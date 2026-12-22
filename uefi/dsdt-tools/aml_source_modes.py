"""Give games landscape low-resolution modes: rewrite GPU0's PRIMARY_SOURCE_MODES in panel-native (portrait) orientation.

usage: python -I aml_source_modes.py <in DSDT.aml> <out DSDT.aml>

Root cause (2026-12-15): qcdx offers the primary display the source modes listed in the GPU0 ACPI config section
"PRIMARY_SOURCE_MODES" (Kona DSDT: 32 standard landscape sizes 640x480 .. 3200x1800) that fit the panel's native
target mode. alioth's panel is natively portrait 1080x2400 and the desktop runs rotated 270, so only the five sizes
<= 1080 wide survive (640x480, 640x360, 800x600, 960x540, 1024x768) and Windows rotates them to portrait
(480x640 ... 768x1024): no 1280x720 / 1920x1080 for games.
Fix: list the sizes in target (portrait) space - 720x1280 is shown as 1280x720 after the rotation - all fitting
1080x2400. Every entry is Package(2){WordConst w, WordConst h} (all values 0x100..0xFFFF), so the 32 slots are
rewritten in place: no PkgLength changes anywhere.
"""
import struct, sys

# (width, height) in the panel's native portrait space; Windows shows them as height x width (landscape)
MODES = [
    (360, 640), (480, 640), (480, 720), (600, 800), (540, 960), (600, 960), (600, 1024), (768, 1024),
    (640, 1136), (768, 1152), (864, 1152), (540, 1200), (900, 1200), (720, 1280), (768, 1280), (800, 1280),
    (960, 1280), (1024, 1280), (750, 1334), (768, 1360), (768, 1366), (900, 1440), (720, 1440), (1050, 1400),
    (1080, 1440), (720, 1600), (900, 1600), (1050, 1680), (864, 1920), (1080, 1920), (1080, 2160), (1080, 2340),
]
NATIVE_W, NATIVE_H = 1080, 2400
assert len(MODES) == 32 and len(set(MODES)) == 32
assert all(256 <= w <= NATIVE_W and 256 <= h <= NATIVE_H for w, h in MODES)

t = bytearray(open(sys.argv[1], 'rb').read())
assert t[:4] == b'DSDT' and sum(t) & 0xFF == 0 and struct.unpack_from('<I', t, 4)[0] == len(t)
key = b'\x0dPRIMARY_SOURCE_MODES\x00'
assert t.count(key) == 1, 'expected one PRIMARY_SOURCE_MODES'
p = t.find(key) + len(key)
assert t[p] == 0x0A and t[p + 1] == 32, 'count is not ByteConst 32: %r' % t[p:p + 2]
p += 2
old = []
for k in range(32):
    # Package(2){WordConst, WordConst} = 12 02 | 02 | 0B lo hi | 0B lo hi   (PkgLength 1 byte = 8)
    assert t[p:p + 3] == b'\x12\x08\x02' and t[p + 3] == 0x0B and t[p + 6] == 0x0B, 'slot %d: %s' % (k, t[p:p + 9].hex())
    old.append(struct.unpack_from('<H', t, p + 4)[0:1] + struct.unpack_from('<H', t, p + 7))
    w, h = MODES[k]
    struct.pack_into('<H', t, p + 4, w)
    struct.pack_into('<H', t, p + 7, h)
    p += 9
t[9] = 0
t[9] = -sum(t) & 0xFF
assert sum(t) & 0xFF == 0
open(sys.argv[2], 'wb').write(t)
print('PRIMARY_SOURCE_MODES rewritten in place')
print('  old:', ' '.join('%dx%d' % m for m in old))
print('  new (shown landscape):', ' '.join('%dx%d' % (h, w) for w, h in MODES))
