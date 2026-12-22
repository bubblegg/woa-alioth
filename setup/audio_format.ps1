# Speakers: 16 bit 48 kHz stereo and default for sound and calls. Earpiece ("Internal Handset Speaker"): 16 bit 48 kHz mono.
# The audio driver accepts only these; other stored formats give silence. Uses what the Sound control panel uses (IPolicyConfig).
param([switch]$Check)
Add-Type @'
using System; using System.Runtime.InteropServices;
[ComImport, Guid("f8679f50-850a-41cf-9c72-430f290290c8"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IWoaPolicyConfig {
  [PreserveSig] int GetMixFormat([MarshalAs(UnmanagedType.LPWStr)] string id, out IntPtr f);
  [PreserveSig] int GetDeviceFormat([MarshalAs(UnmanagedType.LPWStr)] string id, int def, out IntPtr f);
  [PreserveSig] int ResetDeviceFormat([MarshalAs(UnmanagedType.LPWStr)] string id);
  [PreserveSig] int SetDeviceFormat([MarshalAs(UnmanagedType.LPWStr)] string id, IntPtr ep, IntPtr mix);
  [PreserveSig] int GetProcessingPeriod([MarshalAs(UnmanagedType.LPWStr)] string id, int def, IntPtr a, IntPtr b);
  [PreserveSig] int SetProcessingPeriod([MarshalAs(UnmanagedType.LPWStr)] string id, IntPtr a);
  [PreserveSig] int GetShareMode([MarshalAs(UnmanagedType.LPWStr)] string id, IntPtr m);
  [PreserveSig] int SetShareMode([MarshalAs(UnmanagedType.LPWStr)] string id, IntPtr m);
  [PreserveSig] int GetPropertyValue([MarshalAs(UnmanagedType.LPWStr)] string id, int fx, IntPtr k, IntPtr v);
  [PreserveSig] int SetPropertyValue([MarshalAs(UnmanagedType.LPWStr)] string id, int fx, IntPtr k, IntPtr v);
  [PreserveSig] int SetDefaultEndpoint([MarshalAs(UnmanagedType.LPWStr)] string id, int role); }
[ComImport, Guid("870af99c-171d-4f9e-af0d-e63df40c2bc9")] class WoaPolicyConfigClient { }
public static class WoaAudio {
  static IntPtr Wfx(int ch, int mask, int bits, bool flt) { IntPtr p = Marshal.AllocCoTaskMem(40); short al = (short)(ch * bits / 8);
    Marshal.WriteInt16(p, 0, unchecked((short)0xFFFE)); Marshal.WriteInt16(p, 2, (short)ch); Marshal.WriteInt32(p, 4, 48000); Marshal.WriteInt32(p, 8, 48000 * al);
    Marshal.WriteInt16(p, 12, al); Marshal.WriteInt16(p, 14, (short)bits); Marshal.WriteInt16(p, 16, 22); Marshal.WriteInt16(p, 18, (short)bits); Marshal.WriteInt32(p, 20, mask);
    Marshal.Copy(new Guid(flt ? "00000003-0000-0010-8000-00AA00389B71" : "00000001-0000-0010-8000-00AA00389B71").ToByteArray(), 0, p + 24, 16); return p; }
  public static string Get(string id) { IntPtr f; int r = ((IWoaPolicyConfig)new WoaPolicyConfigClient()).GetDeviceFormat(id, 0, out f);
    return r != 0 || f == IntPtr.Zero ? "error " + r.ToString("X8") : Marshal.ReadInt16(f, 2) + " ch " + Marshal.ReadInt32(f, 4) + " Hz " + Marshal.ReadInt16(f, 14) + " bit"; }
  public static int Set(string id, int ch) { int m = ch == 1 ? 4 : 3; return ((IWoaPolicyConfig)new WoaPolicyConfigClient()).SetDeviceFormat(id, Wfx(ch, m, 16, false), Wfx(ch, m, 32, true)); }
  public static int Default(string id) { int r = 0; for (int i = 0; i < 3; i++) r |= ((IWoaPolicyConfig)new WoaPolicyConfigClient()).SetDefaultEndpoint(id, i); return r; } }
'@
foreach ($e in @('^Speakers \(Qualcomm', 2), @('^Internal Handset Speaker \(Qualcomm', 1)) {
    $d = Get-PnpDevice -Class AudioEndpoint -PresentOnly -ErrorAction SilentlyContinue | Where-Object FriendlyName -match $e[0] | Select-Object -First 1
    if (-not $d) { "audio: '$($e[0])' not there yet"; continue }
    $id = $d.InstanceId -replace '^SWD\\MMDEVAPI\\'; $now = [WoaAudio]::Get($id); $want = "$($e[1]) ch 48000 Hz 16 bit"
    if ($now -eq $want) { "audio: $($d.FriendlyName): $now" }
    elseif ($Check) { "  would set $($d.FriendlyName) to $want (now $now)" }
    else { "audio: $($d.FriendlyName): $now -> $want, result $([WoaAudio]::Set($id, $e[1]).ToString('X8'))" }
    if ($e[1] -eq 2 -and -not $Check -and $now -ne $want) { "audio: speakers as default, result $([WoaAudio]::Default($id).ToString('X8'))" }
}
