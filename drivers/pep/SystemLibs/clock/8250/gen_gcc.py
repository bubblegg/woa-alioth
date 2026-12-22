# Deterministic SM8250 GCC/GPUCC/DISPCC/VIDEOCC clock_data.c generator.
# Usage: python3 -B gen_gcc.py [--ref-dir DIR] [out_clock_data.c]
import argparse
import os
import pathlib
import re
import sys

DEFAULT_REF_DIR = "/run/media/eslam/linux/woa/ref_linux"

WRITABLE_GCC = (
    "ufs_phy_axi",
    "ufs_phy_unipro_core",
    "ufs_phy_ice_core",
    "ufs_phy_phy_aux",
    "usb30_prim_master",
    "usb30_sec_master",
    "usb30_prim_mock_utmi",
    "usb30_sec_mock_utmi",
    "usb3_prim_phy_aux",
    "usb3_sec_phy_aux",
    "pcie_0_aux",
    "pcie_1_aux",
    "sdcc2_apps",
)

SRC_MAP = {
    "P_BI_TCXO": (0, "GCC_SRC_XO"),
    "P_GPLL0_OUT_MAIN": (1, "GCC_SRC_GPLL0"),
    "P_GPLL0_OUT_EVEN": (1, "GCC_SRC_GPLL0"),
    "P_GPLL0_OUT_MAIN_DIV": (3, "GCC_SRC_GPLL0_GPU_DIV"),
    "P_GPU_CC_PLL1_OUT_MAIN": (4, "GCC_SRC_GPU_PLL1"),
    "P_DISP_CC_PLL0_OUT_MAIN": (5, "GCC_SRC_DISP_PLL0"),
    "P_DISP_CC_PLL1_OUT_MAIN": (6, "GCC_SRC_DISP_PLL1"),
}

# Preserve original 8845->8250 order for GCC entries (domains[0..35] & clocks[0..97]).
BASE_GCC_ITEMS = [
    ("gcc_aggre_ufs_phy_axi_clk", "GCC_KIND_BRANCH"),
    ("gcc_aggre_usb3_prim_axi_clk", "GCC_KIND_BRANCH"),
    ("gcc_boot_rom_ahb_clk", "GCC_KIND_BRANCH"),
    ("gcc_camera_hf_axi_clk", "GCC_KIND_BRANCH"),
    ("gcc_camera_sf_axi_clk", "GCC_KIND_BRANCH"),
    ("gcc_camera_xo_clk", "GCC_KIND_BRANCH"),
    ("gcc_cfg_noc_usb3_prim_axi_clk", "GCC_KIND_BRANCH"),
    ("gcc_disp_hf_axi_clk", "GCC_KIND_BRANCH"),
    ("gcc_disp_sf_axi_clk", "GCC_KIND_BRANCH"),
    ("gcc_gp1_clk", "GCC_KIND_BRANCH"),
    ("gcc_gp2_clk", "GCC_KIND_BRANCH"),
    ("gcc_gp3_clk", "GCC_KIND_BRANCH"),
    ("gcc_pcie_0_aux_clk", "GCC_KIND_BRANCH"),
    ("gcc_pcie_0_cfg_ahb_clk", "GCC_KIND_BRANCH"),
    ("pcie_0_gdsc", "GCC_KIND_GDSC"),
    ("gcc_pcie_0_mstr_axi_clk", "GCC_KIND_BRANCH"),
    ("gcc_pcie_0_pipe_clk", "GCC_KIND_REQ"),
    ("gcc_pcie_0_slv_axi_clk", "GCC_KIND_BRANCH"),
    ("gcc_pcie_0_slv_q2a_axi_clk", "GCC_KIND_BRANCH"),
    ("gcc_pdm2_clk", "GCC_KIND_BRANCH"),
    ("gcc_pdm_ahb_clk", "GCC_KIND_BRANCH"),
    ("gcc_pdm_xo4_clk", "GCC_KIND_BRANCH"),
    ("gcc_qmip_camera_nrt_ahb_clk", "GCC_KIND_BRANCH"),
    ("gcc_qmip_camera_rt_ahb_clk", "GCC_KIND_BRANCH"),
    ("gcc_qmip_video_cvp_ahb_clk", "GCC_KIND_BRANCH"),
    ("gcc_qmip_video_vcodec_ahb_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap1_core_2x_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap1_core_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap1_s0_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap1_s1_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap1_s2_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap1_s3_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap1_s4_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap1_s5_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap2_core_2x_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap2_core_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap2_s0_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap2_s1_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap2_s2_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap2_s3_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap2_s4_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap2_s5_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap_1_s_ahb_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap_2_m_ahb_clk", "GCC_KIND_BRANCH"),
    ("gcc_qupv3_wrap_2_s_ahb_clk", "GCC_KIND_BRANCH"),
    ("gcc_sdcc2_ahb_clk", "GCC_KIND_BRANCH"),
    ("gcc_sdcc2_apps_clk", "GCC_KIND_BRANCH"),
    ("gcc_ufs_phy_ahb_clk", "GCC_KIND_BRANCH"),
    ("gcc_ufs_phy_axi_clk", "GCC_KIND_BRANCH"),
    ("ufs_phy_gdsc", "GCC_KIND_GDSC"),
    ("gcc_ufs_phy_ice_core_clk", "GCC_KIND_BRANCH"),
    ("gcc_ufs_phy_phy_aux_clk", "GCC_KIND_BRANCH"),
    ("gcc_ufs_phy_rx_symbol_0_clk", "GCC_KIND_REQ"),
    ("gcc_ufs_phy_rx_symbol_1_clk", "GCC_KIND_REQ"),
    ("gcc_ufs_phy_tx_symbol_0_clk", "GCC_KIND_REQ"),
    ("gcc_ufs_phy_unipro_core_clk", "GCC_KIND_BRANCH"),
    ("usb30_prim_gdsc", "GCC_KIND_GDSC"),
    ("gcc_usb30_prim_master_clk", "GCC_KIND_BRANCH"),
    ("gcc_usb30_prim_mock_utmi_clk", "GCC_KIND_BRANCH"),
    ("gcc_usb30_prim_sleep_clk", "GCC_KIND_BRANCH"),
    ("gcc_usb3_prim_phy_aux_clk", "GCC_KIND_BRANCH"),
    ("gcc_usb3_prim_phy_com_aux_clk", "GCC_KIND_BRANCH"),
    ("gcc_usb3_prim_phy_pipe_clk", "GCC_KIND_REQ"),
    ("gcc_video_axi0_clk", "GCC_KIND_BRANCH"),
    ("gcc_video_axi1_clk", "GCC_KIND_BRANCH"),
    ("gcc_video_xo_clk", "GCC_KIND_BRANCH"),
]


def parse_linux_cc(path: pathlib.Path):
    lx = path.read_text(encoding="utf-8", errors="replace")
    br = {}
    for m in re.finditer(r"static struct clk_branch (\w+) = \{(.*?)\n\};", lx, re.S):
        n, b = m.groups()
        g = lambda k: (re.search(k + r"\s*=\s*(0x[0-9a-fA-F]+|BIT\(\d+\)|\w+)", b) or [None, None])[1]
        par = re.search(r"parent_hws.*?&(\w+)\.clkr\.hw", b, re.S)
        br[n] = dict(
            halt=g(r"\.halt_reg"),
            chk=g(r"\.halt_check"),
            en=g(r"\.enable_reg"),
            mask=g(r"\.enable_mask"),
            par=par.group(1) if par else None,
        )
    pmaps = {
        m.group(1): dict((a, int(b)) for a, b in re.findall(r"\{\s*(P_\w+),\s*(\d+)\s*\}", m.group(2)))
        for m in re.finditer(r"static const struct parent_map (\w+)\[\] = \{(.*?)\};", lx, re.S)
    }
    ftbls = {
        m.group(1): re.findall(r"F\((\d+),\s*(P_\w+),\s*([\d.]+),\s*(\d+),\s*(\d+)\)", m.group(2))
        for m in re.finditer(r"static const struct freq_tbl (\w+)\[\] = \{(.*?)\};", lx, re.S)
    }
    rcg = {}
    for m in re.finditer(r"static struct clk_rcg2 (\w+) = \{(.*?)\n\};", lx, re.S):
        n, b = m.groups()
        rcg[n] = (
            re.search(r"cmd_rcgr = (0x\w+)", b).group(1),
            int((re.search(r"mnd_width = (\d+)", b) or [0, 0])[1]),
            (re.search(r"parent_map = (\w+)", b) or [0, None])[1],
            (re.search(r"freq_tbl = (\w+)", b) or [0, None])[1],
        )
    gd = {}
    for m in re.finditer(r"static struct gdsc (\w+) = \{(.*?)\n\};", lx, re.S):
        gd[m.group(1)] = re.search(r"gdscr = (0x\w+)", m.group(2)).group(1)
    resets = {}
    for rm in re.finditer(r"\[(\w+)\]\s*=\s*\{\s*(0x[0-9a-fA-F]+)", lx):
        resets[rm.group(1)] = int(rm.group(2), 16)
    return br, pmaps, ftbls, rcg, gd, resets, lx


def bit_val(m):
    if m and m.startswith("BIT"):
        return 1 << int(re.match(r"BIT\((\d+)\)", m).group(1))
    return int(m, 0) if m else 0


def append_domain(doms, dix, freqs, rcg, ftbls, pmaps, dom_name, writable, extra_freqs=(), replace_hz=None):
    if dom_name in dix:
        return dix[dom_name]
    di = len(doms)
    dix[dom_name] = di
    r = rcg[dom_name]
    first = len(freqs)
    if writable and r[3] in ftbls and r[2] in pmaps:
        entries = list(ftbls[r[3]]) + list(extra_freqs)
        seen_cfg = set()
        resolved = []
        for f, src, h, mm, nn in entries:
            if src not in SRC_MAP or src not in pmaps[r[2]]:
                resolved = []
                break
            hz = int(f)
            if replace_hz and hz in replace_hz:
                hz = replace_hz[hz]
            mux = pmaps[r[2]][src]
            div2x = int(round(float(h) * 2))
            key = (mux, div2x, int(mm), int(nn))
            if key in seen_cfg:
                continue
            seen_cfg.add(key)
            resolved.append((hz, mux, div2x, int(mm), int(nn), SRC_MAP[src][0], src))
        resolved.sort(key=lambda item: item[0])
        for hz, mux, div2x, mm, nn, src_idx, src in resolved:
            freqs.append(
                f"    {{{hz}u, {mux}u, {div2x}u, {mm}u, {nn}u, 255u, {src_idx}u}}, /* {dom_name} {src} */"
            )
    cnt = len(freqs) - first
    doms.append(
        f'    {{"{dom_name}", 0x{int(r[0], 0):X}u, {r[1]}u, {first if cnt else 0}u, {cnt}u, '
        f'{"0u" if cnt else "GCC_DOMAIN_READ_ONLY"}, 0u}},'
    )
    return di


def emit_branch(out, name, c, di, ctl, force_kind=None, bcr=0):
    voted = c["chk"] == "BRANCH_HALT_VOTED"
    halt = int(c["halt"], 0) if c["halt"] else 0
    en = int(c["en"], 0) if c["en"] else 0
    if force_kind is not None:
        out.append(
            f'    {{"{name}", {force_kind}, 0x{halt:X}u, 0x0u, 0x0u, {di}, 0x0u, 0x{bcr:X}u, {ctl}}},'
        )
    elif voted and en and en != halt:
        out.append(
            f'    {{"{name}", GCC_KIND_VOTE, 0x{halt:X}u, 0x{en:X}u, 0x{bit_val(c["mask"]):X}u, '
            f'{di}, 0x0u, 0x{bcr:X}u, {ctl}}},'
        )
    else:
        k = "GCC_KIND_REQ" if c["chk"] in ("BRANCH_HALT_SKIP", "BRANCH_HALT_DELAY") else "GCC_KIND_BRANCH"
        out.append(
            f'    {{"{name}", {k}, 0x{halt:X}u, 0x0u, 0x0u, {di}, 0x0u, 0x{bcr:X}u, {ctl}}},'
        )


def generate(ref_dir: pathlib.Path, out_path: pathlib.Path):
    here = pathlib.Path(__file__).resolve().parent
    gcc_br, gcc_pm, gcc_ft, gcc_rcg, gcc_gd, _, _ = parse_linux_cc(ref_dir / "gcc-sm8250.c")
    gpu_br, gpu_pm, gpu_ft, gpu_rcg, gpu_gd, _, _ = parse_linux_cc(ref_dir / "gpucc-sm8250.c")
    dsp_br, dsp_pm, dsp_ft, dsp_rcg, dsp_gd, _, dsp_lx = parse_linux_cc(ref_dir / "dispcc-sm8250.c")
    vid_br, vid_pm, vid_ft, vid_rcg, vid_gd, vid_rst, vid_lx = parse_linux_cc(ref_dir / "videocc-sm8250.c")

    doms = []
    dix = {}
    freqs = []
    out = []

    kona_list = (here / "kona_dsdt_gcc_clocks.txt").read_text(encoding="utf-8").split()
    seen = {n for n, _ in BASE_GCC_ITEMS}
    gcc_items = list(BASE_GCC_ITEMS) + [(n, "GCC_KIND_BRANCH") for n in kona_list if n not in seen]

    for name, kind in gcc_items:
        if kind == "GCC_KIND_GDSC":
            key = re.sub(r"_gdsc?$", "", name[4:] if name.startswith("gcc_") else name)
            cand = [k for k in gcc_gd if re.sub(r"_gdsc$", "", k) == key]
            if cand:
                out.append(
                    f'    {{"{cand[0]}", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, {gcc_gd[cand[0]]}u, 0x0u, CLOCK_CTL_GCC}},'
                )
            continue
        if name not in gcc_br:
            continue
        c = gcc_br[name]
        di = -1
        if c["par"] in gcc_rcg:
            di = append_domain(
                doms, dix, freqs, gcc_rcg, gcc_ft, gcc_pm, c["par"],
                any(w in c["par"] for w in WRITABLE_GCC),
            )
        emit_branch(out, name, c, di, "CLOCK_CTL_GCC")

    # SM8150 legacy GCC names in DSDT mapped cleanly onto live SM8250 GCC registers (read-only virtual).
    if "gcc_video_axi0_clk" not in gcc_br or "gcc_usb3_prim_phy_com_aux_clk" not in gcc_br:
        raise RuntimeError("Missing expected GCC anchor clocks in gcc-sm8250.c")
    out.append(
        '    {"gcc_video_axic_clk", GCC_KIND_VIRTUAL, 0x%Xu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},'
        % int(gcc_br["gcc_video_axi0_clk"]["halt"], 0)
    )
    out.append(
        '    {"gcc_usb3_prim_clkref_en", GCC_KIND_VIRTUAL, 0x%Xu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},'
        % int(gcc_br["gcc_usb3_prim_phy_com_aux_clk"]["halt"], 0)
    )
    out.append(
        '    {"gcc_usb_phy_cfg_ahb2phy_clk", GCC_KIND_VIRTUAL, 0x%Xu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},'
        % int(gcc_br["gcc_usb3_prim_phy_com_aux_clk"]["halt"], 0)
    )

    # --- GPUCC (0x03D90000) ---
    gpu_gmu_di = append_domain(doms, dix, freqs, gpu_rcg, gpu_ft, gpu_pm, "gpu_cc_gmu_clk_src", True)
    gpu_specs = [
        ("gpu_cc_ahb_clk", -1, None),
        ("gpu_cc_crc_ahb_clk", -1, None),
        ("gpu_cc_cx_apb_clk", -1, None),
        ("gpu_cc_cx_gmu_clk", gpu_gmu_di, None),
        ("gpu_cc_cx_snoc_dvm_clk", -1, None),
        ("gpu_cc_cxo_aon_clk", -1, None),
        ("gpu_cc_cxo_clk", -1, None),
        ("gpu_cc_gx_gmu_clk", gpu_gmu_di, "GCC_KIND_REQ"),
        ("gpu_cc_hlos1_vote_gpu_smmu_clk", -1, "GCC_KIND_REQ"),
    ]
    for name, di, fkind in gpu_specs:
        emit_branch(out, name, gpu_br[name], di, "CLOCK_CTL_GPUCC", force_kind=fkind)
    out.append(
        f'    {{"cx_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0x{int(gpu_gd["gpu_cx_gdsc"], 0):X}u, 0x0u, CLOCK_CTL_GPUCC}},'
    )

    # --- DISPCC (0x0AF00000) ---
    mdp_di = append_domain(
        doms, dix, freqs, dsp_rcg, dsp_ft, dsp_pm, "disp_cc_mdss_mdp_clk_src", True,
        extra_freqs=[("171428571", "P_DISP_CC_PLL1_OUT_MAIN", "3.5", "0", "0")],
        replace_hz={85714286: 85714288},
    )
    rot_di = append_domain(
        doms, dix, freqs, dsp_rcg, dsp_ft, dsp_pm, "disp_cc_mdss_rot_clk_src", True,
        extra_freqs=[("171428571", "P_DISP_CC_PLL1_OUT_MAIN", "3.5", "0", "0")],
    )
    ro_disp_domains = [
        "disp_cc_mdss_ahb_clk_src",
        "disp_cc_mdss_vsync_clk_src",
        "disp_cc_mdss_pclk0_clk_src",
        "disp_cc_mdss_pclk1_clk_src",
        "disp_cc_mdss_byte0_clk_src",
        "disp_cc_mdss_byte1_clk_src",
        "disp_cc_mdss_esc0_clk_src",
        "disp_cc_mdss_esc1_clk_src",
        "disp_cc_mdss_dp_link_clk_src",
        "disp_cc_mdss_dp_link1_clk_src",
        "disp_cc_mdss_dp_pixel_clk_src",
        "disp_cc_mdss_dp_pixel1_clk_src",
        "disp_cc_mdss_dp_pixel2_clk_src",
        "disp_cc_mdss_dp_aux_clk_src",
        "disp_cc_mdss_dp_aux1_clk_src",
    ]
    for dname in ro_disp_domains:
        append_domain(doms, dix, freqs, dsp_rcg, dsp_ft, dsp_pm, dname, False)

    m_xo = re.search(r"(0x[0-9a-fA-F]+),\s*/\*\s*DISP_CC_XO_CLK\s*\*/", dsp_lx)
    if not m_xo:
        raise RuntimeError("DISP_CC_XO_CLK missing in dispcc-sm8250.c")
    out.append(
        f'    {{"disp_cc_xo_clk", GCC_KIND_BRANCH, 0x{int(m_xo.group(1), 0):X}u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_DISPCC}},'
    )
    disp_specs = [
        ("disp_cc_mdss_ahb_clk", dix["disp_cc_mdss_ahb_clk_src"], None),
        ("disp_cc_mdss_non_gdsc_ahb_clk", dix["disp_cc_mdss_ahb_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_mdp_clk", mdp_di, None),
        ("disp_cc_mdss_mdp_lut_clk", mdp_di, "GCC_KIND_REQ"),
        ("disp_cc_mdss_rot_clk", rot_di, None),
        ("disp_cc_mdss_vsync_clk", dix["disp_cc_mdss_vsync_clk_src"], None),
        ("disp_cc_mdss_rscc_ahb_clk", dix["disp_cc_mdss_ahb_clk_src"], None),
        ("disp_cc_mdss_rscc_vsync_clk", dix["disp_cc_mdss_vsync_clk_src"], None),
        ("disp_cc_mdss_pclk0_clk", dix["disp_cc_mdss_pclk0_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_pclk1_clk", dix["disp_cc_mdss_pclk1_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_byte0_clk", dix["disp_cc_mdss_byte0_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_byte0_intf_clk", dix["disp_cc_mdss_byte0_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_byte1_clk", dix["disp_cc_mdss_byte1_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_byte1_intf_clk", dix["disp_cc_mdss_byte1_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_esc0_clk", dix["disp_cc_mdss_esc0_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_esc1_clk", dix["disp_cc_mdss_esc1_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_dp_link_clk", dix["disp_cc_mdss_dp_link_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_dp_link_intf_clk", dix["disp_cc_mdss_dp_link_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_dp_pixel_clk", dix["disp_cc_mdss_dp_pixel_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_dp_pixel1_clk", dix["disp_cc_mdss_dp_pixel1_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_dp_aux_clk", dix["disp_cc_mdss_dp_aux_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_dp_pixel2_clk", dix["disp_cc_mdss_dp_pixel2_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_dp_link1_clk", dix["disp_cc_mdss_dp_link1_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_dp_link1_intf_clk", dix["disp_cc_mdss_dp_link1_clk_src"], "GCC_KIND_REQ"),
        ("disp_cc_mdss_dp_aux1_clk", dix["disp_cc_mdss_dp_aux1_clk_src"], "GCC_KIND_REQ"),
    ]
    for name, di, fkind in disp_specs:
        emit_branch(out, name, dsp_br[name], di, "CLOCK_CTL_DISPCC", force_kind=fkind)
    # SM8250 DP crypto CBCRs verified from qcpep8250.sys (omitted in upstream dispcc-sm8250.c).
    out.append('    {"disp_cc_mdss_dp_crypto_clk", GCC_KIND_REQ, 0x2048u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_DISPCC},')
    out.append('    {"disp_cc_mdss_dp_crypto1_clk", GCC_KIND_REQ, 0x2064u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_DISPCC},')
    out.append(
        f'    {{"mdss_core_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0x{int(dsp_gd["mdss_gdsc"], 0):X}u, 0x0u, CLOCK_CTL_DISPCC}},'
    )

    # --- VIDEOCC (0x0ABF0000) ---
    mvs0_di = append_domain(doms, dix, freqs, vid_rcg, vid_ft, vid_pm, "video_cc_mvs0_clk_src", False)
    mvs1_di = append_domain(doms, dix, freqs, vid_rcg, vid_ft, vid_pm, "video_cc_mvs1_clk_src", False)
    m_vid_ahb = re.search(r"(0x[0-9a-fA-F]+),\s*/\*\s*VIDEO_CC_AHB_CLK\s*\*/", vid_lx)
    m_vid_xo = re.search(r"(0x[0-9a-fA-F]+),\s*/\*\s*VIDEO_CC_XO_CLK\s*\*/", vid_lx)
    if not m_vid_ahb or not m_vid_xo:
        raise RuntimeError("Missing critical VIDEOCC CBCRs in videocc-sm8250.c")
    out.append(
        f'    {{"video_cc_xo_clk", GCC_KIND_REQ, 0x{int(m_vid_xo.group(1), 0):X}u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_VIDEOCC}},'
    )
    out.append(
        f'    {{"video_cc_iris_ahb_clk", GCC_KIND_REQ, 0x{int(m_vid_ahb.group(1), 0):X}u, 0x0u, 0x0u, -1, 0x0u, 0x{vid_rst["VIDEO_CC_CVP_INTERFACE_BCR"]:X}u, CLOCK_CTL_VIDEOCC}},'
    )
    emit_branch(out, "video_cc_mvsc_core_clk", vid_br["video_cc_mvs0c_clk"], mvs0_di, "CLOCK_CTL_VIDEOCC",
                force_kind="GCC_KIND_REQ", bcr=vid_rst["VIDEO_CC_CVP_MVS0C_BCR"])
    emit_branch(out, "video_cc_mvs0_core_clk", vid_br["video_cc_mvs0_clk"], mvs0_di, "CLOCK_CTL_VIDEOCC",
                force_kind="GCC_KIND_REQ", bcr=vid_rst["VIDEO_CC_CVP_MVS0_BCR"])
    emit_branch(out, "video_cc_mvs1_core_clk", vid_br["video_cc_mvs1_div2_clk"], mvs1_di, "CLOCK_CTL_VIDEOCC",
                force_kind="GCC_KIND_REQ", bcr=vid_rst["VIDEO_CC_CVP_MVS1_BCR"])
    out.append(
        f'    {{"mvsc_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0x{int(vid_gd["mvs0c_gdsc"], 0):X}u, 0x0u, CLOCK_CTL_VIDEOCC}},'
    )
    out.append(
        f'    {{"mvs0_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0x{int(vid_gd["mvs0_gdsc"], 0):X}u, 0x0u, CLOCK_CTL_VIDEOCC}},'
    )
    out.append(
        f'    {{"mvs1_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0x{int(vid_gd["mvs1_gdsc"], 0):X}u, 0x0u, CLOCK_CTL_VIDEOCC}},'
    )

    body = (
        "/* SM8250 GCC/GPUCC/DISPCC/VIDEOCC data generated from Linux drivers/clk/qcom/*-sm8250.c (gen_gcc.py).\n"
        " * Non-DFS RCG domains are READ_ONLY except UFS/USB/PCIe-aux/gpu_cc_gmu/disp_cc_mdss_{mdp,rot}. */\n"
        '#include "gcc.h"\n\n'
        "const gcc_freq_t gcc_freqs[] = {\n"
        + "\n".join(freqs)
        + f"\n}};\nconst unsigned int gcc_freq_cnt = {len(freqs)}u;\n\n"
        "const gcc_domain_t gcc_domains[] = {\n"
        + "\n".join(doms)
        + f"\n}};\nconst unsigned int gcc_domain_cnt = {len(doms)}u;\n\n"
        "const gcc_clock_t gcc_clocks[] = {\n"
        + "\n".join(out)
        + "\n};\nconst unsigned int gcc_clock_cnt = sizeof(gcc_clocks) / sizeof(gcc_clocks[0]);\n\n"
        "/* GPLL0/GPLL4 mode registers (read only) and APCS PLL vote (Linux gcc-sm8250.c). */\n"
        "const unsigned int gcc_gpll0_mode_offset = 0x0u;\n"
        "const unsigned int gcc_gpll4_mode_offset = 0x76000u;\n"
        "const unsigned int gcc_apcs_pll_vote_offset = 0x52018u;\n"
    )
    out_path.write_text(body, encoding="utf-8")
    print(f"Generated {len(out)} clocks, {len(doms)} domains, {len(freqs)} freqs -> {out_path}")


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--ref-dir", default=DEFAULT_REF_DIR)
    ap.add_argument("out", nargs="?", default=str(pathlib.Path(__file__).resolve().parent / "src/clock_data.c"))
    args = ap.parse_args()
    ref = pathlib.Path(args.ref_dir)
    if not ref.exists() and pathlib.Path("/tmp/lx").exists():
        ref = pathlib.Path("/tmp/lx")
    generate(ref, pathlib.Path(args.out))
