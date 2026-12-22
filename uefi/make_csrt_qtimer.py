"""Append a Qualcomm QTimer resource group (VEN_QCOM DEV_100A) to a CSRT, for HalExtQCTimer.dll.

usage: python -I make_csrt_qtimer.py <in_csrt.aml> <out_csrt.aml>

Without an always-on timer Windows disables every LPI idle state deeper than WFI (C3/C4/cluster/DRIPS showed
Flags=0 in the Kernel-Processor-Power rundown, 2026-12-08). On Qualcomm the always-on timer is the QTimer frame,
registered by HalExtQCTimer.dll, which binds the CSRT group QCOM/0x100A. Layout recovered from the dll:
  group header (24 bytes): Length, 'QCOM', SubvendorId 0, DeviceId 0x100A, SubdeviceId 0, Revision 0, Reserved,
                           SharedInfoLength 0
  timer descriptor (32 bytes): Length 0x20, Type 2 (timer), Subtype 0, Uid,
                           u32 1 (descriptor kind the dll registers), u64 CNTBase frame physical address,
                           u32 counter frequency (Hz), u32 GSIV
The dll maps 4 KB at the base and uses CNTP_CVAL (+0x20), CNTP_TVAL (+0x28), CNTP_CTL (+0x2C); the counter is
read from CNTPCT_EL0. SM8250 QTimer frame 0: CNTBase 0x17C21000, SPI 8 = GSIV 40 (GTDT GT block and Linux
sm8250.dtsi agree), 19.2 MHz.
"""
import struct, sys

FRAME_BASE = 0x17C21000
FREQ_HZ = 19200000
GSIV = 40
UID = 0

src, dst = sys.argv[1], sys.argv[2]
t = bytearray(open(src, 'rb').read())
assert t[:4] == b'CSRT' and struct.unpack_from('<I', t, 4)[0] == len(t) and sum(t) & 0xFF == 0, 'input CSRT bad'

# refuse to add a second 100A group
o = 36
while o < len(t):
    glen, = struct.unpack_from('<I', t, o)
    assert glen >= 24 and o + glen <= len(t), f'bad group at {o}'
    assert not (t[o + 4:o + 8] == b'QCOM' and struct.unpack_from('<H', t, o + 12)[0] == 0x100A), 'already has QCOM 100A'
    o += glen
assert o == len(t)

desc = struct.pack('<IHHIIQII', 0x20, 2, 0, UID, 1, FRAME_BASE, FREQ_HZ, GSIV)
assert len(desc) == 0x20
grp = struct.pack('<I4sIHHHHI', 24 + len(desc), b'QCOM', 0, 0x100A, 0, 0, 0, 0) + desc
t += grp
struct.pack_into('<I', t, 4, len(t))
t[9] = 0
t[9] = (-sum(t)) & 0xFF
assert sum(t) & 0xFF == 0
open(dst, 'wb').write(t)
print(f'CSRT {len(t) - len(grp)} -> {len(t)} bytes; added QCOM 100A timer @{FRAME_BASE:#x} {FREQ_HZ} Hz GSIV {GSIV}')
