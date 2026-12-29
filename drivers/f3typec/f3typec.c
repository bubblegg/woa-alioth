/* f3typec: USB Type-C connector manager (UcmCx client) for the Poco F3 (SM8250 + PM8150B), ACPI\QCOM2575 (UCP0).
 *
 * Replaces Qualcomm's qcusbctcpm (an SM8150 UcmTcpciCx client that needs the closed Qualcomm PEP's PoFx P-state
 * protocol; code 10 with the open-source QualcommPEP). This driver reads the PM8150B Type-C block (v6 = 1.0.0.14:
 * through the SPMI bus owner qcspmi and its lock, common\f3spmi.h) and reports attach/detach to UcmCx, which tells
 * URS0 to load the host stack (partner UFP: OTG devices) or the function stack (partner DFP: a PC).
 * Connector 0 = UCP0.CON0 (_ADR 0), whose _PLD matches URS0.USB0.RHUB.PRT1.
 *
 * PM8150B (SID 2), smb5 register names: TYPEC 0x1500: SNK_STATUS 0x06 (Rp: bit1 3.0A, bit2 1.5A, bit3 default),
 * SRC_STATUS 0x08, MISC_STATUS 0x0B (bit0 CC_ATTACHED, bit1 CC orientation, bit6 SNK_SRC_MODE = we are source),
 * MODE_CFG 0x44 (bits 2:0 = 0: dual role). DCDC 0x1100: OTG_CFG 0x53 bit1 OTG_EN_SRC_CFG (Type-C hardware sources VBUS).
 * Registry (Services\f3typec\Parameters): Diag (REG_BINARY, layout at diag_*), PollMs (default 300).
 */
#include <ntddk.h>
#include <wdf.h>
#include <ucm/1.0/UcmCx.h>
#include "../common/f3spmi.h"

/* arbiter tables, read only: which channel serves a peripheral and which EE owns it (diagnostics, write check) */
#define SPMI_CORE 0x0C440000ull
#define SPMI_CNFG 0x0C40A000ull

typedef struct spmi_chan {
    PF3SPMI bus;    /* NULL: no such peripheral */
    ULONG base;     /* ppid << 8 */
    BOOLEAN rw;     /* we own it: writes allowed */
    ULONG apid;
    ULONG owner;
} spmi_chan_t;

enum { diag_state, diag_apid_typec, diag_apid_dcdc, diag_polls, diag_misc, diag_snk, diag_src, diag_mode_cfg,
       diag_otg_cfg, diag_attaches, diag_detaches, diag_last_partner, diag_last_attach_status, diag_last_detach_status,
       diag_connector_status, diag_qs_hs_before, diag_qs_hs_after, diag_qs_ss_after,
       diag_qs_skipped, diag_apsd_status, diag_apsd_result, diag_icl_ma, diag_icl_opt0,
       diag_hist_idx, diag_hist0, diag_hist1, diag_hist2, diag_hist3,
       diag_otg_status, diag_apid_pdphy, diag_pd_rx, diag_pd_tx, diag_pd_txfail, diag_pd_hardreset,
       diag_pd_state, diag_pd_contract_ma, diag_pd_drswap, diag_spmi_connect, diag_count };
/* otg_status: last CMD_OTG write status | 0x100 if on */
/* hist entry per sink attach: byte0 = ICL mA/50, byte1 = Rp (UCM_TYPEC_CURRENT), byte2 = APSD status, byte3 = APSD result */

/* v3: (1) QSCRATCH sits in the USB30_PRIM power domain. With a wall charger nothing enumerates, the function stack
 * idles the controller to D3 (GDSC and master clock off), and the old detach path wrote QSCRATCH unclocked -> bus
 * hang, SoC freeze with no dump. Every QSCRATCH access is now gated on GCC USB30_PRIM_GDSCR (0x0010F004) PWR_ON bit31
 * and USB30_PRIM_MASTER_CBCR (0x0010F010) CLK_OFF bit31 == 0.
 * (2) Input current limit, as Linux smb5 smblib_get_charge_current/smblib_set_icl_current: UEFI leaves USBIN in
 * USB51 mode (USBIN_ICL_OPTIONS 0x1366 bit2 USBIN_MODE_CHG = 0, 500/900 mA) for every charger. On a sink attach,
 * after APSD (0x1307 bit0 done, 0x1308 result) pick Rp 3.0A -> 3000, Rp 1.5A / CDP / DCP / OCP / float / QC -> 1500,
 * SDP with default Rp -> leave the USB default; program USBIN_CURRENT_LIMIT_CFG 0x1370 (50 mA steps) and set HC
 * mode. USBIN_LOAD_CFG 0x1365 bit4 ICL_OVERRIDE_AFTER_APSD is already set by UEFI; AICL (0x1380 bit2) stays on, so
 * a weak source is still protected. Detach restores the USB default. HVDCP stays off (5 V only, no PD). */
#define GCC_USB_PAGE 0x0010F000ull
#define GCC_USB30_PRIM_GDSCR 0x004
#define GCC_USB30_PRIM_MASTER_CBCR 0x010
#define USBIN_APSD_STATUS 0x07
#define USBIN_APSD_RESULT 0x08
#define USBIN_ICL_OPTIONS 0x66
#define USBIN_MODE_CHG_BIT 0x04
#define USBIN_CURRENT_LIMIT_CFG 0x70
#define ICL_USB_DEFAULT_CFG 0x0A /* 500 mA */
/* v3c: OTG VBUS in software, as Linux smb5 (vbus regulator -> DCDC CMD_OTG 0x1140 bit0 OTG_EN). The autonomous path
 * (DCDC_OTG_CFG 0x1153 bit1 OTG_EN_SRC_CFG, set at start by v1-v3 and by the PEP) is cleared again on every cable
 * detach (seen 2026-12-13: 0x22 -> 0x20), so OTG devices got no power. Now: sink attached (we are source) -> OTG_EN
 * on before the UCM attach; detach -> off. */
#define DCDC_CMD_OTG 0x40

/* v2: device role needs the DWC3 Qualcomm glue told that VBUS is valid (VBUS is not wired to the core; Linux
 * dwc3-qcom vbus_override_enable). SM8250 USB1 QSCRATCH 0x0A6F8800: HS_PHY_CTRL +0x10 UTMI_OTG_VBUS_VALID bit20 |
 * SW_SESSVLD_SEL bit28; SS_PHY_CTRL +0x30 LANE0_PWR_PRESENT bit24. Set while a host (partner DFP) is attached. */
#define QSCRATCH_BASE 0x0A6F8800ull
#define QS_HS_PHY_CTRL 0x10
#define QS_SS_PHY_CTRL 0x30
#define QS_HS_VBUS_BITS ((1u << 20) | (1u << 28))
#define QS_SS_PWR_PRESENT (1u << 24)

/* v5: USB Power Delivery, sink side, on the PM8150B PD PHY (PPID 0x217; register use as Linux qcom_pmic_typec_pdphy).
 * Why: a USB-C hub with charge pass-through is a power source, so plain Type-C makes it the DFP and us a device; a
 * PD hub then asks for DR_Swap to become UFP. Without PD the phone could never be host while being charged.
 * Policy (sink only): answer Source_Capabilities with a 5 V Request (PDO 1, up to 3 A), ACCEPT DR_Swap (partner-
 * initiated only: we never start one, so a PC host keeps us as its device), reject PR_Swap / VCONN_Swap /
 * Get_Source_Cap, answer Get_Sink_Cap, NAK structured VDM requests, Accept Soft_Reset, recover from Hard Reset.
 * PD 2.0 headers (a PD 3.0 source falls back to the lower revision). GoodCRC and retries are done by the PHY.
 * Timing: replies are due within tSenderResponse (24-30 ms), so while a PD partner is attached the thread runs from a
 * 2 ms high-resolution timer; otherwise it keeps the slow Type-C poll (nothing extra on battery).
 * RX is enabled only after the attach handling, because the PHY acks (GoodCRC) on its own and a late Request would
 * make the source hard-reset. Registry Parameters: Pd (default 1), PdLog (REG_BINARY ring, see pd_log). */
#define PDPHY_INT_RT_STS 0x10
#define PDPHY_INT_SET_TYPE 0x11 /* 1 = edge */
#define PDPHY_INT_POL_HIGH 0x12 /* 1 = rising edge */
#define PDPHY_INT_POL_LOW 0x13
#define PDPHY_INT_LATCHED_CLR 0x14
#define PDPHY_INT_EN_SET 0x15
#define PDPHY_INT_LATCHED_STS 0x18
#define PDPHY_MSG_CONFIG 0x40
#define PDPHY_TX_SIZE 0x42
#define PDPHY_TX_CONTROL 0x44
#define PDPHY_EN_CONTROL 0x46
#define PDPHY_RX_SIZE 0x48
#define PDPHY_RX_STATUS 0x4A
#define PDPHY_RX_ACK 0x4B
#define PDPHY_FRAME_FILTER 0x4C
#define PDPHY_TX_HDR 0x60
#define PDPHY_TX_DATA 0x62
#define PDPHY_RX_BUF 0x80
#define PDI_SIG_TX 0x01
#define PDI_SIG_RX 0x02 /* hard reset received */
#define PDI_MSG_TX 0x04
#define PDI_MSG_RX 0x08
#define PDI_TX_FAIL 0x10
#define PDI_TX_DISC 0x20
#define PDI_RX_DISC 0x40
/* PD message types */
#define PDC_GOODCRC 1
#define PDC_GOTOMIN 2
#define PDC_ACCEPT 3
#define PDC_REJECT 4
#define PDC_PING 5
#define PDC_PS_RDY 6
#define PDC_GET_SRC_CAP 7
#define PDC_GET_SNK_CAP 8
#define PDC_DR_SWAP 9
#define PDC_PR_SWAP 10
#define PDC_VCONN_SWAP 11
#define PDC_WAIT 12
#define PDC_SOFT_RESET 13
#define PDD_SRC_CAP 1
#define PDD_REQUEST 2
#define PDD_SNK_CAP 4
#define PDD_VDM 15
enum { pd_off, pd_wait_caps, pd_wait_accept, pd_wait_psrdy, pd_ready, pd_idle,
       pd_src_caps, pd_src_wait_req, pd_src_ready, pd_swap_wait_psrdy };
/* v5f PR_Swap source -> sink (partner-initiated, PD 2.0 6.3.9 / Linux tcpm PR_SWAP_SRC_SNK_*): a dual-role hub we
 * power asks for the swap once a charger is plugged into it. Accept, wait tSrcTransition, VBUS off and wait for
 * vSafe0V (TYPEC SM_STATUS bit6), Type-C sink-only (Rd), PS_RDY as sink, wait for the new source's PS_RDY
 * (tPSSourceOn), then the normal sink negotiation. The data role does not change: we stay the USB host, and the
 * Type-C poll treats the source -> (unattached) -> sink transition as part of the swap, not as detach + attach. */
#define TYPEC_SM_STATUS 0x0A
#define TYPEC_SM_VSAFE0V 0x40
#define TYPEC_MODE_CFG 0x44
#define TYPEC_MODE_ROLE_MASK 0x07
#define TYPEC_MODE_SNK_ONLY 0x02
#define DCDC_OTG_CFG 0x53
#define DCDC_OTG_EN_SRC_CFG 0x02
enum { ev_rx = 1, ev_tx, ev_state, ev_hardreset, ev_pdo, ev_role, ev_err, ev_enable, ev_int, ev_phy, ev_typec,
       ev_prswap };
/* v5d source side: when we power a sink, offer one PDO (fixed 5 V 1.5 A = the Rp we present; DRP + USB comm +
 * dual-role data), accept a Request for it, PS_RDY. PR_Swap is still rejected but logged, to see how a powered hub
 * asks for it before the CC role switch is implemented. */
#define SRC_PDO ((1u << 29) | (1u << 26) | (1u << 25) | (100u << 10) | 150u)
#define PD_LOG_N 96

typedef struct dev_ctx {
    UCMCONNECTOR connector;
    volatile UCHAR* core;
    volatile UCHAR* cnfg;
    F3SPMI spmi;
    spmi_chan_t typec, dcdc, usbin, pdphy;
    /* PD */
    ULONG pd_enabled;   /* registry Pd */
    ULONG try_snk;      /* registry TrySnk */
    ULONG pd_state;
    ULONG pd_txid;      /* MessageID counter for SOP */
    LONG pd_rxid;       /* last received MessageID, -1 none */
    ULONG pd_dfp;       /* current data role after swaps: 1 = we are DFP (host) */
    ULONG pd_src;       /* 1 = we are the power source in this PD session */
    ULONG pr_swap;      /* 0 none, 1 source -> sink swap in progress, 2 swapped (sink, still host) */
    LONGLONG pr_swap_deadline; /* Type-C changes until then belong to the swap */
    ULONG pd_caps_tries;
    ULONG pd_caps[7], pd_ncaps, pd_rdo, pd_ma;
    LONGLONG pd_deadline; /* interrupt time (100 ns) for the current wait state, 0 none */
    LONGLONG pd_t0;
    ULONG pd_wait_retry;
    PEX_TIMER tick_timer;
    KEVENT tick;
    BOOLEAN fast;
    BOOLEAN ucm_attached;   /* UcmConnectorTypeCAttach done for the current sink attach */
    BOOLEAN pd_notify_pending; /* contract made before the UCM attach: notify after it */
    BOOLEAN in_service;     /* pd_service re-entrancy guard (handlers may wait) */
    ULONG pd_last_lat;
    BOOLEAN log_dirty;
    LONGLONG log_saved;
    ULONG pd_log_idx;
    ULONG pd_log[PD_LOG_N * 3];
    volatile UCHAR* gcc_usb; /* GCC page with the USB30_PRIM GDSC and master clock */
    ULONG icl_opt0;          /* USBIN_ICL_OPTIONS as UEFI left it, HC bit cleared */
    volatile LONG asleep, resumed;  /* v15: system sleep */
    volatile UCHAR* qs_page; /* QSCRATCH, mapped page-aligned */
    volatile UCHAR* qs;
    PKTHREAD thread;
    KEVENT stop;
    ULONG poll_ms;
    ULONG diag[diag_count];
} dev_ctx_t;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(dev_ctx_t, get_ctx)

static BOOLEAN pd_sleep(dev_ctx_t* x, ULONG ms);

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD evt_device_add;
EVT_WDF_DEVICE_PREPARE_HARDWARE evt_prepare_hardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE evt_release_hardware;
EVT_UCM_CONNECTOR_SET_DATA_ROLE evt_set_data_role;
EVT_UCM_CONNECTOR_SET_POWER_ROLE evt_set_power_role;

static volatile UCHAR* io_map(ULONGLONG pa, SIZE_T bytes)
{
    PHYSICAL_ADDRESS p;
    p.QuadPart = (LONGLONG)pa;
    return (volatile UCHAR*)MmMapIoSpaceEx(p, bytes, PAGE_READWRITE | PAGE_NOCACHE);
}

/* byte, or 0x100 | qcspmi error code. f3spmi.h repeats dropped and failed commands (they were not executed; seen ~1 in a
 * few thousand at the 2 ms PD poll). */
static ULONG spmi_read(spmi_chan_t* c, ULONG reg)
{
    UCHAR v = 0;
    ULONG r = c->bus ? F3SpmiRead(c->bus, c->base | (reg & 0xFF), &v, 1) : F3SPMI_NO_CHANNEL;
    return r ? 0x100 | r : v;
}

/* 1 = done (as the arbiter's DONE status before v6), or 0x100 | qcspmi error code */
static ULONG spmi_write(spmi_chan_t* c, ULONG reg, ULONG val)
{
    ULONG r = c->rw ? F3SpmiWrite1(c->bus, c->base | (reg & 0xFF), (UCHAR)val) : F3SPMI_DENIED;
    return r ? 0x100 | r : 1;
}

static void spmi_open(dev_ctx_t* x, ULONG ppid, spmi_chan_t* c)
{
    ULONG n, v;
    RtlZeroMemory(c, sizeof(*c));
    c->apid = 0xFFFF;
    for (n = 0; n < 512; ++n) {
        v = READ_REGISTER_ULONG((volatile ULONG*)(x->core + 0x900 + 4 * n));
        if (v && ((v >> 8) & 0xFFF) == ppid) { /* v5 apid map: ppid in bits 19:8 */
            c->apid = n;
            break;
        }
    }
    if (c->apid == 0xFFFF)
        return;
    c->owner = READ_REGISTER_ULONG((volatile ULONG*)(x->cnfg + 0x700 + 4 * c->apid)) & 7;
    c->bus = &x->spmi;
    c->base = ppid << 8;
    c->rw = c->owner == 0;
}

static void save_diag(dev_ctx_t* x)
{
    UNICODE_STRING us, name;
    OBJECT_ATTRIBUTES oa;
    HANDLE h = NULL;
    RtlInitUnicodeString(&us, L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\f3typec\\Parameters");
    RtlInitUnicodeString(&name, L"Diag");
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&h, KEY_SET_VALUE, &oa))) {
        (void)ZwSetValueKey(h, &name, 0, REG_BINARY, x->diag, sizeof(x->diag));
        ZwClose(h);
    }
}

static ULONG query_param(WDFDRIVER drv, PCWSTR name, ULONG def)
{
    WDFKEY key;
    UNICODE_STRING us;
    ULONG v = def;
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(drv, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        RtlInitUnicodeString(&us, name);
        if (!NT_SUCCESS(WdfRegistryQueryULong(key, &us, &v)))
            v = def;
        WdfRegistryClose(key);
    }
    return v;
}

static BOOLEAN usb_powered(dev_ctx_t* x)
{
    ULONG gdsc, cbcr;
    if (!x->gcc_usb)
        return FALSE;
    gdsc = READ_REGISTER_ULONG((volatile ULONG*)(x->gcc_usb + GCC_USB30_PRIM_GDSCR));
    cbcr = READ_REGISTER_ULONG((volatile ULONG*)(x->gcc_usb + GCC_USB30_PRIM_MASTER_CBCR));
    return (gdsc & 0x80000000u) && !(cbcr & 0x80000000u);
}

/* sink attach: input current limit from APSD + Rp (see v3 note); returns the limit set in mA, 0 = USB default kept */
static ULONG set_input_limit(dev_ctx_t* x, UCM_TYPEC_CURRENT rp)
{
    ULONG i, s = 0x1FF, r = 0x1FF, ma = 0;
    if (!x->usbin.rw)
        return 0;
    for (i = 0; i < 50; ++i) { /* APSD takes ~0.5-1.5 s after VBUS, longer on proprietary chargers */
        s = spmi_read(&x->usbin, USBIN_APSD_STATUS);
        if (s < 0x100 && (s & 1))
            break;
        if (pd_sleep(x, 100)) /* PD keeps being answered meanwhile */
            return 0;
    }
    if (s < 0x100 && (s & 1))
        r = spmi_read(&x->usbin, USBIN_APSD_RESULT);
    x->diag[diag_apsd_status] = s;
    x->diag[diag_apsd_result] = r;
    if (rp == UcmTypeCCurrent3000mA)
        ma = 3000;
    else if (rp == UcmTypeCCurrent1500mA)
        ma = 1500;
    else if (r < 0x100 && (r & 0x7E)) /* OCP, CDP, DCP, float, QC2, QC3 (HVDCP off: 5 V) */
        ma = 1500;
    if (ma) {
        (void)spmi_write(&x->usbin, USBIN_CURRENT_LIMIT_CFG, ma / 50);
        (void)spmi_write(&x->usbin, USBIN_ICL_OPTIONS, x->icl_opt0 | USBIN_MODE_CHG_BIT);
    }
    x->diag[diag_icl_ma] = ma;
    x->diag[diag_hist0 + (x->diag[diag_hist_idx]++ & 3)] =
        (ma / 50) | (((ULONG)rp & 0xFF) << 8) | ((s & 0xFF) << 16) | ((r & 0xFF) << 24);
    return ma;
}

static void restore_input_limit(dev_ctx_t* x)
{
    if (!x->usbin.rw)
        return;
    (void)spmi_write(&x->usbin, USBIN_ICL_OPTIONS, x->icl_opt0);
    (void)spmi_write(&x->usbin, USBIN_CURRENT_LIMIT_CFG, ICL_USB_DEFAULT_CFG);
    x->diag[diag_icl_ma] = 0;
}

static void otg_vbus(dev_ctx_t* x, BOOLEAN on)
{
    if (x->dcdc.rw)
        x->diag[diag_otg_status] = spmi_write(&x->dcdc, DCDC_CMD_OTG, on ? 1u : 0u) | (on ? 0x100u : 0u);
}

/* Type-C power role command, MODE_CFG bits 2:0 (0 = dual role); Try.SNK (bit 4) is kept */
static void set_typec_role(dev_ctx_t* x, ULONG role_bits)
{
    ULONG v = spmi_read(&x->typec, TYPEC_MODE_CFG);
    if (v < 0x100 && (v & TYPEC_MODE_ROLE_MASK) != role_bits)
        (void)spmi_write(&x->typec, TYPEC_MODE_CFG, (v & ~TYPEC_MODE_ROLE_MASK) | role_bits);
}

static void vbus_override(dev_ctx_t* x, BOOLEAN on)
{
    ULONG hs, ss;
    if (!x->qs)
        return;
    if (!usb_powered(x)) { /* controller in D3: QSCRATCH is unclocked, touching it hangs the bus */
        x->diag[diag_qs_skipped]++;
        return;
    }
    hs = READ_REGISTER_ULONG((volatile ULONG*)(x->qs + QS_HS_PHY_CTRL));
    ss = READ_REGISTER_ULONG((volatile ULONG*)(x->qs + QS_SS_PHY_CTRL));
    x->diag[diag_qs_hs_before] = hs;
    hs = on ? (hs | QS_HS_VBUS_BITS) : (hs & ~QS_HS_VBUS_BITS);
    ss = on ? (ss | QS_SS_PWR_PRESENT) : (ss & ~QS_SS_PWR_PRESENT);
    WRITE_REGISTER_ULONG((volatile ULONG*)(x->qs + QS_SS_PHY_CTRL), ss);
    WRITE_REGISTER_ULONG((volatile ULONG*)(x->qs + QS_HS_PHY_CTRL), hs);
    x->diag[diag_qs_hs_after] = READ_REGISTER_ULONG((volatile ULONG*)(x->qs + QS_HS_PHY_CTRL));
    x->diag[diag_qs_ss_after] = READ_REGISTER_ULONG((volatile ULONG*)(x->qs + QS_SS_PHY_CTRL));
}

/* 0 = detached, 1 = partner UFP (we host), 2 = partner DFP (we device) */
static ULONG read_typec(dev_ctx_t* x, UCM_TYPEC_CURRENT* cur)
{
    ULONG misc = spmi_read(&x->typec, 0x0B), snk;
    x->diag[diag_misc] = misc;
    *cur = UcmTypeCCurrentDefaultUsb;
    if (misc >= 0x100 || !(misc & 0x01))
        return 0;
    if (misc & 0x40) {
        x->diag[diag_src] = spmi_read(&x->typec, 0x08);
        return 1;
    }
    snk = spmi_read(&x->typec, 0x06);
    x->diag[diag_snk] = snk;
    if (snk < 0x100) {
        if (snk & 0x02)
            *cur = UcmTypeCCurrent3000mA;
        else if (snk & 0x04)
            *cur = UcmTypeCCurrent1500mA;
    }
    return 2;
}

/* ---------------- USB PD (v5) ---------------- */

static LONGLONG now_100ns(void)
{
    return (LONGLONG)KeQueryInterruptTime();
}

/* log entry: t (ms since PD enable), (event << 24) | aux (24 bits), value */
static void pd_log(dev_ctx_t* x, ULONG ev, ULONG aux, ULONG val)
{
    ULONG i = (x->pd_log_idx++ % PD_LOG_N) * 3;
    x->pd_log[i] = (ULONG)((now_100ns() - x->pd_t0) / 10000);
    x->pd_log[i + 1] = (ev << 24) | (aux & 0xFFFFFF);
    x->pd_log[i + 2] = val;
    x->log_dirty = TRUE;
}

static void save_pd_log(dev_ctx_t* x)
{
    UNICODE_STRING us, name, iname;
    OBJECT_ATTRIBUTES oa;
    HANDLE h = NULL;
    ULONG idx = x->pd_log_idx;
    RtlInitUnicodeString(&us, L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\f3typec\\Parameters");
    RtlInitUnicodeString(&name, L"PdLog");
    RtlInitUnicodeString(&iname, L"PdLogIdx");
    InitializeObjectAttributes(&oa, &us, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&h, KEY_SET_VALUE, &oa))) {
        (void)ZwSetValueKey(h, &name, 0, REG_BINARY, x->pd_log, sizeof(x->pd_log));
        (void)ZwSetValueKey(h, &iname, 0, REG_DWORD, &idx, sizeof(idx));
        ZwClose(h);
    }
    x->log_dirty = FALSE;
    x->log_saved = now_100ns();
}

static void pd_set_state(dev_ctx_t* x, ULONG s, ULONG timeout_ms)
{
    x->pd_state = s;
    x->diag[diag_pd_state] = s;
    x->pd_deadline = timeout_ms ? now_100ns() + 10000LL * timeout_ms : 0;
    pd_log(x, ev_state, s, timeout_ms);
}

/* v5h: a status register the PHY only sets (latched interrupt status, RX_ACK) read until two consecutive reads agree.
 * Rare SPMI reads return garbage with a DONE status (0xDF on 2026-12-15, right after the swap's role change: bit 7
 * and sig-tx set, which never happen here), and a bogus sig-rx bit was taken for a hard reset that dropped the host
 * role. Bit 7 (fast role swap) is not enabled, so a value with it set is garbage too. 0x1FF = no stable value. */
static ULONG pd_read_stable(dev_ctx_t* x, ULONG off)
{
    ULONG a = spmi_read(&x->pdphy, off), b, i;
    for (i = 0; i < 4; ++i) {
        b = spmi_read(&x->pdphy, off);
        if (a == b && a < 0x100 && !(a & 0x80))
            return a;
        a = b;
    }
    pd_log(x, ev_err, 0x400 | off, b);
    return 0x1FF;
}

static void pd_clear_ints(dev_ctx_t* x, ULONG bits)
{
    (void)spmi_write(&x->pdphy, PDPHY_INT_LATCHED_CLR, bits);
}

static void pd_msg_config(dev_ctx_t* x)
{
    /* spec rev 2.0 (1), power role bit2 = source, data role bit3 = DFP */
    (void)spmi_write(&x->pdphy, PDPHY_MSG_CONFIG, 0x01 | (x->pd_src ? 0x04u : 0u) | (x->pd_dfp ? 0x08u : 0u));
}

static void pd_phy_off(dev_ctx_t* x)
{
    if (!x->pdphy.rw)
        return;
    (void)spmi_write(&x->pdphy, PDPHY_TX_CONTROL, 0);
    (void)spmi_write(&x->pdphy, PDPHY_FRAME_FILTER, 0);
    (void)spmi_write(&x->pdphy, PDPHY_EN_CONTROL, 0);
}

static void pd_phy_on(dev_ctx_t* x)
{
    pd_msg_config(x);
    (void)spmi_write(&x->pdphy, PDPHY_EN_CONTROL, 0);
    (void)spmi_write(&x->pdphy, PDPHY_EN_CONTROL, 1);
    (void)spmi_write(&x->pdphy, PDPHY_FRAME_FILTER, 0x21); /* SOP + hard reset */
    pd_clear_ints(x, 0x7F);
    (void)spmi_write(&x->pdphy, PDPHY_RX_ACK, 0);            /* RX buffer to the PHY: receive on */
}

/* hdr: type, our roles, rev 2.0, MessageID, object count */
static ULONG pd_header(dev_ctx_t* x, ULONG type, ULONG nobj)
{
    return (type & 0x1F) | (x->pd_dfp ? 0x20u : 0u) | (1u << 6) | (x->pd_src ? 0x100u : 0u) | ((x->pd_txid & 7) << 9) |
           ((nobj & 7) << 12);
}

/* 0 ok, 1 failed (no GoodCRC), 2 discarded (partner message arrived), 3 busy (RX pending), 4 timeout */
static ULONG pd_send(dev_ctx_t* x, ULONG type, const ULONG* obj, ULONG nobj)
{
    ULONG hdr = pd_header(x, type, nobj), i, st = 4, lat;
    LONGLONG end;
    if (!x->pdphy.rw)
        return 4;
    i = pd_read_stable(x, PDPHY_RX_ACK);
    if (i < 0x100 && (i & 1)) { /* a received message still holds the buffer */
        pd_log(x, ev_tx, hdr | (3u << 16), nobj ? obj[0] : 0);
        return 3;
    }
    pd_clear_ints(x, PDI_MSG_TX | PDI_TX_FAIL | PDI_TX_DISC);
    (void)spmi_write(&x->pdphy, PDPHY_TX_CONTROL, 0);
    (void)spmi_read(&x->pdphy, PDPHY_TX_CONTROL);
    (void)spmi_write(&x->pdphy, PDPHY_TX_HDR, hdr & 0xFF);
    (void)spmi_write(&x->pdphy, PDPHY_TX_HDR + 1, hdr >> 8);
    for (i = 0; i < nobj * 4; ++i)
        (void)spmi_write(&x->pdphy, PDPHY_TX_DATA + i, (obj[i / 4] >> (8 * (i % 4))) & 0xFF);
    (void)spmi_write(&x->pdphy, PDPHY_TX_SIZE, 2 + nobj * 4 - 1);
    (void)spmi_write(&x->pdphy, PDPHY_TX_CONTROL, 0);
    (void)spmi_read(&x->pdphy, PDPHY_TX_CONTROL);
    (void)spmi_write(&x->pdphy, PDPHY_TX_CONTROL, (3u << 5) | 0x01); /* SOP, 3 hardware retries, send */
    end = now_100ns() + 10000LL * 30;
    while (now_100ns() < end) {
        lat = pd_read_stable(x, PDPHY_INT_LATCHED_STS);
        if (lat < 0x100) {
            if (lat & PDI_MSG_TX) { st = 0; break; }
            if (lat & PDI_TX_FAIL) { st = 1; break; }
            if (lat & PDI_TX_DISC) { st = 2; break; }
        }
        KeStallExecutionProcessor(50);
    }
    pd_clear_ints(x, PDI_MSG_TX | PDI_TX_FAIL | PDI_TX_DISC);
    if (st == 0) {
        x->pd_txid = (x->pd_txid + 1) & 7;
        x->diag[diag_pd_tx]++;
    } else {
        x->diag[diag_pd_txfail]++;
    }
    pd_log(x, ev_tx, hdr | (st << 16), nobj ? obj[0] : 0);
    return st;
}

static void pd_set_icl(dev_ctx_t* x, ULONG ma)
{
    if (!x->usbin.rw || !ma)
        return;
    if (ma > 3000)
        ma = 3000;
    (void)spmi_write(&x->usbin, USBIN_CURRENT_LIMIT_CFG, ma / 50);
    (void)spmi_write(&x->usbin, USBIN_ICL_OPTIONS, x->icl_opt0 | USBIN_MODE_CHG_BIT);
    x->diag[diag_icl_ma] = ma;
}

/* data role change after an accepted DR_Swap (or back to UFP after a hard reset) */
static void pd_apply_data_role(dev_ctx_t* x, ULONG dfp)
{
    if (x->pd_dfp == dfp)
        return;
    x->pd_dfp = dfp;
    pd_msg_config(x);
    x->diag[diag_pd_drswap]++;
    pd_log(x, ev_role, dfp, 0);
    if (dfp) {
        vbus_override(x, FALSE); /* device-mode VBUS-valid off: the host stack takes the controller */
        UcmConnectorDataDirectionChanged(x->connector, TRUE, UcmDataRoleDfp);
    } else {
        UcmConnectorDataDirectionChanged(x->connector, TRUE, UcmDataRoleUfp);
        (void)pd_sleep(x, 1500); /* function stack up, then VBUS valid */
        vbus_override(x, TRUE);
    }
}

static void pd_request(dev_ctx_t* x)
{
    ULONG pdo = x->pd_caps[0], ma, rdo;
    /* PDO 1 is always fixed vSafe5V */
    ma = (pdo & 0x3FF) * 10;
    if (ma > 3000)
        ma = 3000;
    rdo = (1u << 28) | (1u << 25) | (1u << 24) | ((ma / 10) << 10) | (ma / 10); /* pos 1, USB comm, no suspend */
    x->pd_rdo = rdo;
    x->pd_ma = ma;
    if (pd_send(x, PDD_REQUEST, &rdo, 1) == 0)
        pd_set_state(x, pd_wait_accept, 100);
    else
        pd_set_state(x, pd_wait_caps, 2500); /* the source resends its capabilities */
}

/* UcmCx learns about the contract only after the Type-C attach it belongs to */
static void pd_notify_ucm(dev_ctx_t* x)
{
    UCM_PD_POWER_DATA_OBJECT pdos[7];
    UCM_CONNECTOR_PD_CONN_STATE_CHANGED_PARAMS p;
    ULONG i;
    x->pd_notify_pending = FALSE;
    for (i = 0; i < x->pd_ncaps; ++i)
        UCM_PD_POWER_DATA_OBJECT_INIT_ULONG(&pdos[i], x->pd_caps[i]);
    (void)UcmConnectorPdPartnerSourceCaps(x->connector, pdos, (UCHAR)x->pd_ncaps);
    UCM_CONNECTOR_PD_CONN_STATE_CHANGED_PARAMS_INIT(&p, UcmPdConnStateNegotiationSucceeded);
    p.Rdo.Ul = x->pd_rdo;
    p.ChargingState = x->pd_ma >= 1500 ? UcmChargingStateNominalCharging : UcmChargingStateSlowCharging;
    (void)UcmConnectorPdConnectionStateChanged(x->connector, &p);
}

static void pd_contract(dev_ctx_t* x)
{
    pd_set_state(x, pd_ready, 0);
    x->pd_wait_retry = 0;
    pd_set_icl(x, x->pd_ma);
    x->diag[diag_pd_contract_ma] = x->pd_ma;
    if (x->ucm_attached)
        pd_notify_ucm(x);
    else
        x->pd_notify_pending = TRUE;
}

static void pd_reset_protocol(dev_ctx_t* x)
{
    x->pd_txid = 0;
    x->pd_rxid = -1;
}

static ULONG pd_sink_cap(void)
{
    /* fixed 5 V 3 A, dual-role power (bit29), USB communications capable (bit26), dual-role data (bit25) */
    return (1u << 29) | (1u << 26) | (1u << 25) | (100u << 10) | 300u;
}

/* partner asked for PR_Swap while we source it: become the sink, stay the host (see TYPEC_SM_STATUS above) */
static void pd_pr_swap_to_sink(dev_ctx_t* x)
{
    LARGE_INTEGER t;
    LONGLONG t0, end;
    ULONG sm = 0x100, ms, r;
    if (x->pd_state != pd_src_ready || !x->ucm_attached) {
        (void)pd_send(x, x->pd_state == pd_src_ready ? PDC_WAIT : PDC_REJECT, NULL, 0);
        return;
    }
    if (pd_send(x, PDC_ACCEPT, NULL, 0) != 0)
        return; /* no GoodCRC for our Accept: the swap did not start */
    x->pr_swap = 1;
    x->pr_swap_deadline = now_100ns() + 10000LL * 3000;
    pd_log(x, ev_prswap, 1, 0);
    t.QuadPart = -10000LL * 30; /* tSrcTransition 25..35 ms */
    KeDelayExecutionThread(KernelMode, FALSE, &t);

    /* VBUS off: the software OTG command and the autonomous Type-C source path */
    otg_vbus(x, FALSE);
    r = spmi_read(&x->dcdc, DCDC_OTG_CFG);
    if (r < 0x100 && (r & DCDC_OTG_EN_SRC_CFG))
        (void)spmi_write(&x->dcdc, DCDC_OTG_CFG, r & ~DCDC_OTG_EN_SRC_CFG);
    t0 = now_100ns();
    end = t0 + 10000LL * 650; /* tSrcSwapStdby */
    t.QuadPart = -10000LL * 5;
    for (;;) {
        sm = spmi_read(&x->typec, TYPEC_SM_STATUS);
        if (sm < 0x100 && (sm & TYPEC_SM_VSAFE0V))
            break;
        if (now_100ns() > end)
            break;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
    }
    ms = (ULONG)((now_100ns() - t0) / 10000);
    pd_log(x, ev_prswap, 2, (sm & 0xFFFF) | (ms << 16));

    /* Rd: we are the sink now; PS_RDY carries the new power role */
    set_typec_role(x, TYPEC_MODE_SNK_ONLY);
    x->pd_src = 0;
    pd_msg_config(x);
    r = pd_send(x, PDC_PS_RDY, NULL, 0);
    pd_log(x, ev_prswap, 3, r);
    pd_set_state(x, pd_swap_wait_psrdy, 600); /* tPSSourceOn 390..480 ms */
}

/* we are the source (the partner is a sink we power) */
static void pd_handle_src(dev_ctx_t* x, ULONG type, const ULONG* obj, ULONG nobj)
{
    ULONG r, pos, op;
    LARGE_INTEGER t;
    if (nobj) {
        if (type == PDD_REQUEST) {
            pos = (obj[0] >> 28) & 7;
            op = (obj[0] >> 10) & 0x3FF; /* operating current, 10 mA */
            if (pos == 1 && op <= 150) {
                if (pd_send(x, PDC_ACCEPT, NULL, 0) == 0) {
                    t.QuadPart = -10000LL * 30; /* tSrcTransition: VBUS is already 5 V */
                    KeDelayExecutionThread(KernelMode, FALSE, &t);
                    if (pd_send(x, PDC_PS_RDY, NULL, 0) == 0)
                        pd_set_state(x, pd_src_ready, 0);
                }
            } else {
                (void)pd_send(x, PDC_REJECT, NULL, 0);
            }
        }
        return; /* VDM replies, BIST etc.: ignored */
    }
    switch (type) {
    case PDC_GET_SRC_CAP:
        r = SRC_PDO;
        if (pd_send(x, PDD_SRC_CAP, &r, 1) == 0)
            pd_set_state(x, pd_src_wait_req, 100);
        break;
    case PDC_GET_SNK_CAP:
        r = pd_sink_cap();
        (void)pd_send(x, PDD_SNK_CAP, &r, 1);
        break;
    case PDC_PR_SWAP: /* a powered hub: it charges us from now on */
        pd_pr_swap_to_sink(x);
        break;
    case PDC_DR_SWAP:   /* we stay the host */
    case PDC_VCONN_SWAP:
        (void)pd_send(x, PDC_REJECT, NULL, 0);
        break;
    case PDC_GOODCRC:
    case PDC_GOTOMIN:
    case PDC_PING:
    case PDC_ACCEPT:
    case PDC_PS_RDY:
        break;
    default:
        (void)pd_send(x, PDC_REJECT, NULL, 0);
        break;
    }
}

static void pd_handle(dev_ctx_t* x, ULONG hdr, const ULONG* obj, ULONG nobj)
{
    ULONG type = hdr & 0x1F, id = (hdr >> 9) & 7, r, snk;
    if (!nobj && type == PDC_SOFT_RESET) {
        pd_reset_protocol(x);
        (void)pd_send(x, PDC_ACCEPT, NULL, 0);
        if (x->pd_src) {
            x->pd_caps_tries = 0;
            pd_set_state(x, pd_src_caps, 0);
        } else {
            pd_set_state(x, pd_wait_caps, 2500);
        }
        return;
    }
    if ((LONG)id == x->pd_rxid)
        return; /* retransmission (our GoodCRC was lost) */
    x->pd_rxid = (LONG)id;
    if (x->pd_src) {
        pd_handle_src(x, type, obj, nobj);
        return;
    }
    if (nobj) {
        switch (type) {
        case PDD_SRC_CAP:
            x->pd_ncaps = nobj > 7 ? 7 : nobj;
            for (r = 0; r < x->pd_ncaps; ++r) {
                x->pd_caps[r] = obj[r];
                pd_log(x, ev_pdo, r, obj[r]);
            }
            pd_request(x);
            break;
        case PDD_VDM:
            /* structured VDM request (command type 0) from the DFP: NAK it */
            if ((obj[0] & 0x8000) && ((obj[0] >> 6) & 3) == 0 && !x->pd_dfp) {
                r = (obj[0] & ~0xC0u) | (2u << 6);
                (void)pd_send(x, PDD_VDM, &r, 1);
            }
            break;
        default:
            break; /* BIST, Request (not for a sink): ignored */
        }
        return;
    }
    switch (type) {
    case PDC_ACCEPT:
        if (x->pd_state == pd_wait_accept)
            pd_set_state(x, pd_wait_psrdy, 600);
        break;
    case PDC_PS_RDY:
        if (x->pd_state == pd_wait_psrdy) {
            pd_contract(x);
        } else if (x->pd_state == pd_swap_wait_psrdy) {
            /* the new source has VBUS on: swap done, its Source_Capabilities follow */
            x->pr_swap = 2;
            pd_log(x, ev_prswap, 4, 0);
            UcmConnectorPowerDirectionChanged(x->connector, TRUE, UcmPowerRoleSink);
            pd_set_state(x, pd_wait_caps, 2500);
        }
        break;
    case PDC_REJECT:
    case PDC_WAIT:
        if (x->pd_state == pd_wait_accept) {
            /* keep the implicit contract; retry the Request after tSinkRequest */
            x->pd_wait_retry++;
            pd_set_state(x, x->pd_wait_retry < 5 ? pd_wait_caps : pd_ready, x->pd_wait_retry < 5 ? 150 : 0);
        }
        break;
    case PDC_DR_SWAP:
        if (x->pd_state != pd_ready) {
            (void)pd_send(x, PDC_REJECT, NULL, 0);
            break;
        }
        if (!x->ucm_attached) { /* our attach handling is still running: ask the partner to retry */
            (void)pd_send(x, PDC_WAIT, NULL, 0);
            break;
        }
        if (x->pd_dfp) { /* already the host (after a swap): stay host for the hub's peripherals */
            (void)pd_send(x, PDC_REJECT, NULL, 0);
            break;
        }
        if (pd_send(x, PDC_ACCEPT, NULL, 0) == 0)
            pd_apply_data_role(x, !x->pd_dfp);
        break;
    case PDC_GET_SNK_CAP:
        snk = pd_sink_cap();
        (void)pd_send(x, PDD_SNK_CAP, &snk, 1);
        break;
    case PDC_PR_SWAP:
    case PDC_VCONN_SWAP:
    case PDC_GET_SRC_CAP:
        (void)pd_send(x, PDC_REJECT, NULL, 0);
        break;
    case PDC_GOODCRC:
    case PDC_GOTOMIN:
    case PDC_PING:
        break;
    default:
        (void)pd_send(x, PDC_REJECT, NULL, 0);
        break;
    }
}

static void pd_hard_reset_received(dev_ctx_t* x)
{
    x->diag[diag_pd_hardreset]++;
    pd_log(x, ev_hardreset, 0, 0);
    (void)spmi_write(&x->pdphy, PDPHY_TX_CONTROL, 0);
    (void)spmi_write(&x->pdphy, PDPHY_FRAME_FILTER, 0);
    (void)spmi_write(&x->pdphy, PDPHY_FRAME_FILTER, 0x21);
    pd_reset_protocol(x);
    if (x->pd_src) { /* we stay source and host; offer again after the partner's reset */
        x->pd_caps_tries = 0;
        pd_set_state(x, pd_src_caps, 1000);
        return;
    }
    pd_apply_data_role(x, 0); /* hard reset restores the default roles: sink = UFP */
    pd_set_state(x, pd_wait_caps, 2500);
}

/* one service pass: hard reset, received messages, timeouts */
static void pd_service(dev_ctx_t* x)
{
    ULONG lat, pend, size, st, i, b, hdr, nobj;
    ULONG obj[7];
    UCHAR buf[32];
    if (x->pd_state == pd_off || x->in_service)
        return;
    x->in_service = TRUE;
    lat = pd_read_stable(x, PDPHY_INT_LATCHED_STS);
    if (lat != x->pd_last_lat) { /* what the PHY saw, including events we do not act on */
        x->pd_last_lat = lat;
        if (lat)
            pd_log(x, ev_int, lat, spmi_read(&x->pdphy, PDPHY_INT_RT_STS));
    }
    if (lat < 0x100 && (lat & PDI_SIG_RX)) {
        pd_clear_ints(x, PDI_SIG_RX);
        pd_hard_reset_received(x);
        x->in_service = FALSE;
        return;
    }
    /* v5c: a message is read when msg-rx latched (as Linux, which never looks at RX_ACK for RX) or, as a fallback for
     * a lost latch, when RX_ACK shows the buffer held. v5b required RX_ACK == 1 and dropped the Accept to our Request
     * whenever that read failed. A stale re-read is harmless: the MessageID check drops it. */
    pend = pd_read_stable(x, PDPHY_RX_ACK);
    if ((lat < 0x100 && (lat & PDI_MSG_RX)) || (pend < 0x100 && (pend & 1))) {
        pd_clear_ints(x, PDI_MSG_RX | PDI_RX_DISC);
        {
            size = spmi_read(&x->pdphy, PDPHY_RX_SIZE);
            st = spmi_read(&x->pdphy, PDPHY_RX_STATUS);
            if (size >= 1 && size < sizeof(buf) && st < 0x100) {
                for (i = 0; i <= size; ++i) {
                    b = spmi_read(&x->pdphy, PDPHY_RX_BUF + i);
                    if (b >= 0x100) { /* unreadable even after retries: drop rather than act on garbage */
                        pd_log(x, ev_err, 0x100 | i, b);
                        size = 0;
                        break;
                    }
                    buf[i] = (UCHAR)b;
                }
            } else {
                pd_log(x, ev_err, 0x300 | (st & 0xFF), size); /* RX latched but no message: taken by someone else? */
                size = 0;
            }
            (void)spmi_write(&x->pdphy, PDPHY_RX_ACK, 0); /* buffer back to the PHY */
            if (size) {
                hdr = buf[0] | (buf[1] << 8);
                nobj = (hdr >> 12) & 7;
                if (nobj * 4 + 1 > size)
                    nobj = (size - 1) / 4;
                for (i = 0; i < nobj; ++i)
                    obj[i] = buf[2 + 4 * i] | (buf[3 + 4 * i] << 8) | (buf[4 + 4 * i] << 16) | ((ULONG)buf[5 + 4 * i] << 24);
                x->diag[diag_pd_rx]++;
                pd_log(x, ev_rx, hdr | ((st & 7) << 16), nobj ? obj[0] : 0);
                if ((st & 7) == 0) /* SOP only */
                    pd_handle(x, hdr, obj, nobj);
            }
        }
    }
    if (x->pd_deadline && now_100ns() > x->pd_deadline) {
        x->pd_deadline = 0;
        switch (x->pd_state) {
        case pd_wait_caps:
            if (x->pd_ncaps && x->pd_wait_retry && x->pd_wait_retry < 5) {
                pd_request(x); /* after Wait/Reject: ask again */
            } else {
                /* no PD source (or it gave up): Type-C current only; keep RX on, stop the fast tick */
                UCM_CONNECTOR_PD_CONN_STATE_CHANGED_PARAMS p;
                pd_set_state(x, pd_idle, 0);
                UCM_CONNECTOR_PD_CONN_STATE_CHANGED_PARAMS_INIT(&p, UcmPdConnStateNotSupported);
                p.ChargingState = UcmChargingStateNominalCharging;
                (void)UcmConnectorPdConnectionStateChanged(x->connector, &p);
            }
            break;
        case pd_wait_accept:
        case pd_wait_psrdy:
            pd_log(x, ev_err, x->pd_state, 0);
            pd_set_state(x, pd_wait_caps, 2500); /* the source will soft/hard reset and resend */
            break;
        case pd_src_wait_req:
            pd_log(x, ev_err, x->pd_state, 0);
            /* fall through: offer again */
        case pd_src_caps: {
            ULONG pdo = SRC_PDO;
            if (pd_send(x, PDD_SRC_CAP, &pdo, 1) == 0) {
                pd_set_state(x, pd_src_wait_req, 100);
            } else if (++x->pd_caps_tries >= 30) {
                pd_set_state(x, pd_idle, 0); /* no GoodCRC: a sink without PD (mouse, flash drive) */
            } else {
                x->pd_deadline = now_100ns() + 10000LL * 150; /* tTypeCSendSourceCap */
            }
            break;
        }
        case pd_swap_wait_psrdy:
            /* no PS_RDY from the new source: if its VBUS came anyway it still sends capabilities; if not, the Type-C
             * poll sees the detach once the swap window ends */
            pd_log(x, ev_prswap, 5, spmi_read(&x->typec, TYPEC_SM_STATUS));
            pd_set_state(x, pd_wait_caps, 2500);
            break;
        default:
            break;
        }
    }
    x->in_service = FALSE;
}

/* wait ms while still answering PD (2 ms ticks while fast); TRUE if the driver is stopping */
static BOOLEAN pd_sleep(dev_ctx_t* x, ULONG ms)
{
    LONGLONG end = now_100ns() + 10000LL * ms, left;
    LARGE_INTEGER t;
    PVOID w[2];
    w[0] = &x->stop;
    w[1] = &x->tick;
    for (;;) {
        left = end - now_100ns();
        if (left <= 0)
            return FALSE;
        t.QuadPart = -left;
        if (KeWaitForMultipleObjects(2, w, WaitAny, Executive, KernelMode, FALSE, &t, NULL) == STATUS_WAIT_0)
            return TRUE;
        pd_service(x);
    }
}

static void tick_cb(PEX_TIMER timer, PVOID ctx)
{
    UNREFERENCED_PARAMETER(timer);
    KeSetEvent(&((dev_ctx_t*)ctx)->tick, IO_NO_INCREMENT, FALSE);
}

static void set_fast(dev_ctx_t* x, BOOLEAN on)
{
    if (!x->tick_timer || x->fast == on)
        return;
    x->fast = on;
    if (on)
        (void)ExSetTimer(x->tick_timer, -20000LL, 20000LL, NULL); /* 2 ms, high resolution */
    else
        (void)ExCancelTimer(x->tick_timer, NULL);
}

/* sink attached and the attach handling done: start PD */
static void pd_start(dev_ctx_t* x)
{
    if (!x->pd_enabled || !x->pdphy.rw)
        return;
    pd_reset_protocol(x);
    x->pd_src = 0;
    x->pd_dfp = 0;
    x->pd_ncaps = 0;
    x->pd_wait_retry = 0;
    x->pd_ma = 0;
    x->pd_last_lat = 0;
    x->pd_notify_pending = FALSE;
    pd_log(x, ev_enable, 1, 0);
    pd_phy_on(x);
    pd_log(x, ev_phy, (spmi_read(&x->pdphy, PDPHY_EN_CONTROL) & 0xFF) | ((spmi_read(&x->pdphy, PDPHY_FRAME_FILTER) & 0xFF) << 8) |
           ((spmi_read(&x->pdphy, PDPHY_MSG_CONFIG) & 0xFF) << 16),
           spmi_read(&x->pdphy, 0x15) | (spmi_read(&x->pdphy, PDPHY_RX_ACK) << 8) | (spmi_read(&x->typec, 0x0B) << 16));
    pd_set_state(x, pd_wait_caps, 2500);
    set_fast(x, TRUE);
}

/* sink partner attached, VBUS on, host stack requested: offer PD as source */
static void pd_start_src(dev_ctx_t* x)
{
    if (!x->pd_enabled || !x->pdphy.rw)
        return;
    pd_reset_protocol(x);
    x->pd_src = 1;
    x->pd_dfp = 1;
    x->pd_ncaps = 0;
    x->pd_caps_tries = 0;
    x->pd_last_lat = 0;
    pd_log(x, ev_enable, 2, 0);
    pd_phy_on(x);
    pd_set_state(x, pd_src_caps, 50); /* first Source_Capabilities after VBUS settles */
    set_fast(x, TRUE);
}

static void pd_stop(dev_ctx_t* x)
{
    if (x->pr_swap) { /* back to dual role for the next attach */
        set_typec_role(x, 0);
        x->pr_swap = 0;
    }
    if (x->pd_state == pd_off)
        return;
    pd_phy_off(x);
    set_fast(x, FALSE);
    pd_log(x, ev_enable, 0, 0);
    x->pd_dfp = 0;
    x->pd_src = 0;
    x->pd_ncaps = 0;
    x->diag[diag_pd_contract_ma] = 0;
    pd_set_state(x, pd_off, 0);
}

/* PM8150B settings that a power cycle loses: PD PHY, Type-C mode, OTG source. At start and after hibernation (v15). */
static void pmic_init(dev_ctx_t* x)
{
    ULONG v;
    pd_phy_off(x); /* UEFI leaves the PHY enabled; PD starts per attach */
    /* v5e: the PD PHY status latches. qcpmictcc used to configure them (rising edge) when it connected PTCC's
     * interrupts; f3ptcc replaces it and connects none, so f3typec, the PHY's only user, sets them. Without EN the
     * latched register stays 0 (every send times out); in level mode a set status re-latches forever. No CPU
     * interrupt results: nothing connects the PD PHY's arbiter interrupt. */
    if (x->pdphy.rw) {
        (void)spmi_write(&x->pdphy, PDPHY_INT_SET_TYPE, 0x7F);
        (void)spmi_write(&x->pdphy, PDPHY_INT_POL_HIGH, 0x7F);
        (void)spmi_write(&x->pdphy, PDPHY_INT_POL_LOW, 0x00);
        (void)spmi_write(&x->pdphy, PDPHY_INT_LATCHED_CLR, 0x7F);
        (void)spmi_write(&x->pdphy, PDPHY_INT_EN_SET, 0x7F);
    }
    /* dual role (bits 2:0 = 0). v5b: Try.SNK (bit4, as Linux qcom_pmic_typec_port): against another dual-role port
     * (a USB-C hub with a charger on it) we prefer to be the sink, so the hub powers us and PD can follow; pure sinks
     * (OTG devices) and pure sources (PCs, chargers) are unaffected. Registry TrySnk = 0 turns it off. */
    v = spmi_read(&x->typec, 0x44);
    x->diag[diag_mode_cfg] = v;
    if (v < 0x100) {
        ULONG want = (v & ~0x1Fu) | (x->try_snk ? 0x10u : 0u);
        if (want != v)
            (void)spmi_write(&x->typec, 0x44, want);
    }
    v = spmi_read(&x->dcdc, 0x53);
    x->diag[diag_otg_cfg] = v;
    if (v < 0x100 && !(v & 2))
        (void)spmi_write(&x->dcdc, 0x53, v | 2);
}

static void typec_detach(dev_ctx_t* x, ULONG state)
{
    pd_stop(x);
    x->ucm_attached = FALSE;
    if (state == 2) {
        vbus_override(x, FALSE);
        restore_input_limit(x);
    } else if (state == 1) {
        otg_vbus(x, FALSE);
    }
    {
        NTSTATUS st = UcmConnectorTypeCDetach(x->connector);
        x->diag[diag_last_detach_status] = (ULONG)st;
    }
    x->diag[diag_detaches]++;
}

static VOID poll_thread(PVOID ctx)
{
    dev_ctx_t* x = (dev_ctx_t*)ctx;
    LARGE_INTEGER t;
    ULONG state = 0, cand = 0, stable = 0, s;
    UCM_TYPEC_CURRENT cur = UcmTypeCCurrentDefaultUsb, cand_cur = UcmTypeCCurrentDefaultUsb;
    NTSTATUS st;
    PVOID waits[2];
    LONGLONG next_typec = 0;
    waits[0] = &x->stop;
    waits[1] = &x->tick;
    for (;;) {
        if (x->asleep)
            goto wait;
        if (InterlockedExchange(&x->resumed, 0)) {
            /* v15: back from hibernation, the SoC and the PMIC made a cold start. The Type-C settings are the boot
             * firmware's, and the USB controller has lost its VBUS-valid override. Set the PMIC up again and handle the
             * partner like a fresh plug: UCM detach and attach, so URS and the function stack start from the beginning. */
            if (state != 0)
                typec_detach(x, state);
            state = cand = stable = 0;
            pmic_init(x);
            next_typec = now_100ns() + 10000LL * 500;
        }
        /* PD runs on every tick (2 ms while a PD partner is attached); the Type-C poll keeps its own period */
        pd_service(x);
        set_fast(x, x->pd_state != pd_off && x->pd_state != pd_idle);
        if (x->log_dirty && now_100ns() - x->log_saved > 10000LL * 200 && x->pd_state != pd_wait_accept &&
            x->pd_state != pd_wait_psrdy && x->pd_state != pd_swap_wait_psrdy)
            save_pd_log(x);
        if (now_100ns() < next_typec)
            goto wait;
        next_typec = now_100ns() + 10000LL * x->poll_ms;
        x->diag[diag_polls]++;
        s = read_typec(x, &cur);
        if (s != cand) {
            cand = s;
            cand_cur = cur;
            stable = 0;
        } else if (++stable == 2 && s != state) { /* debounced change */
            /* typec event: new state | MISC << 8 | SNK << 16 | SRC << 24, value = SM_STATUS 0x0A | VBUS input APSD << 8 */
            pd_log(x, ev_typec, s | ((x->diag[diag_misc] & 0xFF) << 8) | ((x->diag[diag_snk] & 0xFF) << 16),
                   (spmi_read(&x->typec, 0x0A) & 0xFF) | ((x->diag[diag_src] & 0xFF) << 8) |
                   ((spmi_read(&x->usbin, USBIN_APSD_STATUS) & 0xFF) << 16));
            if (x->pr_swap && state == 1) {
                if (s == 2) {
                    /* the swap's sink attach: same partner, we stay the host; UcmCx already knows the new power
                     * direction, so no detach/attach (that would hand the controller to the function stack) */
                    state = 2;
                    x->diag[diag_last_partner] = 2;
                    (void)set_input_limit(x, cand_cur);
                    if (x->pd_state == pd_ready)
                        pd_set_icl(x, x->pd_ma); /* contract already done: it outranks the Rp/APSD limit */
                    save_diag(x);
                    goto wait;
                }
                if (now_100ns() < x->pr_swap_deadline) { /* Rd-Rd gap while the partner switches to Rp */
                    stable = 0;
                    goto wait;
                }
            }
            if (state != 0) {
                typec_detach(x, state);
            }
            if (s != 0) {
                UCM_CONNECTOR_TYPEC_ATTACH_PARAMS p;
                ULONG ma;
                if (s == 2)
                    pd_start(x); /* a PD source sends its first capabilities within ~250 ms: answer from now on */
                ma = s == 2 ? set_input_limit(x, cand_cur) : 0;
                if (s == 1)
                    otg_vbus(x, TRUE); /* power the device before the host stack starts */
                UCM_CONNECTOR_TYPEC_ATTACH_PARAMS_INIT(&p, s == 1 ? UcmTypeCPartnerUfp : UcmTypeCPartnerDfp);
                /* what the port supplies to us: Rp, or BC1.2 (CDP/DCP 1.5 A) when the Rp is the default */
                p.CurrentAdvertisement = s == 1 ? UcmTypeCCurrentDefaultUsb
                                       : (ma >= 3000 ? UcmTypeCCurrent3000mA
                                                     : ma >= 1500 ? UcmTypeCCurrent1500mA : cand_cur);
                p.ChargingState = s == 1 ? UcmChargingStateNotCharging
                                         : (ma ? UcmChargingStateNominalCharging : UcmChargingStateSlowCharging);
                st = UcmConnectorTypeCAttach(x->connector, &p);
                x->diag[diag_last_attach_status] = (ULONG)st;
                x->diag[diag_attaches]++;
                x->diag[diag_last_partner] = s;
                x->ucm_attached = NT_SUCCESS(st); /* v5g: also as source (gates the PR_Swap; v5f answered Wait) */
                if (s == 1)
                    pd_start_src(x);
                if (s == 2) {
                    if (x->pd_state == pd_ready) {
                        pd_set_icl(x, x->pd_ma); /* the contract outranks the Rp/APSD limit just set */
                        if (x->pd_notify_pending)
                            pd_notify_ucm(x);
                    }
                    /* URS loads the function stack (powered controller); then signal VBUS valid, unless a DR_Swap
                     * already made us the host */
                    (void)pd_sleep(x, 1500);
                    if (!x->pd_dfp)
                        vbus_override(x, TRUE);
                }
            }
            state = s;
            save_diag(x);
        }
        if (x->diag[diag_polls] <= 3 || (x->diag[diag_polls] % 200) == 0)
            save_diag(x);
    wait:
        t.QuadPart = -10000LL * x->poll_ms;
        st = KeWaitForMultipleObjects(2, waits, WaitAny, Executive, KernelMode, FALSE, x->fast ? NULL : &t, NULL);
        if (st == STATUS_WAIT_0)
            break;
    }
    pd_stop(x);
    if (x->log_dirty)
        save_pd_log(x);
    if (state == 2) {
        vbus_override(x, FALSE);
        restore_input_limit(x);
    } else if (state == 1) {
        otg_vbus(x, FALSE);
    }
    if (state != 0)
        (void)UcmConnectorTypeCDetach(x->connector);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS evt_set_data_role(UCMCONNECTOR connector, UCM_DATA_ROLE role)
{
    UNREFERENCED_PARAMETER(connector);
    UNREFERENCED_PARAMETER(role);
    return STATUS_NOT_SUPPORTED; /* we never start a DR_Swap; partner-initiated swaps are accepted (see v5) */
}

NTSTATUS evt_set_power_role(UCMCONNECTOR connector, UCM_POWER_ROLE role)
{
    UNREFERENCED_PARAMETER(connector);
    UNREFERENCED_PARAMETER(role);
    return STATUS_NOT_SUPPORTED; /* we never start a PR_Swap; a partner's source -> sink request is accepted (v5f) */
}

NTSTATUS evt_prepare_hardware(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST xlat)
{
    dev_ctx_t* x = get_ctx(dev);
    UCM_CONNECTOR_CONFIG cfg;
    UCM_CONNECTOR_TYPEC_CONFIG tc;
    UCM_CONNECTOR_PD_CONFIG pdc;
    HANDLE th;
    ULONG v;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(raw);
    UNREFERENCED_PARAMETER(xlat);

    if (!x->connector) {
        UCM_CONNECTOR_TYPEC_CONFIG_INIT(&tc, UcmTypeCOperatingModeDrp, UcmTypeCCurrentDefaultUsb);
        tc.EvtSetDataRole = evt_set_data_role;
        UCM_CONNECTOR_CONFIG_INIT(&cfg, 0);
        cfg.TypeCConfig = &tc;
        if (x->pd_enabled) {
            UCM_CONNECTOR_PD_CONFIG_INIT(&pdc, UcmPowerRoleSink | UcmPowerRoleSource);
            pdc.EvtSetPowerRole = evt_set_power_role;
            cfg.PdConfig = &pdc;
        }
        st = UcmConnectorCreate(dev, &cfg, WDF_NO_OBJECT_ATTRIBUTES, &x->connector);
        x->diag[diag_connector_status] = (ULONG)st;
        if (!NT_SUCCESS(st)) {
            save_diag(x);
            return st;
        }
    }
    /* The bus driver is a boot driver and normally runs already. Everything below needs it, so wait for it (max 5 s). */
    for (v = 0; !NT_SUCCESS(st = F3SpmiConnect(&x->spmi)) && v < 50; ++v) {
        LARGE_INTEGER d;
        d.QuadPart = -10000LL * 100;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &d);
    }
    x->diag[diag_spmi_connect] = (ULONG)st;
    if (!NT_SUCCESS(st)) {
        save_diag(x);
        return st;
    }
    x->core = io_map(SPMI_CORE, 0x1100);
    x->cnfg = io_map(SPMI_CNFG, 0x1000);
    if (!x->core || !x->cnfg)
        return STATUS_INSUFFICIENT_RESOURCES;
    x->diag[diag_state] |= 1;
    x->qs_page = io_map(QSCRATCH_BASE & ~0xFFFull, 0x1000);
    if (x->qs_page)
        x->qs = x->qs_page + (QSCRATCH_BASE & 0xFFF);
    spmi_open(x, 0x215, &x->typec);
    spmi_open(x, 0x211, &x->dcdc);
    spmi_open(x, 0x213, &x->usbin);
    spmi_open(x, 0x217, &x->pdphy);
    x->diag[diag_apid_pdphy] = x->pdphy.apid | (x->pdphy.owner << 16);
    pmic_init(x);
    x->pd_state = pd_off;
    x->pd_t0 = now_100ns(); /* log times are ms since driver start */
    otg_vbus(x, FALSE); /* nothing attached yet as far as this driver knows; the poll turns it on for a sink */
    x->gcc_usb = io_map(GCC_USB_PAGE, 0x1000);
    v = spmi_read(&x->usbin, USBIN_ICL_OPTIONS);
    x->icl_opt0 = v < 0x100 ? (v & ~USBIN_MODE_CHG_BIT) : 0x03;
    x->diag[diag_icl_opt0] = v;
    x->diag[diag_apid_typec] = x->typec.apid | (x->typec.owner << 16);
    x->diag[diag_apid_dcdc] = x->dcdc.apid | (x->dcdc.owner << 16);
    if (!x->typec.bus) {
        save_diag(x);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    x->diag[diag_state] |= 2;
    save_diag(x);

    KeInitializeEvent(&x->stop, NotificationEvent, FALSE);
    KeInitializeEvent(&x->tick, SynchronizationEvent, FALSE);
    x->fast = FALSE;
    if (!x->tick_timer)
        x->tick_timer = ExAllocateTimer(tick_cb, x, EX_TIMER_HIGH_RESOLUTION);
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, poll_thread, x);
    if (!NT_SUCCESS(st))
        return st;
    (void)ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID*)&x->thread, NULL);
    ZwClose(th);
    return STATUS_SUCCESS;
}

/* v15: system sleep (hibernation). No SPMI traffic while the bus driver is down, and a new start afterwards. */
NTSTATUS evt_smio_init(WDFDEVICE dev) { UNREFERENCED_PARAMETER(dev); return STATUS_SUCCESS; }
NTSTATUS evt_smio_suspend(WDFDEVICE dev) { get_ctx(dev)->asleep = 1; return STATUS_SUCCESS; }
NTSTATUS evt_smio_restart(WDFDEVICE dev)
{
    InterlockedExchange(&get_ctx(dev)->resumed, 1);
    get_ctx(dev)->asleep = 0;
    return STATUS_SUCCESS;
}

NTSTATUS evt_release_hardware(WDFDEVICE dev, WDFCMRESLIST xlat)
{
    dev_ctx_t* x = get_ctx(dev);
    UNREFERENCED_PARAMETER(xlat);
    if (x->thread) {
        KeSetEvent(&x->stop, IO_NO_INCREMENT, FALSE);
        (void)KeWaitForSingleObject(x->thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(x->thread);
        x->thread = NULL;
    }
    if (x->tick_timer) {
        (void)ExDeleteTimer(x->tick_timer, TRUE, TRUE, NULL);
        x->tick_timer = NULL;
    }
    F3SpmiDisconnect(&x->spmi);
    if (x->gcc_usb)
        MmUnmapIoSpace((PVOID)x->gcc_usb, 0x1000);
    x->gcc_usb = NULL;
    if (x->core)
        MmUnmapIoSpace((PVOID)x->core, 0x1100);
    if (x->cnfg)
        MmUnmapIoSpace((PVOID)x->cnfg, 0x1000);
    x->core = x->cnfg = NULL;
    if (x->qs_page)
        MmUnmapIoSpace((PVOID)x->qs_page, 0x1000);
    x->qs_page = x->qs = NULL;
    return STATUS_SUCCESS;
}

NTSTATUS evt_device_add(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attr;
    UCM_MANAGER_CONFIG ucm;
    WDFDEVICE dev;
    NTSTATUS st;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = evt_prepare_hardware;
    pnp.EvtDeviceReleaseHardware = evt_release_hardware;
    pnp.EvtDeviceSelfManagedIoInit = evt_smio_init;
    pnp.EvtDeviceSelfManagedIoSuspend = evt_smio_suspend;
    pnp.EvtDeviceSelfManagedIoRestart = evt_smio_restart;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, dev_ctx_t);
    st = WdfDeviceCreate(&init, &attr, &dev);
    if (!NT_SUCCESS(st))
        return st;
    st = F3SpmiInit(&get_ctx(dev)->spmi, dev);
    if (!NT_SUCCESS(st))
        return st;
    get_ctx(dev)->poll_ms = query_param(drv, L"PollMs", 300);
    if (get_ctx(dev)->poll_ms < 50)
        get_ctx(dev)->poll_ms = 50;
    get_ctx(dev)->pd_enabled = query_param(drv, L"Pd", 1);
    get_ctx(dev)->try_snk = query_param(drv, L"TrySnk", 1);
    UCM_MANAGER_CONFIG_INIT(&ucm);
    return UcmInitializeDevice(dev, &ucm);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, evt_device_add);
    return WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
