"""Let Windows' inbox Basic Display Adapter run on the alioth display device \\_SB.GPU0 and report the DSI panel as an
internal display (needed for sensor auto-rotation: Windows only auto-rotates INTERNAL output technology panels).

usage: python -I aml_gpu0_bda.py <in DSDT.aml> <out DSDT.aml>

Standard Windows mechanism: display.inf binds MSBDA (BasicDisplay.sys) to ACPI\\CLS_0003&SUBCLS_0000 = GPU0's _CLS.
BasicDisplay then evaluates the adapter's _DOD and reports a child as D3DKMDT_VOT_INTERNAL when its ID uses the ACPI
3.0 scheme (bit 31) with display type 4 = internal flat panel (bits 11:8) (RE of BasicDisplay.sys 22621, rva D2C0;
IDs with bit 17 set are dropped, rva 77C4).

Two same-size edits inside Device (GPU0), so no PkgLength changes:
  1. _DEP: \\_SB.MMU1 -> \\_SB.MMU0. Mu-Silicium has MMU1 (GPU SMMU) _STA 0, so the dependency can never be met and
     acpi.sys never enumerated GPU0. (The Adreno driver would need MMU1 back; BasicDisplay does not use it.)
  2. _DOD: 0x00024321 (Qualcomm ID, bit 17 set, type 3) -> 0x80010400 (ACPI 3.0 scheme, BIOS-detectable,
     internal digital flat panel, port 0, index 0).
"""
import struct, sys

src, dst = sys.argv[1], sys.argv[2]
b = bytearray(open(src, 'rb').read())
assert b[:4] == b'DSDT' and sum(b) & 0xFF == 0

sig = b'GPU0\x08_HID\rQCOM2536\x00'
assert b.count(sig) == 1, 'GPU0 device'
name = b.find(sig)
op = name - 5
assert b[op:op + 2] == b'\x5b\x82', 'DeviceOp'
lead = b[op + 2]; n = lead >> 6
plen = (lead & 0x0F) | sum(b[op + 3 + k] << (4 + 8 * k) for k in range(n))
start, end = op + 2, op + 2 + plen
assert end <= len(b)

def one(old, new, what):
    i = b.find(old, start, end)
    assert i > 0 and b.find(old, i + 1, end) < 0, what + ': not exactly one match in GPU0'
    assert len(old) == len(new)
    b[i:i + len(old)] = new
    print(f'{what}: 0x{i:X}')

dep = b.find(b'\x08_DEP\x12', start, end)
assert dep > 0, 'GPU0._DEP'
i = b.find(b'\\._SB_MMU1', dep, dep + 0x80)   # RootChar DualNamePrefix _SB_ MMU1
assert i > 0, 'MMU1 in GPU0._DEP'
seg_at = b.find(b'MMU1', i, i + 16)
b[seg_at:seg_at + 4] = b'MMU0'
print(f'_DEP MMU1 -> MMU0: 0x{seg_at:X}')

one(b'\x08_DOD\x12\x07\x01\x0c\x21\x43\x02\x00', b'\x08_DOD\x12\x07\x01\x0c' + struct.pack('<I', 0x80010400), '_DOD 0x00024321 -> 0x80010400')

b[9] = 0
b[9] = (-sum(b)) & 0xFF
open(dst, 'wb').write(b)
print('ok', len(b))
