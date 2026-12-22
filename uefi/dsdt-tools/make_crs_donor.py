"""Make a one-device donor table for aml_splice_device.py: device DEV from <target.aml> with its _CRS buffer
replaced by the _CRS buffer of the same-named device in <old.aml> (e.g. restore the Kona LLC_ resources).

usage: python -I make_crs_donor.py <target.aml> <old.aml> DEV <donor.aml>
Only handles Name(_CRS, Buffer) or a _CRS method whose first Buffer is the template (the first 0x11 op after the
_CRS name inside the device); prints both buffers decoded by compare_crs for checking.
"""
import importlib.util, os, struct, sys
here = os.path.dirname(os.path.abspath(__file__))
def load(n):
    s = importlib.util.spec_from_file_location(n, os.path.join(here, n + '.py')); m = importlib.util.module_from_spec(s)
    return s, m
spec = importlib.util.spec_from_file_location('cc', os.path.join(here, 'compare_crs.py'))
cc = importlib.util.module_from_spec(spec); spec.loader.exec_module(cc)


def pkglen(b, i):
    lead = b[i]; n = lead >> 6
    if n == 0: return lead & 0x3F, 1
    v = lead & 0x0F
    for k in range(n): v |= b[i + 1 + k] << (4 + 8 * k)
    return v, n + 1


def enc_pkglen(body_wo, hint):
    for n in [hint] + [x for x in (1, 2, 3, 4) if x != hint]:
        v = body_wo + n
        if n == 1 and v <= 0x3F: return bytes([v])
        if n > 1 and v < (1 << (4 + 8 * (n - 1))):
            out = [((n - 1) << 6) | (v & 0x0F)]; v >>= 4
            for _ in range(n - 1): out.append(v & 0xFF); v >>= 8
            return bytes(out)
    raise ValueError


def find_device(b, name):
    hits = []; i = 36
    while True:
        i = b.find(b'\x5b\x82', i)
        if i < 0: break
        ln, nl = pkglen(b, i + 2); nm, nn = cc.namestring(b, i + 2 + nl)
        if nm and nm.split('.')[-1].lstrip('\\^') == name and i + 2 + ln <= len(b): hits.append((i, i + 2 + ln))
        i += 2
    assert len(hits) == 1, f'{name}: {len(hits)} found'
    return hits[0]


def crs_buffer(b, s, e):
    """(start, end) of the Buffer op (0x11 ...) that holds the _CRS template inside device span s..e"""
    k = b.find(b'_CRS', s, e); assert k > 0, 'no _CRS'
    j = b.find(b'\x11', k + 4, e); assert j > 0
    ln, nl = pkglen(b, j + 1)
    return j, j + 1 + ln


t = open(sys.argv[1], 'rb').read(); o = open(sys.argv[2], 'rb').read(); dev = sys.argv[3]
s, e = find_device(t, dev); os_, oe = find_device(o, dev)
bs, be = crs_buffer(t, s, e); obs, obe = crs_buffer(o, os_, oe)
print('target _CRS buffer:', t[bs:be].hex()); print('old    _CRS buffer:', o[obs:obe].hex())
dop = bytearray(t[s:bs] + o[obs:obe] + t[be:e])
# fix the device's PkgLength (op 5B 82 at 0..1)
old_len, old_n = pkglen(t, s + 2)
body_wo = old_len - old_n + (obe - obs) - (be - bs)
enc = enc_pkglen(body_wo, old_n)
dop[2:2 + old_n] = enc
# a Method(_CRS){Return(Buffer)} wrapping the buffer: fix its PkgLength too (same encoded size required)
k = t.find(b'_CRS', s, e)
for n in (1, 2):
    m = k - 1 - n
    if t[m] == 0x14 and pkglen(t, m + 1)[1] == n and m + 1 + pkglen(t, m + 1)[0] >= be:
        ml, mn = pkglen(t, m + 1); menc = enc_pkglen(ml - mn + (obe - obs) - (be - bs), mn)
        assert len(menc) == mn, 'method PkgLength size changed'
        r = m - s + (len(enc) - old_n); dop[r + 1:r + 1 + mn] = menc
        print(f'_CRS method PkgLength {ml:#x} -> {pkglen(menc, 0)[0]:#x}')
        break
tbl = bytearray(t[:36] + bytes(dop)); struct.pack_into('<I', tbl, 4, len(tbl)); tbl[9] = 0; tbl[9] = (-sum(tbl)) & 0xFF
open(sys.argv[4], 'wb').write(tbl)
print(f'donor {sys.argv[4]}: device {e - s} -> {len(dop)} bytes')
