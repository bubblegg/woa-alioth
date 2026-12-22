"""Give the alioth DSDT's TSENS thermal zones a real _TMP (standard ACPI: acpi.sys then reports temperatures,
runs _PSV/_CRT and polls with _TZP itself - no driver, no OS-side workaround).

usage: python -I aml_tsens_tmp.py <in DSDT.aml> <out DSDT.aml>

How it works:
  * Appends, at the end of the table, top-level Scope(\\_SB) { OperationRegion(TSN0/TSN1, SystemMemory, ...)
    Field(...) TA00..TA15 / TB00..TB08; Method TSCV(raw) -> tenths of Kelvin } and one
    Scope(\\_SB.TZxx) { Method(_TMP) ; Name(_TZP, n) } per zone. Appending needs no PkgLength fix-ups of
    existing objects; only the table length and checksum change.
  * A zone that already has Name(_TZP, Zero) gets that object renamed to XTZP in place (same length), so the new
    _TZP is not a duplicate.
SM8250 TSENS v2 (Linux sm8250.dtsi): TM 0x0C263000 (16 sensors), 0x0C265000 (9 sensors); TM_Sn_STATUS at
+0xA0+4n: [11:0] last temperature in signed deci-degC, bit 21 valid.
Sensors: tsens0 0 aoss0, 1-4 cpu0-3, 5 cpuss0, 6 cpuss1, 7-10 cpu4-7 top, 11-14 cpu4-7 bottom, 15 gpu top;
         tsens1 16 aoss1, 17 wlan, 18 video, 19 ddr, 20 q6-hvx, 21 camera, 22 cdsp, 23 npu, 24 gpu bottom.
"""
import struct, sys

ZONES = {  # zone: (sensors (global index), _TZP in tenths of s, rename existing _TZP)
    'TZ0_': ([1, 2, 3, 4, 5], 100),            # silver CPU cluster (reporting)
    'TZ1_': ([1, 2, 3, 4, 5], 30),             # silver CPU cluster (passive 105 C on PEP0)
    'TZ2_': ([7, 8, 9, 11, 12, 13, 6], 100),   # gold cpu4-6 (reporting)
    'TZ3_': ([7, 8, 9, 11, 12, 13, 6], 30),    # gold cpu4-6 (passive)
    'TZ4_': ([10, 14], 100),                   # prime cpu7 (reporting)
    'TZ5_': ([10, 14], 30),                    # prime cpu7 (passive)
    'TZ6_': ([15, 24], 30),                    # GPU (passive on GPU0)
    'TZ7_': ([22], 100),                       # CDSP / compute (QCOM2551 = TSENS 22 in Qualcomm's 253B+n ids)
    'TZ9_': ([17], 100),                       # WLAN (QCOM254C = TSENS 17)
    'TZ12': ([16], 100),                       # AOSS1 (QCOM254B = TSENS 16)
    'TZ13': (list(range(25)), 100),            # SoC maximum (reporting)
    'TZ99': (list(range(25)), 30),             # SoC maximum (system passive + critical)
}
# TZ11 (QCOM25BF, modem junction MJCT) and the PMIC-ADC zones (TZ31/51/58/59/61/32) are not TSENS: left alone.


def pkg(body):
    """PkgLength + body"""
    n = len(body)
    for k in (1, 2, 3, 4):
        v = n + k
        if k == 1 and v <= 0x3F:
            return bytes([v]) + body
        if k > 1 and v < (1 << (4 + 8 * (k - 1))):
            out = [((k - 1) << 6) | (v & 0x0F)]; v >>= 4
            for _ in range(k - 1):
                out.append(v & 0xFF); v >>= 8
            return bytes(out) + body
    raise ValueError


def seg(s):
    s = s.ljust(4, '_'); assert len(s) == 4
    return s.encode()


def path(p):  # absolute \A.B or \A
    parts = p.lstrip('\\').split('.')
    if len(parts) == 1:
        return b'\\' + seg(parts[0])
    if len(parts) == 2:
        return b'\\\x2e' + seg(parts[0]) + seg(parts[1])
    return b'\\\x2f' + bytes([len(parts)]) + b''.join(seg(x) for x in parts)


def integer(v):
    if v == 0: return b'\x00'
    if v == 1: return b'\x01'
    if v <= 0xFF: return b'\x0a' + bytes([v])
    if v <= 0xFFFF: return b'\x0b' + struct.pack('<H', v)
    if v <= 0xFFFFFFFF: return b'\x0c' + struct.pack('<I', v)
    return b'\x0e' + struct.pack('<Q', v)


ARG0, ARG1, L0, L1 = b'\x68', b'\x69', b'\x60', b'\x61'
def AND(a, b, t=b'\x00'): return b'\x7b' + a + b + t
def OR(a, b, t): return b'\x7d' + a + b + t
def ADD(a, b, t): return b'\x72' + a + b + t
def STORE(a, t): return b'\x70' + a + t
def LNOT(a): return b'\x92' + a
def LGREATER(a, b): return b'\x94' + a + b
def IF(pred, body): return b'\xa0' + pkg(pred + body)
def RET(a): return b'\xa4' + a
def METHOD(name, nargs, body): return b'\x14' + pkg(seg(name) + bytes([nargs]) + body)
def SCOPE(p, body): return b'\x10' + pkg(path(p) + body)
def NAME(n, v): return b'\x08' + seg(n) + v


def regs(prefix, cnt):
    return [f'{prefix}{i:02d}' for i in range(cnt)]


TA, TB = regs('TA', 16), regs('TB', 9)
FIELDS = TA + TB  # global sensor index -> field name


def opregion(name, base, length):
    return b'\x5b\x80' + seg(name) + b'\x00' + integer(base) + integer(length)


def field(region, names):  # DWordAcc, NoLock, Preserve; each 32 bits
    return b'\x5b\x81' + pkg(seg(region) + b'\x03' + b''.join(seg(n) + b'\x20' for n in names))


INVALID = 2982  # 25.0 C in tenths of K: returned for a not-valid / out-of-range sample (never trips anything)
tscv = METHOD('TSCV', 1,
              IF(LNOT(AND(ARG0, integer(0x00200000))), RET(integer(INVALID))) +
              STORE(AND(ARG0, integer(0x0FFF)), L0) +
              IF(AND(L0, integer(0x0800)), OR(L0, integer(0xFFFFFFFFFFFFF000), L0)) +
              ADD(L0, integer(2732), L1) +
              IF(LGREATER(L1, integer(2732 + 1400)), RET(integer(INVALID))) +  # > 140 C: not a real reading
              RET(L1))
helpers = SCOPE('\\_SB', opregion('TSN0', 0x0C2630A0, 16 * 4) + field('TSN0', TA) +
                opregion('TSN1', 0x0C2650A0, 9 * 4) + field('TSN1', TB) + tscv)


def call_tscv(idx):
    return path('\\_SB.TSCV') + path('\\_SB.' + FIELDS[idx])


def tmp_method(sensors):
    body = STORE(call_tscv(sensors[0]), L0)
    for s in sensors[1:]:
        body += STORE(call_tscv(s), L1) + IF(LGREATER(L1, L0), STORE(L1, L0))
    return METHOD('_TMP', 0, body + RET(L0))


def pkglen_at(b, i):
    lead = b[i]; n = lead >> 6
    if n == 0: return lead & 0x3F, 1
    v = lead & 0x0F
    for k in range(n): v |= b[i + 1 + k] << (4 + 8 * k)
    return v, n + 1


def main():
    t = bytearray(open(sys.argv[1], 'rb').read())
    assert t[:4] == b'DSDT' and t[8] == 2 and sum(t) & 0xFF == 0 and struct.unpack_from('<I', t, 4)[0] == len(t)
    for n in ['TSN0', 'TSN1', 'TSCV', 'XTZP'] + FIELDS:
        assert seg(n) not in t, f'name {n} already used'
    # locate zones
    zones = {}
    i = 36
    while (i := t.find(b'\x5b\x85', i)) >= 0:
        ln, nl = pkglen_at(t, i + 2); nm = bytes(t[i + 2 + nl:i + 2 + nl + 4]).decode('latin1')
        if nm in ZONES:
            assert nm not in zones; zones[nm] = (i + 2 + nl + 4, i + 2 + ln)
        i += 2
    assert set(zones) == set(ZONES), set(ZONES) - set(zones)
    out = helpers
    for z, (sensors, tzp) in ZONES.items():
        a, e = zones[z]; body = bytes(t[a:e])
        assert b'_TMP' not in body
        k = body.find(b'\x08_TZP')
        if k >= 0:
            assert body.count(b'\x08_TZP') == 1 and body[k + 5] == 0x00, f'{z}: _TZP not Name(_TZP, Zero)'
            t[a + k + 1:a + k + 5] = b'XTZP'
        # acpi.sys runs its thermal-zone logic (ACPI\ThermalZone id, _TMP/_TZP/_PSV/_CRT, GUID_DEVICE_THERMAL_ZONE,
        # kernel thermal manager) only for a ThermalZone WITHOUT _HID (22621 acpi.sys: _HID lookup at rva 1AF5C,
        # thermal path at 3FFA8). Qualcomm's zones carry _HID for their closed qcpep: rename _HID/_UID in place.
        for nm in (b'_HID', b'_UID'):
            k = body.find(b'\x08' + nm)
            assert k >= 0 and body.count(b'\x08' + nm) == 1, f'{z}: {nm}'
            t[a + k + 1:a + k + 5] = b'X' + nm[1:]
        out += SCOPE('\\_SB.' + z, tmp_method(sensors) + NAME('_TZP', integer(tzp)))
    t += out
    struct.pack_into('<I', t, 4, len(t)); t[9] = 0; t[9] = (-sum(t)) & 0xFF
    assert sum(t) & 0xFF == 0
    open(sys.argv[2], 'wb').write(t)
    print(f'{len(ZONES)} zones, +{len(out)} bytes -> {sys.argv[2]} ({len(t)} bytes)')


if __name__ == '__main__':
    main()
