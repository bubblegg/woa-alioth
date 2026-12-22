"""CPU passive cooling for the alioth DSDT (standard ACPI passive cooling: the Windows kernel thermal
manager limits the maximum performance state of the processors listed in a zone's _TZD).

usage: python -I aml_cpu_passive.py <in DSDT.aml> <out DSDT.aml> [passive degC, default 90]

Qualcomm's per-cluster zones TZ1/TZ3/TZ5 have _TZD = {\\_SB.PEP0} with _PSV 105 C. That relied on the closed qcpep
acting as a cooling device; the open PEP is not one, so those trips cooled nothing. This script points each zone at
its own CPUs and sets Linux sm8250.dtsi's passive trip (cpuN-thermal alert0, 90 C):
  TZ1 silver (TSENS cpu0-3 + cpuss0) -> CPU0-3, TZ3 gold (cpu4-6) -> CPU4-6, TZ5 prime (cpu7) -> CPU7.
The existing _TZD/_PSV/_TC1/_TC2/_TSP are renamed in place (X...), new ones are appended in Scope(\\_SB.TZn), so
no existing PkgLength changes. TZ99 (whole SoC, all CPUs, 105 C passive / 115 C critical) is the backstop and is
left as it is.
Must run on a DSDT that aml_tsens_tmp.py already gave _TMP (and _HID removal) to.
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from aml_tsens_tmp import pkg, seg, path, integer, SCOPE, NAME, pkglen_at

CPU = '\\_SB.SYSM.CLUS.CPU{}'
ZONES = {'TZ1_': range(0, 4), 'TZ3_': range(4, 7), 'TZ5_': range(7, 8)}
TC1, TC2, TSP = 2, 1, 5   # dP% = TC1*(Tn-Tn-1) + TC2*(Tn-Tpsv) in tenths of K, sampled every TSP/10 s
RENAME = [b'_TZD', b'_PSV', b'_TC1', b'_TC2', b'_TSP']


def package(items):
    body = bytes([len(items)]) + b''.join(items)
    return b'\x12' + pkg(body)


def main():
    t = bytearray(open(sys.argv[1], 'rb').read())
    psv_c = int(sys.argv[3]) if len(sys.argv) > 3 else 90
    assert 50 <= psv_c <= 105
    psv = 2732 + psv_c * 10
    assert t[:4] == b'DSDT' and sum(t) & 0xFF == 0 and struct.unpack_from('<I', t, 4)[0] == len(t)
    assert b'\x14\x0b_TMP' in t or b'_TMP' in t, 'run aml_tsens_tmp.py first'
    for n in RENAME:
        assert b'X' + n[1:] not in t, f'X{n[1:]} already used'
    zones = {}
    i = 36
    while (i := t.find(b'\x5b\x85', i)) >= 0:
        ln, nl = pkglen_at(t, i + 2); nm = bytes(t[i + 2 + nl:i + 2 + nl + 4]).decode('latin1')
        if nm in ZONES:
            assert nm not in zones; zones[nm] = (i + 2 + nl + 4, i + 2 + ln)
        i += 2
    assert set(zones) == set(ZONES)
    out = b''
    for z, cpus in ZONES.items():
        a, e = zones[z]; body = bytes(t[a:e])
        assert b'PEP0' in body and b'XHID' in body, f'{z}: unexpected zone'
        for nm in RENAME:
            k = body.find(nm)
            assert k > 0 and body.count(nm) == 1, f'{z}: {nm}'
            assert body[k - 1] == 0x08 or body[k - 2] == 0x14 or body[k - 3] == 0x14, f'{z}: {nm} not a definition'
            t[a + k:a + k + 4] = b'X' + nm[1:]
        out += SCOPE('\\_SB.' + z,
                     NAME('_TZD', package([path(CPU.format(c)) for c in cpus])) +
                     NAME('_PSV', integer(psv)) + NAME('_TC1', integer(TC1)) +
                     NAME('_TC2', integer(TC2)) + NAME('_TSP', integer(TSP)))
    t += out
    struct.pack_into('<I', t, 4, len(t)); t[9] = 0; t[9] = (-sum(t)) & 0xFF
    assert sum(t) & 0xFF == 0
    open(sys.argv[2], 'wb').write(t)
    print(f'{len(ZONES)} zones, passive {psv_c} C, +{len(out)} bytes -> {sys.argv[2]} ({len(t)} bytes)')


if __name__ == '__main__':
    main()
