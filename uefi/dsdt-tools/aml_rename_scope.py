"""Rewrite the NameString of one Scope() op (any length change) and fix the PkgLengths of the Scope and every
enclosing Scope/Device, then the table length/checksum. Helpers come from aml_splice_device.py.
usage: python -I aml_rename_scope.py <in.aml> <old path e.g. \\_SB.ADSP.ADCM.AUDD> <new path> <out.aml>"""
import os, struct, sys
src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'aml_splice_device.py')).read()
g = {'__file__': os.path.join(os.path.dirname(os.path.abspath(__file__)), 'aml_splice_device.py')}
exec(src.split('\nt = open(')[0], g)
pkglen, enc_pkglen, walk_top, cc = g['pkglen'], g['enc_pkglen'], g['walk_top'], g['cc']


def encode(path):
    segs = [s.ljust(4, '_').encode() for s in path.lstrip('\\').split('.')]
    pre = b'\\' if path.startswith('\\') else b''
    if len(segs) == 1: return pre + segs[0]
    if len(segs) == 2: return pre + b'\x2e' + b''.join(segs)
    return pre + b'\x2f' + bytes([len(segs)]) + b''.join(segs)


t = open(sys.argv[1], 'rb').read(); old, new = encode(sys.argv[2]), encode(sys.argv[3])
hits = []
i = 36
while (i := t.find(old, i)) >= 0:
    for nl in (1, 2, 3, 4):
        k = i - nl - 1
        if t[k] == 0x10 and pkglen(t, k + 1)[1] == nl: hits.append(k)
    i += 1
assert len(hits) == 1, f'{len(hits)} Scope ops with that name'
k = hits[0]; ln, nl = pkglen(t, k + 1); end = k + 1 + ln; delta = len(new) - len(old)
top = walk_top(t)
chain = [(x[2], x[3]) for x in top if x[0] < k and x[3] >= end]
assert len(chain) == 1
p = chain[0][0]
while True:
    q = None
    for j in range(p + 1, k):
        if t[j] == 0x10: ol = 1
        elif t[j] == 0x5B and t[j + 1] == 0x82: ol = 2
        else: continue
        l2, n2 = pkglen(t, j + ol); nm, nn = cc.namestring(t, j + ol + n2)
        if nm and j + ol + l2 >= end and j + ol + l2 <= chain[-1][1] and j + ol + n2 + nn <= k:
            q = (j + ol, j + ol + l2); break
    if q is None: break
    chain.append(q); p = q[0]
chain.append((k + 1, end))
nb = bytearray(t[:k + 1 + nl] + new + t[k + 1 + nl + len(old):])
extra = 0
for (pl, e) in sorted(chain, key=lambda c: -c[0]):
    ol_len, ol_n = pkglen(t, pl)
    enc = enc_pkglen(ol_len - ol_n + delta + extra, ol_n)
    nb[pl:pl + ol_n] = enc; extra += len(enc) - ol_n
struct.pack_into('<I', nb, 4, len(nb)); nb[9] = 0; nb[9] = (-sum(nb)) & 0xFF
walk_top(bytes(nb))
open(sys.argv[4], 'wb').write(nb)
print(f'scope @{k:#x} renamed, {len(chain)} pkglens fixed, {len(t)} -> {len(nb)} bytes')
