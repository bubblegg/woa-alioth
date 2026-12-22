"""Add Name(_DEP, Package(){<path>}) to one Device of a DSDT: builds a donor table holding only
Scope(\\_SB){Device(DEV){_DEP + original body}} and lets aml_splice_device.py splice it in (it fixes the
enclosing PkgLengths, the table length and checksum, and checks every other Device stays byte-identical).

usage: python -I aml_add_dep.py <in.aml> DEV <\\_SB.XXXX> <out.aml>
e.g.   aml_add_dep.py DSDT_adsptree2_pci0.aml QPPX \\_SB.MMU0 DSDT_pci0_dep.aml
(DEV must sit directly in \\_SB, and must not already have a _DEP.)
"""
import os, struct, subprocess, sys, tempfile


class sp:  # same helpers as aml_splice_device.py (that script runs on import)
    @staticmethod
    def pkglen(b, i):
        lead = b[i]; n = lead >> 6
        if n == 0: return lead & 0x3F, 1
        v = lead & 0x0F
        for k in range(n): v |= b[i + 1 + k] << (4 + 8 * k)
        return v, n + 1

    @staticmethod
    def enc_pkglen(total_wo_bytes, size_hint):
        for n in [size_hint] + [x for x in (1, 2, 3, 4) if x != size_hint]:
            v = total_wo_bytes + n
            if n == 1 and v <= 0x3F: return bytes([v])
            if n > 1 and v < (1 << (4 + 8 * (n - 1))):
                out = [((n - 1) << 6) | (v & 0x0F)]; v >>= 4
                for _ in range(n - 1): out.append(v & 0xFF); v >>= 8
                return bytes(out)
        raise ValueError('too long')


src, dev, path, dst = sys.argv[1:5]
b = open(src, 'rb').read()
hits = []; i = 36
while (i := b.find(b'\x5b\x82', i)) >= 0:
    ln, nl = sp.pkglen(b, i + 2)
    if b[i + 2 + nl:i + 6 + nl] == dev.encode() and i + 2 + ln <= len(b): hits.append((i, i + 2 + ln))
    i += 2
assert len(hits) == 1, f'{dev}: {len(hits)} Device ops'
s, e = hits[0]
ln, nl = sp.pkglen(b, s + 2)
name_at = s + 2 + nl
assert b[name_at:name_at + 4] == dev.encode(), 'Device name must be a plain NameSeg'
body = b[name_at + 4:e]
assert b'_DEP' not in body[:64], 'already has _DEP?'
segs = [x.ljust(4, '_') for x in path.lstrip('\\').split('.')]   # ASL "_SB" = NameSeg "_SB_"
assert all(len(x) == 4 for x in segs) and len(segs) == 2, 'path must be \\XXXX.YYYY'
ns = b'\\\x2e' + segs[0].encode() + segs[1].encode()       # RootChar DualNamePrefix seg seg
pkg_body = b'\x01' + ns                                     # NumElements 1, element = NameString
dep = b'\x08_DEP\x12' + sp.enc_pkglen(len(pkg_body), 1) + pkg_body
dev_body = dev.encode() + dep + body
devop = b'\x5b\x82' + sp.enc_pkglen(len(dev_body), nl) + dev_body
scope_body = b'_SB_' + devop
scope = b'\x10' + sp.enc_pkglen(len(scope_body), 4) + scope_body
hdr = bytearray(b[:36]); struct.pack_into('<I', hdr, 4, 36 + len(scope)); hdr[9] = 0
donor = bytearray(hdr + scope); donor[9] = (-sum(donor)) & 0xFF
with tempfile.TemporaryDirectory() as t:
    dp = os.path.join(t, 'donor.aml'); open(dp, 'wb').write(donor)
    r = subprocess.run([sys.executable, '-I', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'aml_splice_device.py'), src, dp, dev, dst])
    sys.exit(r.returncode)
