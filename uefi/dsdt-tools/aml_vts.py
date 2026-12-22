"""Add PMIC thermistor thermal zones to the alioth DSDT, Microsoft thermal-extension style (no OS workaround):

  Device(VTSn) { _HID "F3VT0001"; _UID n; _DEP {\\_SB.ADCx}; Method TSCF -> {"\\??\\QCOM_ADCx", "<channel>", divisor} }
  ThermalZone(TZxx) { _DSM {14d399cd-7a27-4b18-8fb4-7cb7b9f4e500}: fn0 -> {0x05}, fn2 -> "\\_SB.VTSn" (String);
                      _DEP {\\_SB.VTSn}; _TZP }
The f3vts driver binds to F3VT0001 and answers IOCTL_THERMAL_READ_TEMPERATURE from Qualcomm's qcadc driver.
Zones are generic ACPI thermal zones (no _HID), so acpi.sys runs its thermal-zone logic for them.

usage: python -I aml_vts.py <in DSDT.aml> <out DSDT.aml>
"""
import os, struct, sys, uuid
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from aml_tsens_tmp import pkg, seg, path, integer, METHOD, SCOPE, NAME, IF, RET, ARG0, ARG1  # noqa: E402

ARG2 = b'\x6a'
# zone, sensor device, ADC device (ACPI), qcadc link, channel, physical units per degree C, _TZP (tenths of s)
SENSORS = [
    ('TZPM', 'VTS0', 'ADC1', r'\??\QCOM_ADC',  'PMIC_THERM', 1000, 100),  # PM8150 die
    ('TZS1', 'VTS1', 'ADC1', r'\??\QCOM_ADC',  'SYS_THERM1', 1,    100),  # PM8150 AMUX_THM1 100k NTC
    ('TZPA', 'VTS2', 'ADC1', r'\??\QCOM_ADC',  'PA_THERM',   1,    100),  # PM8150 AMUX_THM2
    ('TZP1', 'VTS3', 'ADC2', r'\??\QCOM_ADC2', 'PA_THERM1',  1,    100),  # PM8150B thermistor
    ('TZS4', 'VTS4', 'ADC3', r'\??\QCOM_ADC3', 'SYS_THERM4', 1,    100),  # PM8150L thermistors
    ('TZS5', 'VTS5', 'ADC3', r'\??\QCOM_ADC3', 'SYS_THERM5', 1,    100),
    ('TZS6', 'VTS6', 'ADC3', r'\??\QCOM_ADC3', 'SYS_THERM6', 1,    100),
]
# XO_THERM, SYS_THERM2, SYS_THERM3 read full scale (no thermistor fitted on alioth): left out.
MS_THERMAL_DSM = uuid.UUID('14d399cd-7a27-4b18-8fb4-7cb7b9f4e500').bytes_le


def string(s): return b'\x0d' + s.encode('ascii') + b'\x00'
def buffer(b): return b'\x11' + pkg(integer(len(b)) + bytes(b))
def package(*el): return b'\x12' + pkg(bytes([len(el)]) + b''.join(el))
def LEQUAL(a, b): return b'\x93' + a + b
def DEVICE(name, body): return b'\x5b\x82' + pkg(seg(name) + body)
def THERMALZONE(name, body): return b'\x5b\x85' + pkg(seg(name) + body)


def sensor_dev(dev, adc, link, chan, div, uid):
    return DEVICE(dev, NAME('_HID', string('F3VT0001')) + NAME('_UID', integer(uid)) +
                  NAME('_DEP', package(path('\\_SB.' + adc))) +
                  METHOD('TSCF', 0, RET(package(string(link), string(chan), integer(div)))))


def zone(tz, dev, tzp):
    dsm = METHOD('_DSM', 4,
                 IF(LEQUAL(ARG0, buffer(MS_THERMAL_DSM)),
                    IF(LEQUAL(ARG2, integer(0)), RET(buffer(b'\x05'))) +     # functions 0 and 2
                    # acpi.sys 22621 requires a String path here (result type checked == String at rva 435E8,
                    # then resolved with its namespace lookup); a bare device reference fails INVALID_OBJTYPE.
                    IF(LEQUAL(ARG2, integer(2)), RET(string('\\_SB.' + dev)))) +
                 RET(buffer(b'\x00')))
    return THERMALZONE(tz, dsm + NAME('_DEP', package(path('\\_SB.' + dev))) + NAME('_TZP', integer(tzp)))


def main():
    t = bytearray(open(sys.argv[1], 'rb').read())
    assert t[:4] == b'DSDT' and sum(t) & 0xFF == 0 and struct.unpack_from('<I', t, 4)[0] == len(t)
    for tz, dev, adc, *_ in SENSORS:
        for n in (tz, dev, 'TSCF'):
            assert seg(n) not in t, f'name {n} already used'
        assert b'\x5b\x82' in t and seg(adc) in t
    body = b''
    for i, (tz, dev, adc, link, chan, div, tzp) in enumerate(SENSORS):
        body += sensor_dev(dev, adc, link, chan, div, i) + zone(tz, dev, tzp)
    out = SCOPE('\\_SB', body)
    t += out
    struct.pack_into('<I', t, 4, len(t)); t[9] = 0; t[9] = (-sum(t)) & 0xFF
    assert sum(t) & 0xFF == 0
    open(sys.argv[2], 'wb').write(t)
    print(f'{len(SENSORS)} sensors/zones, +{len(out)} bytes -> {sys.argv[2]} ({len(t)} bytes)')


if __name__ == '__main__':
    main()
