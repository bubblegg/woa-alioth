"""Make the alioth TSENS thermal zones interrupt driven (Microsoft thermal-extension sensor devices + f3tsens).

usage: python -I aml_tsens_irq.py <in DSDT.aml> <out DSDT.aml> [_TZP tenths of s for the TSENS zones, default 0]

Input: a DSDT already processed by aml_tsens_tmp.py (zones TZ0-7, 9, 12, 13, 99 have _TMP/_TZP, no _HID).
Adds, in Scope(\\_SB):
  Device(TSNC) { _HID "F3TS0001"; _CRS: TM0 0x0C263000, TM1 0x0C265000, Interrupt(Level, High, Shared) 538, 539 }
  Device(TSZn) { _HID "F3TZ0001"; _UID n; _DEP {TSNC}; Name TSCF = bitmask of the zone's TSENS sensors }
and, per zone: _DSM {14d399cd-7a27-4b18-8fb4-7cb7b9f4e500} fn0 {5}, fn2 "\\_SB.TSZn"; _DEP {TSZn}.
In place (same length): the zone's old _TMP -> XTMP and _DEP -> XDEP; _TZP value -> argument; PEP0's _CRS
descriptors for GSIV 538/539 (TSENS0/1 upper-lower, never connected by the open PEP) Exclusive -> Shared, so the
TSENS controller device can own the interrupt.
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from aml_tsens_tmp import ZONES, seg, path, integer, NAME, SCOPE, pkglen_at  # noqa: E402
from aml_vts import string, buffer, package, DEVICE, METHOD, IF, RET, LEQUAL, ARG0, ARG2, MS_THERMAL_DSM  # noqa: E402

TM = [(0x0C263000, 0x200), (0x0C265000, 0x200)]
IRQ = [538, 539]          # GIC SPI 506/507 (Linux sm8250.dtsi tsens0/1 "uplow")


def mem32(base, ln): return b'\x86\x09\x00\x01' + struct.pack('<II', base, ln)
def irq(gsiv, flags=0x09): return b'\x89\x06\x00' + bytes([flags, 1]) + struct.pack('<I', gsiv)  # consumer, level, high, shared


def scopes_of(t, name):
    """(body start, end) of every top-level-style Scope(\\_SB.name) in the table."""
    p = path('\\_SB.' + name)
    out, i = [], 36
    while (i := t.find(p, i)) >= 0:
        for back in (2, 3, 4, 5):           # 0x10 + PkgLength(1..4) + path
            s = i - back
            if s >= 0 and t[s] == 0x10:
                ln, nl = pkglen_at(t, s + 1)
                if nl == back - 1:
                    out.append((i + len(p), s + 1 + ln)); break
        i += 1
    return out


def zone_body(t, name):
    i = 36
    while (i := t.find(b'\x5b\x85', i)) >= 0:
        ln, nl = pkglen_at(t, i + 2)
        if bytes(t[i + 2 + nl:i + 6 + nl]) == seg(name):
            return i + 6 + nl, i + 2 + ln
        i += 2
    raise KeyError(name)


def rename_def(t, a, e, old, new, what):
    """rename the single definition (Name 0x08 / Method 0x14) of `old` inside t[a:e]"""
    body = bytes(t[a:e]); hits = []
    k = 0
    while (k := body.find(old, k)) >= 0:
        if body[k - 1] == 0x08 or 0x14 in body[max(0, k - 3):k]:
            hits.append(k)
        k += 1
    assert len(hits) == 1, f'{what}: {old} definitions {len(hits)}'
    t[a + hits[0]:a + hits[0] + 4] = new


def main():
    t = bytearray(open(sys.argv[1], 'rb').read())
    tzp = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    assert 0 <= tzp <= 255
    assert t[:4] == b'DSDT' and sum(t) & 0xFF == 0 and struct.unpack_from('<I', t, 4)[0] == len(t)
    devs = [f'TSZ{i:X}' for i in range(len(ZONES))]
    for n in ['TSNC', 'XTMP', 'XDEP'] + devs:
        assert seg(n) not in t, f'name {n} already used'

    # PEP0 _CRS: TSENS upper/lower interrupts Exclusive(AndWake) -> Shared(AndWake)
    for g in IRQ:
        pat = b'\x89\x06\x00\x11\x01' + struct.pack('<I', g)
        assert t.count(pat) == 1, f'PEP0 descriptor for {g}'
        t[t.find(pat) + 3] = 0x19

    out = DEVICE('TSNC', NAME('_HID', string('F3TS0001')) + NAME('_UID', integer(0)) +
                 NAME('_CRS', buffer(mem32(*TM[0]) + mem32(*TM[1]) + irq(IRQ[0]) + irq(IRQ[1]) + b'\x79\x00')))
    for (z, (sensors, _)), dev, uid in zip(ZONES.items(), devs, range(len(ZONES))):
        mask = sum(1 << s for s in sensors)
        out += DEVICE(dev, NAME('_HID', string('F3TZ0001')) + NAME('_UID', integer(uid)) +
                      NAME('_DEP', package(path('\\_SB.TSNC'))) + NAME('TSCF', integer(mask)))
        a, e = zone_body(t, z)
        assert b'_DSM' not in t[a:e], f'{z}: has _DSM'
        rename_def(t, a, e, b'_DEP', b'XDEP', z)
        sc = scopes_of(t, z)
        tm = [(sa, se) for sa, se in sc if b'_TMP' in t[sa:se]]
        assert len(tm) == 1, f'{z}: _TMP scopes {len(tm)}'
        sa, se = tm[0]
        rename_def(t, sa, se, b'_TMP', b'XTMP', z)
        k = bytes(t[sa:se]).find(b'\x08_TZP\x0a')
        assert k >= 0, f'{z}: _TZP'
        # No polling: trips arrive by threshold interrupt (acpi.sys keeps one waiting read per zone bracketing its
        # trips), and a temperature query (perf counter / WMI) makes acpi.sys send an immediate read on demand.
        t[sa + k + 6] = tzp
        dsm = METHOD('_DSM', 4,
                     IF(LEQUAL(ARG0, buffer(MS_THERMAL_DSM)),
                        IF(LEQUAL(ARG2, integer(0)), RET(buffer(b'\x05'))) +
                        IF(LEQUAL(ARG2, integer(2)), RET(string('\\_SB.' + dev)))) +
                     RET(buffer(b'\x00')))
        out += SCOPE('\\_SB.' + z, dsm + NAME('_DEP', package(path('\\_SB.' + dev))))
    # PMIC thermistor zones (aml_vts, f3vts): no trips, so nothing to wait for; read on demand only.
    from aml_vts import SENSORS
    for z, *_ in SENSORS:
        a, e = zone_body(t, z)
        k = bytes(t[a:e]).find(b'\x08_TZP\x0a')
        assert k >= 0 and bytes(t[a:e]).count(b'\x08_TZP') == 1, f'{z}: _TZP'
        t[a + k + 6] = tzp
    out = SCOPE('\\_SB', out)
    t += out
    struct.pack_into('<I', t, 4, len(t)); t[9] = 0; t[9] = (-sum(t)) & 0xFF
    assert sum(t) & 0xFF == 0
    open(sys.argv[2], 'wb').write(t)
    print(f'{len(ZONES)} TSENS zones -> f3tsens, _TZP {tzp}, +{len(out)} bytes -> {sys.argv[2]} ({len(t)} bytes)')


if __name__ == '__main__':
    main()
