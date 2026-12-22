#include "clock_target.h"
#include "config.h"
#include "gcc.h"
#include <string.h>

#if defined(PEP_TARGET_8250)
/* Kona DSDT FOOTSWITCH names carry no gcc_ prefix. */
const char clock_ufs_domain[] = "ufs_phy_gdsc";
#else
const char clock_ufs_domain[] = "gcc_ufs_phy_gdsc";
#endif
const char clock_ufs_ice[] = "gcc_ufs_phy_ice_core_clk";
#if defined(PEP_TARGET_8250)
const char clock_ufs_enable[] = "/fs/ufs_phy_gdsc/enable";
#else
const char clock_ufs_enable[] = "/fs/gcc_ufs_phy_gdsc/enable";
#endif

static const clock_window_t windows[CLOCK_CTL_COUNT] = {
    {GCC_WINDOW_PHYS, 0u, GCC_WINDOW_BYTES},
    /* SM8250: GPUCC @ 0x03D90000 (keeps clear of KGSL SMMU1 @ 0x03DA0000). */
    {UINT64_C(0x03D90000), 0u, 0xA000u},
    {UINT64_C(0x0AF00000), 0u, 0x10000u},
    {0u, 0u, 0u},
    {UINT64_C(0x0ABF0000), 0u, 0x10000u},
};

const clock_window_t* clock_window_get(uint32_t controller)
{
    return controller < CLOCK_CTL_COUNT && windows[controller].bytes ? &windows[controller] : NULL;
}

int clock_window_offset(uint32_t controller, uint32_t offset, uint32_t* relative)
{
    const clock_window_t* window = clock_window_get(controller);
    if (!window || !relative || window->bytes < 4u || (offset & 3u) || offset < window->first ||
        offset - window->first > window->bytes - 4u)
        return 0;
    *relative = offset - window->first;
    return 1;
}

static const clock_config_rule_t config_rules[] = {
    {clock_ufs_ice, UFS_ICE_CONFIG_FORCE_ON, UFS_ICE_CORE_CBCR, UFS_ICE_FORCE_MEM_CORE},
#if defined(PEP_TARGET_8250)
    /* SM8250 VIDEOCC mem/periph force selectors (0x12=memcoreenable, 0x14=periforceon). */
    {"video_cc_mvs0_core_clk", 0x12u, 0xD34u, 0u},
    {"video_cc_mvs0_core_clk", 0x14u, 0xD34u, 0u},
    {"video_cc_mvs1_core_clk", 0x12u, 0xDF4u, 0u},
    {"video_cc_mvs1_core_clk", 0x14u, 0xDF4u, 0u},
    {"video_cc_mvsc_core_clk", 0x12u, 0xC34u, 0u},
    {"video_cc_mvsc_core_clk", 0x14u, 0xC34u, 0u},
    /* SM8250 USB30_PRIM/SEC DSDT CLOCK_OP_CFG selectors (0x08/0x0C): software-verified CBCR. */
    {"gcc_usb30_prim_sleep_clk", 0x08u, 0xF018u, 0u},
    {"gcc_usb30_prim_sleep_clk", 0x0Cu, 0xF018u, 0u},
    {"gcc_usb3_prim_phy_com_aux_clk", 0x08u, 0xF058u, 0u},
    {"gcc_usb3_prim_phy_pipe_clk", 0x08u, 0xF05Cu, 0u},
    /* alioth r25: URS0 USB0/UFN0 D0/D2 "CLOCK master_clk 9 18" (0x12 = MEM_CORE force on) and D3
     * "9 19" (0x13 = don't force). Software-verified like the selectors above: accepted and checked
     * against the live CBCR, no FORCE_MEM_CORE write (upstream Linux sm8250 never sets it either).
     * Known gap: the action path always writes enabled=1, so a real set/clear needs per-action
     * selectors first. */
    {"gcc_usb30_prim_master_clk", 0x12u, 0xF010u, 0u},
    {"gcc_usb30_prim_master_clk", 0x13u, 0xF010u, 0u},
    {"gcc_usb30_sec_sleep_clk", 0x08u, 0x10018u, 0u},
    {"gcc_usb30_sec_sleep_clk", 0x0Cu, 0x10018u, 0u},
    {"gcc_usb3_sec_phy_com_aux_clk", 0x08u, 0x10058u, 0u},
    {"gcc_usb3_sec_phy_pipe_clk", 0x08u, 0x1005Cu, 0u},
#endif
};

static const char* const probe_clocks[] = {
    /* SM8250: QUP wrap1 is the always-used (UART/I2C) wrapper on pipa. */
    "gcc_qupv3_wrap1_core_clk",
    "gcc_qupv3_wrap1_core_2x_clk",
    "gcc_qupv3_wrap_1_m_ahb_clk",
    "gcc_qupv3_wrap_1_s_ahb_clk",
};

const clock_config_rule_t* clock_config_rule(const char* name, uint32_t selector)
{
    unsigned i;
    if (!name)
        return NULL;
    for (i = 0u; i < sizeof(config_rules) / sizeof(config_rules[0]); ++i)
        if (config_rules[i].selector == selector && !strcmp(config_rules[i].name, name))
            return &config_rules[i];
    return NULL;
}

const char* clock_probe_name(uint32_t index)
{
    return index < sizeof(probe_clocks) / sizeof(probe_clocks[0]) ? probe_clocks[index] : NULL;
}
