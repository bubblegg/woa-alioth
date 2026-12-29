/*
 * f3pcie - Poco F3 (alioth, SM8250) PCIe0 bring-up for the QCA6390 Wi-Fi (KMDF).
 * Binds to ACPI\QCOM2596 (\_SB.QPPX). \_SB.PCI0 has _DEP on QPPX, so pci.sys starts PCI0 only after this
 * driver has trained the link. Port of woa-pipa uefi/PcieInitDxe (Linux pcie-qcom / phy-qcom-qmp-pcie sm8250)
 * with direct GCC writes (no clock driver), plus woa-pipa pipapwr SmmuMapPcie (SIDs 0x1C00/0x1C01 ->
 * a free context bank, S1_TRANS_S2_BYPASS, SCTLR.M=0). Verified live with f3dev\pcie_up.ps1 (bus1 = 110117CB).
 * Result: Services\f3pcie\Parameters  Step, PhyStatus, LinkStatus, Ltssm, Bus1Id, ClockErrors, SmmuCb.
 * v27, hibernation: it ends with a cold start, so clocks, PHY, link, BDF-to-SID table and SMMU entries are gone while Windows
 * believes the bus is still there; the first access of pci.sys then hangs the SoC. f3pcie is therefore also an upper filter on the PCI
 * root bus (ACPI\PNP0A08, f3pciflt.inf): it holds the S0 power request after hibernation until the link is up again (PcieResume).
 * Never touch PARF/DBI/PHY unless the GDSC and cfg_ahb clock run: that stalls the bus (hard reset).
 */
#include <ntddk.h>
#include <wdf.h>

#define GCC_PA    0x00100000ULL
#define GCC_LEN   0x00100000
#define PARF_PA   0x01C00000ULL
#define PARF_LEN  0x3000          /* incl. the BDF-to-SID table at 0x2000 */
#define PHY_PA    0x01C06000ULL
#define PHY_LEN   0x1000
#define DBI_PA    0x60000000ULL
#define DBI_LEN   0x2000          /* DBI 0x000-0xFFF, iATU 0x1000-0x1FFF */
#define CFG_PA    0x60100000ULL
#define TLMM_PA   0x0F900000ULL
#define SMMU_PA   0x15000000ULL
#define SMMU_LEN  0x100000

typedef struct { ULONG Step, PhyStatus, LinkStatus, Ltssm, Bus1Id, ClockErrors, SmmuCb, ReadyMs, PrepAgeMs, Early, WlanEnWas, BtEnWas, PerstBootMs, PrepBootMs; } F3PCIE_ST;
static F3PCIE_ST g_St;
static ULONG g_Cap;
static ULONGLONG g_PerstTime;     /* KeQueryInterruptTime at PERST# release, 0 = not this boot */
static BOOLEAN g_FirstStart;      /* first start since boot (volatile key Parameters\ThisBoot did not exist) */

static BOOLEAN FirstStartThisBoot(HANDLE parent)
{
    OBJECT_ATTRIBUTES oa; UNICODE_STRING n; HANDLE h; ULONG disp = 0;
    RtlInitUnicodeString(&n, L"ThisBoot");
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, parent, NULL);
    if (!NT_SUCCESS(ZwCreateKey(&h, KEY_READ, &oa, 0, NULL, REG_OPTION_VOLATILE, &disp))) return FALSE;
    ZwClose(h);
    return disp == REG_CREATED_NEW_KEY;
}
static volatile UCHAR *g_Gcc, *g_Parf, *g_Phy, *g_Dbi;
static HANDLE g_Key;              /* Services\f3pcie\Parameters, for flushed breadcrumbs */

static VOID Crumb(ULONG v)        /* "Crumb" = last point reached, flushed to disk so a hard reset leaves it */
{
    UNICODE_STRING n; RtlInitUnicodeString(&n, L"Crumb");
    if (!g_Key) return;
    ZwSetValueKey(g_Key, &n, 0, REG_DWORD, &v, sizeof(v));
    ZwFlushKey(g_Key);
}

static volatile UCHAR *Map(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS a; a.QuadPart = (LONGLONG)pa;
    return (volatile UCHAR *)MmMapIoSpaceEx(a, len, PAGE_READWRITE | PAGE_NOCACHE);
}
#define RD(b, o)      READ_REGISTER_ULONG((volatile ULONG *)((b) + (o)))
#define WR(b, o, v)   WRITE_REGISTER_ULONG((volatile ULONG *)((b) + (o)), (ULONG)(v))
#define OR(b, o, m)   WR(b, o, RD(b, o) | (m))
#define ANDN(b, o, m) WR(b, o, RD(b, o) & ~(ULONG)(m))

static VOID SleepMs(ULONG ms) { LARGE_INTEGER t; t.QuadPart = -10000LL * ms; KeDelayExecutionThread(KernelMode, FALSE, &t); }

static VOID Tlmm(ULONG pin, ULONG ctl, LONG out)
{
    volatile UCHAR *b = Map(TLMM_PA + 0x1000ULL * pin, 8);
    if (!b) return;
    if (out >= 0) WR(b, 4, out ? 2 : 0);
    WR(b, 0, ctl);
    MmUnmapIoSpace((PVOID)b, 8);
}

static ULONG g_PowerOffMs = 200;
static BOOLEAN g_Resume;          /* bring-up after hibernation: BT_EN belongs to f3bt, which may already have started the Bluetooth half */
static ULONG TlmmState(ULONG pin)      /* cfg[15:0] | in_out[1:0] << 16 */
{
    volatile UCHAR *b = Map(TLMM_PA + 0x1000ULL * pin, 8); ULONG v;
    if (!b) return 0xFFFFFFFF;
    v = (RD(b, 0) & 0xFFFF) | ((RD(b, 4) & 3) << 16);
    MmUnmapIoSpace((PVOID)b, 8);
    return v;
}

static VOID GccReset(ULONG off) { OR(g_Gcc, off, 1); SleepMs(1); ANDN(g_Gcc, off, 1); SleepMs(1); }

static BOOLEAN ClkOk(VOID) { return (RD(g_Gcc, 0x6b004) & 0x80000000u) && !(RD(g_Gcc, 0x6b024) & 0x80000000u); }

static ULONG FindCap(VOID)
{
    ULONG p = RD(g_Dbi, 0x34) & 0xFF, n = 0, w;
    while (p && n++ < 48) { w = RD(g_Dbi, p & 0xFC); if ((w & 0xFF) == 0x10) return p; p = (w >> 8) & 0xFF; }
    return 0;
}

static VOID Atu(ULONG i, ULONG type, ULONG x, ULONG base, ULONG lim, ULONG tgt)
{
    ULONG r = 0x1000 + 0x200 * i;
    WR(g_Dbi, r + 0x08, base); WR(g_Dbi, r + 0x0C, 0); WR(g_Dbi, r + 0x10, lim); WR(g_Dbi, r + 0x20, 0);
    WR(g_Dbi, r + 0x14, tgt); WR(g_Dbi, r + 0x18, 0); WR(g_Dbi, r + 0x00, type); WR(g_Dbi, r + 0x04, 0x80000000u | x);
    KeStallExecutionProcessor(10);
}

typedef struct { USHORT Off; UCHAR Val; } PHY_REG;
static const PHY_REG g_PhyInit[] = {
    {0x94,0x08},{0x154,0x34},{0x16C,0x08},{0x58,0x0F},{0xA4,0x42},{0x110,0x24},{0x11C,0x03},{0x118,0xB4},{0x10C,0x02},
    {0x1BC,0x11},{0xBC,0x82},{0xD4,0x03},{0xD0,0x55},{0xCC,0x55},{0xB0,0x1A},{0xAC,0x0A},{0xC4,0x68},{0xE0,0x02},
    {0xDC,0xAA},{0xD8,0xAB},{0xB8,0x34},{0xB4,0x14},{0x158,0x01},{0x74,0x06},{0x7C,0x16},{0x84,0x36},{0x78,0x06},
    {0x80,0x16},{0x88,0x36},{0x1B0,0x1E},{0x1AC,0xCA},{0x1B8,0x18},{0x1B4,0xA2},{0x10,0x01},{0x1C,0x31},{0x20,0x01},
    {0x24,0xDE},{0x28,0x07},{0x30,0x4C},{0x34,0x06},{0x48,0x90},
    {0x29C,0x12},{0x284,0x35},{0x23C,0x11},
    {0x408,0x0C},{0x414,0x03},{0x4DC,0x1B},{0x4FC,0x00},{0x4F8,0xC0},{0x460,0x30},{0x4D4,0x04},{0x4D8,0x07},{0x434,0x7F},
    {0x444,0x70},{0x4EC,0x0E},{0x4F0,0x4A},{0x4F4,0x0F},{0x51C,0x03},{0x518,0x1C},{0x524,0x1E},{0x510,0x17},{0x598,0xD4},
    {0x59C,0x54},{0x5A0,0xDB},{0x5A4,0x3B},{0x5A8,0x31},{0x584,0x24},{0x578,0xFF},{0x57C,0x7F},{0x5BC,0x0C},{0x588,0xE4},
    {0x58C,0xEC},{0x590,0x3B},{0x594,0x36},
    {0x9A4,0x01},{0x988,0x77},{0x998,0x0B},
    {0xC90,0x00},{0xC40,0x01},{0xC48,0x01},{0xCB4,0x33},{0xCBC,0x00},{0xCE0,0x58},{0xC1C,0xC1},
    {0x50,0x07},
    {0x464,0x00},{0x4E8,0x00},{0x5B4,0x04},{0x570,0x3F},{0x580,0x14},{0x5B8,0x30},
    {0x8DC,0x0D},{0x9EC,0x12},
    {0xC50,0x00},{0xCA4,0x0F},
};

/* link already trained (driver restart / second start)? PARF is safe once the clocks run. */
static BOOLEAN LinkAlreadyUp(VOID)
{
    ULONG cap;
    if (!ClkOk() || RD(g_Parf, 0x350) != (ULONG)DBI_PA || !(RD(g_Parf, 0x1B0) & 0x100)) return FALSE;
    cap = FindCap();
    return cap && (RD(g_Dbi, cap + 0x10) & 0x20000000u);
}

/* steps 1-5: power, clocks, controller, PHY, RC config (PERST# held). Runs in QPPX PrepareHardware, so the
   root complex config space is live before pci.sys (PCI0, _DEP on QPPX) reads it. */
static VOID PcieController(VOID)
{
    ULONG i, t, cap, cbcr[] = { 0x6b024, 0x6b01c, 0x6b014, 0x6b010, 0x6b028, 0x6f004, 0x6f02c, 0x9000c, 0x8d058, 0x8c004 };

    Crumb(0x10);
    /* a warm reboot keeps the controller and card running: re-init (PERST# cycle) on the first start of each boot,
       keep a trained link only on later starts in the same boot (driver restart / update with the card in use) */
    if (!g_FirstStart && LinkAlreadyUp()) { g_St.Step = 8; return; }
    Crumb(0x11);
    /* 1. PERST# low, CLKREQ# pci_e0 pull-up, WAKE# in pull-up, BT_EN + WLAN_EN high (QCA6390 PMU). No WLAN_EN/BT_EN
       power-off first: v7-v9 did that and the card then failed with Code 10; a PERST# cycle is enough (v3). */
    Tlmm(79, 0x1 | 0x200, 0);
    Tlmm(80, 0x3 | (1 << 2), -1);
    Tlmm(81, 0x3, -1);
    g_St.WlanEnWas = TlmmState(20); g_St.BtEnWas = TlmmState(21);
    /* v16: full power cycle (Linux pwrseq-qcom-wcn style): enables low for PowerOffMs, so every boot starts the
       QCA6390 from a known off state; a stuck card survived reboots + PERST# cycles (v14/v15, 3 boots, Code 10). */
    if (g_PowerOffMs) { Tlmm(20, 0x200, 0); if (!g_Resume) Tlmm(21, 0x200, 0); SleepMs(g_PowerOffMs); }
    if (!g_Resume) { Tlmm(21, 0x3 | (7 << 6) | 0x200, 1); SleepMs(20); }
    Tlmm(20, 0x3 | (7 << 6) | 0x200, 1); SleepMs(20);
    g_St.Step = 1; Crumb(0x20);

    /* 2. GDSC, refgen 100 MHz (GPLL0_OUT_EVEN/3), branch votes + enables */
    ANDN(g_Gcc, 0x6b004, 1);
    for (t = 0; t < 100 && !(RD(g_Gcc, 0x6b004) & 0x80000000u); t++) SleepMs(1);
    if (!(RD(g_Gcc, 0x6b004) & 0x80000000u)) { g_St.ClockErrors |= 0x80000000u; return; }
    if (!(RD(g_Gcc, 0x6f018) & 0x700)) { WR(g_Gcc, 0x6f018, (RD(g_Gcc, 0x6f018) & ~0x71Fu) | 0x605); OR(g_Gcc, 0x6f014, 1); SleepMs(1); }
    OR(g_Gcc, 0x52008, 0x1 | 0x2 | 0x4 | 0x8 | 0x20);
    OR(g_Gcc, 0x6f004, 1); OR(g_Gcc, 0x6f02c, 1); OR(g_Gcc, 0x9000c, 1); OR(g_Gcc, 0x8d058, 1); OR(g_Gcc, 0x8c004, 1);
    SleepMs(2);
    for (i = 0; i < RTL_NUMBER_OF(cbcr); i++) if (RD(g_Gcc, cbcr[i]) & 0x80000000u) g_St.ClockErrors |= 1u << (16 + i);
    if (!ClkOk()) { g_St.ClockErrors |= 0x40000000u; return; }
    g_St.Step = 2; Crumb(0x30);

    /* 3. controller BCR + PARF (qcom_pcie_init_2_7_0) */
    GccReset(0x6B000);
    WR(g_Parf, 0x1000, 4);
    ANDN(g_Parf, 0x40, 1);
    WR(g_Parf, 0x350, (ULONG)DBI_PA); WR(g_Parf, 0x354, 0);
    WR(g_Parf, 0x634, (ULONG)DBI_PA + 0x1000); WR(g_Parf, 0x638, 0);
    WR(g_Parf, 0x358, 0); WR(g_Parf, 0x35C, 0x80000000u);
    WR(g_Parf, 0x380, (ULONG)DBI_PA); WR(g_Parf, 0x384, 0);
    ANDN(g_Parf, 0x00, 0x20000000u);
    OR(g_Parf, 0x174, 0x10);
    ANDN(g_Parf, 0x20, 0x20);
    OR(g_Parf, 0x1A8, 0x80000000u);
    g_St.Step = 3; Crumb(0x40);

    /* 4. PHY */
    GccReset(0x6C01C);
    OR(g_Phy, 0x840, 3);
    for (i = 0; i < RTL_NUMBER_OF(g_PhyInit); i++) WR(g_Phy, g_PhyInit[i].Off, g_PhyInit[i].Val);
    ANDN(g_Phy, 0x800, 1);
    OR(g_Phy, 0x844, 3);
    OR(g_Gcc, 0x52008, 0x10);                              /* pipe clock vote */
    for (t = 0; t < 50 && (RD(g_Phy, 0x814) & 0x40); t++) SleepMs(2);
    g_St.PhyStatus = RD(g_Phy, 0x814);
    if (g_St.PhyStatus & 0x40) return;
    g_St.Step = 4; Crumb(0x50);

    /* 5a. v25: PARF BDF-to-SID table (Linux qcom_pcie_config_sid_1_9_0, sm8250 iommu-map <0x0 0x1c00>, <0x100 0x1c01>).
       The controller looks up each requester's BDF here (entry index = CRC-8/poly 7 of the big-endian BDF; entry =
       BDF[31:16] | SID offset[15:8] | next[7:0]) to pick the SMMU stream ID of its DMA. The table is SRAM: after power-up
       it holds random bits, so without this the card's DMA left with a random SID (not mapped to our CB) and its PBL
       failed to fetch the firmware ("image transfer failed") on a random share of boots. */
    for (t = 0; t < 256; t++) WR(g_Parf, 0x2000 + 4 * t, 0);
    WR(g_Parf, 0x2000 + 4 * 0x00, 0x00000000);              /* BDF 00:00.0 (root port) -> SID 0x1C00 */
    WR(g_Parf, 0x2000 + 4 * 0x15, 0x01000100);              /* BDF 01:00.0 (QCA6390)   -> SID 0x1C01 */
    KeMemoryBarrier();
    /* 5. DWC RC + iATU (0: CFG0 shift 0x60100000 -> bus 1, 1: MEM 1:1) */
    OR(g_Dbi, 0x8BC, 1);
    WR(g_Dbi, 0x10, 4); WR(g_Dbi, 0x14, 0);
    WR(g_Dbi, 0x18, 0x00FF0100);
    WR(g_Dbi, 0x08, (RD(g_Dbi, 0x08) & 0xFF) | 0x06040000);
    OR(g_Dbi, 0x04, 0x107);
    cap = FindCap();
    if (cap) { ANDN(g_Dbi, cap + 0x14, 0x40); ANDN(g_Dbi, cap + 0x0C, 0x400); }
    ANDN(g_Dbi, 0x8BC, 1);
    Atu(0, 4, 0x10000000, (ULONG)CFG_PA, (ULONG)CFG_PA + 0xFFFFF, 0x00100000);
    Atu(1, 0, 0, 0x60200000, 0x61FEFFFF, 0x60200000);
    if (cap) { g_St.Step = 5; g_Cap = cap; }
    Crumb(0x60);
}

/* steps 6-7: PERST# release, LTSSM, DL_Active, endpoint id (PCIe spec timing: 100 ms before config access). */
static VOID PcieLink(VOID)
{
    ULONG t, cap = g_Cap;
    if (g_St.Step != 5 || !cap) return;
    Crumb(0x68);
    SleepMs(100);
    Tlmm(79, 0x3 | 0x200, 1);
    g_PerstTime = KeQueryInterruptTime();
    SleepMs(50);
    OR(g_Parf, 0x1B0, 0x100);
    for (t = 0; t < 100 && !(RD(g_Dbi, cap + 0x10) & 0x20000000u); t++) SleepMs(20);
    g_St.LinkStatus = RD(g_Dbi, cap + 0x10);
    g_St.Ltssm = RD(g_Dbi, 0x728);
    if (!(g_St.LinkStatus & 0x20000000u)) return;
    g_St.Step = 6; Crumb(0x70);

    /* 7. endpoint id */
    SleepMs(100);
    {
        volatile UCHAR *c = Map(CFG_PA, 0x1000);
        if (c) { g_St.Bus1Id = RD(c, 0); MmUnmapIoSpace((PVOID)c, 0x1000); }
    }
    g_St.Step = 7;
}

/* 8. card readiness study (v15). The WLAN driver fails (Code 10, "The version number is incorrect") if it starts
   within ~0.5 s of PERST# release and works after ~10 s. BAR0/MHI is no readiness signal: it reads 0xDEADBEEF for
   30 s+ until the WLAN driver itself wakes the chip (v13). So look for one in config space and the RC: a system thread
   started at link-up samples the card's whole config space (bus 1, 4 KB), RC DBI 0x000-0x1FF + port logic
   0x700-0x73F and PARF 0x000-0x3FF every 20 ms until the card is HoldMs old, and logs every change (first 4 per
   register, Trace) plus per-register totals (Summary). QPPX start waits for it, so pci.sys has not touched the card
   yet: every change seen comes from the card/link itself. Read-only: config reads don't wake or disturb the chip. */
#define N_CARD 1024
#define N_DBI  (128 + 16)
#define N_PARF 256
#define N_ALL  (N_CARD + N_DBI + N_PARF)
#define TR_MAX 1024
typedef struct { ULONG Ms, Where, Old, New; } TR_ENT;
typedef struct { ULONG Where, Count, LastMs, LastVal; } SUM_ENT;
static TR_ENT g_Tr[TR_MAX]; static ULONG g_TrN;
static ULONG g_Prev[N_ALL], g_Count[N_ALL], g_LastMs[N_ALL];
static PVOID g_Sampler;
static ULONG g_HoldMs = 15000;
static volatile UCHAR *g_Cfg;

static ULONG AgeMs(VOID) { return g_PerstTime ? (ULONG)((KeQueryInterruptTime() - g_PerstTime) / 10000) : 0; }

static VOID Sample(BOOLEAN first)
{
    ULONG i, ms = AgeMs();
    for (i = 0; i < N_ALL; i++) {
        ULONG where, v;
        if (i < N_CARD) { where = 0x10000 | (i * 4); v = RD(g_Cfg, i * 4); }
        else if (i < N_CARD + 128) { where = 0x20000 | ((i - N_CARD) * 4); v = RD(g_Dbi, (i - N_CARD) * 4); }
        else if (i < N_CARD + N_DBI) { where = 0x20000 | (0x700 + (i - N_CARD - 128) * 4); v = RD(g_Dbi, 0x700 + (i - N_CARD - 128) * 4); }
        else { where = 0x30000 | ((i - N_CARD - N_DBI) * 4); v = RD(g_Parf, (i - N_CARD - N_DBI) * 4); }
        if (!first && v != g_Prev[i]) {
            if (g_Count[i] < 4 && g_TrN < TR_MAX) { g_Tr[g_TrN].Ms = ms; g_Tr[g_TrN].Where = where; g_Tr[g_TrN].Old = g_Prev[i]; g_Tr[g_TrN].New = v; g_TrN++; }
            g_Count[i]++; g_LastMs[i] = ms;
        }
        g_Prev[i] = v;
    }
}

static KSTART_ROUTINE SamplerThread;
static VOID SamplerThread(PVOID ctx)
{
    BOOLEAN first = TRUE;
    UNREFERENCED_PARAMETER(ctx);
    for (;;) { Sample(first); first = FALSE; if (AgeMs() >= g_HoldMs) break; SleepMs(20); }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* v20 boot watch (f3pcieb only, WatchMs > 0): after the early link, sample every ~1 ms the pins and states that others
   (PEP PCI0 preload / D0: TLMMGPIO WLAN_EN + CLKREQ, FOOTSWITCH, CLOCKs) may touch, and log each change with its boot
   time: Watch = {ms since boot, id, value}. ids: 1-4 TLMM 20/21/79/80 cfg, 11-14 their in_out, 21 GDSC 0x6b004,
   22 aux CBCR 0x6b024 (bit 31 = off), 23 GCC vote 0x52008, 24 pipe CBCR 0x6b028?, 31 RC link status (only read
   while GDSC on and cfg_ahb runs: DBI with clocks off stalls the bus). */
#define W_MAX 4096
typedef struct { ULONG Ms, Id, Val; } W_ENT;
static ULONG g_CbSctlr = 0xE0;
/* v26: WatchMs = 0xFFFFFFFF -> ring mode: runs for the whole session, g_W wraps (entry n at n % W_MAX), found in a crash
   dump by the magic in g_WHdr (tools\kdump_f3watch.py). */
static struct { char Magic[16]; ULONG *N; W_ENT *W; ULONG Max; } g_WHdr;
static W_ENT g_W[W_MAX]; static ULONG g_WN, g_WatchMs = 40000, g_WatchBusy = 1;
static KSTART_ROUTINE WatchThread;
static VOID WatchThread(PVOID ctx)
{
    static const ULONG pins[4] = { 20, 21, 79, 80 };
    volatile UCHAR *t[4], *cfg; ULONG prev[40], cnt[40], i, loop = 0, start = (ULONG)(KeQueryInterruptTime() / 10000);
    UNREFERENCED_PARAMETER(ctx);
    for (i = 0; i < 4; i++) t[i] = Map(TLMM_PA + 0x1000ULL * pins[i], 8);
    cfg = Map(CFG_PA, 0x1000);
    for (i = 0; i < 40; i++) { prev[i] = 0xA5A5A5A5; cnt[i] = 0; }
    RtlCopyMemory(g_WHdr.Magic, "F3PCIEWATCHRING1", 16); g_WHdr.N = &g_WN; g_WHdr.W = g_W; g_WHdr.Max = W_MAX;
    for (;;) {
        ULONG ms = (ULONG)(KeQueryInterruptTime() / 10000), v[32], ids[32], k = 0;
        for (i = 0; i < 4; i++) if (t[i]) { ids[k] = 1 + i; v[k++] = RD(t[i], 0) & 0xFFFF; ids[k] = 11 + i; v[k++] = RD(t[i], 4) & 3; }
        ids[k] = 21; v[k++] = RD(g_Gcc, 0x6b004);
        ids[k] = 22; v[k++] = RD(g_Gcc, 0x6b024) & 0x80000001u;
        ids[k] = 23; v[k++] = RD(g_Gcc, 0x52008);
        ids[k] = 24; v[k++] = RD(g_Gcc, 0x6b028) & 0x80000001u;
        if (g_Cap && (RD(g_Gcc, 0x6b004) & 0x80000000u) && !(RD(g_Gcc, 0x6b024) & 0x80000000u) && !(RD(g_Gcc, 0x6b01c) & 0x80000000u)) {
            ULONG lnk = RD(g_Dbi, g_Cap + 0x10) >> 16;
            ids[k] = 31; v[k++] = lnk;
            /* v22: root port state while the card's PBL fetches its firmware (BHI): command (MEM/BME), PMCSR (D-state),
               secondary status (master/target abort), device status (UR detected), AER uncorrectable status */
            ids[k] = 32; v[k++] = RD(g_Dbi, 0x04) & 0xFFFF;
            ids[k] = 33; v[k++] = RD(g_Dbi, 0x44) & 0xFFFF;
            ids[k] = 34; v[k++] = RD(g_Dbi, 0x1C) >> 16;
            ids[k] = 35; v[k++] = RD(g_Dbi, g_Cap + 0x08) >> 16;
            ids[k] = 36; v[k++] = RD(g_Dbi, 0x104);
            ids[k] = 39; v[k++] = RD(g_Parf, 0x480);                 /* v26: PARF LTSSM / PM state */
            /* v23: card markers on the same clock, every 32nd pass (~10 ms) and only with the data link up (a config read
               to a card that is not there is an error TLP): 37 card command (pci.sys sets MEM/BME when it starts the
               card), 38 card link control (qcwlan's pci_configure_L1ss writes it as it starts, 0x48 -> 0x40) */
            if (cfg && (lnk & 0x2000) && !(loop & 31)) {
                ids[k] = 37; v[k++] = RD(cfg, 0x04) & 0xFFFF;
                ids[k] = 38; v[k++] = RD(cfg, 0x80) & 0xFFFF;
                ids[k] = 30; v[k++] = RD(cfg, 0x44) & 0xFFFF;         /* v26: card PMCSR (D-state) */
            }
        }
        loop++;
        for (i = 0; i < k; i++) {
            ULONG id = ids[i];
            if (v[i] != prev[id] && (g_WatchMs == 0xFFFFFFFF || (g_WN < W_MAX && cnt[id] < 300))) {
                W_ENT *e = &g_W[g_WN % W_MAX]; e->Ms = ms; e->Id = id; e->Val = v[i]; g_WN++; cnt[id]++;
            }
            prev[id] = v[i];
        }
        if (g_WatchMs != 0xFFFFFFFF && ms - start >= g_WatchMs) break;
        if (g_WatchBusy) KeStallExecutionProcessor(250);       /* busy sampling (~0.3 ms) */
        else SleepMs(1);                                       /* idle-friendly sampling (~1-15 ms) */
    }
    for (i = 0; i < 4; i++) if (t[i]) MmUnmapIoSpace((PVOID)t[i], 8);
    if (cfg) MmUnmapIoSpace((PVOID)cfg, 0x1000);
    {
        OBJECT_ATTRIBUTES oa; UNICODE_STRING kp, vn; HANDLE h;
        RtlInitUnicodeString(&kp, L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\f3pcie\\Parameters");
        RtlInitUnicodeString(&vn, L"Watch");
        InitializeObjectAttributes(&oa, &kp, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (NT_SUCCESS(ZwOpenKey(&h, KEY_WRITE, &oa))) { ZwSetValueKey(h, &vn, 0, REG_BINARY, g_W, g_WN * sizeof(W_ENT)); ZwClose(h); }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}
static VOID StartWatch(VOID)
{
    HANDLE h; OBJECT_ATTRIBUTES oa;
    if (!g_WatchMs) return;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, WatchThread, NULL))) ZwClose(h);
}

static VOID StartSampler(VOID)
{
    HANDLE h; OBJECT_ATTRIBUTES oa;
    if (g_Sampler || !g_PerstTime || !g_HoldMs) return;
    if (!(g_Cfg = Map(CFG_PA, 0x1000))) return;
    InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, SamplerThread, NULL))) return;
    if (!NT_SUCCESS(ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, &g_Sampler, NULL))) g_Sampler = NULL;
    ZwClose(h);
}

static VOID WaitSampler(HANDLE key)
{
    static SUM_ENT sum[N_ALL];
    ULONG i, n = 0; UNICODE_STRING nt, ns;
    if (!g_Sampler) return;
    KeWaitForSingleObject(g_Sampler, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(g_Sampler); g_Sampler = NULL;
    MmUnmapIoSpace((PVOID)g_Cfg, 0x1000); g_Cfg = NULL;
    for (i = 0; i < N_ALL; i++) if (g_Count[i]) {
        sum[n].Where = i < N_CARD ? 0x10000 | (i * 4) : i < N_CARD + 128 ? 0x20000 | ((i - N_CARD) * 4)
                     : i < N_CARD + N_DBI ? 0x20000 | (0x700 + (i - N_CARD - 128) * 4) : 0x30000 | ((i - N_CARD - N_DBI) * 4);
        sum[n].Count = g_Count[i]; sum[n].LastMs = g_LastMs[i]; sum[n].LastVal = g_Prev[i]; n++;
    }
    RtlInitUnicodeString(&nt, L"Trace"); RtlInitUnicodeString(&ns, L"Summary");
    if (key) {
        ZwSetValueKey(key, &nt, 0, REG_BINARY, g_Tr, g_TrN * sizeof(TR_ENT));
        ZwSetValueKey(key, &ns, 0, REG_BINARY, sum, n * sizeof(SUM_ENT));
    }
}

/* PCIe0 streams (qcsmmu never maps PCI endpoints itself; DmaRemappingCompatible changes nothing): SIDs 0x1C00 (root
   port) and 0x1C01 (card) -> a context bank with S1 translation off (CBAR S1_TRANS_S2_BYPASS, SCTLR.M=0) = identity
   DMA, as the card driver expects (it gets physical addresses). This must happen AFTER qcsmmu initialised the apps
   SMMU: QPPX has _DEP on \_SB.MMU0 (DSDT_pci0_qppxdep.aml). Findings, boot dumps kernel_20261206-221540/-224107:
   - qcsmmu's init scan (qcsmmu8250+0x21538/0x21580, ~11 s into boot) adopts every valid SMR into its per-CB table
     (+0xC50, 64 entries; the bounds check tests the previous SMR's CB): a CB >= 64 there = 0x7E at +0xbe58/+0xbeac,
     a CB < 64 is adopted and the card then fails with Code 10 (v6/v7).
   - S2CR TYPE=bypass is not accepted (the hypervisor reads it back as fault 0x000200FF).
   So: the highest free CB (>= 64: qcsmmu never hands those out) and the highest free SMRs. SmmuCb = CB. */
static VOID SmmuMapPcie(VOID)
{
    static const ULONG sids[] = { 0x1c01, 0x1c00 };
    volatile UCHAR *b = Map(SMMU_PA, SMMU_LEN), *c;
    ULONG idr1, nsmr, ncb, pg, cbOff, i, k, cb = 0xFFFFFFFF;
    g_St.SmmuCb = 0xFFFFFFFF;
    if (!b) return;
    nsmr = RD(b, 0x20) & 0xFF; idr1 = RD(b, 0x24);
    ncb = idr1 & 0xFF; pg = (idr1 & 0x80000000u) ? 0x10000 : 0x1000;
    cbOff = pg * (1u << (((idr1 >> 28) & 7) + 1));
    if (cbOff + ncb * pg > SMMU_LEN || nsmr > 128) goto out;
    for (i = 0; i < nsmr; i++) {
        ULONG smr = RD(b, 0x800 + 4 * i);
        if ((smr & 0x80000000u) && (smr & 0x7FFF) == sids[0]) { g_St.SmmuCb = 0x10000 | (RD(b, 0xC00 + 4 * i) & 0xFF); goto out; }
    }
    for (i = ncb; i-- > 0 && cb == 0xFFFFFFFF; ) {
        BOOLEAN used = FALSE;
        if (RD(b, pg + 4 * i) != 0) continue;                /* CBAR in use */
        for (k = 0; k < nsmr; k++)
            if (((RD(b, 0xC00 + 4 * k) >> 16) & 3) == 0 && (RD(b, 0xC00 + 4 * k) & 0xFF) == i) used = TRUE;  /* incl. qcsmmu's pre-filled S2CRs */
        if (!used) cb = i;
    }
    if (cb == 0xFFFFFFFF) goto out;
    c = b + cbOff + cb * pg;
    WR(b, pg + 4 * cb, 0x0001F000);                          /* CBAR: S1_TRANS_S2_BYPASS, VMID 0 */
    WR(b, pg + 0x800 + 4 * cb, 1);                           /* CBA2R: VA64 */
    WR(c, 0x20, 0); WR(c, 0x24, 0); WR(c, 0x28, 0); WR(c, 0x2C, 0); WR(c, 0x30, 0); WR(c, 0x38, 0); WR(c, 0x3C, 0);
    /* SCTLR: M=0 (bypass), transaction attributes from the master (PCI0 _CCA=0). Parameters\CbSctlr overrides it
       (v24 tried 0x009F00E0 = forced cacheable/inner-shareable like the firmware's CB2/CB3: no effect, not the cause). */
    WR(c, 0x00, g_CbSctlr);
    KeMemoryBarrier();
    for (k = 0; k < RTL_NUMBER_OF(sids); k++) {
        /* highest free SMR: qcsmmu hands out the low ones to devices that attach later */
        for (i = nsmr; i-- > 0; ) if (!(RD(b, 0x800 + 4 * i) & 0x80000000u) && RD(b, 0xC00 + 4 * i) == 0x000200FF) break;
        if (i >= nsmr) break;
        WR(b, 0xC00 + 4 * i, cb);                            /* S2CR: translate via cb */
        KeMemoryBarrier();
        WR(b, 0x800 + 4 * i, 0x80000000u | sids[k]);         /* SMR: VALID, exact ID */
        KeMemoryBarrier();
    }
    g_St.SmmuCb = cb;
out:
    MmUnmapIoSpace((PVOID)b, SMMU_LEN);
}

/* f3pcieb = the same image under a second, non-PnP boot service (Boot Bus Extender): Windows runs its DriverEntry in
   the boot-driver phase (~2 s) on every boot, while the PnP f3pcie only gets DriverEntry when QPPX is enumerated
   (after MMU0, ~12 s; v18 with LoadOrderGroup alone: early on the first boot after install only). f3pcieb does the
   early link; both keep their state in Services\f3pcie\Parameters (ThisBoot volatile key, BootPerstMs). */
static BOOLEAN g_BootStage;
static NTSTATUS OpenParams(WDFDRIVER drv, ACCESS_MASK acc, WDFKEY *key)
{
    DECLARE_CONST_UNICODE_STRING(p, L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\f3pcie\\Parameters");
    if (!g_BootStage) return WdfDriverOpenParametersRegistryKey(drv, acc, WDF_NO_OBJECT_ATTRIBUTES, key);
    return WdfRegistryOpenKey(NULL, &p, acc, WDF_NO_OBJECT_ATTRIBUTES, key);
}

static VOID SaveStatus(WDFDRIVER drv)
{
    WDFKEY key; DECLARE_CONST_UNICODE_STRING(n0, L"Step"); DECLARE_CONST_UNICODE_STRING(n1, L"PhyStatus");
    DECLARE_CONST_UNICODE_STRING(n2, L"LinkStatus"); DECLARE_CONST_UNICODE_STRING(n3, L"Ltssm");
    DECLARE_CONST_UNICODE_STRING(n4, L"Bus1Id"); DECLARE_CONST_UNICODE_STRING(n5, L"ClockErrors");
    DECLARE_CONST_UNICODE_STRING(n6, L"SmmuCb"); DECLARE_CONST_UNICODE_STRING(n7, L"ReadyMs");
    DECLARE_CONST_UNICODE_STRING(n8, L"PrepAgeMs"); DECLARE_CONST_UNICODE_STRING(n9, L"Early");
    DECLARE_CONST_UNICODE_STRING(na, L"WlanEnWas"); DECLARE_CONST_UNICODE_STRING(nb, L"BtEnWas");
    DECLARE_CONST_UNICODE_STRING(nc, L"PerstBootMs"); DECLARE_CONST_UNICODE_STRING(nd, L"PrepBootMs");
    if (!NT_SUCCESS(OpenParams(drv, KEY_WRITE, &key))) return;
    WdfRegistryAssignULong(key, &n0, g_St.Step); WdfRegistryAssignULong(key, &n1, g_St.PhyStatus);
    WdfRegistryAssignULong(key, &n2, g_St.LinkStatus); WdfRegistryAssignULong(key, &n3, g_St.Ltssm);
    WdfRegistryAssignULong(key, &n4, g_St.Bus1Id); WdfRegistryAssignULong(key, &n5, g_St.ClockErrors);
    WdfRegistryAssignULong(key, &n6, g_St.SmmuCb); WdfRegistryAssignULong(key, &n7, g_St.ReadyMs);
    WdfRegistryAssignULong(key, &n8, g_St.PrepAgeMs); WdfRegistryAssignULong(key, &n9, g_St.Early);
    WdfRegistryAssignULong(key, &na, g_St.WlanEnWas); WdfRegistryAssignULong(key, &nb, g_St.BtEnWas);
    WdfRegistryAssignULong(key, &nc, g_St.PerstBootMs); WdfRegistryAssignULong(key, &nd, g_St.PrepBootMs);
    WdfRegistryClose(key);
}

/* Two phases, the way platform firmware does it (UEFI trains the link long before the OS driver loads):
   - early (boot-start DriverEntry, ~1 s into boot): power, clocks, controller, PHY, PERST# release, link training.
     The card then boots its firmware while Windows starts. No SMMU entry yet: the card cannot DMA before its driver
     enables bus mastering, and qcsmmu's init scan (~11 s) must not see our SMRs (see SmmuMapPcie).
   - QPPX start (after MMU0 via _DEP, before PCI0 which has _DEP on QPPX): SMMU stream mapping; link-up again only
     if the early phase did not run (driver installed/updated live).
   LinkAgeMs = ms from PERST# release to the end of QPPX start, i.e. how long the card had before enumeration. */
static ULONG g_Mode = 2;
static BOOLEAN g_Early;

static BOOLEAN MapAll(VOID)
{
    if (!g_Gcc) g_Gcc = Map(GCC_PA, GCC_LEN);
    if (!g_Parf) g_Parf = Map(PARF_PA, PARF_LEN);
    if (!g_Phy) g_Phy = Map(PHY_PA, PHY_LEN);
    if (!g_Dbi) g_Dbi = Map(DBI_PA, DBI_LEN);
    return g_Gcc && g_Parf && g_Phy && g_Dbi;
}

static VOID Phase(WDFDRIVER drv, BOOLEAN early)
{
    WDFKEY key; ULONG mode = 2; DECLARE_CONST_UNICODE_STRING(nm, L"Mode");
    if (!NT_SUCCESS(OpenParams(drv, KEY_READ | KEY_WRITE, &key))) return;
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &nm, &mode))) mode = 2;
    g_Mode = mode;
    { DECLARE_CONST_UNICODE_STRING(nh, L"HoldMs"); ULONG h; if (NT_SUCCESS(WdfRegistryQueryULong(key, &nh, &h))) g_HoldMs = h; }
    { DECLARE_CONST_UNICODE_STRING(np, L"PowerOffMs"); ULONG h; if (NT_SUCCESS(WdfRegistryQueryULong(key, &np, &h))) g_PowerOffMs = h; }
    { DECLARE_CONST_UNICODE_STRING(ncs, L"CbSctlr"); ULONG h; if (NT_SUCCESS(WdfRegistryQueryULong(key, &ncs, &h))) g_CbSctlr = h; }
    { DECLARE_CONST_UNICODE_STRING(nw, L"WatchMs"); ULONG h; if (NT_SUCCESS(WdfRegistryQueryULong(key, &nw, &h))) g_WatchMs = h; }
    { DECLARE_CONST_UNICODE_STRING(nwb, L"WatchBusy"); ULONG h; if (NT_SUCCESS(WdfRegistryQueryULong(key, &nwb, &h))) g_WatchBusy = h; }
    g_Key = WdfRegistryWdmGetHandle(key);
    if (early) {
        g_FirstStart = FirstStartThisBoot(g_Key);
        Crumb(0x01);
        if (g_FirstStart && mode >= 2) {
            if (MapAll()) { PcieController(); PcieLink(); g_Early = (g_St.Step == 7); if (g_Early && !g_BootStage) StartSampler(); if (g_Early && g_BootStage) StartWatch(); }
            else g_St.ClockErrors = 0xFFFFFFFF;
        }
        if (g_BootStage) {
            DECLARE_CONST_UNICODE_STRING(nbs, L"BootStep"); DECLARE_CONST_UNICODE_STRING(nbp, L"BootPerstMs");
            ULONG ms = (ULONG)(g_PerstTime / 10000);
            WdfRegistryAssignULong(key, &nbs, g_St.Step); WdfRegistryAssignULong(key, &nbp, g_Early ? ms : 0);
        }
        Crumb(0x0F);
    } else {
        BOOLEAN first = FALSE;
        if (!g_Early) first = FirstStartThisBoot(g_Key);     /* demand start (installed live): behave as before */
        if (!g_Early && !first && !g_PerstTime) {          /* f3pcieb linked this boot: take its PERST# time */
            DECLARE_CONST_UNICODE_STRING(nbp, L"BootPerstMs"); ULONG ms;
            if (NT_SUCCESS(WdfRegistryQueryULong(key, &nbp, &ms)) && ms) g_PerstTime = (ULONGLONG)ms * 10000;
        }
        Crumb(first ? 0x11 : 0x91);
        g_St.PrepAgeMs = AgeMs(); g_St.Early = g_Early;
        if (MapAll()) {
            if (mode >= 2 && !g_Early) {
                RtlZeroMemory(&g_St, sizeof(g_St));
                g_FirstStart = first; PcieController(); PcieLink();
                if (g_St.Step == 7) StartSampler();
            }
            /* v17: card settle wait BEFORE the SMMU stream mapping. v15/v16 mapped first and then waited: when QPPX
               starts ~0.5 s after link-up the card then fails (Code 10) even after 15 s; it worked only when the
               mapping came ~10 s after link-up. */
            Crumb(0x14);
            WaitSampler(g_Key);
            if (mode == 1 || mode == 2) { Crumb(0x12); SmmuMapPcie(); Crumb(0x13); }
            g_St.PerstBootMs = (ULONG)(g_PerstTime / 10000); g_St.PrepBootMs = (ULONG)(KeQueryInterruptTime() / 10000);
        } else g_St.ClockErrors = 0xFFFFFFFF;
        g_St.ReadyMs = AgeMs();
        Crumb(0xFF);
    }
    g_Key = NULL;
    WdfRegistryClose(key);
    SaveStatus(drv);
}

/* ---- hibernation: upper filter on the PCI root bus ---- */
typedef struct { PIO_WORKITEM Work; PIRP Irp; } FLT_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FLT_CTX, FltCtx)
static ULONG g_SmrSave[128], g_SmrN;      /* valid stream table entries when hibernation started, without ours */
static LONG g_PowerLost;
static ULONG g_ResCount;

static BOOLEAN IsPcieSid(ULONG smr) { return (smr & 0x7FFF) == 0x1C00 || (smr & 0x7FFF) == 0x1C01; }

static VOID SmmuSave(VOID)
{
    volatile UCHAR *b = Map(SMMU_PA, 0x1000); ULONG i;
    if (!b) return;
    g_SmrN = RD(b, 0x20) & 0xFF;
    if (g_SmrN > RTL_NUMBER_OF(g_SmrSave)) g_SmrN = 0;
    for (i = 0; i < g_SmrN; i++) { ULONG v = RD(b, 0x800 + 4 * i); g_SmrSave[i] = ((v & 0x80000000u) && !IsPcieSid(v)) ? v : 0; }
    MmUnmapIoSpace((PVOID)b, 0x1000);
}

/* qcsmmu writes its whole table back after hibernation, without our two entries: wait for the last one, then map again.
   Returns the waiting time in ms, bit 31 = it never became complete. */
static ULONG SmmuWait(VOID)
{
    volatile UCHAR *b = Map(SMMU_PA, 0x1000); ULONG i, ms;
    if (!b) return 0xFFFFFFFF;
    for (ms = 0; ms < 5000; ms += 10) {
        for (i = 0; i < g_SmrN; i++) if (g_SmrSave[i] && RD(b, 0x800 + 4 * i) != g_SmrSave[i]) break;
        if (i == g_SmrN) break;
        SleepMs(10);
    }
    MmUnmapIoSpace((PVOID)b, 0x1000);
    return ms < 5000 ? ms : (ms | 0x80000000u);
}

static VOID PcieResume(WDFDRIVER drv)
{
    WDFKEY key; ULONGLONG t0 = KeQueryInterruptTime(); ULONG wait = 0, step; BOOLEAN kept;
    DECLARE_CONST_UNICODE_STRING(n0, L"ResumeCount"); DECLARE_CONST_UNICODE_STRING(n1, L"ResumeStep"); DECLARE_CONST_UNICODE_STRING(n2, L"ResumeMs");
    DECLARE_CONST_UNICODE_STRING(n3, L"ResumeSmmuWait"); DECLARE_CONST_UNICODE_STRING(n4, L"ResumeLink"); DECLARE_CONST_UNICODE_STRING(n5, L"ResumeErrors");
    if (!g_Mode || !MapAll()) return;
    RtlZeroMemory(&g_St, sizeof(g_St));
    g_FirstStart = FALSE; g_Resume = TRUE;
    PcieController();                                    /* returns at once when the link survived (hibernation was cancelled) */
    kept = g_St.Step == 8;
    if (!kept) PcieLink();
    g_Resume = FALSE; step = g_St.Step;
    wait = SmmuWait();
    SleepMs(20);
    SmmuMapPcie();
    g_ResCount++;
    if (!NT_SUCCESS(OpenParams(drv, KEY_WRITE, &key))) return;
    WdfRegistryAssignULong(key, &n0, g_ResCount); WdfRegistryAssignULong(key, &n1, step);
    WdfRegistryAssignULong(key, &n2, (ULONG)((KeQueryInterruptTime() - t0) / 10000)); WdfRegistryAssignULong(key, &n3, wait);
    WdfRegistryAssignULong(key, &n4, g_St.LinkStatus); WdfRegistryAssignULong(key, &n5, g_St.ClockErrors);
    WdfRegistryClose(key);
    SaveStatus(drv);
}

static IO_WORKITEM_ROUTINE FltResumeWork;
static VOID FltResumeWork(PDEVICE_OBJECT dobj, PVOID ctx)
{
    WDFDEVICE dev = (WDFDEVICE)ctx; PIRP irp = FltCtx(dev)->Irp;
    UNREFERENCED_PARAMETER(dobj);
    PcieResume(WdfDeviceGetDriver(dev));
    IoSkipCurrentIrpStackLocation(irp);
    (VOID)WdfDeviceWdmDispatchPreprocessedIrp(dev, irp);
}

static EVT_WDFDEVICE_WDM_IRP_PREPROCESS FltPower;
static NTSTATUS FltPower(WDFDEVICE dev, PIRP irp)
{
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(irp);
    if (sl->Parameters.Power.Type == SystemPowerState) {
        if (sl->Parameters.Power.State.SystemState == PowerSystemHibernate) { SmmuSave(); InterlockedExchange(&g_PowerLost, 1); }
        else if (sl->Parameters.Power.State.SystemState == PowerSystemWorking && InterlockedExchange(&g_PowerLost, 0)) {
            /* not on this thread: the same one may have to wake the SMMU next */
            IoMarkIrpPending(irp);
            FltCtx(dev)->Irp = irp;
            IoQueueWorkItem(FltCtx(dev)->Work, FltResumeWork, DelayedWorkQueue, dev);
            return STATUS_PENDING;
        }
    }
    IoSkipCurrentIrpStackLocation(irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(dev, irp);
}

static EVT_WDF_OBJECT_CONTEXT_CLEANUP FltCleanup;
static VOID FltCleanup(WDFOBJECT o) { if (FltCtx(o)->Work) { IoFreeWorkItem(FltCtx(o)->Work); FltCtx(o)->Work = NULL; } }

static NTSTATUS FltAdd(PWDFDEVICE_INIT init)
{
    WDF_OBJECT_ATTRIBUTES at; WDFDEVICE dev; UCHAR minor = IRP_MN_SET_POWER; NTSTATUS st;
    WdfFdoInitSetFilter(init);
    st = WdfDeviceInitAssignWdmIrpPreprocessCallback(init, FltPower, IRP_MJ_POWER, &minor, 1);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&at, FLT_CTX); at.EvtCleanupCallback = FltCleanup;
    st = WdfDeviceCreate(&init, &at, &dev);
    if (!NT_SUCCESS(st)) return st;
    FltCtx(dev)->Work = IoAllocateWorkItem(WdfDeviceWdmGetDeviceObject(dev));
    return FltCtx(dev)->Work ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

EVT_WDF_DEVICE_PREPARE_HARDWARE F3PciePrepare;
NTSTATUS F3PciePrepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST xlat)
{
    UNREFERENCED_PARAMETER(raw); UNREFERENCED_PARAMETER(xlat);
    Phase(WdfDeviceGetDriver(dev), FALSE);
    return STATUS_SUCCESS;                                   /* never fail: PCI0 just finds an empty bus */
}

EVT_WDF_DRIVER_DEVICE_ADD F3PcieAdd;
NTSTATUS F3PcieAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp; WDFDEVICE dev; static WCHAR id[256]; ULONG len = 0;
    UNREFERENCED_PARAMETER(drv);
    if (NT_SUCCESS(WdfFdoInitQueryProperty(init, DevicePropertyHardwareID, sizeof(id) - 2 * sizeof(WCHAR), id, &len))) {
        PCWSTR p;                                            /* a list of strings: "ACPI\VEN_PNP&DEV_0A08", "ACPI\PNP0A08", ... */
        for (p = id; *p; p += wcslen(p) + 1) if (wcsstr(p, L"PNP0A08")) return FltAdd(init);
    }
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = F3PciePrepare;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    return WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &dev);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG cfg; WDFDRIVER d; NTSTATUS st;
    WDF_DRIVER_CONFIG_INIT(&cfg, F3PcieAdd);
    if (reg && reg->Length >= 8 * sizeof(WCHAR) &&
        _wcsnicmp(reg->Buffer + reg->Length / sizeof(WCHAR) - 8, L"\\f3pcieb", 8) == 0) {
        g_BootStage = TRUE;
        cfg.DriverInitFlags |= WdfDriverInitNonPnpDriver;
        cfg.EvtDriverDeviceAdd = NULL;
    }
    st = WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, &d);
    if (NT_SUCCESS(st)) Phase(d, TRUE);                      /* early link (boot start) */
    return st;
}
