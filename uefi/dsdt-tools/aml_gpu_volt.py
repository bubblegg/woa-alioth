"""Run the Adreno 650 on Xiaomi's stock (Android) voltage plan instead of the Kona Windows reference table.

usage: python -I aml_gpu_volt.py <in DSDT.aml> <out DSDT.aml>

Background (2026-12-15 audit): GPU0's PMCL-style method picks one of P001..P005 ("ENGINE_PSTATE_SET",
"GRAPHICS_FREQ_CONTROL", "CORE_CLOCK") by chip id; alioth (SM8250-AC, SIDV 0x20001) falls through to P004:
    670@0x1A0 625@0x180 595@0x140 530@0x100 392@0xC0 315@0x80 235@0x40 156@0x30   (MHz @ RPMh corner)
qcdx hands that table to the GMU unchanged (GMU DTCM perf table), DCVS ran 625 MHz @ TURBO under load.
Xiaomi's stock kernel for this exact SoC (vendor_boot kona v2.1 dtb, gpu-opp-table_v2 + speed-bin 2 = fuse
QFPROM 0x78419B bits 7:5 read back as 2 on this phone) and mainline sm8250.dtsi run the same clocks lower:
    670@0x140 (NOM_L1) 587@0x100 (NOM) 525@0xE0 490@0xC0 441.6@0x90 400@0x80 305@0x40 (LOW_SVS)
This builds that plan, minus 525/441.6: the third per-level DSDT value is keyed by corner in every Kona table
(0x140->0x5F11, 0x100->0x6711, 0xC0->0x7D11, 0x80->0x8C11, 0x40->0xA511) and SVS_L2/SVS_L0 have no known value.
Field rules taken from P001..P005: "GPU" busy value = round(100 * f / f_max) (0 on the lowest level); header
items 8/9 = index of the SVS (0x80) row; 4th PSTATE item = row index; ACD word kept per corner as in P004
(the KMD sends ACD 0 to the GMU anyway).

Patch: the one Store(P004, ...) in the selector becomes Store(GVLT, ...) (same length, no PkgLength changes) and
Name(GVLT, Package) is appended in Scope(\\_SB.GPU0); P004 itself stays (reverting = booting the old image).
"""
import struct, sys

LEVELS = [  # MHz, Hz, RPMh corner (stock gpu-opp-table_v2), ACD word (P004 per corner), corner-keyed 3rd value
    (670, 670000000, 0x140, 0xA02C5FFD, 0x5F11),
    (587, 587000000, 0x100, 0xA02C5FFD, 0x6711),
    (490, 490000000, 0x0C0, 0x802D5FFD, 0x7D11),
    (400, 400000000, 0x080, 0x802D5FFD, 0x8C11),
    (305, 305000000, 0x040, 0xA02D5FFD, 0xA511),
]


def pkglen(body):
    for k in (1, 2, 3, 4):
        v = len(body) + k
        if k == 1 and v <= 0x3F:
            return bytes([v]) + body
        if k > 1 and v < (1 << (4 + 8 * (k - 1))):
            return bytes([((k - 1) << 6) | (v & 0x0F)]) + (v >> 4).to_bytes(k - 1, 'little') + body
    raise ValueError


def i(v):
    if v == 0:
        return b'\x00'
    if v == 1:
        return b'\x01'
    if v < 0x100:
        return b'\x0a' + bytes([v])
    if v < 0x10000:
        return b'\x0b' + struct.pack('<H', v)
    return b'\x0c' + struct.pack('<I', v)


def s(t): return b'\x0d' + t.encode() + b'\x00'


def package(items): return b'\x12' + pkglen(bytes([len(items)]) + b''.join(items))


fmax = LEVELS[0][1]
svs = next(k for k, l in enumerate(LEVELS) if l[2] == 0x80)
rows = []
for k, (mhz, hz, corner, acd, third) in enumerate(LEVELS):
    busy = 0 if k == len(LEVELS) - 1 else round(100 * hz / fmax)
    rows.append(package([s('PSTATE'), i(k), i(hz), i(k), package([s('GPU'), i(busy)]), package([i(corner), i(acd), i(third)])]))
n = len(LEVELS)
rows.append(package([s('PSTATE'), i(n), i(0), i(n), package([s('GPU'), i(0)]), package([i(0), i(0), i(0)])]))
table = package([s('ENGINE_PSTATE_SET'), i(2), s('GRAPHICS_FREQ_CONTROL'), s('CORE_CLOCK'), i(n + 1), i(3), s('TRUE'),
                 i(svs), i(svs)] + rows)
scope = b'\x10' + pkglen(b'\\\x2e_SB_GPU0' + b'\x08GVLT' + table)

t = bytearray(open(sys.argv[1], 'rb').read())
assert t[:4] == b'DSDT' and sum(t) & 0xFF == 0 and struct.unpack_from('<I', t, 4)[0] == len(t)
assert t.count(b'GVLT') == 0, 'already patched'
assert t.count(b'\x08P004') == 1, 'expected one Name(P004)'
assert t.count(b'\x70P004') == 1, 'expected one Store(P004, ...)'
# sanity: P004 is still the Kona table this was derived from (670 MHz top row at corner 0x1A0)
p4 = t.find(b'\x08P004')
assert t.find(struct.pack('<I', 670000000), p4) - p4 < 0x80 and t.find(b'\x0b\xa0\x01', p4) - p4 < 0x100, 'P004 not the expected table'
j = t.find(b'\x70P004')
t[j + 1:j + 5] = b'GVLT'
t += scope
struct.pack_into('<I', t, 4, len(t))
t[9] = 0
t[9] = -sum(t) & 0xFF
assert sum(t) & 0xFF == 0
open(sys.argv[2], 'wb').write(t)
print('GPU0 table -> GVLT (+%d bytes): %s' % (len(scope), ', '.join('%d MHz@0x%X busy %d' % (l[0], l[2], 0 if k == n - 1 else round(100 * l[1] / fmax))
                                                                  for k, l in enumerate(LEVELS))))
