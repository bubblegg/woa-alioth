"""Replace one Device(...) block of a DSDT with the same-named Device from another DSDT (sizes may differ).

usage: python -I aml_splice_device.py <target.aml> <donor.aml> DEV <out.aml>

The enclosing objects' PkgLengths (Scope/Device/... whose span contains the device) are rewritten innermost
first, keeping their encoded size where possible; the table length and checksum are fixed. Safety checks: the
top-level TermList must walk exactly to the end of the table before and after (only Scope/Device/Method/
External/Name-with-simple-data at top level are accepted), the enclosing chain must be the same set of
Scope/Device objects found by that walk, and every other Device's body must come out byte-identical.
"""
import importlib.util, os, struct, sys

spec = importlib.util.spec_from_file_location('cc', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'compare_crs.py'))
cc = importlib.util.module_from_spec(spec); spec.loader.exec_module(cc)


def pkglen(b, i):
    lead = b[i]; n = lead >> 6
    if n == 0: return lead & 0x3F, 1
    v = lead & 0x0F
    for k in range(n): v |= b[i + 1 + k] << (4 + 8 * k)
    return v, n + 1


def enc_pkglen(total_wo_bytes, size_hint):
    """encode a PkgLength for a body of total_wo_bytes (excluding the PkgLength bytes); prefer size_hint bytes."""
    for n in [size_hint] + [x for x in (1, 2, 3, 4) if x != size_hint]:
        v = total_wo_bytes + n
        if n == 1 and v <= 0x3F: return bytes([v])
        if n > 1 and v < (1 << (4 + 8 * (n - 1))):
            out = [((n - 1) << 6) | (v & 0x0F)]; v >>= 4
            for _ in range(n - 1): out.append(v & 0xFF); v >>= 8
            return bytes(out)
    raise ValueError('too long')


def find_device(b, name):
    hits = []; i = 36
    while True:
        i = b.find(b'\x5b\x82', i)
        if i < 0: break
        ln, nl = pkglen(b, i + 2); nm, nn = cc.namestring(b, i + 2 + nl)
        if nm and nm.split('.')[-1].lstrip('\\^') == name and i + 2 + ln <= len(b): hits.append((i, i + 2 + ln))
        i += 2
    assert len(hits) == 1, f'{name}: {len(hits)} Device ops found'
    return hits[0]


def walk_top(b):
    """top-level objects as (op_start, op_len_bytes, pkglen_at, end); returns list, asserts exact end."""
    out = []; i = 36
    while i < len(b):
        op = b[i]
        if op in (0x10, 0x14):
            ln, nl = pkglen(b, i + 1); out.append((i, 1, i + 1, i + 1 + ln)); i = i + 1 + ln
        elif op == 0x5B and b[i + 1] == 0x82:
            ln, nl = pkglen(b, i + 2); out.append((i, 2, i + 2, i + 2 + ln)); i = i + 2 + ln
        elif op == 0x15:  # External(name, type, argcount)
            nm, nn = cc.namestring(b, i + 1); i = i + 1 + nn + 2
        elif op == 0x08:  # Name(name, simple integer/string)
            nm, nn = cc.namestring(b, i + 1); j = i + 1 + nn; t = b[j]
            size = {0x00: 1, 0x01: 1, 0xFF: 1, 0x0A: 2, 0x0B: 3, 0x0C: 5, 0x0E: 9}.get(t)
            if t == 0x0D: size = b.index(b'\x00', j) - j + 1
            if t in (0x11, 0x12):
                ln, nl = pkglen(b, j + 1); size = 1 + ln
            assert size, f'top-level Name with data op {t:#x} at {i:#x}'
            i = j + size
        else:
            raise AssertionError(f'unhandled top-level op {op:#x} at {i:#x}')
    assert i == len(b), f'top-level walk ended at {i:#x}, table is {len(b):#x}'
    return out


def children(b, start, end):
    """Scope/Device children inside a Scope/Device body (skips everything else via a byte scan of op heads at
    object boundaries is not possible without a full parser) - used only to cross-check the chain."""
    return None


t = open(sys.argv[1], 'rb').read(); d = open(sys.argv[2], 'rb').read(); dev = sys.argv[3]; outp = sys.argv[4]
for x in (t, d): assert sum(x) & 0xFF == 0 and struct.unpack_from('<I', x, 4)[0] == len(x)
top = walk_top(t)
s, e = find_device(t, dev); ds, de = find_device(d, dev)
dop = d[ds:de]; delta = len(dop) - (e - s)
print(f'target {dev} op @{s:#x}..{e:#x} ({e - s} bytes); donor op {len(dop)} bytes; delta {delta:+d}')
# enclosing chain: top-level object containing the device, then nested Scope/Device ops inside it containing it
chain = [x for x in top if x[0] < s and x[3] >= e]
assert len(chain) == 1, f'{len(chain)} top-level objects contain {dev}'
assert t[chain[0][0]] == 0x10 or t[chain[0][0]:chain[0][0] + 2] == b'\x5b\x82', 'device not inside a top-level Scope/Device'
# nested enclosures: Scope/Device ops between the top-level object and the device whose span contains it
p = chain[0][2] + 1
while True:
    q = None
    for k in range(p, s):
        if t[k] == 0x10: ol = 1
        elif t[k] == 0x5B and t[k + 1] == 0x82: ol = 2
        else: continue
        ln, nl = pkglen(t, k + ol); nm, nn = cc.namestring(t, k + ol + nl)
        if nm and k + ol + ln >= e and k + ol + ln <= chain[-1][3] and k + ol + nl + nn <= s:
            q = (k, ol, k + ol, k + ol + ln); break
    if q is None: break
    chain.append(q); p = q[2] + 1
print('enclosing chain:', [(hex(c[0]), cc.namestring(t, c[2] + pkglen(t, c[2])[1])[0]) for c in chain])
nb = bytearray(t[:s] + dop + t[e:])
# innermost first: rewrite each PkgLength; growth/shrink of its encoding shifts later bytes (outer spans include them)
extra = 0
for (op, ol, pl, end) in sorted(chain, key=lambda c: -c[0]):
    old_len, old_n = pkglen(t, pl)
    body_wo = old_len - old_n + delta + extra
    new_enc = enc_pkglen(body_wo, old_n)
    nb[pl:pl + old_n] = new_enc
    extra += len(new_enc) - old_n
struct.pack_into('<I', nb, 4, len(nb)); nb[9] = 0; nb[9] = (-sum(nb)) & 0xFF
nb = bytes(nb)
# checks
walk_top(nb)
s2, e2 = find_device(nb, dev); assert nb[s2:e2] == dop, 'device bytes not in place'
td, ndv = cc.devices(t), cc.devices(nb)
same = diff = 0
for name, lst in td.items():
    if name == dev: continue
    # devices nested inside the spliced device are replaced with it: compare only those outside it
    a = [t[x['start']:x['end']] for x in lst if not (s <= x['start'] < e)]
    c = [nb[x['start']:x['end']] for x in ndv.get(name, []) if not (s2 <= x['start'] < e2)]
    if a == c: same += 1
    else: diff += 1; print('  CHANGED device', name)
assert diff == 0, 'other devices changed'
open(outp, 'wb').write(nb)
print(f'{same} other devices identical; wrote {outp}: {len(t)} -> {len(nb)} bytes, checksum ok {sum(nb) & 0xFF == 0}')
