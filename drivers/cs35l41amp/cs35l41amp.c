/*
 * cs35l41amp - Poco F3 (alioth) CS35L41 smart amp helper (KMDF).
 * Binds to ACPI\CS35L41 (\_SB.ADSP.ADCM.AUDD.SPK0 @0x41, SPK1 @0x40 on I2C4).
 *  - Releases the shared amp reset (TLMM gpio114, not in ACPI) by direct TLMM MMIO, once per cold start.
 *  - Applies an optional register sequence from the device HW key value "InitSeq" (REG_BINARY, pairs of
 *    {u32 reg, u32 val}; reg 0xFFFFFFFF = delay val microseconds) on every D0 entry.
 *  - Exposes \\.\F3Amp<UID> with IOCTLs for 32-bit register read/write, sequences and reset control.
 * CS35L41 I2C protocol: 32-bit big-endian register address, 32-bit big-endian data.
 *
 * v6 (2026-12-29): speaker protection. The amp has its own DSP (HALO core); stock Android runs Cirrus' protection program
 *  in it, which watches voltage and current of the speaker and limits coil temperature and cone movement. The files are the
 *  phone's own stock ones (vendor and persist partition), not part of this package, in HALO_DIR:
 *    spk-prot.wmfw   vendor/firmware/cs35l41-dsp1-spk-prot-revb2.wmfw
 *    amp0.bin        ...-spk-prot-RCV-revb2.bin (tuning, top speaker, 0x41)    amp1.bin   ...-spk-prot-revb2.bin (bottom, 0x40)
 *    cal0.bin        persist/audio/cs35l41_cal_right.bin (factory value)       cal1.bin   persist/audio/cs35l41_cal.bin
 *  Without the files, or if the program does not start, the amp stays on the direct path as in v5.
 */
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <devpkey.h>
#include <spb.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <ntstrsafe.h>

#define TLMM_GPIO114_PA   0x0F972000ULL  /* north tile 0x0F900000 + 114 * 0x1000 */
#define TLMM_CFG          0x0
#define TLMM_IO           0x4
#define TLMM_CFG_OE       (1u << 9)

#define IOCTL_AMP_READ    CTL_CODE(0x8F3A, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_AMP_WRITE   CTL_CODE(0x8F3A, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_AMP_SEQ     CTL_CODE(0x8F3A, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_AMP_RESET   CTL_CODE(0x8F3A, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_AMP_INFO    CTL_CODE(0x8F3A, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _AMP_INFO {
    ULONG    Uid;           /* last char of the instance id ('0' / '1') */
    ULONG    HaveI2c;
    LONG     OpenStatus;
    LONG     InitStatus;    /* result of the InitSeq at the last D0 entry (0 = ok or none) */
    ULONG    InitCount;     /* pairs applied at the last D0 entry */
    ULONG    ResetCfg;      /* TLMM gpio114 CFG / IO after our reset handling */
    ULONG    ResetIo;
    ULONG    Vote;          /* GCC 0x52008 after our vote */
    ULONG    S3Cbcr;        /* gcc_qupv3_wrap0_s3_clk CBCR (bit 31 = CLK_OFF) */
    ULONG    PinCfg119;     /* TLMM cfg of gpio119 / gpio120 (SDA/SCL) */
    ULONG    PinCfg120;
    LONG     ClkStatus;     /* STATUS_SUCCESS when SE3 is clocked; otherwise I2C stays disabled */
    LONG     HaloStatus;    /* v6: 0 = protection program runs, STATUS_PENDING = not tried yet, else why not */
    ULONG    HaloStep;      /* v6: progress of the last load */
    ULONG    HaloMs;        /* v6: load time */
    ULONG    HaloCalR;      /* v6: calibration given to the program (0 = none) */
} AMP_INFO;
#define AMP_INFO_V5_SIZE FIELD_OFFSET(AMP_INFO, HaloStatus)

#define HALO_CHUNK 240      /* multiple of 12 and 20 bytes: whole packed XM/YM and PM groups */

typedef struct _DEV_CTX {
    WDFIOTARGET   I2c;
    LARGE_INTEGER ConnId;
    BOOLEAN       HaveConn;
    WDFWAITLOCK   Lock;
    UCHAR         Buf[16];  /* nonpaged transfer buffer */
    AMP_INFO      Info;
    ULONG         Step;     /* AmpInit progress, reported in Info.InitCount as step | attempts << 16 */
    ULONG         Attempts;
    ULONG         Gain;
    WDFTIMER      Retry;
    WDFTIMER      Halo;     /* v6: loads the protection program once the amp is up */
    ULONG         HaloTries;
    volatile BOOLEAN Down;
    UCHAR         Burst[4 + HALO_CHUNK];
} DEV_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEV_CTX, GetCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD AmpDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE AmpPrepare;
EVT_WDF_DEVICE_D0_ENTRY AmpD0Entry;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL AmpIoctl;
EVT_WDF_TIMER AmpRetryTimer;
EVT_WDF_TIMER AmpHaloTimer;
EVT_WDF_DEVICE_D0_EXIT AmpD0Exit;

static LONG g_ResetDone;
static KEVENT g_ResetEvt;

static VOID Delay(ULONG us)
{
    LARGE_INTEGER t; t.QuadPart = -(LONGLONG)us * 10;
    KeDelayExecutionThread(KernelMode, FALSE, &t);
}

/*
 * I2C4 = QUP0 SE3 (0x98C000). Our PEP has no entry for it, so nothing turns its clocks on or muxes its pins, and
 * the inbox I2C driver touching an unclocked SE hard-resets the SoC. Do what ft3658spi does for SE4: vote the
 * QUP0 wrapper clocks plus the s3 branch in GCC (always clocked, safe), wait for the branches, mux gpio119/120.
 */
#define GCC_VOTE_PA   0x00152008ULL   /* APCS clock branch enable vote */
#define GCC_P17_PA    0x00117000ULL
#define GCC_P23_PA    0x00123000ULL
#define VOTE_BITS     ((1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 13))  /* m_ahb s_ahb core core2x s3 */
#define CBCR_M_AHB    0x004u
#define CBCR_S_AHB    0x008u
#define CBCR_S3       0x39Cu
#define CBCR_CORE     0x000u
#define CBCR_CORE2X   0x008u
#define TLMM_GPIO119_PA 0x0F977000ULL
#define QUP3_PIN_CFG  (1u << 2)       /* func 1 = qup3, 2 mA, no pull (kona dts qupv3_se3_i2c_active) */

static PVOID MapIo(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS p; p.QuadPart = (LONGLONG)pa;
    return MmMapIoSpaceEx(p, len, PAGE_READWRITE | PAGE_NOCACHE);
}

static ULONG CbcrOff(ULONG v) { return ((v & 0x80000000u) && !(v & 2u)) ? 1u : 0u; }  /* HW_CTL branches idle-off */

static NTSTATUS EnableSe3(AMP_INFO *inf)
{
    volatile ULONG *v = (volatile ULONG *)MapIo(GCC_VOTE_PA, 4);
    volatile ULONG *p17 = (volatile ULONG *)MapIo(GCC_P17_PA, 0x400);
    volatile ULONG *p23 = (volatile ULONG *)MapIo(GCC_P23_PA, 0x10);
    volatile ULONG *pin = (volatile ULONG *)MapIo(TLMM_GPIO119_PA, 0x1004);
    NTSTATUS st = STATUS_INSUFFICIENT_RESOURCES; ULONG i, off = 1;
    if (v && p17 && p23 && pin) {
        ULONG cur = *v;
        if ((cur & VOTE_BITS) != VOTE_BITS) *v = cur | VOTE_BITS;
        for (i = 0; i < 2000 && off; i++) {
            off = CbcrOff(p17[CBCR_M_AHB / 4]) | CbcrOff(p17[CBCR_S_AHB / 4]) | CbcrOff(p17[CBCR_S3 / 4]) |
                  CbcrOff(p23[CBCR_CORE / 4]) | CbcrOff(p23[CBCR_CORE2X / 4]);
            if (off) KeStallExecutionProcessor(10);
        }
        inf->Vote = *v; inf->S3Cbcr = p17[CBCR_S3 / 4];
        if (((pin[0] >> 2) & 0xF) != 1u) pin[0] = QUP3_PIN_CFG;
        if (((pin[0x1000 / 4] >> 2) & 0xF) != 1u) pin[0x1000 / 4] = QUP3_PIN_CFG;
        inf->PinCfg119 = pin[0]; inf->PinCfg120 = pin[0x1000 / 4];
        st = off ? STATUS_IO_TIMEOUT : STATUS_SUCCESS;
    }
    if (v) MmUnmapIoSpace((PVOID)v, 4);
    if (p17) MmUnmapIoSpace((PVOID)p17, 0x400);
    if (p23) MmUnmapIoSpace((PVOID)p23, 0x10);
    if (pin) MmUnmapIoSpace((PVOID)pin, 0x1004);
    inf->ClkStatus = st;
    return st;
}

/* reset: level 1 = release (drive high), 0 = assert (drive low). Returns CFG/IO after. */
static NTSTATUS SetReset(ULONG level, ULONG *cfgOut, ULONG *ioOut)
{
    PHYSICAL_ADDRESS pa; volatile ULONG *r;
    pa.QuadPart = (LONGLONG)TLMM_GPIO114_PA;
    r = (volatile ULONG *)MmMapIoSpaceEx(pa, 8, PAGE_READWRITE | PAGE_NOCACHE);
    if (!r) return STATUS_INSUFFICIENT_RESOURCES;
    r[TLMM_IO / 4] = level ? 2u : 0u;           /* output value first, then enable the driver */
    r[TLMM_CFG / 4] = TLMM_CFG_OE | (1u << 6);  /* func 0 (GPIO), 4 mA, no pull, output enable */
    KeMemoryBarrier();
    if (cfgOut) *cfgOut = r[TLMM_CFG / 4];
    if (ioOut) *ioOut = r[TLMM_IO / 4];
    MmUnmapIoSpace((PVOID)r, 8);
    return STATUS_SUCCESS;
}

static NTSTATUS RegWrite(DEV_CTX *c, ULONG reg, ULONG val)
{
    WDF_MEMORY_DESCRIPTOR md; ULONG_PTR n = 0;
    if (!c->I2c) return STATUS_DEVICE_NOT_READY;
    c->Buf[0] = (UCHAR)(reg >> 24); c->Buf[1] = (UCHAR)(reg >> 16); c->Buf[2] = (UCHAR)(reg >> 8); c->Buf[3] = (UCHAR)reg;
    c->Buf[4] = (UCHAR)(val >> 24); c->Buf[5] = (UCHAR)(val >> 16); c->Buf[6] = (UCHAR)(val >> 8); c->Buf[7] = (UCHAR)val;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&md, c->Buf, 8);
    return WdfIoTargetSendWriteSynchronously(c->I2c, NULL, &md, NULL, NULL, &n);
}

static NTSTATUS RegRead(DEV_CTX *c, ULONG reg, ULONG *val)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    WDF_MEMORY_DESCRIPTOR md; ULONG_PTR n = 0; NTSTATUS st;
    if (!c->I2c) return STATUS_DEVICE_NOT_READY;
    c->Buf[0] = (UCHAR)(reg >> 24); c->Buf[1] = (UCHAR)(reg >> 16); c->Buf[2] = (UCHAR)(reg >> 8); c->Buf[3] = (UCHAR)reg;
    RtlZeroMemory(&c->Buf[8], 4);
    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, &c->Buf[0], 4);
    seq.List.Transfers[1] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, &c->Buf[8], 4);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&md, &seq, sizeof(seq));
    st = WdfIoTargetSendIoctlSynchronously(c->I2c, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &md, NULL, NULL, &n);
    if (NT_SUCCESS(st))
        *val = ((ULONG)c->Buf[8] << 24) | ((ULONG)c->Buf[9] << 16) | ((ULONG)c->Buf[10] << 8) | c->Buf[11];
    return st;
}

/* pairs {reg, val}; reg 0xFFFFFFFF = delay val us. Stops at the first failure; *done = pairs applied. */
static NTSTATUS RunSeq(DEV_CTX *c, const ULONG *p, ULONG pairs, ULONG *done)
{
    NTSTATUS st = STATUS_SUCCESS; ULONG i;
    for (i = 0; i < pairs; i++) {
        if (p[2 * i] == 0xFFFFFFFFu) { Delay(p[2 * i + 1]); continue; }
        st = RegWrite(c, p[2 * i], p[2 * i + 1]);
        if (!NT_SUCCESS(st)) break;
    }
    *done = i;
    return st;
}

/*
 * TERT MI2S (mi2s2) pins, west TLMM tile: gpio133 SCK, 134 DATA0, 135 WS (func 1), 137 DATA1 (func 3); 8 mA, no pull.
 * Our PEP does not mux them, so without this the LPASS I2S clocks never reach the amps.
 */
#define TLMM_WEST_PA  0x0F100000ULL
static VOID MuxI2sPins(VOID)
{
    static const ULONG pins[4][2] = { { 133, 0xC4 }, { 134, 0xC4 }, { 135, 0xC4 }, { 137, 0xCC } };
    ULONG i;
    for (i = 0; i < 4; i++) {
        volatile ULONG *r = (volatile ULONG *)MapIo(TLMM_WEST_PA + 0x1000ULL * pins[i][0], 4);
        if (!r) continue;
        if ((*r & 0x3FF) != pins[i][1]) *r = pins[i][1];
        MmUnmapIoSpace((PVOID)r, 4);
    }
}

static NTSTATUS RegWrite(DEV_CTX *c, ULONG reg, ULONG val);
static NTSTATUS RegRead(DEV_CTX *c, ULONG reg, ULONG *val);

static NTSTATUS Upd(DEV_CTX *c, ULONG reg, ULONG mask, ULONG val)
{
    ULONG old; NTSTATUS st = RegRead(c, reg, &old);
    if (NT_SUCCESS(st)) st = RegWrite(c, reg, (old & ~mask) | (val & mask));
    return st;
}
static VOID KeyUnlock(DEV_CTX *c) { RegWrite(c, 0x40, 0x55); RegWrite(c, 0x40, 0xAA); }
static VOID KeyLock(DEV_CTX *c) { RegWrite(c, 0x40, 0xCC); RegWrite(c, 0x40, 0x33); }

/* Linux cs35l41 otp_map_1 (OTPID 0x08): reg, shift, size; starts at OTP word 2 bit 16 */
static const struct { ULONG Reg; UCHAR Shift, Size; } g_Otp[] = {
 {0x2030,0,4},{0x2030,7,1},{0x208C,24,6},{0x2090,14,4},{0x2090,10,4},{0x300C,11,4},{0x394C,23,2},
 {0x3950,0,7},{0x3950,8,7},{0x3950,16,8},{0x3950,24,8},{0x3954,0,7},{0x3954,8,7},{0x3954,16,8},{0x3954,24,8},
 {0x3958,0,7},{0x3958,8,7},{0x3958,16,8},{0x3958,24,8},{0x395C,0,7},{0x395C,8,7},{0x395C,16,8},{0x395C,24,8},
 {0x416C,0,8},{0x4160,0,7},{0x416C,8,8},{0x4160,16,10},{0x416C,16,12},{0x416C,28,1},
 {0x4170,0,6},{0x4170,6,1},{0x4170,8,6},{0x4170,14,1},{0x4170,16,9},{0x4360,0,5},{0x4360,6,9},
 {0x4448,0,8},{0x4448,8,8},{0x4448,16,8},{0x4448,24,8},{0x444C,0,3},
 {0x6E30,0,5},{0x6E30,8,5},{0x6E30,16,5},{0x6E30,24,5},{0x6E34,0,5},{0x6E34,8,5},{0x6E34,16,5},{0x6E34,24,5},
 {0x6E38,0,5},{0x6E38,8,5},{0x6E38,16,5},{0x6E38,24,5},{0x6E3C,0,5},{0x6E3C,8,5},{0x6E3C,16,5},{0x6E3C,24,5},
 {0x6E40,0,5},{0x6E40,8,5},{0x6E40,16,5},{0x6E40,24,5},{0x6E44,0,5},
 {0x6E48,0,10},{0x6E48,10,10},{0x6E48,20,10},{0x6E4C,0,10},{0x6E4C,10,10},{0x6E4C,20,10},{0x6E50,0,10},{0x6E50,10,10},{0x6E50,20,10},
 {0x6E54,0,10},{0x6E54,10,10},{0x6E54,20,10},{0x6E58,0,10},{0x6E58,10,10},{0x6E58,20,10},{0x6E5C,0,10},{0x6E5C,10,10},{0x6E5C,20,10},
 {0x6E60,0,10},{0x6E60,10,10},{0x6E60,20,10},{0x6E64,0,10},
 {0x7418,7,5},{0x741C,0,5},{0x741C,11,4},{0x741C,19,4},{0x7434,17,1},{0x7434,18,7},{0x7068,0,9},{0x410C,7,1},{0x400C,0,7},
 {0,0,1},{0x17040,0,8},{0x17040,8,8},{0x17040,16,8},{0x17040,24,8},{0x17044,0,24} };

static NTSTATUS ApplyOtp(DEV_CTX *c)
{
    ULONG mem[33], id = 0, i, w = 2, b = 16; NTSTATUS st = RegRead(c, 0x10, &id);
    if (!NT_SUCCESS(st)) return st;
    if (id != 8) return STATUS_NOT_SUPPORTED;
    mem[32] = 0;
    for (i = 0; i < 32; i++) { st = RegRead(c, 0x400 + 4 * i, &mem[i]); if (!NT_SUCCESS(st)) return st; }
    for (i = 0; i < RTL_NUMBER_OF(g_Otp) && w < 32; i++) {
        ULONG s = g_Otp[i].Size; ULONG64 v;
        if (b + s - 1 >= 32) { ULONG hb = b + s - 32; v = ((ULONG64)mem[w] >> b) | (((ULONG64)mem[w + 1] & ((1ULL << hb) - 1)) << (32 - b)); w++; b = hb; }
        else { v = ((ULONG64)mem[w] >> b) & ((1ULL << s) - 1); b += s; }
        if (b == 32) { b = 0; w++; }
        if (g_Otp[i].Reg) {
            ULONG m = (ULONG)(((1ULL << s) - 1) << g_Otp[i].Shift);
            st = Upd(c, g_Otp[i].Reg, m, (ULONG)(v << g_Otp[i].Shift));
            if (!NT_SUCCESS(st)) return st;
        }
    }
    return STATUS_SUCCESS;
}

/*
 * Linux cs35l41 bring-up for a revB2 part with internal boost (alioth DT: 1000 nH, 15 uF, 4000 mA), ASP as I2S slave,
 * 16-bit slots, 48 kHz, PLL from SCLK 1.536 MHz. Amp0 plays ASPRX1 (left), amp1 ASPRX2 (right). GLOBAL_EN is set
 * without a clock; the amp finishes power-up (PUP_DONE, PLL lock) by itself when the first stream starts SCLK.
 */
static NTSTATUS AmpInit(DEV_CTX *c, ULONG gain)
{
    static const ULONG errata[][2] = { {0x4100,0},{0x4310,0},{0x4400,0},{0x381C,0x51},{0x2BC20E0,0},{0x2BC2020,0},
                                       {0x2018,0},{0x6C04,0},{0x4C28,0},{0x4C2C,0} };
    ULONG v = 0, i, ch = (c->Info.Uid == '1') ? 1u : 0u; NTSTATUS st;
    c->Step = 1; st = RegRead(c, 0, &v);                        /* DEVID: is the chip answering at all? */
    if (!NT_SUCCESS(st)) return st;
    c->Step = 2; st = RegWrite(c, 0x20, 0x5A000000);            /* SFT_RESET */
    if (!NT_SUCCESS(st)) return st;
    Delay(3000);
    for (i = 0; i < 50; i++) { if (NT_SUCCESS(RegRead(c, 0x1001C, &v)) && (v & 2)) break; Delay(2000); }  /* OTP_BOOT_DONE */
    c->Step = 3 + (i << 8); if (i == 50) return STATUS_IO_TIMEOUT;
    KeyUnlock(c);
    for (i = 0; i < RTL_NUMBER_OF(errata); i++) RegWrite(c, errata[i][0], errata[i][1]);
    KeyLock(c);
    c->Step = 4 + (i << 8); KeyUnlock(c); st = ApplyOtp(c); KeyLock(c);
    if (!NT_SUCCESS(st)) return st;
    c->Step = 5 + (i << 8);
    RegWrite(c, 0x2BC1000, 0);                                  /* halo DSP core held */
    RegWrite(c, 0x10110, 0x7FFCFE3F);                           /* IRQ1_MASK1 default */
    RegWrite(c, 0x3810, 0x2424);                                /* boost k1/k2 */
    Upd(c, 0x3814, 0xFF03, 0x7500);                             /* slope, lbst 1000 nH */
    Upd(c, 0x3808, 0x7F, 0x40);                                 /* peak current 4000 mA */
    Upd(c, 0x480C, 3, 3);                                       /* SDOUT hi-z */
    Upd(c, 0x4808, 0xFFFF0755u, (16u << 24) | (16u << 16) | 0x200);  /* I2S, slave, 16-bit slots */
    Upd(c, 0x4840, 0x3F, 16);                                   /* RX word length */
    RegWrite(c, 0x4820, 0x100);                                 /* RX1 = slot 0, RX2 = slot 1 */
    Upd(c, 0x2C0C, 0x1F, 3);                                    /* 48 kHz */
    Upd(c, 0x4C00, 0x7F, 8 + ch);                               /* DAC <- ASPRX1 / ASPRX2 */
    Upd(c, 0x4800, 0x30000, 0x30000);                           /* ASPRX1/2 enable */
    Upd(c, 0x2C04, 0x800, 0x800); Upd(c, 0x2C04, 0x7E0, 0x1Bu << 5); Upd(c, 0x2C04, 0x10, 0);
    Upd(c, 0x2C04, 7, 0); Upd(c, 0x2C04, 0x800, 0); Upd(c, 0x2C04, 0x10, 0x10);   /* PLL <- SCLK 1.536 MHz */
    Upd(c, 0x6C04, 0x3E0, (gain > 20 ? 20 : gain) << 5);       /* analog PCM gain (0.5 dB + 1 dB/step) */
    Upd(c, 0x2018, 0x31, 0x21);                                 /* boost + amp enable */
    KeyUnlock(c); RegWrite(c, 0x2084, 0x002F1AA0); KeyLock(c);  /* pup patch */
    st = Upd(c, 0x2014, 1, 1);                                  /* GLOBAL_EN */
    for (i = 0; i < 5; i++) { if (NT_SUCCESS(RegRead(c, 0x10010, &v)) && (v & 0x01000000)) break; Delay(2000); }
    if (v & 0x01000000) RegWrite(c, 0x10010, 0x01000000);
    RegWrite(c, 0x2024, 0);                                     /* AMP_OUT_MUTE off */
    return st;
}

/* ---------------------------------------------------------------- v6: speaker protection program (HALO DSP)
 * File formats and register use as in Linux cs_dsp.c / cs35l41-lib.c (HALO): WMFW v3 = blocks {type << 24 | offset, length},
 * WMDR = blocks {offset16, type16, algorithm, version, rate, length}. The bytes go to the DSP memory in file order. */
#define HALO_DIR      L"\\SystemRoot\\System32\\drivers\\DriverData\\f3proj\\cs35l41\\"
#define XM_PACK       0x02000000u
#define YM_PACK       0x02C00000u
#define PM_PACK       0x03800000u
#define XM_WORD       0x02800000u
#define YM_WORD       0x03400000u
#define HALO_CTRL     0x02B80000u
#define HALO_CORE     (HALO_CTRL + 0x41000u)
#define HALO_MPU      (HALO_CTRL + 0x43000u)
#define ALG_CSPL      0xCDu         /* the protection algorithm */
#define ALG_MAX       8
#define HALO_GAIN     18            /* stock mixer: AMP PCM Gain 18 */
#define FILE_MAX_LEN  (256 * 1024)

typedef struct _BLOB { UCHAR *P; ULONG Len; } BLOB;
typedef struct _HALO_ALG { ULONG Id, Xm, Ym; } HALO_ALG;

static ULONG Le32(const UCHAR *p) { return p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) | ((ULONG)p[3] << 24); }
static ULONG Le16(const UCHAR *p) { return p[0] | ((ULONG)p[1] << 8); }

static VOID BlobFree(BLOB *b) { if (b->P) ExFreePoolWithTag(b->P, 'hmA3'); b->P = NULL; b->Len = 0; }

static NTSTATUS BlobRead(PCWSTR name, BLOB *b)
{
    DECLARE_UNICODE_STRING_SIZE(path, 128); OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    FILE_STANDARD_INFORMATION fi; LARGE_INTEGER zero = { 0 };
    b->P = NULL; b->Len = 0;
    st = RtlUnicodeStringPrintf(&path, L"%ws%ws", HALO_DIR, name);
    if (!NT_SUCCESS(st)) return st;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                      FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    st = ZwQueryInformationFile(h, &io, &fi, sizeof(fi), FileStandardInformation);
    if (NT_SUCCESS(st) && (fi.EndOfFile.QuadPart < 4 || fi.EndOfFile.QuadPart > FILE_MAX_LEN)) st = STATUS_FILE_INVALID;
    if (NT_SUCCESS(st)) {
        b->Len = fi.EndOfFile.LowPart; b->P = (UCHAR *)ExAllocatePool2(POOL_FLAG_PAGED, b->Len, 'hmA3');
        st = b->P ? ZwReadFile(h, NULL, NULL, NULL, &io, b->P, b->Len, &zero, NULL) : STATUS_INSUFFICIENT_RESOURCES;
        if (NT_SUCCESS(st) && io.Information != b->Len) st = STATUS_FILE_INVALID;
        if (!NT_SUCCESS(st)) BlobFree(b);
    }
    ZwClose(h);
    return st;
}

static NTSTATUS BurstWrite(DEV_CTX *c, ULONG reg, const UCHAR *p, ULONG len)
{
    if ((reg | len) & 3) return STATUS_FILE_INVALID;
    while (len) {
        WDF_MEMORY_DESCRIPTOR md; ULONG_PTR done = 0; NTSTATUS st; ULONG n = len < HALO_CHUNK ? len : HALO_CHUNK;
        c->Burst[0] = (UCHAR)(reg >> 24); c->Burst[1] = (UCHAR)(reg >> 16); c->Burst[2] = (UCHAR)(reg >> 8); c->Burst[3] = (UCHAR)reg;
        RtlCopyMemory(c->Burst + 4, p, n);
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&md, c->Burst, 4 + n);
        st = WdfIoTargetSendWriteSynchronously(c->I2c, NULL, &md, NULL, NULL, &done);
        if (!NT_SUCCESS(st)) return st;
        reg += n; p += n; len -= n;
    }
    return STATUS_SUCCESS;
}

/* v3 algorithm block: id, name (u8 length), description (u16 length), count, then {offset16, type16, size, u8 name length, name ...} */
static BOOLEAN FindCoef(const UCHAR *b, ULONG len, ULONG alg, const char *name, ULONG *word)
{
    ULONG q, n, sz, nl = (ULONG)strlen(name);
    if (len < 16 || Le32(b) != alg) return FALSE;
    q = 4 + ((b[4] + 4u) & ~3u); if (q + 2 > len) return FALSE;
    q += (Le16(b + q) + 5u) & ~3u; if (q + 4 > len) return FALSE;
    for (n = Le32(b + q), q += 4; n && q + 9 <= len; n--, q += 8 + sz) {
        sz = Le32(b + q + 4); if (sz > len - q - 8) return FALSE;
        if (b[q + 8] == nl && nl < sz && Le16(b + q + 2) == 5 && RtlEqualMemory(b + q + 9, name, nl)) { *word = Le16(b + q); return TRUE; }
    }
    return FALSE;
}

static const HALO_ALG *FindAlg(const HALO_ALG *a, ULONG n, ULONG id)
{
    for (; n; n--, a++) if (a->Id == id) return a;
    return NULL;
}

#define TRY(x) do { st = (x); if (!NT_SUCCESS(st)) return st; } while (0)
static NTSTATUS HaloStart(DEV_CTX *c, const BLOB *fw, const BLOB *tune, ULONG calR)
{
    static const ULONG src[6] = { 0x18, 0x19, 0x28, 0x29, 0x3A, 0x3B };    /* DSP RX3..8: V, I, battery, boost, temperature monitors */
    static const char *const cal[4] = { "CAL_AMBIENT", "CAL_R", "CAL_STATUS", "CAL_CHECKSUM" };
    static const UCHAR acc[5] = { 0x00, 0x04, 0x08, 0x0C, 0x14 };
    ULONG calv[4], calw[4] = { 0 }, o, i, k, l, t, v, n, ch = (c->Info.Uid == '1') ? 1u : 0u, have = 0;
    HALO_ALG alg[ALG_MAX + 1]; const HALO_ALG *a; NTSTATUS st; const UCHAR *p;
    calv[0] = 30; calv[1] = calR; calv[2] = 1; calv[3] = calR + 1;
    if (fw->Len < 48 || !RtlEqualMemory(fw->P, "WMFW", 4) || fw->P[10] != 4 || Le32(fw->P + 4) > fw->Len ||
        tune->Len < 36 || !RtlEqualMemory(tune->P, "WMDR", 4) || (Le32(tune->P + 4) & 0xFFFFFF) > tune->Len) return STATUS_FILE_INVALID;

    /* DAC input off, amp off, core stopped and reset */
    c->Info.HaloStep = 10;
    TRY(Upd(c, 0x4C00, 0x7F, 0)); TRY(Upd(c, 0x2014, 1, 0)); Delay(5000);
    TRY(RegWrite(c, HALO_CORE, 0)); TRY(RegWrite(c, HALO_CTRL + 0x10, 1)); Delay(2000);
    for (i = 0; i < 8; i++) { TRY(RegWrite(c, HALO_CTRL + 0x80 + 8 * i, 1)); TRY(RegWrite(c, HALO_CTRL + 0x280 + 8 * i, 1)); }  /* fs errata */

    c->Info.HaloStep = 11;
    for (o = Le32(fw->P + 4); o + 8 <= fw->Len; o += 8 + l) {
        t = Le32(fw->P + o); l = Le32(fw->P + o + 4); p = fw->P + o + 8;
        if (l > fw->Len - o - 8) return STATUS_FILE_INVALID;
        switch (t >> 24) {
        case 0x10: TRY(BurstWrite(c, PM_PACK + (t & 0xFFFFFF) * 5, p, l)); break;
        case 0x11: TRY(BurstWrite(c, (XM_PACK + (t & 0xFFFFFF) * 3) & ~3u, p, l)); break;
        case 0x12: TRY(BurstWrite(c, (YM_PACK + (t & 0xFFFFFF) * 3) & ~3u, p, l)); break;
        case 0xF2: for (i = 0; i < 4; i++) if (FindCoef(p, l, ALG_CSPL, cal[i], &calw[i])) have |= 1u << i; break;
        case 0xFE: case 0xFF: break;                                     /* name, info text */
        default: return STATUS_FILE_INVALID;
        }
    }

    /* algorithm table in XM: {core, revision, vendor, id, version, xm base, size, ym base, size, count}, then {id, version, xm, size, ym, size} */
    c->Info.HaloStep = 12;
    TRY(RegRead(c, XM_WORD + 4 * 3, &alg[0].Id)); TRY(RegRead(c, XM_WORD + 4 * 5, &alg[0].Xm)); TRY(RegRead(c, XM_WORD + 4 * 7, &alg[0].Ym));
    TRY(RegRead(c, XM_WORD + 4 * 9, &n));
    if (n == 0 || n > ALG_MAX) return STATUS_FILE_INVALID;
    for (i = 0; i < n; i++) {
        k = XM_WORD + 4 * (10 + 6 * i);
        TRY(RegRead(c, k, &alg[i + 1].Id)); TRY(RegRead(c, k + 8, &alg[i + 1].Xm)); TRY(RegRead(c, k + 16, &alg[i + 1].Ym));
    }
    n++;

    c->Info.HaloStep = 13;
    for (o = Le32(tune->P + 4) & 0xFFFFFF; o + 20 <= tune->Len; o += 20 + ((l + 3) & ~3u)) {
        k = Le16(tune->P + o); t = Le16(tune->P + o + 2); l = Le32(tune->P + o + 16); p = tune->P + o + 20;
        if (l > tune->Len - o - 20) return STATUS_FILE_INVALID;
        if ((t >> 8) >= 0xFC) continue;                                  /* text, metadata */
        a = FindAlg(alg, n, Le32(tune->P + o + 4)); if (!a) return STATUS_FILE_INVALID;
        switch (t) {
        case 0x11: v = ((XM_PACK + a->Xm * 3) & ~3u) + k; break;
        case 0x12: v = ((YM_PACK + a->Ym * 3) & ~3u) + k; break;
        case 0x05: v = XM_WORD + a->Xm * 4 + k; break;
        case 0x06: v = YM_WORD + a->Ym * 4 + k; break;
        default: return STATUS_FILE_INVALID;
        }
        TRY(BurstWrite(c, v, p, l));
    }

    c->Info.HaloStep = 14;
    a = FindAlg(alg, n, ALG_CSPL); if (!a || have != 0xF) return STATUS_FILE_INVALID;
    if (calR) for (i = 0; i < 4; i++) TRY(RegWrite(c, XM_WORD + 4 * (a->Xm + calw[i]), calv[i]));

    /* memory protection open for the core, inputs, monitors, gain; then start */
    c->Info.HaloStep = 15;
    TRY(RegWrite(c, HALO_MPU + 0x140, 0x5555)); TRY(RegWrite(c, HALO_MPU + 0x140, 0xAAAA));
    for (k = 0; k < 4; k++) for (i = 0; i < 5; i++) TRY(RegWrite(c, HALO_MPU + 0x18 * k + acc[i], 0xFFFFFFFF));
    TRY(RegWrite(c, HALO_MPU + 0x140, 0));
    TRY(RegWrite(c, 0x4C40, 8 + ch)); TRY(RegWrite(c, 0x4C44, 8 + ch));   /* audio in: ASPRX1 / ASPRX2 */
    for (i = 0; i < 6; i++) TRY(RegWrite(c, 0x4C48 + 4 * i, src[i]));
    TRY(Upd(c, 0x2018, 0x3700, 0x3700));                                 /* VP, VBST, temperature, V, I monitors on */
    TRY(Upd(c, 0x6C04, 0x3E0, HALO_GAIN << 5));
    TRY(RegWrite(c, HALO_CORE, 0x201)); TRY(RegWrite(c, HALO_CORE, 0x001));

    c->Info.HaloStep = 16;
    for (i = 0, v = 0; i < 25 && v != 2; i++) { Delay(2000); TRY(RegRead(c, XM_WORD + 4 * alg[0].Xm, &v)); }   /* HALO_STATE: 2 = running */
    if (v != 2) return STATUS_IO_TIMEOUT;
    TRY(RegRead(c, XM_WORD + 4 * (a->Xm + 3), &v)); if (v) return STATUS_UNSUCCESSFUL;       /* CSPL_ERRORNO */
    TRY(Upd(c, 0x4C00, 0x7F, 0x32)); TRY(Upd(c, 0x2014, 1, 1));          /* DAC <- DSP TX1, GLOBAL_EN */
    c->Info.HaloStep = 0; c->Info.HaloCalR = calR;
    return STATUS_SUCCESS;
}

/* Lock held, amp initialized. Any failure leaves the amp on the direct path. */
static NTSTATUS HaloLoad(DEV_CTX *c)
{
    BLOB fw, tune, cal; ULONG calR = 0; BOOLEAN one = c->Info.Uid == '1'; NTSTATUS st; ULONGLONG t0 = KeQueryInterruptTime();
    c->Info.HaloStep = 1; c->Info.HaloCalR = 0;
    st = BlobRead(L"spk-prot.wmfw", &fw);
    if (!NT_SUCCESS(st)) return st;
    c->Info.HaloStep = 2;
    st = BlobRead(one ? L"amp1.bin" : L"amp0.bin", &tune);
    if (NT_SUCCESS(st)) {
        if (NT_SUCCESS(BlobRead(one ? L"cal1.bin" : L"cal0.bin", &cal))) {
            calR = Le32(cal.P); if (calR < 4000 || calR > 20000) calR = 0;   /* about 2.9 .. 14 ohm */
            BlobFree(&cal);
        }
        st = HaloStart(c, &fw, &tune, calR);
        if (!NT_SUCCESS(st)) { ULONG step = c->Info.HaloStep; (void)AmpInit(c, c->Gain); c->Info.HaloStep = step; }
        BlobFree(&tune);
    }
    BlobFree(&fw);
    c->Info.HaloMs = (ULONG)((KeQueryInterruptTime() - t0) / 10000);
    return st;
}

VOID AmpHaloTimer(WDFTIMER t)
{
    DEV_CTX *c = GetCtx((WDFDEVICE)WdfTimerGetParentObject(t)); NTSTATUS st;
    if (c->Down) return;
    WdfWaitLockAcquire(c->Lock, NULL);
    st = c->Info.HaloStatus = HaloLoad(c);
    WdfWaitLockRelease(c->Lock);
    if (!NT_SUCCESS(st) && c->Info.HaloStep >= 10 && st != STATUS_FILE_INVALID && !c->Down && ++c->HaloTries < 3)
        WdfTimerStart(t, WDF_REL_TIMEOUT_IN_MS(2000));                   /* bus trouble: again */
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG cfg;
    KeInitializeEvent(&g_ResetEvt, NotificationEvent, FALSE);
    WDF_DRIVER_CONFIG_INIT(&cfg, AmpDeviceAdd);
    return WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}

NTSTATUS AmpDeviceAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp; WDF_OBJECT_ATTRIBUTES attr; WDF_IO_QUEUE_CONFIG q;
    WDFDEVICE dev; DEV_CTX *c; NTSTATUS st; WCHAR id[128]; ULONG len = 0; DEVPROPTYPE t;
    WDF_DEVICE_PROPERTY_DATA pd; DECLARE_UNICODE_STRING_SIZE(link, 32);
    UNREFERENCED_PARAMETER(drv);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = AmpPrepare;
    pnp.EvtDeviceD0Entry = AmpD0Entry;
    pnp.EvtDeviceD0Exit = AmpD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, DEV_CTX);
    st = WdfDeviceCreate(&init, &attr, &dev);
    if (!NT_SUCCESS(st)) return st;
    c = GetCtx(dev);
    st = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &c->Lock);
    if (!NT_SUCCESS(st)) return st;
    {
        WDF_TIMER_CONFIG tc; WDF_OBJECT_ATTRIBUTES ta;
        WDF_TIMER_CONFIG_INIT(&tc, AmpRetryTimer); tc.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&ta); ta.ParentObject = dev; ta.ExecutionLevel = WdfExecutionLevelPassive;
        if (!NT_SUCCESS(WdfTimerCreate(&tc, &ta, &c->Retry))) c->Retry = NULL;
        WDF_TIMER_CONFIG_INIT(&tc, AmpHaloTimer); tc.AutomaticSerialization = FALSE;
        if (!NT_SUCCESS(WdfTimerCreate(&tc, &ta, &c->Halo))) c->Halo = NULL;
    }

    c->Info.Uid = '?'; c->Info.HaloStatus = STATUS_PENDING;
    WDF_DEVICE_PROPERTY_DATA_INIT(&pd, &DEVPKEY_Device_InstanceId);
    RtlZeroMemory(id, sizeof(id));
    if (NT_SUCCESS(WdfDeviceQueryPropertyEx(dev, &pd, sizeof(id) - sizeof(WCHAR), id, &len, &t)) && len >= 2 * sizeof(WCHAR))
        c->Info.Uid = id[len / sizeof(WCHAR) - 2];  /* last char before the terminating NUL */
    RtlUnicodeStringPrintf(&link, L"\\DosDevices\\F3Amp%wc", (WCHAR)c->Info.Uid);
    st = WdfDeviceCreateSymbolicLink(dev, &link);
    if (!NT_SUCCESS(st)) return st;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&q, WdfIoQueueDispatchSequential);
    q.EvtIoDeviceControl = AmpIoctl;
    q.PowerManaged = WdfFalse;
    return WdfIoQueueCreate(dev, &q, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
}

NTSTATUS AmpPrepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST xl)
{
    DEV_CTX *c = GetCtx(dev); ULONG i, n = WdfCmResourceListGetCount(xl);
    WDF_IO_TARGET_OPEN_PARAMS op; DECLARE_UNICODE_STRING_SIZE(path, RESOURCE_HUB_PATH_SIZE); NTSTATUS st;
    UNREFERENCED_PARAMETER(raw);
    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(xl, i);
        if (d && d->Type == CmResourceTypeConnection && d->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            d->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C && !c->HaveConn) {
            c->ConnId.LowPart = d->u.Connection.IdLowPart; c->ConnId.HighPart = d->u.Connection.IdHighPart; c->HaveConn = TRUE;
        }
    }
    c->Info.HaveI2c = c->HaveConn;
    if (!c->HaveConn) { c->Info.OpenStatus = STATUS_NOT_FOUND; return STATUS_SUCCESS; }  /* stay up for diagnostics */
    st = EnableSe3(&c->Info);
    if (!NT_SUCCESS(st)) { c->Info.OpenStatus = st; return STATUS_SUCCESS; }  /* never touch an unclocked SE3 */
    st = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, c->ConnId.LowPart, c->ConnId.HighPart);
    if (NT_SUCCESS(st)) st = WdfIoTargetCreate(dev, WDF_NO_OBJECT_ATTRIBUTES, &c->I2c);
    if (NT_SUCCESS(st)) {
        WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&op, &path, GENERIC_READ | GENERIC_WRITE);
        st = WdfIoTargetOpen(c->I2c, &op);
        if (!NT_SUCCESS(st)) { WdfObjectDelete(c->I2c); c->I2c = NULL; }
    }
    c->Info.OpenStatus = st;
    return STATUS_SUCCESS;
}

static NTSTATUS TryInit(DEV_CTX *c)
{
    NTSTATUS st;
    WdfWaitLockAcquire(c->Lock, NULL);
    c->Step = 0; st = AmpInit(c, c->Gain); c->Attempts++;
    c->Info.InitStatus = st; c->Info.InitCount = (c->Step & 0xFFFF) | (c->Attempts << 16);
    WdfWaitLockRelease(c->Lock);
    return st;
}

/* amp1 has NACKed through the whole D0 entry at boot: keep retrying every 2 s for a minute */
VOID AmpRetryTimer(WDFTIMER t)
{
    DEV_CTX *c = GetCtx((WDFDEVICE)WdfTimerGetParentObject(t));
    if (c->Down) return;
    if (NT_SUCCESS(TryInit(c))) { if (c->Halo && !c->Down) WdfTimerStart(c->Halo, WDF_REL_TIMEOUT_IN_MS(50)); }
    else if (c->Attempts < 33 && !c->Down) WdfTimerStart(t, WDF_REL_TIMEOUT_IN_MS(2000));
}

NTSTATUS AmpD0Exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    DEV_CTX *c = GetCtx(dev);
    UNREFERENCED_PARAMETER(target);
    /* v7: hibernation ends with a cold start, gpio114 holds both amps in reset again. The next D0 entries pulse it once more
     * (in a system transition both amps go down before either comes back; not for one amp alone, the line is shared). */
    if (WdfDeviceGetSystemPowerAction(dev) == PowerActionHibernate) {
        KeClearEvent(&g_ResetEvt);
        InterlockedExchange(&g_ResetDone, 0);
    }
    c->Down = TRUE;                                  /* the callbacks no longer re-arm the timers */
    if (c->Retry) WdfTimerStop(c->Retry, TRUE);
    if (c->Halo) WdfTimerStop(c->Halo, TRUE);
    c->Info.HaloStatus = STATUS_PENDING;
    return STATUS_SUCCESS;
}

NTSTATUS AmpD0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    DEV_CTX *c = GetCtx(dev); WDFKEY k; DECLARE_CONST_UNICODE_STRING(vn, L"InitSeq");
    ULONG len = 0, type = 0, done = 0; PULONG seq; NTSTATUS st;
    UNREFERENCED_PARAMETER(prev);
    c->HaloTries = 0; c->Down = FALSE;

    /* both amps share the reset line and their D0 entries run in parallel: the first one pulses it, the other waits */
    if (InterlockedCompareExchange(&g_ResetDone, 1, 0) == 0) {
        SetReset(0, NULL, NULL); Delay(2000);
        SetReset(1, &c->Info.ResetCfg, &c->Info.ResetIo); Delay(3000);  /* >1.5 ms before the first I2C access */
        KeSetEvent(&g_ResetEvt, IO_NO_INCREMENT, FALSE);
    } else {
        LARGE_INTEGER to; to.QuadPart = -10LL * 1000 * 1000;  /* 1 s */
        KeWaitForSingleObject(&g_ResetEvt, Executive, KernelMode, FALSE, &to);
    }
    c->Info.InitStatus = 0; c->Info.InitCount = 0;
    if (c->I2c && !NT_SUCCESS(EnableSe3(&c->Info))) { c->Info.InitStatus = c->Info.ClkStatus; return STATUS_SUCCESS; }
    MuxI2sPins();
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(dev, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &k)))
        k = NULL;
    if (c->I2c) {
        ULONG n; DECLARE_CONST_UNICODE_STRING(gn, L"AmpGain");
        c->Gain = 20; c->Attempts = 0;
        if (k) WdfRegistryQueryULong(k, &gn, &c->Gain);
        for (n = 0; n < 3 && !NT_SUCCESS(TryInit(c)); n++) Delay(20000);
        if (NT_SUCCESS(c->Info.InitStatus)) { if (c->Halo) WdfTimerStart(c->Halo, WDF_REL_TIMEOUT_IN_MS(50)); }
        else if (c->Retry) WdfTimerStart(c->Retry, WDF_REL_TIMEOUT_IN_MS(2000));
    }
    if (!k) return STATUS_SUCCESS;
    st = WdfRegistryQueryValue(k, &vn, 0, NULL, &len, &type);
    if ((st == STATUS_BUFFER_OVERFLOW || NT_SUCCESS(st)) && type == REG_BINARY && len >= 8 && len <= 64 * 1024) {
        seq = (PULONG)ExAllocatePool2(POOL_FLAG_PAGED, len, 'pmA3');
        if (seq) {
            if (NT_SUCCESS(WdfRegistryQueryValue(k, &vn, len, seq, NULL, NULL))) {
                WdfWaitLockAcquire(c->Lock, NULL);
                st = RunSeq(c, seq, len / 8, &done);
                if (NT_SUCCESS(c->Info.InitStatus)) c->Info.InitStatus = st;
                WdfWaitLockRelease(c->Lock);
            }
            ExFreePoolWithTag(seq, 'pmA3');
        }
    }
    WdfRegistryClose(k);
    return STATUS_SUCCESS;  /* never fail D0 on amp trouble: keep the debug interface alive */
}

VOID AmpIoctl(WDFQUEUE q, WDFREQUEST req, size_t outLen, size_t inLen, ULONG code)
{
    DEV_CTX *c = GetCtx(WdfIoQueueGetDevice(q)); NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    PVOID in = NULL, out = NULL; size_t got; ULONG_PTR info = 0; ULONG done = 0;
    UNREFERENCED_PARAMETER(outLen);

    if (inLen) { st = WdfRequestRetrieveInputBuffer(req, 4, &in, &got); if (!NT_SUCCESS(st)) goto fin; inLen = got; }
    WdfWaitLockAcquire(c->Lock, NULL);
    switch (code) {
    case IOCTL_AMP_READ:
        if (inLen < 4) { st = STATUS_INVALID_PARAMETER; break; }
        st = WdfRequestRetrieveOutputBuffer(req, 4, &out, &got);
        if (NT_SUCCESS(st)) st = RegRead(c, *(ULONG *)in, (ULONG *)out);
        if (NT_SUCCESS(st)) info = 4;
        break;
    case IOCTL_AMP_WRITE:
        if (inLen < 8) { st = STATUS_INVALID_PARAMETER; break; }
        st = RegWrite(c, ((ULONG *)in)[0], ((ULONG *)in)[1]);
        break;
    case IOCTL_AMP_SEQ:
        if (inLen < 8) { st = STATUS_INVALID_PARAMETER; break; }
        st = RunSeq(c, (ULONG *)in, (ULONG)(inLen / 8), &done);
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(req, 4, &out, &got))) { *(ULONG *)out = done; info = 4; }
        break;
    case IOCTL_AMP_RESET:
        if (inLen < 4) { st = STATUS_INVALID_PARAMETER; break; }
        st = SetReset(*(ULONG *)in, &c->Info.ResetCfg, &c->Info.ResetIo);
        if (NT_SUCCESS(st) && *(ULONG *)in) Delay(3000);
        break;
    case IOCTL_AMP_INFO:
        st = WdfRequestRetrieveOutputBuffer(req, AMP_INFO_V5_SIZE, &out, &got);
        if (NT_SUCCESS(st)) { info = got < sizeof(AMP_INFO) ? AMP_INFO_V5_SIZE : sizeof(AMP_INFO); RtlCopyMemory(out, &c->Info, info); }
        break;
    }
    WdfWaitLockRelease(c->Lock);
fin:
    WdfRequestCompleteWithInformation(req, st, info);
}


