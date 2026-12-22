"""Give GPU0 a working BLCP (backlight control packet) method for the alioth panel.

usage: python -I aml_blcp.py <in DSDT.aml> <out DSDT.aml>

qcdxkm8250 sets DSI-panel brightness in 0xE3F28: it evaluates \\_SB.GPU0.BLCP(level, x) (0xD4B94: level = 0..65535, method
name table 0x147518) and sends every packet found in the returned buffer:
  { u32 length; u8 DSI data type; u8 payload[length - 1]; }  ... a zero length ends the list, buffer at most 0x100 bytes.
Mu's BLCP returns 256 zero bytes = no packet, so qcdx falls back to the 8-bit "15 51 xx". The AMS667 panel has an 11-bit
brightness register: DCS 0x51 needs two bytes, high then low (its own init list uses "39 51 00 00").

The old method is renamed XLCP (unused); the new one is added in a Scope at the end of the DSDT, so no PkgLength changes.
"""
import struct, sys

MAX_LEVEL = 2047    # 11 bits (BacklightBitWidth in Mu's XML)


def pkg(body):
    for k in (1, 2, 3, 4):
        v = len(body) + k
        if k == 1 and v <= 0x3F:
            return bytes([v]) + body
        if k > 1 and v < (1 << (4 + 8 * (k - 1))):
            return bytes([((k - 1) << 6) | (v & 0x0F)]) + (v >> 4).to_bytes(k - 1, 'little') + body
    raise ValueError


def word(v): return b'\x0b' + struct.pack('<H', v)


L0, ARG0 = b'\x60', b'\x68'
packet = struct.pack('<I', 4) + bytes([0x39, 0x51, 0, 0])
body = (b'\x08RBUF\x11' + pkg(word(0x100) + packet) +                       # Name (RBUF, Buffer (0x100) {packet})
        b'\x77' + ARG0 + word(MAX_LEVEL) + L0 +                             # Local0 = Arg0 * MAX_LEVEL
        b'\x78' + L0 + word(0xFFFF) + b'\x00' + L0 +                        # Local0 /= 0xFFFF
        b'\x7a' + L0 + b'\x0a\x08' + b'\x88RBUF\x0a\x06\x00' +              # RBUF [6] = Local0 >> 8
        b'\x7b' + L0 + b'\x0a\xff' + b'\x88RBUF\x0a\x07\x00' +              # RBUF [7] = Local0 & 0xFF
        b'\xa4RBUF')                                                        # Return (RBUF)
scope = b'\x10' + pkg(b'\\\x2e_SB_GPU0' + b'\x14' + pkg(b'BLCP\x02' + body))

t = bytearray(open(sys.argv[1], 'rb').read())
assert t[:4] == b'DSDT' and t[8] == 2 and sum(t) & 0xFF == 0 and struct.unpack_from('<I', t, 4)[0] == len(t)
old = b'\x14\x15BLCP\x02\x08RBUF\x11\x04\x0b\x00\x01\xa4RBUF'
assert t.count(b'BLCP') == 1 and t.count(old) == 1, "expected exactly one BLCP: Mu's empty one"
i = t.find(old) + 2
t[i:i + 4] = b'XLCP'
t += scope
struct.pack_into('<I', t, 4, len(t))
t[9] = 0; t[9] = -sum(t) & 0xFF
assert sum(t) & 0xFF == 0
open(sys.argv[2], 'wb').write(t)
print(f'BLCP replaced (+{len(scope)} bytes), levels 0..{MAX_LEVEL}')
