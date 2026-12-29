/*
 * f3wdt - Poco F3 (alioth) hardware watchdog: resets the phone when Windows hangs (2026-12-10/11).
 *
 * v4 uses the PM8150 PMIC watchdog (PON block, SID 0 0x0800): if it is not petted, the PMIC itself performs a
 * DVDD hard reset - the same reset as a long press of the power key - whatever state the SoC is in.
 * (v1-v3 used the SoC's APSS watchdog; its bite is caught by TrustZone and only froze the phone. The APSS
 * watchdog in ACPI \_SB.WDT0's _CRS is now only forced off.)
 *
 * PON PMIC_WD registers (pm8916_wdt / downstream qpnp-pon layout, verified live 2026-12-11):
 *   0x54 S1_TIMER (s)  0x55 S2_TIMER  0x56 S2_CTL (reset type: 0x08 DVDD hard reset, as KPDPWR 0x42)
 *   0x57 S2_CTL2 (bit7 enable)  0x58 PET (bit0)
 *   Reset defaults 1F 01 01 00: a PMIC reset (watchdog, power key, normal restart) clears the enable bit,
 *   so an armed watchdog never survives into the next boot (no boot loop).
 * Access (v7): through the SPMI bus owner qcspmi and its lock (common\f3spmi.h), so our transactions no longer mix
 *   with its own on the PON channel. The arbiter's channel is used directly (SPMI PMIC arbiter v5: PON ppid 0x008 has
 *   an apid owned by EE 0; writes through chnls 0x0C600000 + 0x10000 * apid, reads through obsrvr 0x0E600000 +
 *   0x80 * apid) only where the watchdog must not depend on another driver: until qcspmi can be opened, at a bug check
 *   (another CPU may be frozen inside the lock), and if qcspmi reports an error. STATUS.SharedLock tells which.
 *
 * Behaviour:
 *   - D0Entry arms the PMIC watchdog (TimeoutSec) and a periodic DPC-level timer pets it every PetMs.
 *   - Supervised mode (IOCTL, off by default): pets also need a user-mode heartbeat within SuperviseMs.
 *   - IRP_MJ_SHUTDOWN: pets stop, so a shutdown/restart that hangs is reset after TimeoutSec.
 *   - Bug check (v9): the watchdog is set to 127 s and petted with every piece of the dump that is written, so a dump is
 *     not cut off, but a phone that hangs in it or after it still comes back. (v4-v8 switched it off.)
 *   - Hibernation (v9): on the way down it stays armed with 127 s, for writing the image and powering off. Powering off
 *     clears it; a kernel timer of the restored system finds that and arms it again, before the devices are resumed.
 *   - D0Exit for anything but system shutdown (disable, uninstall): the watchdog is disabled.
 * Registry (Services\f3wdt\Parameters, DWORD): Enable (1), TimeoutSec (30, 10..127), PetMs (2000),
 *   SuperviseMs (0 = off), HibStuckSec (60, 0 = off; bug check 0xF3000001 when hibernation hangs). Enable = 0 is the offline way out.
 * IOCTLs on \\.\F3Wdt (administrators only: INF Security "D:P(A;;GA;;;SY)(A;;GA;;;BA)"):
 *   0x8F3D2000 STATUS     out F3WDT_STATUS
 *   0x8F3D2004 RESET_NOW  in ULONG 'RST!' (0x21545352): PMIC watchdog reset within ~2 s
 *   0x8F3D2008 HEARTBEAT  (no data)
 *   0x8F3D200C SUPERVISE  in ULONG ms (0 = off, else >= 10000)
 *   0x8F3D2010 ARM        in ULONG 0/1 (runtime disarm/arm, not persistent)
 *   0x8F3D2014 NEXT_BOOT  in ULONG 0 normal, 1 recovery, 2 fastboot: what the boot loader starts after the next
 *                         restart (PON SOFT_RB_SPARE bits 7..1, as Linux qcom-pon); out ULONG: the register (v8)
 */
#include <ntddk.h>
#include <wdf.h>
#include "../common/f3spmi.h"
#include <initguid.h>
/* v5 (2026-12-13): supervision paused while the console display is off (see EvtTimer, DisplayStateCb).
 * Own instance of GUID_CONSOLE_DISPLAY_STATE (wdm.h only declares it extern unless initguid.h came first). */
DEFINE_GUID(F3_GUID_CONSOLE_DISPLAY_STATE, 0x6fe69556, 0x704a, 0x47a0, 0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47);

#define SPMI_CORE_PA   0x0C440000ULL   /* + 0x900 + 4*apid: ppid in bits 8..19 */
#define SPMI_CNFG_PA   0x0C40A000ULL   /* + 0x700 + 4*apid: owner EE in bits 0..2 */
#define SPMI_CHNLS_PA  0x0C600000ULL   /* + 0x10000 * apid: RW channel */
#define SPMI_OBS_PA    0x0E600000ULL   /* + 0x80 * apid (EE 0): observer channel */
#define SPMI_MAX_APID  512
#define PON_PPID       0x008
#define CH_CMD   0x00
#define CH_STS   0x08
#define CH_WD0   0x10
#define CH_RD0   0x18
#define PON_S1_TIMER 0x54
#define PON_S2_TIMER 0x55
#define PON_S2_CTL   0x56
#define PON_S2_CTL2  0x57
#define PON_PET      0x58
#define S2_EN        0x80
#define RESET_DVDD_HARD 0x08
#define PON_SOFT_RB_SPARE 0x8F   /* boot loader reads the restart reason here, bits 7..1 (PM8150 = gen 2 layout) */

#define APSS_EN  0x08

#define IOCTL_F3WDT_STATUS    0x8F3D2000u
#define IOCTL_F3WDT_RESET_NOW 0x8F3D2004u
#define IOCTL_F3WDT_HEARTBEAT 0x8F3D2008u
#define IOCTL_F3WDT_SUPERVISE 0x8F3D200Cu
#define IOCTL_F3WDT_ARM       0x8F3D2010u
#define IOCTL_F3WDT_NEXT_BOOT 0x8F3D2014u
#define RESET_MAGIC           0x21545352u  /* "RST!" */

#define MODE_OFF      0
#define MODE_RUNNING  1
#define MODE_SHUTDOWN 2
#define MODE_BUGCHECK 3
#define MODE_HIBERNATE 4   /* v9: on the way down, armed, no pets */
#define MODE_RESUME    5   /* v9: image restored, armed again, no pets until D0Entry */
#define LONG_TIMEOUT  127  /* the most the PMIC can do */

typedef struct _F3WDT_STATUS {
    ULONG     Version;
    ULONG     Mode;           /* MODE_* */
    ULONG     Enabled;        /* registry Enable */
    ULONG     TimeoutSec;
    ULONG     PetMs;
    ULONG     SuperviseMs;
    ULONG     Pets;
    ULONG     SkippedPets;    /* supervised mode: pets withheld for a missing heartbeat */
    ULONG     PonRegs;        /* PON 0x54..0x57: S1_TIMER | S2_TIMER<<8 | S2_CTL<<16 | S2_CTL2<<24 */
    ULONG     Apid;
    ULONG     SpmiErrors;     /* failed transactions (after retries) */
    ULONG     SpmiRetries;
    LONGLONG  MsSinceHeartbeat;
    /* v5 (returned when the output buffer is large enough) */
    ULONG     DisplayOff;     /* console display off (Modern Standby): supervision paused */
    ULONG     DisplayOffCount;
    ULONG     MaxGapOffMs;    /* longest heartbeat gap seen while the display was off */
    ULONG     SharedLock;     /* v7: 1 = PON accesses go through qcspmi (its lock), 0 = directly */
} F3WDT_STATUS;
#define F3WDT_STATUS_V4_SIZE FIELD_OFFSET(F3WDT_STATUS, DisplayOff)

typedef struct _DEV_CTX {
    volatile UCHAR *Apss;     /* ACPI _CRS: APSS watchdog, only forced off */
    SIZE_T   ApssLen;
    volatile UCHAR *Rw;       /* PON RW channel page */
    volatile UCHAR *Obs;      /* observer page containing the PON observer channel */
    ULONG    ObsOff;
    ULONG    Apid;
    KSPIN_LOCK SpmiLock;      /* our own direct accesses against each other */
    F3SPMI   Spmi;
    WDFWORKITEM ConnectItem;  /* v7: opens qcspmi once it runs (PASSIVE) */
    WDFTIMER Timer;
    ULONG    Enabled, TimeoutSec, PetMs;
    volatile LONG Mode;
    volatile LONG SuperviseMs;
    volatile LONG Pets, Skipped, SpmiErrors, SpmiRetries;
    volatile LONGLONG LastBeat;
    volatile LONG DisplayOff, DisplayOffCount, MaxGapOffMs;
    PVOID    DisplayCbHandle;
    WDFWORKITEM TripItem;     /* v6: records a supervision trip in the registry (PASSIVE) */
    volatile LONG Tripped;    /* 1 while pets are being withheld; cleared by the next pet */
    volatile LONGLONG TripGapMs;
    BOOLEAN  ShutdownRegistered;
    BOOLEAN  BugcheckRegistered;
    KBUGCHECK_REASON_CALLBACK_RECORD BcReason;
    KBUGCHECK_CALLBACK_RECORD        BcLegacy;
    KBUGCHECK_REASON_CALLBACK_RECORD BcDumpIo;   /* v9 */
    BOOLEAN  DumpIoRegistered;
    BOOLEAN  BcArmed;
    LONGLONG BcLastPet;
    KTIMER   HibTimer;        /* v9: runs from the hibernation D0Exit to the next D0Entry */
    KDPC     HibDpc;
    ULONG    HibRearmed;
    ULONG    HibStuckSec;     /* v10: Parameters\HibStuckSec */
    ULONG    HibTicks;
} DEV_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEV_CTX, Ctx)

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD EvtAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE EvtRelease;
static EVT_WDF_DEVICE_D0_ENTRY EvtD0Entry;
static EVT_WDF_DEVICE_D0_EXIT EvtD0Exit;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL EvtIoctl;
static EVT_WDF_TIMER EvtTimer;
static EVT_WDFDEVICE_WDM_IRP_PREPROCESS EvtShutdownIrp;
static KBUGCHECK_REASON_CALLBACK_ROUTINE BcReasonCb;
static KBUGCHECK_REASON_CALLBACK_ROUTINE BcDumpIoCb;
static KBUGCHECK_CALLBACK_ROUTINE BcLegacyCb;
static KDEFERRED_ROUTINE HibDpcRoutine;

static LONGLONG NowMs(void) { return (LONGLONG)(KeQueryInterruptTime() / 10000); }
static void W32(volatile UCHAR *b, ULONG off, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + off), v); }
static ULONG R32(volatile UCHAR *b, ULONG off) { return READ_REGISTER_ULONG((volatile ULONG *)(b + off)); }

static PVOID MapPa(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS p; p.QuadPart = (LONGLONG)pa;
    return MmMapIoSpaceEx(p, len, PAGE_READWRITE | PAGE_NOCACHE);
}

/* ---------------------------------------------------------------- SPMI (caller holds SpmiLock or is at bugcheck) */
static BOOLEAN WaitDone(volatile UCHAR *ch)
{
    ULONG i, s = 0;
    for (i = 0; i < 2000; i++) {
        s = R32(ch, CH_STS);
        if (s & 0xF) break;
        KeStallExecutionProcessor(1);
    }
    return s == 1;
}

static BOOLEAN PonWriteRaw(DEV_CTX *dx, UCHAR off, UCHAR v)
{
    ULONG t;
    for (t = 0; t < 4; t++) {
        W32(dx->Rw, CH_WD0, v);
        W32(dx->Rw, CH_CMD, ((ULONG)off << 4));             /* EXT_WRITEL (opcode 0), 1 byte */
        if (WaitDone(dx->Rw)) return TRUE;
        InterlockedIncrement(&dx->SpmiRetries);
    }
    InterlockedIncrement(&dx->SpmiErrors);
    return FALSE;
}

static BOOLEAN PonReadRaw(DEV_CTX *dx, UCHAR off, UCHAR n, ULONG *out)
{
    volatile UCHAR *ch = dx->Obs + dx->ObsOff;
    ULONG t;
    for (t = 0; t < 4; t++) {
        W32(ch, CH_CMD, (1u << 27) | ((ULONG)off << 4) | (ULONG)(n - 1));   /* EXT_READL */
        if (WaitDone(ch)) { *out = R32(ch, CH_RD0); return TRUE; }
        InterlockedIncrement(&dx->SpmiRetries);
    }
    InterlockedIncrement(&dx->SpmiErrors);
    return FALSE;
}

static BOOLEAN PonWrite(DEV_CTX *dx, UCHAR off, UCHAR v)
{
    KIRQL irql; BOOLEAN ok;
    if (F3SpmiWrite1(&dx->Spmi, (PON_PPID << 8) | off, v) == 0) return TRUE;
    KeAcquireSpinLock(&dx->SpmiLock, &irql);
    ok = PonWriteRaw(dx, off, v);
    KeReleaseSpinLock(&dx->SpmiLock, irql);
    return ok;
}

static BOOLEAN PonRegs(DEV_CTX *dx, ULONG *v)
{
    KIRQL irql; BOOLEAN ok;
    if (F3SpmiRead(&dx->Spmi, (PON_PPID << 8) | PON_S1_TIMER, (PUCHAR)v, 4) == 0) return TRUE;
    KeAcquireSpinLock(&dx->SpmiLock, &irql);
    ok = PonReadRaw(dx, PON_S1_TIMER, 4, v);
    KeReleaseSpinLock(&dx->SpmiLock, irql);
    return ok;
}

static BOOLEAN PonRead1(DEV_CTX *dx, UCHAR off, UCHAR *out)
{
    KIRQL irql; BOOLEAN ok; ULONG v = 0;
    if (F3SpmiRead(&dx->Spmi, (PON_PPID << 8) | off, out, 1) == 0) return TRUE;
    KeAcquireSpinLock(&dx->SpmiLock, &irql);
    ok = PonReadRaw(dx, off, 1, &v);
    KeReleaseSpinLock(&dx->SpmiLock, irql);
    *out = (UCHAR)v;
    return ok;
}

static void WdtDisable(DEV_CTX *dx) { if (dx->Rw) PonWrite(dx, PON_S2_CTL2, 0); }
static void WdtPet(DEV_CTX *dx) { if (dx->Rw) PonWrite(dx, PON_PET, 1); }

/* arm with S1 = sec seconds (bark), S2 = 1 (bite one step later), reset type DVDD hard reset */
static BOOLEAN WdtArm(DEV_CTX *dx, ULONG sec)
{
    ULONG v = 0;
    if (!dx->Rw) return FALSE;
    if (sec > 127) sec = 127;
    if (!PonWrite(dx, PON_S2_CTL2, 0) || !PonWrite(dx, PON_S2_CTL, RESET_DVDD_HARD) ||
        !PonWrite(dx, PON_S1_TIMER, (UCHAR)sec) || !PonWrite(dx, PON_S2_TIMER, 1) ||
        !PonWrite(dx, PON_PET, 1) || !PonWrite(dx, PON_S2_CTL2, S2_EN))
        return FALSE;
    return PonRegs(dx, &v) && v == ((ULONG)sec | (1u << 8) | ((ULONG)RESET_DVDD_HARD << 16) | ((ULONG)S2_EN << 24));
}

/* the same without qcspmi (it may be powered down or its lock held by a frozen CPU); caller: SpmiLock or bug check */
static BOOLEAN WdtArmRaw(DEV_CTX *dx, ULONG sec)
{
    return dx->Rw && PonWriteRaw(dx, PON_S2_CTL2, 0) && PonWriteRaw(dx, PON_S2_CTL, RESET_DVDD_HARD) &&
           PonWriteRaw(dx, PON_S1_TIMER, (UCHAR)sec) && PonWriteRaw(dx, PON_S2_TIMER, 1) &&
           PonWriteRaw(dx, PON_PET, 1) && PonWriteRaw(dx, PON_S2_CTL2, S2_EN);
}

/* ---------------------------------------------------------------- hibernation */
static VOID HibDpcRoutine(PKDPC Dpc, PVOID Context, PVOID A1, PVOID A2)
{
    DEV_CTX *dx = (DEV_CTX *)Context;
    ULONG v = 0;
    UNREFERENCED_PARAMETER(Dpc); UNREFERENCED_PARAMETER(A1); UNREFERENCED_PARAMETER(A2);
    if (dx->Mode != MODE_HIBERNATE && dx->Mode != MODE_RESUME) return;
    /* v10: a device that never finishes its power change would hold the hibernation for ever (or until the reset, which says
     * nothing): crash instead, the dump shows who it waits for. Seconds with DPCs running, 0 = off. */
    if (dx->HibStuckSec && ++dx->HibTicks >= dx->HibStuckSec)
        KeBugCheckEx(0xF3000001, dx->Mode, dx->HibTicks, 0, 0);
    if (dx->Mode == MODE_RESUME) return;
    KeAcquireSpinLockAtDpcLevel(&dx->SpmiLock);
    /* enable bit gone = the PMIC was powered off since D0Exit: this is the restored system */
    if (PonReadRaw(dx, PON_S1_TIMER, 4, &v) && !((v >> 24) & S2_EN) && WdtArmRaw(dx, LONG_TIMEOUT)) {
        dx->HibRearmed++;
        dx->HibTicks = 0;
        dx->Mode = MODE_RESUME;
    }
    KeReleaseSpinLockFromDpcLevel(&dx->SpmiLock);
}

/* ---------------------------------------------------------------- bug check: never cut a dump off */
static void BugcheckDisable(DEV_CTX *dx)
{
    LONGLONG now;
    if (!dx->Rw) return;
    if (dx->Mode == MODE_OFF) return;              /* switched off by the user: it stays off */
    if (!dx->DumpIoRegistered) {                   /* nobody would pet it: off, as before v9 */
        PonWriteRaw(dx, PON_S2_CTL2, 0);           /* no lock: other CPUs are frozen */
        dx->Mode = MODE_BUGCHECK;
        return;
    }
    now = KeQueryPerformanceCounter(NULL).QuadPart;
    if (!dx->BcArmed) {
        dx->BcArmed = TRUE;
        (void)WdtArmRaw(dx, LONG_TIMEOUT);
    } else if (now - dx->BcLastPet < 19200000) {   /* 1 s of the 19.2 MHz counter */
        return;
    } else
        PonWriteRaw(dx, PON_PET, 1);
    dx->BcLastPet = now;
    dx->Mode = MODE_BUGCHECK;
}

static VOID BcDumpIoCb(KBUGCHECK_CALLBACK_REASON Reason, struct _KBUGCHECK_REASON_CALLBACK_RECORD *Record,
                       PVOID Data, ULONG Length)
{
    UNREFERENCED_PARAMETER(Reason); UNREFERENCED_PARAMETER(Data); UNREFERENCED_PARAMETER(Length);
    BugcheckDisable(CONTAINING_RECORD(Record, DEV_CTX, BcDumpIo));
}

static VOID BcReasonCb(KBUGCHECK_CALLBACK_REASON Reason, struct _KBUGCHECK_REASON_CALLBACK_RECORD *Record,
                       PVOID Data, ULONG Length)
{
    UNREFERENCED_PARAMETER(Reason); UNREFERENCED_PARAMETER(Data); UNREFERENCED_PARAMETER(Length);
    BugcheckDisable(CONTAINING_RECORD(Record, DEV_CTX, BcReason));   /* adds no secondary dump data */
}

static VOID BcLegacyCb(PVOID Buffer, ULONG Length)
{
    UNREFERENCED_PARAMETER(Length);
    BugcheckDisable((DEV_CTX *)Buffer);
}

/* ---------------------------------------------------------------- pets */
static VOID EvtTimer(WDFTIMER Timer)
{
    DEV_CTX *dx = Ctx(WdfTimerGetParentObject(Timer));
    LONG sup;
    if (dx->Mode != MODE_RUNNING)
        return;
    if (!dx->Spmi.Ready && dx->ConnectItem)
        WdfWorkItemEnqueue(dx->ConnectItem);
    sup = dx->SuperviseMs;
    if (dx->DisplayOff) {
        /* Modern Standby: Windows freezes user mode, so the heartbeat stops by design (v4 reset the phone ~90 s
         * into every standby). Kernel pets continue, so a kernel/bus hang is still reset; the gap is recorded. */
        LONGLONG gap = NowMs() - dx->LastBeat;
        if (gap > dx->MaxGapOffMs && gap < 0x7FFFFFFF)
            InterlockedExchange(&dx->MaxGapOffMs, (LONG)gap);
    } else if (sup > 0 && NowMs() - dx->LastBeat > sup) {
        InterlockedIncrement(&dx->Skipped);   /* heartbeat missing: let the watchdog run out */
        if (!InterlockedExchange(&dx->Tripped, 1) && dx->TripItem) {
            dx->TripGapMs = NowMs() - dx->LastBeat;
            WdfWorkItemEnqueue(dx->TripItem); /* ~TimeoutSec left: the record reaches the disk before the reset */
        }
        return;
    }
    InterlockedExchange(&dx->Tripped, 0);
    WdtPet(dx);
    InterlockedIncrement(&dx->Pets);
}

/* ---------------------------------------------------------------- shutdown: stop petting */
static NTSTATUS EvtShutdownIrp(WDFDEVICE Device, PIRP Irp)
{
    DEV_CTX *dx = Ctx(Device);
    if (dx->Mode == MODE_RUNNING) {
        WdtPet(dx);                           /* full TimeoutSec from here for the rest of the shutdown */
        dx->Mode = MODE_SHUTDOWN;
    }
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

/* ---------------------------------------------------------------- PnP / power */
static ULONG RegDword(WDFKEY Key, PCWSTR Name, ULONG Default)
{
    UNICODE_STRING n; ULONG v;
    RtlInitUnicodeString(&n, Name);
    return (Key && NT_SUCCESS(WdfRegistryQueryULong(Key, &n, &v))) ? v : Default;
}

static NTSTATUS FindPonChannel(DEV_CTX *dx)
{
    volatile UCHAR *core = (volatile UCHAR *)MapPa(SPMI_CORE_PA, 0x2000);
    volatile UCHAR *cnfg = (volatile UCHAR *)MapPa(SPMI_CNFG_PA, 0x1000);
    ULONG a, apid = SPMI_MAX_APID, v;
    if (core && cnfg) {
        for (a = 0; a < SPMI_MAX_APID; a++) {
            v = R32(core, 0x900 + 4 * a);
            if (v && ((v >> 8) & 0xFFF) == PON_PPID && (R32(cnfg, 0x700 + 4 * a) & 7) == 0) { apid = a; break; }
        }
    }
    if (core) MmUnmapIoSpace((PVOID)core, 0x2000);
    if (cnfg) MmUnmapIoSpace((PVOID)cnfg, 0x1000);
    if (apid == SPMI_MAX_APID)
        return STATUS_DEVICE_CONFIGURATION_ERROR;   /* no apps-owned PON channel */
    dx->Apid = apid;
    dx->Rw = (volatile UCHAR *)MapPa(SPMI_CHNLS_PA + 0x10000ULL * apid, 0x1000);
    dx->ObsOff = (0x80 * apid) & 0xFFF;
    dx->Obs = (volatile UCHAR *)MapPa(SPMI_OBS_PA + ((0x80ULL * apid) & ~0xFFFULL), 0x1000);
    return (dx->Rw && dx->Obs) ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

static NTSTATUS EvtPrepare(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Xlat)
{
    DEV_CTX *dx = Ctx(Device);
    NTSTATUS st;
    ULONG i;
    UNREFERENCED_PARAMETER(Raw);
    for (i = 0; i < WdfCmResourceListGetCount(Xlat); i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Xlat, i);
        if (d && d->Type == CmResourceTypeMemory && !dx->Apss && d->u.Memory.Length >= 0x18) {
            dx->Apss = (volatile UCHAR *)MmMapIoSpaceEx(d->u.Memory.Start, d->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
            dx->ApssLen = d->u.Memory.Length;
        }
    }
    if (dx->Apss)
        W32(dx->Apss, APSS_EN, 0);            /* its bite only freezes alioth (TrustZone): keep it off */

    st = FindPonChannel(dx);
    if (!NT_SUCCESS(st))
        return st;
    (void)F3SpmiConnect(&dx->Spmi);           /* not running yet: EvtTimer tries again */

    KeInitializeCallbackRecord(&dx->BcLegacy);
    KeInitializeCallbackRecord(&dx->BcReason);
    if (KeRegisterBugCheckCallback(&dx->BcLegacy, BcLegacyCb, dx, sizeof(*dx), (PUCHAR)"f3wdt") &&
        KeRegisterBugCheckReasonCallback(&dx->BcReason, BcReasonCb, KbCallbackSecondaryDumpData, (PUCHAR)"f3wdt"))
        dx->BugcheckRegistered = TRUE;
    else {
        KeDeregisterBugCheckCallback(&dx->BcLegacy);
        KeDeregisterBugCheckReasonCallback(&dx->BcReason);
        return STATUS_UNSUCCESSFUL;            /* never arm without the dump protection */
    }
    KeInitializeCallbackRecord(&dx->BcDumpIo);
    dx->DumpIoRegistered = KeRegisterBugCheckReasonCallback(&dx->BcDumpIo, BcDumpIoCb, KbCallbackDumpIo, (PUCHAR)"f3wdt");
    if (NT_SUCCESS(IoRegisterShutdownNotification(WdfDeviceWdmGetDeviceObject(Device))))
        dx->ShutdownRegistered = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtRelease(WDFDEVICE Device, WDFCMRESLIST Xlat)
{
    DEV_CTX *dx = Ctx(Device);
    UNREFERENCED_PARAMETER(Xlat);
    KeCancelTimer(&dx->HibTimer);
    KeFlushQueuedDpcs();
    WdtDisable(dx);
    dx->Mode = MODE_OFF;
    if (dx->DumpIoRegistered) { KeDeregisterBugCheckReasonCallback(&dx->BcDumpIo); dx->DumpIoRegistered = FALSE; }
    if (dx->ShutdownRegistered) { IoUnregisterShutdownNotification(WdfDeviceWdmGetDeviceObject(Device)); dx->ShutdownRegistered = FALSE; }
    if (dx->BugcheckRegistered) {
        KeDeregisterBugCheckCallback(&dx->BcLegacy);
        KeDeregisterBugCheckReasonCallback(&dx->BcReason);
        dx->BugcheckRegistered = FALSE;
    }
    if (dx->ConnectItem) WdfWorkItemFlush(dx->ConnectItem);   /* the timer is stopped (D0Exit) */
    F3SpmiDisconnect(&dx->Spmi);
    if (dx->Rw) { MmUnmapIoSpace((PVOID)dx->Rw, 0x1000); dx->Rw = NULL; }
    if (dx->Obs) { MmUnmapIoSpace((PVOID)dx->Obs, 0x1000); dx->Obs = NULL; }
    if (dx->Apss) { MmUnmapIoSpace((PVOID)dx->Apss, dx->ApssLen); dx->Apss = NULL; }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Prev)
{
    DEV_CTX *dx = Ctx(Device);
    UNREFERENCED_PARAMETER(Prev);
    KeCancelTimer(&dx->HibTimer);
    KeFlushQueuedDpcs();
    if (!dx->Enabled) {
        WdtDisable(dx);
        return STATUS_SUCCESS;
    }
    dx->LastBeat = NowMs();
    if (!WdtArm(dx, dx->TimeoutSec)) {
        WdtDisable(dx);
        return STATUS_SUCCESS;                /* stays MODE_OFF; STATUS shows SpmiErrors */
    }
    dx->Mode = MODE_RUNNING;
    WdfTimerStart(dx->Timer, WDF_REL_TIMEOUT_IN_MS(dx->PetMs));
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE Target)
{
    DEV_CTX *dx = Ctx(Device);
    POWER_ACTION a = WdfDeviceGetSystemPowerAction(Device);
    UNREFERENCED_PARAMETER(Target);
    WdfTimerStop(dx->Timer, TRUE);
    if (dx->Enabled && (dx->Mode == MODE_RUNNING || dx->Mode == MODE_SHUTDOWN) &&
        (a == PowerActionShutdown || a == PowerActionShutdownReset || a == PowerActionShutdownOff)) {
        if (dx->Mode == MODE_RUNNING) { WdtPet(dx); dx->Mode = MODE_SHUTDOWN; }
        return STATUS_SUCCESS;              /* stays armed: a hang in the rest of the shutdown is reset */
    }
    if (dx->Enabled && a == PowerActionHibernate && (dx->Mode == MODE_RUNNING || dx->Mode == MODE_SHUTDOWN) &&
        WdtArm(dx, LONG_TIMEOUT)) {
        LARGE_INTEGER due; due.QuadPart = -10000000LL;
        dx->HibTicks = 0;
        dx->Mode = MODE_HIBERNATE;
        KeSetTimerEx(&dx->HibTimer, due, 1000, &dx->HibDpc);
        return STATUS_SUCCESS;
    }
    WdtDisable(dx);
    dx->Mode = MODE_OFF;
    return STATUS_SUCCESS;
}

/* ---------------------------------------------------------------- IOCTLs */
static VOID EvtIoctl(WDFQUEUE Queue, WDFREQUEST Request, size_t OutLen, size_t InLen, ULONG Code)
{
    DEV_CTX *dx = Ctx(WdfIoQueueGetDevice(Queue));
    NTSTATUS st = STATUS_SUCCESS;
    ULONG_PTR info = 0;
    PULONG in = NULL;
    UNREFERENCED_PARAMETER(OutLen);

    if ((Code == IOCTL_F3WDT_RESET_NOW || Code == IOCTL_F3WDT_SUPERVISE || Code == IOCTL_F3WDT_ARM ||
         Code == IOCTL_F3WDT_NEXT_BOOT) &&
        (InLen < sizeof(ULONG) || !NT_SUCCESS(WdfRequestRetrieveInputBuffer(Request, sizeof(ULONG), (PVOID *)&in, NULL)))) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }
    switch (Code) {
    case IOCTL_F3WDT_STATUS: {
        F3WDT_STATUS *s;
        ULONG v = 0;
        size_t olen = 0;
        st = WdfRequestRetrieveOutputBuffer(Request, F3WDT_STATUS_V4_SIZE, (PVOID *)&s, &olen);
        if (!NT_SUCCESS(st)) break;
        RtlZeroMemory(s, olen < sizeof(*s) ? olen : sizeof(*s));
        s->Version = 10 | (dx->HibRearmed << 16); s->Mode = (ULONG)dx->Mode; s->Enabled = dx->Enabled; s->TimeoutSec = dx->TimeoutSec;
        s->PetMs = dx->PetMs; s->SuperviseMs = (ULONG)dx->SuperviseMs; s->Pets = (ULONG)dx->Pets;
        s->SkippedPets = (ULONG)dx->Skipped; s->Apid = dx->Apid;
        if (dx->Obs && PonRegs(dx, &v)) s->PonRegs = v;
        s->SpmiErrors = (ULONG)(dx->SpmiErrors + dx->Spmi.Errors); s->SpmiRetries = (ULONG)(dx->SpmiRetries + dx->Spmi.Retries);
        s->MsSinceHeartbeat = NowMs() - dx->LastBeat;
        info = F3WDT_STATUS_V4_SIZE;
        if (olen >= sizeof(*s)) {
            s->DisplayOff = (ULONG)dx->DisplayOff; s->DisplayOffCount = (ULONG)dx->DisplayOffCount;
            s->MaxGapOffMs = (ULONG)dx->MaxGapOffMs; s->SharedLock = (ULONG)dx->Spmi.Ready;
            info = sizeof(*s);
        }
        break;
    }
    case IOCTL_F3WDT_RESET_NOW:
        if (*in != RESET_MAGIC || !dx->Rw) { st = STATUS_INVALID_PARAMETER; break; }
        WdfTimerStop(dx->Timer, FALSE);
        dx->Mode = MODE_SHUTDOWN;
        if (!WdtArm(dx, 1)) { st = STATUS_IO_DEVICE_ERROR; break; }   /* bark after 1 s, reset 1 s later */
        break;
    case IOCTL_F3WDT_HEARTBEAT:
        dx->LastBeat = NowMs();
        break;
    case IOCTL_F3WDT_SUPERVISE:
        if (*in != 0 && *in < 10000) { st = STATUS_INVALID_PARAMETER; break; }
        dx->LastBeat = NowMs();
        InterlockedExchange(&dx->SuperviseMs, (LONG)*in);
        break;
    case IOCTL_F3WDT_ARM:
        if (!dx->Rw) { st = STATUS_DEVICE_NOT_READY; break; }
        if (*in) {
            dx->LastBeat = NowMs();
            if (!WdtArm(dx, dx->TimeoutSec)) { WdtDisable(dx); st = STATUS_IO_DEVICE_ERROR; break; }
            dx->Mode = MODE_RUNNING;
            WdfTimerStart(dx->Timer, WDF_REL_TIMEOUT_IN_MS(dx->PetMs));
        } else {
            dx->Mode = MODE_OFF;
            WdfTimerStop(dx->Timer, FALSE);
            WdtDisable(dx);
        }
        break;
    case IOCTL_F3WDT_NEXT_BOOT: {
        ULONG mode = *in, *o = NULL;          /* METHOD_BUFFERED: in and out share the buffer */
        UCHAR r = 0;
        if (mode > 2 || !dx->Rw) { st = STATUS_INVALID_PARAMETER; break; }
        if (!PonRead1(dx, PON_SOFT_RB_SPARE, &r) ||
            !PonWrite(dx, PON_SOFT_RB_SPARE, (UCHAR)((r & 1) | (mode << 1))) ||
            !PonRead1(dx, PON_SOFT_RB_SPARE, &r) || ((ULONG)r >> 1) != mode) { st = STATUS_IO_DEVICE_ERROR; break; }
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&o, NULL))) { *o = r; info = sizeof(ULONG); }
        break;
    }
    default:
        st = STATUS_INVALID_DEVICE_REQUEST;
    }
    WdfRequestCompleteWithInformation(Request, st, info);
}

/* ---------------------------------------------------------------- setup */
static void AddDiag(WDFDRIVER Driver, ULONG Step, NTSTATUS St)
{
    WDFKEY k; UNICODE_STRING n1, n2;
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &k))) return;
    RtlInitUnicodeString(&n1, L"AddStep"); RtlInitUnicodeString(&n2, L"AddStatus");
    WdfRegistryAssignULong(k, &n1, Step); WdfRegistryAssignULong(k, &n2, (ULONG)St);
    WdfRegistryClose(k);
}
#define CHK(step) do { if (!NT_SUCCESS(st)) { AddDiag(Driver, step, st); return st; } } while (0)

/* GUID_CONSOLE_DISPLAY_STATE: 0 = off (Modern Standby / screen off), 1 = on, 2 = dimmed. PASSIVE_LEVEL. */
static NTSTATUS DisplayStateCb(LPCGUID Guid, PVOID Value, ULONG Len, PVOID Context)
{
    DEV_CTX *dx = (DEV_CTX *)Context;
    UNREFERENCED_PARAMETER(Guid);
    if (!Value || Len < sizeof(ULONG))
        return STATUS_SUCCESS;
    if (*(PULONG)Value == 0) {
        if (!InterlockedExchange(&dx->DisplayOff, 1))
            InterlockedIncrement(&dx->DisplayOffCount);
    } else {
        dx->LastBeat = NowMs();               /* user mode is thawing: full SuperviseMs from now */
        InterlockedExchange(&dx->DisplayOff, 0);
    }
    return STATUS_SUCCESS;
}

/* v6: Parameters\LastTrip (REG_BINARY: FILETIME of the trip, heartbeat gap ms, display off flag), flushed.
 * After an unexplained watchdog reset: a LastTrip just before it = supervision (heartbeat lost); none = kernel hang. */
static VOID EvtTripWork(WDFWORKITEM Item)
{
    WDFDEVICE dev = (WDFDEVICE)WdfWorkItemGetParentObject(Item);
    DEV_CTX *dx = Ctx(dev);
    WDFKEY key;
    LARGE_INTEGER now;
    ULONG rec[4];
    DECLARE_CONST_UNICODE_STRING(name, L"LastTrip");
    KeQuerySystemTime(&now);
    rec[0] = now.LowPart; rec[1] = (ULONG)now.HighPart;
    rec[2] = (ULONG)dx->TripGapMs; rec[3] = (ULONG)dx->DisplayOff;
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(dev), KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (void)WdfRegistryAssignValue(key, &name, REG_BINARY, sizeof(rec), rec);
        (void)ZwFlushKey(WdfRegistryWdmGetHandle(key));
        WdfRegistryClose(key);
    }
}

static VOID EvtConnectWork(WDFWORKITEM Item)
{
    (void)F3SpmiConnect(&Ctx(WdfWorkItemGetParentObject(Item))->Spmi);
}

static VOID EvtCleanup(WDFOBJECT Object)
{
    DEV_CTX *dx = Ctx((WDFDEVICE)Object);
    if (dx->DisplayCbHandle) {
        PoUnregisterPowerSettingCallback(dx->DisplayCbHandle);
        dx->DisplayCbHandle = NULL;
    }
}

static NTSTATUS EvtAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_IO_QUEUE_CONFIG qc;
    WDF_TIMER_CONFIG tc;
    WDFDEVICE dev;
    WDFKEY key = NULL;
    DEV_CTX *dx;
    NTSTATUS st;
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\F3Wdt");

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepare;
    pnp.EvtDeviceReleaseHardware = EvtRelease;
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    pnp.EvtDeviceD0Exit = EvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);
    st = WdfDeviceInitAssignWdmIrpPreprocessCallback(Init, EvtShutdownIrp, IRP_MJ_SHUTDOWN, NULL, 0);
    CHK(2);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, DEV_CTX);
    attr.EvtCleanupCallback = EvtCleanup;
    st = WdfDeviceCreate(&Init, &attr, &dev);
    CHK(3);
    dx = Ctx(dev);
    KeInitializeSpinLock(&dx->SpmiLock);
    KeInitializeTimerEx(&dx->HibTimer, NotificationTimer);
    KeInitializeDpc(&dx->HibDpc, HibDpcRoutine, dx);
    st = F3SpmiInit(&dx->Spmi, dev);
    CHK(7);
    dx->LastBeat = NowMs();
    /* failure only means supervision is never paused (v4 behaviour) */
    (void)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(dev), &F3_GUID_CONSOLE_DISPLAY_STATE,
                                         DisplayStateCb, dx, &dx->DisplayCbHandle);

    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        dx->Enabled = RegDword(key, L"Enable", 1);
        dx->TimeoutSec = RegDword(key, L"TimeoutSec", 30);
        dx->PetMs = RegDword(key, L"PetMs", 2000);
        dx->SuperviseMs = (LONG)RegDword(key, L"SuperviseMs", 0);
        dx->HibStuckSec = RegDword(key, L"HibStuckSec", 60);
        WdfRegistryClose(key);
    } else {
        dx->Enabled = 1; dx->TimeoutSec = 30; dx->PetMs = 2000; dx->SuperviseMs = 0;
    }
    if (dx->TimeoutSec < 10) dx->TimeoutSec = 10;
    if (dx->TimeoutSec > 127) dx->TimeoutSec = 127;
    if (dx->PetMs < 250) dx->PetMs = 250;
    if (dx->PetMs > dx->TimeoutSec * 1000 / 3) dx->PetMs = dx->TimeoutSec * 1000 / 3;
    if (dx->SuperviseMs != 0 && dx->SuperviseMs < 10000) dx->SuperviseMs = 10000;

    WDF_TIMER_CONFIG_INIT_PERIODIC(&tc, EvtTimer, dx->PetMs);
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    attr.ParentObject = dev;
    st = WdfTimerCreate(&tc, &attr, &dx->Timer);
    CHK(4);

    {
        WDF_WORKITEM_CONFIG wc;
        WDF_WORKITEM_CONFIG_INIT(&wc, EvtTripWork);
        WDF_OBJECT_ATTRIBUTES_INIT(&attr);
        attr.ParentObject = dev;
        if (!NT_SUCCESS(WdfWorkItemCreate(&wc, &attr, &dx->TripItem)))
            dx->TripItem = NULL;              /* diagnostics only */
        WDF_WORKITEM_CONFIG_INIT(&wc, EvtConnectWork);
        if (!NT_SUCCESS(WdfWorkItemCreate(&wc, &attr, &dx->ConnectItem)))
            dx->ConnectItem = NULL;
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchSequential);
    qc.EvtIoDeviceControl = EvtIoctl;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    CHK(5);
    st = WdfDeviceCreateSymbolicLink(dev, &link);
    CHK(6);
    AddDiag(Driver, 0, STATUS_SUCCESS);
    return st;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
