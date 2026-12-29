# Speaker protection: gives the amplifier driver (cs35l41amp) the program and tuning Android uses, and this phone's own calibration.
# Started by machine_setup.ps1 (first start of Windows, as SYSTEM) and by repair.ps1. Without these files the speakers work, but unprotected and quieter.
#   cs35l41\ next to this script   spk-prot.wmfw, amp0.bin (top), amp1.bin (bottom): stock files, see vendor\get_firmware.py
#   persist partition of the phone  audio/cs35l41_cal.bin (bottom), audio/cs35l41_cal_right.bin (top): measured at the factory. Only read.
$ErrorActionPreference = 'Stop'; $to = "$env:SystemRoot\System32\drivers\DriverData\f3proj\cs35l41"
New-Item -ItemType Directory -Path $to -Force | Out-Null
Copy-Item "$PSScriptRoot\cs35l41\*" $to -Force; "speaker protection files: $(@(Get-ChildItem $to).Count)"

if (-not ('Woa.Ext4' -as [type])) { Add-Type -TypeDefinition @"
using System; using System.Collections.Generic; using System.IO; using System.Text;
namespace Woa { public class Ext4 : IDisposable {   // the few parts of ext4 needed to read a small file; never writes
  FileStream s; long off; int bs, isz, ipg, dsz; uint first; bool wide;
  public Ext4(string disk, long offset) { s = new FileStream(disk, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 4096); off = offset; var b = Raw(1024, 1024);
    if (H(b, 56) != 0xEF53) throw new Exception("not ext4"); bs = 1024 << (int)U(b, 24); ipg = (int)U(b, 40); isz = H(b, 88); first = U(b, 20); wide = (U(b, 96) & 0x80) != 0; dsz = wide ? H(b, 254) : 32; }
  public void Dispose() { s.Dispose(); }
  static uint U(byte[] b, int o) { return BitConverter.ToUInt32(b, o); } static int H(byte[] b, int o) { return BitConverter.ToUInt16(b, o); }
  byte[] Raw(long o, int n) { long a = o & ~4095L; int d = (int)(o - a), len = (d + n + 4095) & ~4095, g = 0; var b = new byte[len]; s.Seek(off + a, SeekOrigin.Begin);
    while (g < len) { int r = s.Read(b, g, len - g); if (r <= 0) throw new Exception("short read"); g += r; } var q = new byte[n]; Buffer.BlockCopy(b, d, q, 0, n); return q; }
  byte[] Inode(uint n) { long g = (n - 1) / ipg, i = (n - 1) % ipg; var d = Raw((long)(first + 1) * bs + g * dsz, dsz); return Raw((U(d, 8) | (wide ? (long)U(d, 40) << 32 : 0)) * bs + i * isz, isz); }
  void Map(byte[] h, int o, List<long[]> l) { if (H(h, o) != 0xF30A) throw new Exception("no extents");
    for (int i = 1; i <= H(h, o + 2); i++) { int e = o + 12 * i; if (H(h, o + 6) == 0) l.Add(new long[] { U(h, e), H(h, e + 4) & 0x7FFF, ((long)H(h, e + 6) << 32) | U(h, e + 8) }); else Map(Raw((((long)H(h, e + 8) << 32) | U(h, e + 4)) * bs, bs), 0, l); } }
  byte[] Data(byte[] n) { long size = U(n, 4); if (size > 1 << 20) throw new Exception("too large"); var r = new byte[size];
    if ((U(n, 32) & 0x10000000) != 0) { Buffer.BlockCopy(n, 40, r, 0, (int)Math.Min(60, size)); return r; }
    var l = new List<long[]>(); Map(n, 40, l); foreach (var e in l) { long p = e[0] * bs; int c = (int)Math.Min(e[1] * bs, size - p); if (c > 0) Buffer.BlockCopy(Raw(e[2] * bs, c), 0, r, (int)p, c); } return r; }
  public byte[] Read(string path) { uint n = 2; foreach (var part in path.Split('/')) { var d = Data(Inode(n)); n = 0;
      for (int o = 0; o + 8 <= d.Length && H(d, o + 4) >= 8; o += H(d, o + 4)) if (U(d, o) != 0 && Encoding.UTF8.GetString(d, o + 8, d[o + 6]) == part) { n = U(d, o); break; }
      if (n == 0) throw new Exception(part + " not found"); } return Data(Inode(n)); }
} }
"@ }
$p = @(Get-Partition | Where-Object GptType -eq '{6c95e238-e343-4ba8-b489-8681ed22ad0b}')   # persist
if ($p.Count -ne 1) { "speaker calibration: $($p.Count) persist partitions found, not used"; return }
try {
    $e = New-Object Woa.Ext4 "\\.\PhysicalDrive$($p[0].DiskNumber)", $p[0].Offset
    try { foreach ($c in @('cal0.bin', 'audio/cs35l41_cal_right.bin'), @('cal1.bin', 'audio/cs35l41_cal.bin')) { $b = $e.Read($c[1]); if ($b.Length -ne 4) { throw "$($c[1]): $($b.Length) bytes" }; [IO.File]::WriteAllBytes("$to\$($c[0])", $b) } } finally { $e.Dispose() }
    'speaker calibration of this phone: found'
} catch { "speaker calibration: $($_.Exception.Message); the program starts with its default" }
