"""Set GPU0's panel XML to the panel's stock 120 Hz timing (k11a 38 08 0a), same length.

usage: python -I aml_panel_120.py <in DSDT.aml> <out DSDT.aml>     prints the @offset:old=new argument for patch_uefi_dsdt.py

From the stock dtbo (timings 60 / 90 / 120 Hz share link clock and DSC): 120 Hz = porches VFP 4, VBP 8, VSW 4 and the last
start command 60 10 instead of 60 00. The shorter numbers are filled up with spaces between the elements.
"""
import sys
d = bytearray(open(sys.argv[1], 'rb').read())
assert d[:4] == b'DSDT' and sum(d) & 0xFF == 0, 'input is not a valid DSDT'
s = d.find(b'<?xml'); e = d.find(b'\0', s)
assert s > 0 and d.find(b'<?xml', s + 1) < 0, 'expected exactly one panel XML'
x = old = bytes(d[s:e])
for a, b in ((b'<DSIRefreshRate>0x3C0000<', b'<DSIRefreshRate>0x780000<'), (b'\n 15 60 00\n', b'\n 15 60 10\n'),
             (b'<VerticalFrontPorch>600</VerticalFrontPorch>', b'<VerticalFrontPorch>4</VerticalFrontPorch>  '),
             (b'<VerticalBackPorch>560</VerticalBackPorch>', b'<VerticalBackPorch>8</VerticalBackPorch>  '),
             (b'<VerticalSyncPulse>32</VerticalSyncPulse>', b'<VerticalSyncPulse>4</VerticalSyncPulse> ')):
    assert len(a) == len(b) and x.count(a) == 1, a
    x = x.replace(a, b)
f = next(i for i in range(len(x)) if x[i] != old[i]); l = max(i for i in range(len(x)) if x[i] != old[i]) + 1
d[s:e] = x; d[9] = 0; d[9] = -sum(d) & 0xFF
open(sys.argv[2], 'wb').write(d)
print(f'@{s + f:#x}:{old[f:l].hex()}={x[f:l].hex()}')
