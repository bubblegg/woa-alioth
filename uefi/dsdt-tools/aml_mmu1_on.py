"""Enable \\_SB.MMU1 (Adreno GPU SMMU, QCOM2509) in the alioth DSDT, now that the PEP can power it.

usage: python -I aml_mmu1_on.py <in DSDT.aml> <out DSDT.aml>

Two same-size edits inside Device (MMU1), so no PkgLength changes:
  1. Method (_STA) { Return (Zero) } -> Method (XSTA): with no _STA, ACPI treats the device as present+enabled (0x0F).
  2. _DEP \\_SB.PEP0 -> \\_SB.MMU0. The PEP runs MMU1's F0 (GPU_CX GDSC + clocks) at PEP_DPM_PREPARE_DEVICE, before
     qcsmmu loads on MMU1, from the SMMC.bin descriptor that qcsmmu submits when it starts on MMU0. MMU0 started
     means the descriptor is there; without it MMU1 would start with the GPU SMMU unpowered.
     (MMU0 itself depends on PEP0, so PEP0 is still ahead of MMU1.)
GPU0's _DEP is left on MMU0 (aml_gpu0_bda.py) until MMU1 is proven.
"""
import sys

src, dst = sys.argv[1], sys.argv[2]
b = bytearray(open(src, 'rb').read())
assert b[:4] == b'DSDT' and sum(b) & 0xFF == 0

sig = b'MMU1\x08_HID\rQCOM2509\x00'
assert b.count(sig) == 1, 'MMU1 device'
name = b.find(sig)
op = name - 4
assert b[op:op + 2] == b'\x5b\x82', 'DeviceOp'
lead = b[op + 2]; n = lead >> 6
assert n == 1
plen = (lead & 0x0F) | (b[op + 3] << 4)
start, end = op + 2, op + 2 + plen


def one(old, new, what):
    i = b.find(old, start, end)
    assert i > 0 and b.find(old, i + 1, end) < 0, what + ': not exactly one match in MMU1'
    assert len(old) == len(new)
    b[i:i + len(old)] = new
    print(f'{what}: 0x{i:X}')


one(b'\x14\x08_STA\x00\xa4\x00', b'\x14\x08XSTA\x00\xa4\x00', '_STA (Return Zero) -> XSTA')
one(b'\x08_DEP\x12\x0c\x01\\._SB_PEP0', b'\x08_DEP\x12\x0c\x01\\._SB_MMU0', '_DEP PEP0 -> MMU0')

b[9] = 0
b[9] = (-sum(b)) & 0xFF
open(dst, 'wb').write(b)
print('ok', len(b))
