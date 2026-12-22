"""GPU0 power components for the alioth DSDT, laid out the way Qualcomm's SM8250 (Kona) firmware does it.

usage: python -I aml_gpu0_comps.py <in DSDT.aml> <Renegade alioth DSDT .asl> <out DSDT.aml>

Qualcomm describes \\_SB.GPU0 one PoFx component per PEP0 method and lists them all in PEP0.STND, so the PEP imports
them as runtime component records (and runs their PRELOAD sections):
  G0MD 0 MDP core + DSI0 panel power   G1MD 1 Adreno core (GPU_CX)   G2MD/G3MD 2/3 MDP rotator/inline
  G4MD 4 video                        G5MD 5 (empty)                G6MD..GLMD 6-11 DSI1/DP/eDP interfaces
(PEP method lists hold names byte-reversed: "DM1G" is G1MD.) The Mu alioth DSDT instead has a non-standard 3-method
set (G0MD/G4MD/G5MD with eDP/DP at comp 4/5, power-on actions under F0 "EXIT", and domain names the PEP does not
know such as disp_cc_mdss_core_gdsc) listed in PEP0.PREL only. That set is renamed away and replaced.

Board values: the Renegade methods carry the Kona reference-board display supplies. alioth's (from the Mu alioth
DSDT, and Linux sm8250 dsi/phy supplies) map one to one at the same voltages:
  LDO3_C 1.2 V (DSI/DP PHY vdda) -> LDO9_A,  LDO1_C 1.8 V (panel vddio) -> LDO14_A,
  panel TE (mdp_vsync, TLMM function 1) GPIO 8 -> 66 (read back: GPIO 66 north tile CFG 0x4 = function 1).
  The fields are [pin, state, function, direction, pull, drive]: F0 EXIT {8,1,1,0,0,0} = function 1 input (TE),
  F1 ENTER {8,1,0,0,1,0} = plain input + pull-down. This is TE, NOT the panel reset (verified 2026-12-12: mapping
  it to alioth's reset GPIO 12 muxed 12 to qup5 at boot and blanked the panel). alioth's panel reset is GPIO 12
  (LineageOS xiaomi-sm8250-common.dtsi qcom,platform-reset-gpio = <&tlmm 12>); it belongs in GPU0 _CRS
  (RESI "DSI_PANEL_RESET"), not here.
  PMICWLED (LCD backlight) dropped: alioth's AMOLED panel has no WLED,
  MDP/ROT preload/prepare/abandon P-states 345/460 MHz (DISP_CC_PLL0) -> 300 MHz, the rate alioth's UEFI runs
  (runtime F-state PSTATE_ADJUSTs keep Qualcomm's 345/460 MHz: PEP r59 runs DISP_CC_PLL0 on demand),
  DisplayPort components 6-11 preload/abandon in their INIT (off) F-state: alioth's UEFI does not drive DP.

Append-only, so no existing PkgLength changes:
  * Mu's G0MD/G4MD/G5MD -> X0MD/X4MD/X5MD, PEP0.STND -> XTND, PEP0.PREL -> XREL (in place, same length);
  * appends Scope(\\_SB.PEP0) { G0MD..G9MD, GKMD, GLMD; Method(STND) { old STNX names + DM0G..DMLG } }.
"""
import os, re, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from aml_tsens_tmp import pkg, integer, METHOD, SCOPE, RET

COMPS = '0123456789KL'
METHODS = [f'G{c}MD' for c in COMPS]
LISTED = [f'DM{c}G' for c in COMPS]
RAILS = {'PPP_RESOURCE_ID_LDO3_C': 'PPP_RESOURCE_ID_LDO9_A', 'PPP_RESOURCE_ID_LDO1_C': 'PPP_RESOURCE_ID_LDO14_A'}
PANEL_RESET = (8, 66)   # name kept for history: this is the TE pin mapping (see docstring)


def string(s): return b'\x0d' + s.encode('ascii') + b'\x00'


def encode(o):
    if isinstance(o, list):
        assert len(o) <= 255
        return b'\x12' + pkg(bytes([len(o)]) + b''.join(encode(x) for x in o))
    if isinstance(o, str):
        return string(o)
    return b'\xff' if o == -1 else integer(o)


TOK = re.compile(r'\s*(?:(Package\s*\(\s*(0x[0-9A-Fa-f]+|\d+|One|Zero)?\s*\))|("(?:[^"\\]|\\.)*")|'
                 r'(0x[0-9A-Fa-f]+|\d+)|(Zero|One|Ones)|([{},]))')


def parse_package(text, pos):
    """Parse an ASL Package(n){...} starting at text[pos]; returns (tree, end pos)."""
    def tok(p):
        m = TOK.match(text, p)
        assert m, f'ASL parse error at: {text[p:p + 60]!r}'
        return m
    m = tok(pos)
    assert m.group(1), 'expected Package'
    declared = m.group(2)
    p = m.end()
    assert tok(p).group(6) == '{'; p = tok(p).end()
    items = []
    while True:
        m = tok(p)
        if m.group(6) == '}':
            p = m.end(); break
        if m.group(6) == ',':
            p = m.end(); continue
        if m.group(1):
            o, p = parse_package(text, p); items.append(o); continue
        if m.group(3):
            s = m.group(3)[1:-1].replace('\\\\', '\\'); assert '\\' not in s.replace('\\_SB', '')
            items.append(s)
        elif m.group(4):
            items.append(int(m.group(4), 0))
        elif m.group(5):
            items.append({'Zero': 0, 'One': 1, 'Ones': -1}[m.group(5)])
        else:
            raise AssertionError(text[p:p + 60])
        p = m.end()
    if declared is not None:
        n = {'One': 1, 'Zero': 0}.get(declared)
        n = int(declared, 0) if n is None else n
        assert n == len(items), f'Package({declared}) has {len(items)} elements'
    return items, p


def asl_method(text, name):
    i = text.find(f'Method({name},')
    assert i > 0 and text.find(f'Method({name},', i + 1) < 0, name
    m = re.compile(r'\s*\{\s*Name\s*\(\s*(\w{4})\s*,\s*').match(text, text.index(')', i) + 1)
    assert m, f'{name}: expected Name(xxxx, Package...)'
    tree, p = parse_package(text, m.end())
    assert re.compile(r'\s*\)\s*Return\s*\(\s*' + m.group(1) + r'\s*\)\s*\}').match(text, p), f'{name}: tail'
    return tree


def board(o, stats):
    """Kona reference-board display supplies -> alioth (see module doc)."""
    if isinstance(o, str):
        if o in RAILS:
            stats[o] = stats.get(o, 0) + 1
            return RAILS[o]
        return o
    if not isinstance(o, list):
        return o
    if len(o) == 2 and o[0] == 'PMICWLED':
        return None
    if len(o) == 2 and o[0] == 'TLMMGPIO' and isinstance(o[1], list):
        assert o[1][0] == PANEL_RESET[0], f'unexpected TLMM GPIO {o[1][0]}'
        stats['gpio'] = stats.get('gpio', 0) + 1
        return ['TLMMGPIO', [PANEL_RESET[1]] + o[1][1:]]
    if len(o) > 1 and o[0] == 'PSTATE_SET':
        o = firmware_rate(o, stats)
    out = []
    for x in o:
        y = board(x, stats)
        if y is None:
            stats['wled'] = stats.get('wled', 0) + 1
        else:
            out.append(y)
    return out


SELECTORS = ('PRELOAD_PSTATE', 'PREPARE_PSTATE', 'ABANDON_PSTATE', 'CRASHDUMP_PSTATE')
PLL0_RATES = (345000000, 460000000)   # DISP_CC_PLL0 (1380 MHz) /4, /3
FW_RATE = 300000000                   # DISP_CC_PLL1 (600 MHz) /2: what alioth's UEFI leaves on MDP


def firmware_rate(pset, stats):
    """Selectors of an MDP/ROT clock-rate P-state set that point at a DISP_CC_PLL0 rate -> the 300 MHz P-state.
    alioth's UEFI runs disp_cc_mdss_mdp_clk_src at 300 MHz from DISP_CC_PLL1 with PLL0 off (read back:
    MDP CFG_RCGR 0x00100403, PLL0 MODE 0x09000004); Kona's firmware leaves 345 MHz from PLL0. The higher P-states
    stay for the display driver."""
    rate = {}
    for y in pset:
        if isinstance(y, list) and len(y) > 2 and y[0] == 'PSTATE':
            r = [a[1][2] for a in y[2:] if isinstance(a, list) and a[0] == 'CLOCK' and len(a[1]) == 4]
            if len(r) == 1:
                rate[y[1]] = r[0]
    fw = [i for i, r in rate.items() if r == FW_RATE]
    if not fw:
        return pset
    out = []
    for y in pset:
        if isinstance(y, list) and len(y) == 2 and y[0] in SELECTORS and rate.get(y[1]) in PLL0_RATES:
            stats['fw_rate'] = stats.get('fw_rate', 0) + 1
            y = [y[0], fw[0]]
        out.append(y)
    return out


def fix_adjust(comp, stats):
    """PSTATE_ADJUST {set, idx} inside a COMPONENT that targets a DISP_CC_PLL0 rate -> the 300 MHz P-state of
    that set (same reason as firmware_rate)."""
    sets = {}
    for x in comp:
        if isinstance(x, list) and len(x) > 1 and x[0] == 'PSTATE_SET':
            rate = {}
            for y in x:
                if isinstance(y, list) and len(y) > 2 and y[0] == 'PSTATE':
                    r = [a[1][2] for a in y[2:] if isinstance(a, list) and a[0] == 'CLOCK' and len(a[1]) == 4]
                    if len(r) == 1:
                        rate[y[1]] = r[0]
            sets[x[1]] = rate

    def walk(o):
        if not isinstance(o, list):
            return o
        if len(o) == 2 and o[0] == 'PSTATE_ADJUST' and isinstance(o[1], list) and len(o[1]) == 2:
            s, i = o[1]
            rate = sets.get(s, {})
            fw = [k for k, r in rate.items() if r == FW_RATE]
            if rate.get(i) in PLL0_RATES and fw:
                stats['fw_adjust'] = stats.get('fw_adjust', 0) + 1
                return ['PSTATE_ADJUST', [s, fw[0]]]
            return o
        return [walk(x) for x in o]
    return walk(comp)


DP_COMPS = range(6, 12)   # DP0/DP1 controllers + MST streams (dp_link/pixel/aux clocks)


def firmware_off(comp, stats):
    """alioth's UEFI never drives DisplayPort, so these components are off at hand-over: PRELOAD/ABANDON F-state
    = INIT F-state (off). Kona's firmware leaves them in F0, which would enable DP link/pixel clocks whose source
    (the DP PHY PLL) is not running. With the component's preload F-state not 0, its P-state preloads are inactive."""
    init = [x[1] for x in comp if isinstance(x, list) and len(x) == 2 and x[0] == 'INIT_FSTATE']
    assert len(init) == 1 and init[0] != 0
    out = []
    for x in comp:
        if isinstance(x, list) and len(x) == 2 and x[0] in ('PRELOAD_FSTATE', 'ABANDON_FSTATE') and x[1] != init[0]:
            stats['dp_off'] = stats.get('dp_off', 0) + 1
            x = [x[0], init[0]]
        out.append(x)
    return out


SMMU_DVM = 'gcc_gpu_snoc_dvm_gfx_clk'


def smmu_link(comp, stats):
    """Adreno core (component 1): hold the GPU SMMU's DVM port clock while GPU_CX is powered.
    Kona's MMU1 descriptor kept it on with an HLOS vote (gcc_hlos1_vote_gpu_smmu_*), names SM8250 lacks; alioth's
    MMU1 F-state now owns gcc_gpu_snoc_dvm_gfx_clk (smmc_mmu1.py), so once qcsmmu idles MMU1 the clock is gated, and
    F0 here re-powers cx_gdsc under it: the live SMMU then never answers DVM syncs and the next TLBI + DSB hangs a
    CPU (CLOCK_WATCHDOG_TIMEOUT in qcsmmu's context-bank write during qcdx StartDevice, 2026-12-08). Linux keeps the
    same invariant with the GPU -> SMMU device link (SMMU runtime-active whenever the GPU is). Votes are counted
    per owner, so MMU1 going F1 no longer gates it under a running GPU.
    F0: on right after the cx_gdsc footswitch; F1: off right before it."""
    out = []
    for x in comp:
        if isinstance(x, list) and len(x) == 3 and x[0] == 'FSTATE' and x[1] in (0, 1) and x[2][0] == 'ENTER':
            acts = list(x[2][1:])
            k = acts.index(['FOOTSWITCH', ['cx_gdsc', 1 if x[1] == 0 else 2]])
            acts.insert(k + 1 if x[1] == 0 else k, ['CLOCK', [SMMU_DVM, 1 if x[1] == 0 else 2]])
            stats['smmu_dvm'] = stats.get('smmu_dvm', 0) + 1
            x = ['FSTATE', x[1], ['ENTER'] + acts]
        out.append(x)
    assert stats.get('smmu_dvm') == 2, stats
    return out


CX_BRANCHES = ['gpu_cc_crc_ahb_clk', 'gpu_cc_cx_apb_clk', 'gpu_cc_cx_snoc_dvm_clk', 'gpu_cc_cxo_aon_clk']


def cx_branches(comp, stats):
    """Adreno core (component 1): the GPU_CC CX-domain branches fed by AHB/CXO (gpucc-sm8250.c: crc_ahb 0x107C,
    cx_apb 0x1088, cx_snoc_dvm 0x108C, cxo_aon 0x1004). Kona's firmware hands them over running (catalogued as
    fixed XO/HUB branches); alioth's Android firmware leaves them gated (2026-12-09 r69 snapshot at qcdx's
    0x88882098: cx_apb CBCR 0x80000000, the others disabled) and qcdx's first GMU CX write (FAL_INTF 0x3D7E3C0)
    then stalls the CPU (0x101) although cx_gdsc, gpu_cc_ahb/cx_gmu/cxo and the GCC GPU clocks are all on.
    pipa's SM8250 bring-up (pipagpu.c) enables exactly these before its own FAL/GMU_GENERAL_7 writes, which succeed.
    F0: on right after the cx_gdsc footswitch (the branches do not hold with CX collapsed); F1: off right before it."""
    out = []
    for x in comp:
        if isinstance(x, list) and len(x) == 3 and x[0] == 'FSTATE' and x[1] in (0, 1) and x[2][0] == 'ENTER':
            acts = list(x[2][1:])
            on = x[1] == 0
            k = acts.index(['FOOTSWITCH', ['cx_gdsc', 1 if on else 2]])
            clocks = [['CLOCK', [n, 1 if on else 2]] for n in (CX_BRANCHES if on else CX_BRANCHES[::-1])]
            acts[k + 1 if on else k:k + 1 if on else k] = clocks
            stats['cx_branches'] = stats.get('cx_branches', 0) + 1
            x = ['FSTATE', x[1], ['ENTER'] + acts]
        out.append(x)
    assert stats.get('cx_branches') == 2, stats
    return out


def check_tree(o):
    """Every action list still names only alioth resources."""
    if isinstance(o, str):
        assert o not in RAILS and 'WLED' not in o, o
    elif isinstance(o, list):
        for x in o:
            check_tree(x)


def rename(t, old, new, hdr):
    """Rename the one Method definition `old` (MethodOp at name-hdr) to `new`."""
    hits = [i for i in range(hdr, len(t)) if t[i:i + 4] == old and t[i - hdr] == 0x14]
    assert len(hits) == 1, f'{old}: {len(hits)} method definitions'
    assert new not in t, f'{new} already used'
    t[hits[0]:hits[0] + 4] = new
    return hits[0]


def main():
    src, asl, dst = sys.argv[1:4]
    t = bytearray(open(src, 'rb').read())
    assert t[:4] == b'DSDT' and t[8] == 2 and sum(t) & 0xFF == 0 and struct.unpack_from('<I', t, 4)[0] == len(t)
    for n in METHODS:
        if n not in ('G0MD', 'G4MD', 'G5MD'):
            assert n.encode() not in t, f'{n} already present'
    for n in ('G0MD', 'G4MD', 'G5MD'):   # Mu's set: MethodOp + 2-byte PkgLength
        rename(t, n.encode(), b'X' + n[1:].encode(), 3)
    # old STND: Method(STND){Return(STNX)} + Name(STNX, Package(){"DMPO",...})
    stnd = rename(t, b'STND', b'XTND', 2)
    k = t.find(b'\x08STNX\x12', stnd)
    assert 0 < k < stnd + 16
    k += 6
    plen, nl = (t[k] & 0x3F, 1) if t[k] >> 6 == 0 else ((t[k] & 0x0F) | (t[k + 1] << 4), 2)
    body = bytes(t[k + nl:k + plen]); cnt = body[0]
    names = [x.decode() for x in re.findall(rb'\x0d(\w{4})\x00', body[1:])]
    assert len(names) == cnt and len(body) == 1 + 6 * cnt, 'STNX is not a plain list of names'
    assert t.find(b'\x08PREX\x12\x14\x03\x0dDM0G\x00\x0dDM4G\x00\x0dDM5G\x00\xa4PREX') > 0, 'PREL is not Mu GPU0 set'
    rename(t, b'PREL', b'XREL', 2)
    new_names = names + [n for n in LISTED if n not in names]
    assert len(new_names) <= 32
    text = re.sub(r'//[^\n]*|/\*.*?\*/', '', open(asl, encoding='utf-8', errors='replace').read(), flags=re.S)
    methods, stats = b'', {}
    for n, c in zip(METHODS, COMPS):
        tree = board(asl_method(text, n), stats)
        if COMPS.index(c) in DP_COMPS:
            tree[0][2] = firmware_off(tree[0][2], stats)
        if c == '1':
            tree[0][2] = smmu_link(tree[0][2], stats)
            tree[0][2] = cx_branches(tree[0][2], stats)
        check_tree(tree)
        assert tree[0][0] == 'DEVICE' and tree[0][1] == '\\_SB.GPU0' and tree[0][2][:2] == ['COMPONENT', '0123456789KL'.index(c)], n
        methods += METHOD(n, 0, RET(encode(tree)))
    out = SCOPE('\\_SB.PEP0', methods + METHOD('STND', 0, RET(encode(new_names))))
    t += out
    struct.pack_into('<I', t, 4, len(t)); t[9] = 0; t[9] = (-sum(t)) & 0xFF
    assert sum(t) & 0xFF == 0
    open(dst, 'wb').write(t)
    print(f'STND +{len(new_names) - len(names)} -> {new_names}')
    print(f'board: {stats}')
    print(f'{len(METHODS)} methods, +{len(out)} bytes -> {dst} ({len(t)} bytes)')


if __name__ == '__main__':
    main()
