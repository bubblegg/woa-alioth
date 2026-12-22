"""Build the Qualcomm (qcdx8250) \\_SB.GPU0 for alioth as an SSDT-shaped AML file to splice into the DSDT.

usage: python -I aml_gpu0_qcdx.py <Renegade alioth DSDT .asl> <panel.xml> <out dir>
writes <out dir>\\gpu0_qcdx.asl, gpu0_qcdx.aml (compiled by the WDK's asl.exe) and k11a_qcdx.xml.

Source: the Kona GPU0 device from the Renegade alioth DSDT (Qualcomm SM8250 firmware layout: resources, RESI
resource names, ENGS/TMDT/PMCL..., _ROM panel configuration), changed only where alioth differs:
  * _HID QCOM053A -> QCOM253A (the ID qcdx8250.inf matches);
  * _ROM serves one panel, alioth's k11a 38 08 0a (Samsung EA8079, 1080x2400 DSC command mode). The XML is
    Xiaomi's own config from the stock XBL DisplayDxe (fw xbl.img, the file the boot firmware drives this panel
    with), plus the PanelName / EDID / Detailed Timing groups Windows reports to the OS
    (physical size 69.5 x 154.6 mm from the stock dtbo qcom,mdss-pan-physical-*-dimension);
    Renegade's six Kona reference panels (MTP Sharp/Truly) are dropped;
  * the AVStream child AVS0 drops \\_SB.VFE0 from its _DEP (no camera front end device on alioth's DSDT).
"""
import os, re, subprocess, sys

asl_in, xml_in, out = sys.argv[1], sys.argv[2], sys.argv[3]
ASL = os.path.join(os.environ.get('WOA_SDK', 'sdk'), 'microsoft.windows.wdk.x64', 'c', 'tools', '10.0.28000.0', 'x64', 'ACPIVerify', 'asl.exe')
lines = open(asl_in, encoding='latin-1').read().split('\n')


def block(start):
    """index of the line closing the block whose header is lines[start] (braces balance)."""
    d = 0
    for i in range(start, len(lines)):
        d += lines[i].count('{') - lines[i].count('}')
        if i > start and d == 0:
            return i
    raise ValueError('unbalanced')


g0 = next(i for i, l in enumerate(lines) if l.strip() == 'Device(GPU0)' and 'QCOM053A' in lines[i + 2])
g1 = block(g0)
dev = lines[g0:g1 + 1]
ind = len(dev[0]) - len(dev[0].lstrip())
dev = [l[ind:] if l[:ind].strip() == '' else l for l in dev]

# _HID
n = sum(1 for l in dev if 'Name(_HID, "QCOM053A")' in l)
assert n == 1, n
dev = [l.replace('Name(_HID, "QCOM053A")', 'Name(_HID, "QCOM253A")') for l in dev]

# AVS0 _DEP without VFE0
k = next(i for i, l in enumerate(dev) if l.strip() == r'\_SB_.VFE0')
assert dev[k - 1].strip() == r'\_SB_.IMM0,' and dev[k - 4].strip() == 'Name(_DEP, Package(0x3)', dev[k - 4:k + 2]
dev[k - 1] = dev[k - 1].replace(r'\_SB_.IMM0,', r'\_SB_.IMM0')
dev[k - 4] = dev[k - 4].replace('Package(0x3)', 'Package(0x2)')
del dev[k]

# panel XML: Xiaomi XBL config + Windows identity groups
x = open(xml_in, 'rb').read().rstrip(b'\0').decode('ascii')
head = '<?xml version="1.0" encoding="utf-8"?>'
assert x.startswith(head)
ident = ("<PanelName>K11A 38 08 0A AMOLED</PanelName>"
         "<Group id='EDID Configuration'> <ManufactureID>0x104D</ManufactureID> <ProductCode>850</ProductCode>"
         " <SerialNumber>0x000001</SerialNumber> <WeekofManufacture>0x01</WeekofManufacture>"
         " <YearofManufacture>0x1E</YearofManufacture> <EDIDVersion>1</EDIDVersion> <EDIDRevision>3</EDIDRevision>"
         " <VideoInputDefinition>0x80</VideoInputDefinition> <HorizontalScreenSize>0x07</HorizontalScreenSize>"
         " <VerticalScreenSize>0x0F</VerticalScreenSize> <DisplayTransferCharacteristics>0x78</DisplayTransferCharacteristics>"
         " <FeatureSupport>0x2</FeatureSupport></Group>"
         "<Group id='Detailed Timing'> <HorizontalScreenSizeMM>0x46</HorizontalScreenSizeMM>"
         " <VerticalScreenSizeMM>0x9B</VerticalScreenSizeMM> <HorizontalVerticalScreenSizeMM>0x00</HorizontalVerticalScreenSizeMM></Group>")
xml = head + ident + x[len(head):]
open(os.path.join(out, 'k11a_qcdx.xml'), 'w', newline='').write(xml)
data = xml.encode('ascii') + b'\0'

# _ROM
r0 = next(i for i, l in enumerate(dev) if l.strip() == 'Method(_ROM, 0x3, NotSerialized)')
r1 = (lambda s: next(i for i in range(s, len(dev)) if sum(a.count('{') - a.count('}') for a in dev[s:i + 1]) == 0 and i > s))(r0)
sp = ' ' * (len(dev[r0]) - len(dev[r0].lstrip()))
hexl = [sp + '        ' + ', '.join(f'0x{c:02x}' for c in data[i:i + 16]) + (',' if i + 16 < len(data) else '')
        for i in range(0, len(data), 16)]
rom = [sp + 'Method(_ROM, 0x3, NotSerialized)', sp + '{',
       sp + f'    Name(PCFG, Buffer(0x{len(data):x})', sp + '    {'] + hexl + [sp + '    })',
       sp + '    Store(PCFG, Local2)',
       sp + '    If(LNot(LLess(Arg0, SizeOf(Local2))))', sp + '    {', sp + '        Return(Buffer(One) { 0x00 })', sp + '    }',
       sp + '    Store(Arg0, Local0)',
       sp + '    If(LGreater(Arg1, 0x1000))', sp + '    {', sp + '        Store(0x1000, Local1)', sp + '    }',
       sp + '    Else', sp + '    {', sp + '        Store(Arg1, Local1)', sp + '    }',
       sp + '    If(LGreater(Add(Local0, Local1, ), SizeOf(Local2)))', sp + '    {',
       sp + '        Subtract(SizeOf(Local2), Local0, Local1)', sp + '    }',
       sp + '    CreateField(Local2, Multiply(0x8, Local0, ), Multiply(0x8, Local1, ), RBUF)',
       sp + '    Return(RBUF)', sp + '}']
dev = dev[:r0] + rom + dev[r1 + 1:]

# _INI: chip identity the firmware failed to publish. Mu-Silicium's ACPI patcher stores 0 into \_SB.SOID and
# \_SB.SDFE on alioth (its SIDS "SM8250" / SIDV 0x20001 are right), so _HRV loses the SoC type/family bits
# (REV_011E) and the PMCL speed-bin tables never match. Kona firmware stores chip ID 0x164 (SM8250; the stock
# dtb is qcom,msm-id <0x164 0x20001>) and family 0x5D (every REV_ in qcdx8250.inf has family bits 1 = 0x5D).
# Only values the firmware left 0 are filled; acpi.sys runs _INI before it reads _HRV.
u = next(i for i, l in enumerate(dev) if l.strip() == 'Name(_UID, Zero)')
sp = ' ' * (len(dev[u]) - len(dev[u].lstrip()))
dev[u + 1:u + 1] = [sp + 'Method(_INI, 0x0, NotSerialized)', sp + '{',
                    sp + r'    If(LEqual(\_SB_.SOID, Zero))', sp + '    {', sp + r'        Store(0x164, \_SB_.SOID)', sp + '    }',
                    sp + r'    If(LEqual(\_SB_.SDFE, Zero))', sp + '    {', sp + r'        Store(0x5d, \_SB_.SDFE)', sp + '    }',
                    sp + '}']

# Panel GPIOs. RESI names the resources qcdx looks up by index in its translated resource list; Renegade's (and
# the Kona reference) RESI ends in DSI_PANEL_RESET and DSI_PANEL_MODE_SELECT, but _CRS carries no GPIO at all, so
# qcdx's StartDevice fails the index check (event 0x381 -> STATUS_INVALID_PARAMETER, code 43).
#  * DSI_PANEL_RESET = TLMM GPIO 12 (alioth dtsi qcom,platform-reset-gpio = <&tlmm 12 0>; free in this DSDT),
#    appended as resource 13 in both ABUF and BBUF, same descriptor layout as the DSDT's other \_SB.GIO0 GpioIo,
#    Exclusive + PullNone;
#  * DSI_PANEL_MODE_SELECT is dropped: alioth's panel has no mode-select pin.
# GPU register bases. Renegade's GPU0 _CRS carries SM8150 (msmnile) addresses for the Adreno blocks: GFX_REGS
# 0x02C00000, GFX_REG_CONT 0x02C60000 (cx_dbgc + GMU + GPU_CC window) and GPU_CC 0x02C90000. SM8250 has them at
# 0x03D00000 / 0x03D60000 / 0x03D90000 (stock alioth vendor_boot DT: kgsl-3d0@3d00000, gmu@3d6a000, gpucc@3d90000;
# same layout inside each block). With the old bases qcdx's first GMU CX write ([GFX_REG_CONT] + 0x1E3C0, FAL_INTF)
# went to 0x02C7E3C0, which nothing decodes on SM8250 -> CPU stall, 0x101 (2026-12-09; the same write to
# 0x03D7E3C0 works live). PDC (BBUF: 0x0B290000 / 0x0B490000), RPMH CPRF, video and the GPU IRQ (SPI 300 -> 332)
# already match SM8250.
RELOC = {0x02C00000: 0x03D00000, 0x02C60000: 0x03D60000, 0x02C90000: 0x03D90000}


def buf_range(nm):
    b = next(i for i, l in enumerate(dev) if re.match(rf'Name\({nm}, Buffer\(0x[0-9a-f]+\)', l.strip()))
    e = next(i for i in range(b, b + 30) if dev[i].strip() == '0x79, 0x00')
    return b, e


for nm in ('ABUF', 'BBUF'):
    b, e = buf_range(nm)
    raw = bytes(int(h, 16) for l in dev[b + 2:e] for h in re.findall(r'0x([0-9a-fA-F]{2})', l))
    data_b = bytearray(raw)
    p, hits = 0, 0
    while p < len(data_b):
        t, ln = data_b[p], data_b[p + 1] | data_b[p + 2] << 8
        if t == 0x86:
            base = int.from_bytes(data_b[p + 4:p + 8], 'little')
            if base in RELOC:
                data_b[p + 4:p + 8] = RELOC[base].to_bytes(4, 'little')
                hits += 1
        p += 3 + ln
    assert hits == 3, (nm, hits)
    lead = dev[e][:len(dev[e]) - len(dev[e].lstrip())]
    dev[b + 2:e] = [lead + ', '.join(f'0x{c:02x}' for c in data_b[i:i + 12]) + ',' for i in range(0, len(data_b), 12)]

gpio = bytes([0x8c, 0x20, 0x00, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00,
              0x19, 0x00, 0x23, 0x00, 0x00, 0x00, 0x0c, 0x00]) + b'\\_SB.GIO0\0'
assert len(gpio) == 0x23
# GPU_RSCC. qcdx maps an optional resource named GPU_RSCC; without it (event 0x339) it falls back to
# GFX_REG_CONT + 0x2D000, where A640 (SM8150/SC8180X) has its RSCC. A650 moved the RSCC out of the GMU window to
# its own block (stock alioth DT kgsl-3d0 "rscc" = <0x3de0000 0x10000>); 0x03D8D000 does not answer and qcdx's
# leaf 0x2BC1F8 (RSCC/PDC setup) stalled the CPU there (0x101, 2026-12-09 gpu0v dump: [adapter+0x68] -> PA
# 0x3D8D000). Added as a memory resource right before the panel GPIO, with its RESI name in the same position.
rscc = bytes([0x86, 0x09, 0x00, 0x01]) + (0x03DE0000).to_bytes(4, 'little') + (0x10000).to_bytes(4, 'little')
gpio = rscc + gpio
for nm in ('ABUF', 'BBUF'):
    b = next(i for i, l in enumerate(dev) if l.strip() == f'Name({nm}, Buffer(0x92)')
    e = next(i for i in range(b, b + 20) if dev[i].strip() == '0x79, 0x00')
    dev[b] = dev[b].replace('Buffer(0x92)', f'Buffer(0x{0x92 + len(gpio):x})')
    lead = dev[e][:len(dev[e]) - len(dev[e].lstrip())]
    dev[e:e + 1] = [lead + ', '.join(f'0x{c:02x}' for c in gpio[i:i + 12]) + ',' for i in range(0, len(gpio), 12)] + [dev[e]]
for nm in ('AINF', 'BINF'):
    b = next(i for i, l in enumerate(dev) if l.strip() == f'Name({nm}, Package(0x11)')
    m = next(i for i in range(b, b + 120) if dev[i].strip() == '"DSI_PANEL_MODE_SELECT",')
    assert dev[m - 3].strip() == 'Package(0x3)' and dev[m - 4].strip() == '},' and dev[m + 2].strip() == '}', dev[m - 4:m + 3]
    dev[m - 4] = dev[m - 4].replace('},', '}')
    del dev[m - 3:m + 3]
    # GPU_RSCC goes right before DSI_PANEL_RESET (same index as in _CRS)
    r = next(i for i in range(b, b + 120) if dev[i].strip() == '"DSI_PANEL_RESET",')
    assert dev[r - 3].strip() == 'Package(0x3)' and dev[r - 2].strip() == '{' and \
        dev[r - 1].strip() == '"RESOURCE",' and dev[r + 1].strip() == '"DISPLAY"' and dev[r + 2].strip() == '}', \
        dev[r - 3:r + 3]
    dev[r - 3:r - 3] = [dev[r - 3], dev[r - 2], dev[r - 1], dev[r].replace('"DSI_PANEL_RESET"', '"GPU_RSCC"'),
                        dev[r + 1].replace('"DISPLAY"', '"GRAPHICS"'), dev[r + 2] + ',']

body = '\n'.join(dev)
ext = sorted(set(re.findall(r'\\_SB_\.([A-Z0-9_]{4})', body)))
DEVS = {'IMM0', 'IMM1', 'MMU0', 'MMU1', 'PEP0', 'PILC', 'PMIC', 'RPEN', 'SCM0', 'TREE'}
src = ['DefinitionBlock("gpu0_qcdx.aml", "SSDT", 0x2, "QCOMM ", "GPU0QCDX", 0x1)', '{']
src += [f'    External(\\_SB_.{e}, {"DeviceObj" if e in DEVS else "IntObj"})' for e in ext if e != 'PSUB']
src += ['    External(\\_SB_.PSUB, StrObj)', '    Scope(\\_SB_)', '    {']
src += ['        ' + l if l else l for l in dev] + ['    }', '}', '']
p = os.path.join(out, 'gpu0_qcdx.asl')
open(p, 'w', newline='\r\n').write('\n'.join(src))
r = subprocess.run([ASL, '/nologo', '/Fo=' + os.path.join(out, 'gpu0_qcdx.aml'), p], capture_output=True, text=True)
print(r.stdout[-1500:], r.stderr[-800:])
sys.exit(r.returncode)
