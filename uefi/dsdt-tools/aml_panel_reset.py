"""Give qcdxkm8250 the alioth panel reset in the key it reads (Display1Reset1Info) inside GPU0._ROM's panel XML.

usage: python -I aml_panel_reset.py <in DSDT.aml> <out DSDT.aml>

Mu's panel XML carries <DisplayResetInfo>2 1000 10000 6000 0</DisplayResetInfo>, a key this qcdx does not know (its key
table has no such name), so the panel was never reset after Modern Standby cuts vddio (LDO14_A): black after wake.
qcdx key Display1Reset1Info (parser 0xD53E0 type 1, user 0xD1398) = "<RESI name>,<asserted level>,<pulse us>,<TRUE: hold
asserted at power-off>". Pulse (0xD41A8) = released, pulse us, asserted, pulse us, released; KeStallExecutionProcessor.
Power-on order 0xE2490: rails -> DSI -> reset pulse -> init sequence. Power-off: reset -> rails.
  DSI_PANEL_RESET = GPU0 _CRS GpioIo TLMM 12 (LineageOS alioth: qcom,platform-reset-gpio = <&tlmm 12>), active low.
Init sequence: Mu's XML has '15 35' (TE on) without its parameter. qcdx checks every command (0xF64B0, length table 0x1C6200:
  type 15 = exactly 2 bytes) and aborts the WHOLE DSIInitSequence at the first bad one, so the last 43 commands incl. 05 29
  (display on) were never sent: no TE, black after every wake (2026-12-12). Fixed to '15 35 00'; verify with panel_seq_check.py.
  FF 0A (10 ms) is put before the first DSI command: settle time after reset (Mu asked for 6 ms there).
BacklightSteps (2026-12-12): missing in Mu's XML -> qcdx default 1 step, so GetPossibleBrightness (0x268B70) offers Windows only
  the levels 0 and 100 and the slider does nothing (0 falls back to 100). 100 = the value in Qualcomm's reference panel XML.
Same length: the keys qcdx ignores (DisplayResetInfo, BacklightBitWidth, PanelDescription) make room, the rest is padded with spaces.
"""
import sys

OLD_RST = b'<DisplayResetInfo>2 1000 10000 6000 0</DisplayResetInfo>'
NEW_RST = b'<Display1Reset1Info>DSI_PANEL_RESET,0,10000,TRUE</Display1Reset1Info>'
OLD_BW = b'<BacklightBitWidth>11</BacklightBitWidth> '
OLD_DESC = b'<PanelDescription>K11a 38 08 0a Single DSI Cmd Mode AMOLED Panel with DSC (1080x2400 24bpp)</PanelDescription>'
OLD_STEPS, NEW_STEPS = b'<BacklightDefault>', b'<BacklightSteps>100</BacklightSteps> <BacklightDefault>'
OLD_TE, NEW_TE = b'\n 15 35\n', b'\n 15 35 00\n'
OLD_INIT, NEW_INIT = b'<DSIInitSequence> 15 9D 01\n', b'<DSIInitSequence> FF 0A\n 15 9D 01\n'

d = bytearray(open(sys.argv[1], 'rb').read())
assert d[:4] == b'DSDT' and sum(d) & 0xFF == 0, 'input is not a valid DSDT'
s = d.find(b'<?xml'); e = d.find(b'\0', s)
assert s > 0 and d.find(b'<?xml', s + 1) < 0, 'expected exactly one panel XML'
x = bytes(d[s:e])
for part in (OLD_RST, OLD_BW, OLD_INIT, OLD_TE, OLD_DESC, OLD_STEPS):
    assert x.count(part) == 1, f'expected once: {part!r}'
new = x.replace(OLD_BW, b'').replace(OLD_INIT, NEW_INIT).replace(OLD_TE, NEW_TE).replace(OLD_DESC, b'').replace(OLD_STEPS, NEW_STEPS)
pad = len(x) - (len(new) - len(OLD_RST) + len(NEW_RST))
assert pad >= 0, f'{-pad} bytes too long'
new = new.replace(OLD_RST, NEW_RST + b' ' * pad)
assert len(new) == len(x)
d[s:e] = new
d[9] = 0; d[9] = -sum(d) & 0xFF
assert sum(d) & 0xFF == 0
open(sys.argv[2], 'wb').write(d)
print(f'panel XML at {s:#x}: Display1Reset1Info set, {pad} pad bytes, checksum {d[9]:#x}')
