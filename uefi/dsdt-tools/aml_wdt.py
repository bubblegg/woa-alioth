"""Add the Snapdragon 865 APSS watchdog to the alioth DSDT so the f3wdt driver can bind to it (2026-12-10):

  Device(WDT0) { _HID "F3WD0001"; _UID 0; _CRS { Memory32Fixed(RW, 0x17C10000, 0x1000) } }

APSS WDT = Linux "qcom,apss-wdt-sm8250" / kpss register layout (RST +4, EN +8, STS +0xC, BARK +0x10, BITE +0x14,
32768 Hz ticks); UEFI leaves it disabled (live read: EN 0, BARK 0x7FFFF, BITE 0xFFFFF). Its bark interrupt
(GIC SPI 0) is not listed: f3wdt only uses the bite (hardware reset).

usage: python -I aml_wdt.py <in DSDT.aml> <out DSDT.aml>
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from aml_tsens_tmp import pkg, seg, integer, NAME, SCOPE  # noqa: E402

WDT_BASE, WDT_LEN = 0x17C10000, 0x1000


def string(s): return b'\x0d' + s.encode('ascii') + b'\x00'
def buffer(b): return b'\x11' + pkg(integer(len(b)) + bytes(b))
def mem32(base, ln): return b'\x86\x09\x00\x01' + struct.pack('<II', base, ln)
def DEVICE(name, body): return b'\x5b\x82' + pkg(seg(name) + body)


def main():
    t = bytearray(open(sys.argv[1], 'rb').read())
    assert t[:4] == b'DSDT' and sum(t) & 0xFF == 0 and struct.unpack_from('<I', t, 4)[0] == len(t)
    assert seg('WDT0') not in t and b'F3WD0001' not in t, 'watchdog device already present'
    assert struct.pack('<I', WDT_BASE) not in t, 'another device already claims the APSS watchdog range'
    dev = DEVICE('WDT0', NAME('_HID', string('F3WD0001')) + NAME('_UID', integer(0)) +
                 NAME('_CRS', buffer(mem32(WDT_BASE, WDT_LEN) + b'\x79\x00')))
    out = SCOPE('\\_SB', dev)
    t += out
    struct.pack_into('<I', t, 4, len(t)); t[9] = 0; t[9] = (-sum(t)) & 0xFF
    assert sum(t) & 0xFF == 0
    open(sys.argv[2], 'wb').write(t)
    print(f'WDT0 added, +{len(out)} bytes -> {sys.argv[2]} ({len(t)} bytes)')


if __name__ == '__main__':
    main()
