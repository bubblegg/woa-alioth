/* SM8250 GCC/GPUCC/DISPCC/VIDEOCC data generated from Linux drivers/clk/qcom/*-sm8250.c (gen_gcc.py).
 * Non-DFS RCG domains are READ_ONLY except UFS/USB/PCIe-aux/gpu_cc_gmu/disp_cc_mdss_{mdp,rot}. */
#include "gcc.h"

const gcc_freq_t gcc_freqs[] = {
    {25000000u, 6u, 24u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_axi_clk_src P_GPLL0_OUT_EVEN */
    {37500000u, 6u, 16u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_axi_clk_src P_GPLL0_OUT_EVEN */
    {75000000u, 6u, 8u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_axi_clk_src P_GPLL0_OUT_EVEN */
    {150000000u, 1u, 8u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_axi_clk_src P_GPLL0_OUT_MAIN */
    {300000000u, 1u, 4u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_axi_clk_src P_GPLL0_OUT_MAIN */
    {33333333u, 6u, 18u, 0u, 0u, 255u, 1u}, /* gcc_usb30_prim_master_clk_src P_GPLL0_OUT_EVEN */
    {66666667u, 6u, 9u, 0u, 0u, 255u, 1u}, /* gcc_usb30_prim_master_clk_src P_GPLL0_OUT_EVEN */
    {133333333u, 1u, 9u, 0u, 0u, 255u, 1u}, /* gcc_usb30_prim_master_clk_src P_GPLL0_OUT_MAIN */
    {200000000u, 1u, 6u, 0u, 0u, 255u, 1u}, /* gcc_usb30_prim_master_clk_src P_GPLL0_OUT_MAIN */
    {240000000u, 1u, 5u, 0u, 0u, 255u, 1u}, /* gcc_usb30_prim_master_clk_src P_GPLL0_OUT_MAIN */
    {9600000u, 0u, 4u, 0u, 0u, 255u, 0u}, /* gcc_pcie_0_aux_clk_src P_BI_TCXO */
    {19200000u, 0u, 2u, 0u, 0u, 255u, 0u}, /* gcc_pcie_0_aux_clk_src P_BI_TCXO */
    {37500000u, 6u, 16u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_ice_core_clk_src P_GPLL0_OUT_EVEN */
    {75000000u, 6u, 8u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_ice_core_clk_src P_GPLL0_OUT_EVEN */
    {150000000u, 1u, 8u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_ice_core_clk_src P_GPLL0_OUT_MAIN */
    {300000000u, 1u, 4u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_ice_core_clk_src P_GPLL0_OUT_MAIN */
    {9600000u, 0u, 4u, 0u, 0u, 255u, 0u}, /* gcc_ufs_phy_phy_aux_clk_src P_BI_TCXO */
    {19200000u, 0u, 2u, 0u, 0u, 255u, 0u}, /* gcc_ufs_phy_phy_aux_clk_src P_BI_TCXO */
    {37500000u, 6u, 16u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_unipro_core_clk_src P_GPLL0_OUT_EVEN */
    {75000000u, 6u, 8u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_unipro_core_clk_src P_GPLL0_OUT_EVEN */
    {150000000u, 1u, 8u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_unipro_core_clk_src P_GPLL0_OUT_MAIN */
    {300000000u, 1u, 4u, 0u, 0u, 255u, 1u}, /* gcc_ufs_phy_unipro_core_clk_src P_GPLL0_OUT_MAIN */
    {19200000u, 0u, 2u, 0u, 0u, 255u, 0u}, /* gcc_usb3_prim_phy_aux_clk_src P_BI_TCXO */
    {33333333u, 6u, 18u, 0u, 0u, 255u, 1u}, /* gcc_usb30_sec_master_clk_src P_GPLL0_OUT_EVEN */
    {66666667u, 6u, 9u, 0u, 0u, 255u, 1u}, /* gcc_usb30_sec_master_clk_src P_GPLL0_OUT_EVEN */
    {133333333u, 1u, 9u, 0u, 0u, 255u, 1u}, /* gcc_usb30_sec_master_clk_src P_GPLL0_OUT_MAIN */
    {200000000u, 1u, 6u, 0u, 0u, 255u, 1u}, /* gcc_usb30_sec_master_clk_src P_GPLL0_OUT_MAIN */
    {240000000u, 1u, 5u, 0u, 0u, 255u, 1u}, /* gcc_usb30_sec_master_clk_src P_GPLL0_OUT_MAIN */
    {9600000u, 0u, 4u, 0u, 0u, 255u, 0u}, /* gcc_pcie_1_aux_clk_src P_BI_TCXO */
    {19200000u, 0u, 2u, 0u, 0u, 255u, 0u}, /* gcc_pcie_1_aux_clk_src P_BI_TCXO */
    {19200000u, 0u, 2u, 0u, 0u, 255u, 0u}, /* gcc_usb3_sec_phy_aux_clk_src P_BI_TCXO */
    {19200000u, 0u, 2u, 0u, 0u, 255u, 0u}, /* gpu_cc_gmu_clk_src P_BI_TCXO */
    {200000000u, 6u, 3u, 0u, 0u, 255u, 3u}, /* gpu_cc_gmu_clk_src P_GPLL0_OUT_MAIN_DIV */
    {500000000u, 3u, 2u, 0u, 0u, 255u, 4u}, /* gpu_cc_gmu_clk_src P_GPU_CC_PLL1_OUT_MAIN */
    {19200000u, 0u, 2u, 0u, 0u, 255u, 0u}, /* disp_cc_mdss_mdp_clk_src P_BI_TCXO */
    {85714288u, 4u, 14u, 0u, 0u, 255u, 6u}, /* disp_cc_mdss_mdp_clk_src P_DISP_CC_PLL1_OUT_MAIN */
    {100000000u, 4u, 12u, 0u, 0u, 255u, 6u}, /* disp_cc_mdss_mdp_clk_src P_DISP_CC_PLL1_OUT_MAIN */
    {150000000u, 4u, 8u, 0u, 0u, 255u, 6u}, /* disp_cc_mdss_mdp_clk_src P_DISP_CC_PLL1_OUT_MAIN */
    {171428571u, 4u, 7u, 0u, 0u, 255u, 6u}, /* disp_cc_mdss_mdp_clk_src P_DISP_CC_PLL1_OUT_MAIN */
    {200000000u, 4u, 6u, 0u, 0u, 255u, 6u}, /* disp_cc_mdss_mdp_clk_src P_DISP_CC_PLL1_OUT_MAIN */
    {300000000u, 4u, 4u, 0u, 0u, 255u, 6u}, /* disp_cc_mdss_mdp_clk_src P_DISP_CC_PLL1_OUT_MAIN */
    {345000000u, 1u, 8u, 0u, 0u, 255u, 5u}, /* disp_cc_mdss_mdp_clk_src P_DISP_CC_PLL0_OUT_MAIN */
    {460000000u, 1u, 6u, 0u, 0u, 255u, 5u}, /* disp_cc_mdss_mdp_clk_src P_DISP_CC_PLL0_OUT_MAIN */
    {19200000u, 0u, 2u, 0u, 0u, 255u, 0u}, /* disp_cc_mdss_rot_clk_src P_BI_TCXO */
    {171428571u, 4u, 7u, 0u, 0u, 255u, 6u}, /* disp_cc_mdss_rot_clk_src P_DISP_CC_PLL1_OUT_MAIN */
    {200000000u, 4u, 6u, 0u, 0u, 255u, 6u}, /* disp_cc_mdss_rot_clk_src P_DISP_CC_PLL1_OUT_MAIN */
    {300000000u, 4u, 4u, 0u, 0u, 255u, 6u}, /* disp_cc_mdss_rot_clk_src P_DISP_CC_PLL1_OUT_MAIN */
    {345000000u, 1u, 8u, 0u, 0u, 255u, 5u}, /* disp_cc_mdss_rot_clk_src P_DISP_CC_PLL0_OUT_MAIN */
    {460000000u, 1u, 6u, 0u, 0u, 255u, 5u}, /* disp_cc_mdss_rot_clk_src P_DISP_CC_PLL0_OUT_MAIN */
    {19200000u, 0u, 2u, 0u, 0u, 255u, 0u}, /* r34 gcc_usb30_{prim,sec}_mock_utmi_clk_src P_BI_TCXO */
    /* r41: USB30 master tables with the XO/2 9.6 MHz low-power rate the DSDT D2/D3 programs request
     * ("0x2580, KHZ_AT_MOST"); Linux's table starts at 33.33 MHz. 50-55 prim, 56-61 sec. */
    {9600000u, 0u, 4u, 0u, 0u, 255u, 0u}, /* gcc_usb30_prim_master_clk_src P_BI_TCXO /2 */
    {33333333u, 6u, 18u, 0u, 0u, 255u, 1u},
    {66666667u, 6u, 9u, 0u, 0u, 255u, 1u},
    {133333333u, 1u, 9u, 0u, 0u, 255u, 1u},
    {200000000u, 1u, 6u, 0u, 0u, 255u, 1u},
    {240000000u, 1u, 5u, 0u, 0u, 255u, 1u},
    {9600000u, 0u, 4u, 0u, 0u, 255u, 0u}, /* gcc_usb30_sec_master_clk_src P_BI_TCXO /2 */
    {33333333u, 6u, 18u, 0u, 0u, 255u, 1u},
    {66666667u, 6u, 9u, 0u, 0u, 255u, 1u},
    {133333333u, 1u, 9u, 0u, 0u, 255u, 1u},
    {200000000u, 1u, 6u, 0u, 0u, 255u, 1u},
    {240000000u, 1u, 5u, 0u, 0u, 255u, 1u},
};
const unsigned int gcc_freq_cnt = 62u;

const gcc_domain_t gcc_domains[] = {
    {"gcc_ufs_phy_axi_clk_src", 0x77024u, 8u, 0u, 5u, 0u, 0u},
    {"gcc_usb30_prim_master_clk_src", 0xF020u, 8u, 50u, 6u, 0u, 0u},
    {"gcc_gp1_clk_src", 0x64004u, 8u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_gp2_clk_src", 0x65004u, 8u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_gp3_clk_src", 0x66004u, 8u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_pcie_0_aux_clk_src", 0x6B038u, 16u, 10u, 2u, 0u, 0u},
    {"gcc_pdm2_clk_src", 0x33010u, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap1_s0_clk_src", 0x18010u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap1_s1_clk_src", 0x18140u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap1_s2_clk_src", 0x18270u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap1_s3_clk_src", 0x183A0u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap1_s4_clk_src", 0x184D0u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap1_s5_clk_src", 0x18600u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap2_s0_clk_src", 0x1E010u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap2_s1_clk_src", 0x1E140u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap2_s2_clk_src", 0x1E270u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap2_s3_clk_src", 0x1E3A0u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap2_s4_clk_src", 0x1E4D0u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap2_s5_clk_src", 0x1E600u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_sdcc2_apps_clk_src", 0x1400Cu, 8u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_ufs_phy_ice_core_clk_src", 0x7706Cu, 0u, 12u, 4u, 0u, 0u},
    {"gcc_ufs_phy_phy_aux_clk_src", 0x770A0u, 0u, 16u, 2u, 0u, 0u},
    {"gcc_ufs_phy_unipro_core_clk_src", 0x77084u, 0u, 18u, 4u, 0u, 0u},
    {"gcc_usb3_prim_phy_aux_clk_src", 0xF064u, 0u, 22u, 1u, 0u, 0u},
    {"gcc_usb30_sec_master_clk_src", 0x10020u, 8u, 56u, 6u, 0u, 0u},
    {"gcc_pcie_phy_refgen_clk_src", 0x6F014u, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_pcie_1_aux_clk_src", 0x8D038u, 16u, 28u, 2u, 0u, 0u},
    {"gcc_qupv3_wrap0_s3_clk_src", 0x173A0u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap0_s4_clk_src", 0x174D0u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap0_s7_clk_src", 0x17860u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_usb3_sec_phy_aux_clk_src", 0x10064u, 0u, 30u, 1u, 0u, 0u},
    {"gcc_qupv3_wrap0_s0_clk_src", 0x17010u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap0_s1_clk_src", 0x17140u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap0_s2_clk_src", 0x17270u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap0_s5_clk_src", 0x17600u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gcc_qupv3_wrap0_s6_clk_src", 0x17730u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"gpu_cc_gmu_clk_src", 0x1120u, 0u, 31u, 3u, 0u, 0u},
    {"disp_cc_mdss_mdp_clk_src", 0x20C8u, 0u, 34u, 9u, 0u, 0u},
    {"disp_cc_mdss_rot_clk_src", 0x20E0u, 0u, 43u, 6u, 0u, 0u},
    {"disp_cc_mdss_ahb_clk_src", 0x22BCu, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_vsync_clk_src", 0x20F8u, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_pclk0_clk_src", 0x2098u, 8u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_pclk1_clk_src", 0x20B0u, 8u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_byte0_clk_src", 0x2110u, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_byte1_clk_src", 0x212Cu, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_esc0_clk_src", 0x2148u, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_esc1_clk_src", 0x2160u, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_dp_link_clk_src", 0x2178u, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_dp_link1_clk_src", 0x220Cu, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_dp_pixel_clk_src", 0x21ACu, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_dp_pixel1_clk_src", 0x21C4u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_dp_pixel2_clk_src", 0x21F4u, 16u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_dp_aux_clk_src", 0x21DCu, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"disp_cc_mdss_dp_aux1_clk_src", 0x2240u, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"video_cc_mvs0_clk_src", 0xB94u, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    {"video_cc_mvs1_clk_src", 0xBB4u, 0u, 0u, 0u, GCC_DOMAIN_READ_ONLY, 0u},
    /* r34: Linux gcc-sm8250 mock_utmi RCGs (XO 19.2 MHz; the 0xF050/0x10050 postdiv is left at reset /1). */
    {"gcc_usb30_prim_mock_utmi_clk_src", 0xF038u, 0u, 49u, 1u, 0u, 0u},
    {"gcc_usb30_sec_mock_utmi_clk_src", 0x10038u, 0u, 49u, 1u, 0u, 0u},
};
const unsigned int gcc_domain_cnt = 58u;

const gcc_clock_t gcc_clocks[] = {
    {"gcc_aggre_ufs_phy_axi_clk", GCC_KIND_BRANCH, 0x770CCu, 0x0u, 0x0u, 0, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_aggre_usb3_prim_axi_clk", GCC_KIND_BRANCH, 0xF080u, 0x0u, 0x0u, 1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_boot_rom_ahb_clk", GCC_KIND_VOTE, 0x38004u, 0x52000u, 0x400u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_camera_hf_axi_clk", GCC_KIND_BRANCH, 0xB02Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_camera_sf_axi_clk", GCC_KIND_BRANCH, 0xB030u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_camera_xo_clk", GCC_KIND_BRANCH, 0xB040u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_cfg_noc_usb3_prim_axi_clk", GCC_KIND_BRANCH, 0xF07Cu, 0x0u, 0x0u, 1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_disp_hf_axi_clk", GCC_KIND_BRANCH, 0xB034u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_disp_sf_axi_clk", GCC_KIND_BRANCH, 0xB038u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_gp1_clk", GCC_KIND_BRANCH, 0x64000u, 0x0u, 0x0u, 2, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_gp2_clk", GCC_KIND_BRANCH, 0x65000u, 0x0u, 0x0u, 3, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_gp3_clk", GCC_KIND_BRANCH, 0x66000u, 0x0u, 0x0u, 4, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_0_aux_clk", GCC_KIND_VOTE, 0x6B028u, 0x52008u, 0x8u, 5, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_0_cfg_ahb_clk", GCC_KIND_VOTE, 0x6B024u, 0x52008u, 0x4u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"pcie_0_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0x6b004u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_0_mstr_axi_clk", GCC_KIND_VOTE, 0x6B01Cu, 0x52008u, 0x2u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_0_pipe_clk", GCC_KIND_REQ, 0x6B02Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_0_slv_axi_clk", GCC_KIND_VOTE, 0x6B014u, 0x52008u, 0x1u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_0_slv_q2a_axi_clk", GCC_KIND_VOTE, 0x6B010u, 0x52008u, 0x20u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pdm2_clk", GCC_KIND_BRANCH, 0x3300Cu, 0x0u, 0x0u, 6, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pdm_ahb_clk", GCC_KIND_BRANCH, 0x33004u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pdm_xo4_clk", GCC_KIND_BRANCH, 0x33008u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qmip_camera_nrt_ahb_clk", GCC_KIND_BRANCH, 0xB018u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qmip_camera_rt_ahb_clk", GCC_KIND_BRANCH, 0xB01Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qmip_video_cvp_ahb_clk", GCC_KIND_BRANCH, 0xB010u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qmip_video_vcodec_ahb_clk", GCC_KIND_BRANCH, 0xB014u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap1_core_2x_clk", GCC_KIND_VOTE, 0x23140u, 0x52008u, 0x40000u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap1_core_clk", GCC_KIND_VOTE, 0x23138u, 0x52008u, 0x80000u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap1_s0_clk", GCC_KIND_VOTE, 0x1800Cu, 0x52008u, 0x400000u, 7, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap1_s1_clk", GCC_KIND_VOTE, 0x1813Cu, 0x52008u, 0x800000u, 8, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap1_s2_clk", GCC_KIND_VOTE, 0x1826Cu, 0x52008u, 0x1000000u, 9, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap1_s3_clk", GCC_KIND_VOTE, 0x1839Cu, 0x52008u, 0x2000000u, 10, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap1_s4_clk", GCC_KIND_VOTE, 0x184CCu, 0x52008u, 0x4000000u, 11, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap1_s5_clk", GCC_KIND_VOTE, 0x185FCu, 0x52008u, 0x8000000u, 12, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap2_core_2x_clk", GCC_KIND_VOTE, 0x23278u, 0x52010u, 0x8u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap2_core_clk", GCC_KIND_VOTE, 0x23270u, 0x52010u, 0x1u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap2_s0_clk", GCC_KIND_VOTE, 0x1E00Cu, 0x52010u, 0x10u, 13, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap2_s1_clk", GCC_KIND_VOTE, 0x1E13Cu, 0x52010u, 0x20u, 14, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap2_s2_clk", GCC_KIND_VOTE, 0x1E26Cu, 0x52010u, 0x40u, 15, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap2_s3_clk", GCC_KIND_VOTE, 0x1E39Cu, 0x52010u, 0x80u, 16, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap2_s4_clk", GCC_KIND_VOTE, 0x1E4CCu, 0x52010u, 0x100u, 17, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap2_s5_clk", GCC_KIND_VOTE, 0x1E5FCu, 0x52010u, 0x200u, 18, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap_1_s_ahb_clk", GCC_KIND_VOTE, 0x18008u, 0x52008u, 0x200000u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap_2_m_ahb_clk", GCC_KIND_VOTE, 0x1E004u, 0x52010u, 0x4u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap_2_s_ahb_clk", GCC_KIND_VOTE, 0x1E008u, 0x52010u, 0x2u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_sdcc2_ahb_clk", GCC_KIND_BRANCH, 0x14008u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_sdcc2_apps_clk", GCC_KIND_BRANCH, 0x14004u, 0x0u, 0x0u, 19, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_ufs_phy_ahb_clk", GCC_KIND_BRANCH, 0x77018u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_ufs_phy_axi_clk", GCC_KIND_BRANCH, 0x77010u, 0x0u, 0x0u, 0, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"ufs_phy_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0x77004u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_ufs_phy_ice_core_clk", GCC_KIND_BRANCH, 0x77064u, 0x0u, 0x0u, 20, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_ufs_phy_phy_aux_clk", GCC_KIND_BRANCH, 0x7709Cu, 0x0u, 0x0u, 21, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_ufs_phy_rx_symbol_0_clk", GCC_KIND_REQ, 0x77020u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_ufs_phy_rx_symbol_1_clk", GCC_KIND_REQ, 0x770B8u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_ufs_phy_tx_symbol_0_clk", GCC_KIND_REQ, 0x7701Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_ufs_phy_unipro_core_clk", GCC_KIND_BRANCH, 0x7705Cu, 0x0u, 0x0u, 22, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"usb30_prim_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0xf004u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb30_prim_master_clk", GCC_KIND_BRANCH, 0xF010u, 0x0u, 0x0u, 1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb30_prim_mock_utmi_clk", GCC_KIND_BRANCH, 0xF01Cu, 0x0u, 0x0u, 56, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb30_prim_sleep_clk", GCC_KIND_BRANCH, 0xF018u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb3_prim_phy_aux_clk", GCC_KIND_BRANCH, 0xF054u, 0x0u, 0x0u, 23, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb3_prim_phy_com_aux_clk", GCC_KIND_BRANCH, 0xF058u, 0x0u, 0x0u, 23, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb3_prim_phy_pipe_clk", GCC_KIND_REQ, 0xF05Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_video_axi0_clk", GCC_KIND_BRANCH, 0xB024u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_video_axi1_clk", GCC_KIND_BRANCH, 0xB028u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_video_xo_clk", GCC_KIND_BRANCH, 0xB03Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_aggre_noc_pcie_tbu_clk", GCC_KIND_BRANCH, 0x9000Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_aggre_usb3_sec_axi_clk", GCC_KIND_BRANCH, 0x10080u, 0x0u, 0x0u, 24, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_cfg_noc_usb3_sec_axi_clk", GCC_KIND_BRANCH, 0x1007Cu, 0x0u, 0x0u, 24, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_ddrss_gpu_axi_clk", GCC_KIND_BRANCH, 0x71154u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_disp_xo_clk", GCC_KIND_BRANCH, 0xB044u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_gpu_memnoc_gfx_clk", GCC_KIND_BRANCH, 0x7100Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    /* MMU1 (adreno SMMU, Linux gcc-sm8250 GCC_GPU_SNOC_DVM_GFX_CLK) */
    {"gcc_gpu_snoc_dvm_gfx_clk", GCC_KIND_BRANCH, 0x71018u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie0_phy_refgen_clk", GCC_KIND_BRANCH, 0x6F02Cu, 0x0u, 0x0u, 25, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie1_phy_refgen_clk", GCC_KIND_BRANCH, 0x6F030u, 0x0u, 0x0u, 25, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_1_aux_clk", GCC_KIND_VOTE, 0x8D028u, 0x52000u, 0x20000000u, 26, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_1_cfg_ahb_clk", GCC_KIND_VOTE, 0x8D024u, 0x52000u, 0x10000000u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_1_mstr_axi_clk", GCC_KIND_VOTE, 0x8D01Cu, 0x52000u, 0x8000000u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_1_pipe_clk", GCC_KIND_REQ, 0x8D02Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_1_slv_axi_clk", GCC_KIND_VOTE, 0x8D014u, 0x52000u, 0x4000000u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_1_slv_q2a_axi_clk", GCC_KIND_VOTE, 0x8D010u, 0x52000u, 0x2000000u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_pcie_phy_aux_clk", GCC_KIND_BRANCH, 0x6F004u, 0x0u, 0x0u, 5, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap0_s3_clk", GCC_KIND_VOTE, 0x1739Cu, 0x52008u, 0x2000u, 27, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap0_s4_clk", GCC_KIND_VOTE, 0x174CCu, 0x52008u, 0x4000u, 28, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap0_s7_clk", GCC_KIND_VOTE, 0x1785Cu, 0x52008u, 0x20000u, 29, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap_0_m_ahb_clk", GCC_KIND_VOTE, 0x17004u, 0x52008u, 0x40u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap_1_m_ahb_clk", GCC_KIND_VOTE, 0x18004u, 0x52008u, 0x100000u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb30_sec_master_clk", GCC_KIND_BRANCH, 0x10010u, 0x0u, 0x0u, 24, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb30_sec_mock_utmi_clk", GCC_KIND_BRANCH, 0x1001Cu, 0x0u, 0x0u, 57, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb30_sec_sleep_clk", GCC_KIND_BRANCH, 0x10018u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb3_sec_clkref_en", GCC_KIND_BRANCH, 0x8C010u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb3_sec_phy_aux_clk", GCC_KIND_BRANCH, 0x10054u, 0x0u, 0x0u, 30, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb3_sec_phy_com_aux_clk", GCC_KIND_BRANCH, 0x10058u, 0x0u, 0x0u, 30, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb3_sec_phy_pipe_clk", GCC_KIND_REQ, 0x1005Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap0_core_clk", GCC_KIND_VOTE, 0x23000u, 0x52008u, 0x100u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap0_core_2x_clk", GCC_KIND_VOTE, 0x23008u, 0x52008u, 0x200u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap_0_s_ahb_clk", GCC_KIND_VOTE, 0x17008u, 0x52008u, 0x80u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap0_s0_clk", GCC_KIND_VOTE, 0x1700Cu, 0x52008u, 0x400u, 31, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap0_s1_clk", GCC_KIND_VOTE, 0x1713Cu, 0x52008u, 0x800u, 32, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap0_s2_clk", GCC_KIND_VOTE, 0x1726Cu, 0x52008u, 0x1000u, 33, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap0_s5_clk", GCC_KIND_VOTE, 0x175FCu, 0x52008u, 0x8000u, 34, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_qupv3_wrap0_s6_clk", GCC_KIND_VOTE, 0x1772Cu, 0x52008u, 0x10000u, 35, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_video_axic_clk", GCC_KIND_VIRTUAL, 0xB024u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb3_prim_clkref_en", GCC_KIND_VIRTUAL, 0xF058u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gcc_usb_phy_cfg_ahb2phy_clk", GCC_KIND_VIRTUAL, 0xF058u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GCC},
    {"gpu_cc_ahb_clk", GCC_KIND_REQ, 0x1078u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GPUCC},
    {"gpu_cc_crc_ahb_clk", GCC_KIND_BRANCH, 0x107Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GPUCC},
    {"gpu_cc_cx_apb_clk", GCC_KIND_BRANCH, 0x1088u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GPUCC},
    {"gpu_cc_cx_gmu_clk", GCC_KIND_BRANCH, 0x1098u, 0x0u, 0x0u, 36, 0x0u, 0x0u, CLOCK_CTL_GPUCC},
    {"gpu_cc_cx_snoc_dvm_clk", GCC_KIND_BRANCH, 0x108Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GPUCC},
    {"gpu_cc_cxo_aon_clk", GCC_KIND_BRANCH, 0x1004u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GPUCC},
    {"gpu_cc_cxo_clk", GCC_KIND_BRANCH, 0x109Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GPUCC},
    {"gpu_cc_gx_gmu_clk", GCC_KIND_REQ, 0x1064u, 0x0u, 0x0u, 36, 0x0u, 0x0u, CLOCK_CTL_GPUCC},
    {"gpu_cc_hlos1_vote_gpu_smmu_clk", GCC_KIND_REQ, 0x5000u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_GPUCC},
    {"cx_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0x106Cu, 0x0u, CLOCK_CTL_GPUCC},
    {"disp_cc_xo_clk", GCC_KIND_BRANCH, 0x605Cu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_ahb_clk", GCC_KIND_BRANCH, 0x2080u, 0x0u, 0x0u, 39, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_non_gdsc_ahb_clk", GCC_KIND_REQ, 0x4004u, 0x0u, 0x0u, 39, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_mdp_clk", GCC_KIND_BRANCH, 0x200Cu, 0x0u, 0x0u, 37, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_mdp_lut_clk", GCC_KIND_REQ, 0x201Cu, 0x0u, 0x0u, 37, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_rot_clk", GCC_KIND_BRANCH, 0x2014u, 0x0u, 0x0u, 38, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_vsync_clk", GCC_KIND_BRANCH, 0x2024u, 0x0u, 0x0u, 40, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_rscc_ahb_clk", GCC_KIND_BRANCH, 0x400Cu, 0x0u, 0x0u, 39, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_rscc_vsync_clk", GCC_KIND_BRANCH, 0x4008u, 0x0u, 0x0u, 40, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_pclk0_clk", GCC_KIND_REQ, 0x2004u, 0x0u, 0x0u, 41, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_pclk1_clk", GCC_KIND_REQ, 0x2008u, 0x0u, 0x0u, 42, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_byte0_clk", GCC_KIND_REQ, 0x2028u, 0x0u, 0x0u, 43, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_byte0_intf_clk", GCC_KIND_REQ, 0x202Cu, 0x0u, 0x0u, 43, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_byte1_clk", GCC_KIND_REQ, 0x2030u, 0x0u, 0x0u, 44, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_byte1_intf_clk", GCC_KIND_REQ, 0x2034u, 0x0u, 0x0u, 44, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_esc0_clk", GCC_KIND_REQ, 0x2038u, 0x0u, 0x0u, 45, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_esc1_clk", GCC_KIND_REQ, 0x203Cu, 0x0u, 0x0u, 46, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_dp_link_clk", GCC_KIND_REQ, 0x2040u, 0x0u, 0x0u, 47, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_dp_link_intf_clk", GCC_KIND_REQ, 0x2044u, 0x0u, 0x0u, 47, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_dp_pixel_clk", GCC_KIND_REQ, 0x204Cu, 0x0u, 0x0u, 49, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_dp_pixel1_clk", GCC_KIND_REQ, 0x2050u, 0x0u, 0x0u, 50, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_dp_aux_clk", GCC_KIND_REQ, 0x2054u, 0x0u, 0x0u, 52, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_dp_pixel2_clk", GCC_KIND_REQ, 0x2058u, 0x0u, 0x0u, 51, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_dp_link1_clk", GCC_KIND_REQ, 0x205Cu, 0x0u, 0x0u, 48, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_dp_link1_intf_clk", GCC_KIND_REQ, 0x2060u, 0x0u, 0x0u, 48, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_dp_aux1_clk", GCC_KIND_REQ, 0x2068u, 0x0u, 0x0u, 53, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    /* the DP crypto (HDCP) branches are secure-owned on production SM8250: both CBCRs ignore HLOS
     * writes (measured on alioth: writing CLK_ENABLE leaves CLK_ENABLE clear, while the neighbouring
     * link1_intf CBCR at 0x2060 toggles normally). Linux models these as protected clocks; here
     * the vote is recorded and the controller is only proven reachable, never written. */
    {"disp_cc_mdss_dp_crypto_clk", GCC_KIND_VIRTUAL, 0x2048u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"disp_cc_mdss_dp_crypto1_clk", GCC_KIND_VIRTUAL, 0x2064u, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_DISPCC},
    {"mdss_core_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0x3000u, 0x0u, CLOCK_CTL_DISPCC},
    {"video_cc_xo_clk", GCC_KIND_REQ, 0xEECu, 0x0u, 0x0u, -1, 0x0u, 0x0u, CLOCK_CTL_VIDEOCC},
    {"video_cc_iris_ahb_clk", GCC_KIND_REQ, 0xE58u, 0x0u, 0x0u, -1, 0x0u, 0xE54u, CLOCK_CTL_VIDEOCC},
    {"video_cc_mvsc_core_clk", GCC_KIND_REQ, 0xC34u, 0x0u, 0x0u, 54, 0x0u, 0xBF4u, CLOCK_CTL_VIDEOCC},
    {"video_cc_mvs0_core_clk", GCC_KIND_REQ, 0xD34u, 0x0u, 0x0u, 54, 0x0u, 0xD14u, CLOCK_CTL_VIDEOCC},
    {"video_cc_mvs1_core_clk", GCC_KIND_REQ, 0xDF4u, 0x0u, 0x0u, 55, 0x0u, 0xD94u, CLOCK_CTL_VIDEOCC},
    {"mvsc_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0xBF8u, 0x0u, CLOCK_CTL_VIDEOCC},
    {"mvs0_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0xD18u, 0x0u, CLOCK_CTL_VIDEOCC},
    {"mvs1_gdsc", GCC_KIND_GDSC, 0x0u, 0x0u, 0x0u, -1, 0xD98u, 0x0u, CLOCK_CTL_VIDEOCC},
};
const unsigned int gcc_clock_cnt = sizeof(gcc_clocks) / sizeof(gcc_clocks[0]);

/* GPLL0/GPLL4 mode registers (read only) and APCS PLL vote (Linux gcc-sm8250.c). */
const unsigned int gcc_gpll0_mode_offset = 0x0u;
const unsigned int gcc_gpll4_mode_offset = 0x76000u;
const unsigned int gcc_apcs_pll_vote_offset = 0x52018u;
