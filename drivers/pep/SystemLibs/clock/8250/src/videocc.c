/* SM8250 video core clocks. Rates, PLL settings and the enable order follow Linux videocc-sm8250.c and
 * clk-alpha-pll.c (Lucid). Firmware leaves both PLLs unconfigured (L = 0), so without this the Venus core runs from
 * the 19.2 MHz crystal. The ACPI rates (240/338/366/444 MHz) are the mvs0 branch rates: its divider (VIDEO_CC+0xD54)
 * is 3, so the PLL runs at three times the branch rate. SM8250 ends at 444 MHz (PLL 1332 MHz); the 533 MHz step of
 * the DSDT is an SM8150 rate. The sequence was verified by hand on alioth before it was written here. */

#include "videocc.h"

#define PLL_MODE 0x00u
#define PLL_L_VAL 0x04u
#define PLL_CAL_L_VAL 0x08u
#define PLL_USER_CTL 0x0Cu
#define PLL_USER_CTL_U 0x10u
#define PLL_USER_CTL_U1 0x14u
#define PLL_CONFIG_CTL 0x18u
#define PLL_CONFIG_CTL_U 0x1Cu
#define PLL_CONFIG_CTL_U1 0x20u
#define PLL_OPMODE 0x38u
#define PLL_ALPHA_VAL 0x40u

#define MODE_OUTCTRL 0x00000001u
#define MODE_RESET_N 0x00000004u
#define MODE_UPDATE_BYPASS 0x00800000u
#define MODE_LOCK_DET 0x80000000u
#define OPMODE_STANDBY 0u
#define OPMODE_RUN 1u
#define USER_CTL_OUT_MASK 0x7u
#define LUCID_CAL_L 0x44u

#define RCG_SRC_XO 0u
#define RCG_SRC_PLL 1u

#define LOCK_POLLS 1000u
#define RCG_POLLS 500u

typedef struct engine_desc {
    uint32_t pll;
    uint32_t cmd_rcgr;
    videocc_rate_t rates[4];
    uint32_t cnt;
} engine_desc_t;

static const engine_desc_t engines[VIDEOCC_ENGINES] = {
    {0x42Cu, 0xB94u,
     {{240000000u, 0x25u, 0x8000u, 64u},    /*  720.0 MHz LOW_SVS */
      {338000000u, 0x34u, 0xD000u, 128u},   /* 1014.0 MHz SVS */
      {366000000u, 0x39u, 0x3000u, 192u},   /* 1098.0 MHz SVS_L1 */
      {444000000u, 0x45u, 0x6000u, 256u}},  /* 1332.0 MHz NOM */
     4u},
    {0x7D0u, 0xBB4u,
     {{280000000u, 0x2Bu, 0xC000u, 64u},    /*  840.0 MHz LOW_SVS */
      {366000000u, 0x39u, 0x3000u, 128u},   /* 1098.0 MHz SVS */
      {444000000u, 0x45u, 0x6000u, 256u}},  /* 1332.0 MHz NOM */
     3u},
};

static int rd(const gcc_io_t* io, uint32_t off, uint32_t* v)
{
    return io->read32(io->ctx, off, v) && *v != UINT32_MAX;
}

static int wr(const gcc_io_t* io, uint32_t off, uint32_t v)
{
    int ok = io->write32(io->ctx, off, v);
    io->barrier(io->ctx);
    return ok;
}

int videocc_engine(const gcc_clock_t* clock)
{
    const gcc_domain_t* d;
    uint32_t i;
    if (!clock || clock->controller != CLOCK_CTL_VIDEOCC || !(d = gcc_clock_domain(clock)))
        return -1;
    for (i = 0u; i < VIDEOCC_ENGINES; ++i)
        if (engines[i].cmd_rcgr == d->cmd_rcgr_offset)
            return (int)i;
    return -1;
}

const videocc_rate_t* videocc_select(uint32_t engine, uint32_t hz)
{
    const engine_desc_t* e;
    uint32_t i;
    if (engine >= VIDEOCC_ENGINES || !hz)
        return 0;
    e = &engines[engine];
    for (i = 0u; i + 1u < e->cnt; ++i)
        if (e->rates[i].hz >= hz)
            break;
    return &e->rates[i];
}

static int select_src(const gcc_io_t* io, const engine_desc_t* e, uint32_t src)
{
    uint32_t cfg, cmd, i;
    if (!rd(io, e->cmd_rcgr + RCG_CFG_OFFSET, &cfg))
        return 0;
    cfg &= ~(CFG_RCGR_SRC_DIV | CFG_RCGR_SRC_SEL | CFG_RCGR_MODE | CFG_RCGR_HW_CLK_CTL);
    if (!wr(io, e->cmd_rcgr + RCG_CFG_OFFSET, cfg | (src << CFG_RCGR_SRC_SHIFT)) ||
        !rd(io, e->cmd_rcgr, &cmd) || !wr(io, e->cmd_rcgr, cmd | CMD_RCGR_UPDATE))
        return 0;
    for (i = 0u; i < RCG_POLLS; ++i) {
        if (!rd(io, e->cmd_rcgr, &cmd))
            return 0;
        if (!(cmd & CMD_RCGR_UPDATE))
            return 1;
        io->stall_microseconds(io->ctx, 1u);
    }
    return 0;
}

static int pll_stop(const gcc_io_t* io, uint32_t pll)
{
    uint32_t mode, user;
    return rd(io, pll + PLL_MODE, &mode) && wr(io, pll + PLL_MODE, mode & ~MODE_OUTCTRL) &&
           rd(io, pll + PLL_USER_CTL, &user) &&
           wr(io, pll + PLL_USER_CTL, user & ~USER_CTL_OUT_MASK) &&
           wr(io, pll + PLL_OPMODE, OPMODE_STANDBY);
}

static int pll_start(const gcc_io_t* io, uint32_t pll, const videocc_rate_t* rate)
{
    uint32_t mode, i;
    if (!wr(io, pll + PLL_L_VAL, rate->l) || !wr(io, pll + PLL_CAL_L_VAL, LUCID_CAL_L) ||
        !wr(io, pll + PLL_ALPHA_VAL, rate->alpha) ||
        !wr(io, pll + PLL_CONFIG_CTL, 0x20485699u) || !wr(io, pll + PLL_CONFIG_CTL_U, 0x00002261u) ||
        !wr(io, pll + PLL_CONFIG_CTL_U1, 0x329A699Cu) || !wr(io, pll + PLL_USER_CTL, 0u) ||
        !wr(io, pll + PLL_USER_CTL_U, 0x00000805u) || !wr(io, pll + PLL_USER_CTL_U1, 0u) ||
        !rd(io, pll + PLL_MODE, &mode))
        return 0;
    mode |= MODE_UPDATE_BYPASS;
    if (!wr(io, pll + PLL_MODE, mode) || !wr(io, pll + PLL_OPMODE, OPMODE_STANDBY) ||
        !wr(io, pll + PLL_MODE, mode | MODE_RESET_N) || !wr(io, pll + PLL_OPMODE, OPMODE_RUN))
        return 0;
    for (i = 0u; i < LOCK_POLLS; ++i) {
        if (!rd(io, pll + PLL_MODE, &mode))
            return 0;
        if (mode & MODE_LOCK_DET)
            return wr(io, pll + PLL_USER_CTL, USER_CTL_OUT_MASK) &&
                   wr(io, pll + PLL_MODE, mode | MODE_OUTCTRL);
        io->stall_microseconds(io->ctx, 1u);
    }
    return 0;
}

int videocc_set_rate(const gcc_io_t* io, uint32_t engine, const videocc_rate_t* rate)
{
    const engine_desc_t* e;
    uint32_t mode, l, alpha, cfg;
    if (!io || !io->read32 || !io->write32 || !io->barrier || !io->stall_microseconds ||
        engine >= VIDEOCC_ENGINES)
        return 0;
    e = &engines[engine];
    if (rate && rd(io, e->pll + PLL_MODE, &mode) && rd(io, e->pll + PLL_L_VAL, &l) &&
        rd(io, e->pll + PLL_ALPHA_VAL, &alpha) && rd(io, e->cmd_rcgr + RCG_CFG_OFFSET, &cfg) &&
        (mode & MODE_LOCK_DET) && (mode & MODE_OUTCTRL) && l == rate->l && alpha == rate->alpha &&
        ((cfg & CFG_RCGR_SRC_SEL) >> CFG_RCGR_SRC_SHIFT) == RCG_SRC_PLL)
        return 1;
    /* the branches keep running from the crystal while the PLL changes. */
    if (!select_src(io, e, RCG_SRC_XO) || !pll_stop(io, e->pll))
        return 0;
    if (!rate)
        return 1;
    if (pll_start(io, e->pll, rate) && select_src(io, e, RCG_SRC_PLL))
        return 1;
    (void)select_src(io, e, RCG_SRC_XO);
    (void)pll_stop(io, e->pll);
    return 0;
}
