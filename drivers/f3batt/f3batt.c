/*
 * f3batt - Poco F3 (alioth, SM8250) battery miniclass driver on \_SB.PMBT (ACPI\QCOM252E).
 *
 * Replaces qcbattmngr8250 + qcbattminiclass8250 (WHEA SError every boot at ~350 s). Data comes from the PM8150B (PMIC SID 2) fuel gauge and charger.
 * v6: read through the SPMI bus owner, qcspmi (common\f3spmi.h), not through the arbiter's channels directly.
 *   FG_BATT_SOC  ppid 0x240: +0x09 monotonic SOC (0..255), +0x0A its shadow copy (must match, as Linux fg-gen4 checks)
 *   FG_BATT_INFO ppid 0x241: +0xA0 VBATT (122.07 uV/LSB), +0xA2 IBATT (488.281 uA/LSB, signed, + = discharge)
 *   CHGR         ppid 0x210: +0x06 BATTERY_CHARGER_STATUS_1 [2:0] (0..3 charging, 4 done, 5..7 inhibit/off/pause)
 *   USBIN        ppid 0x213: +0x10 INT_RT_STS bit 4 USBIN plugged
 * Read only: charging is left to the PMIC hardware as firmware configured it.
 * No WMI registration (the BATTC/WMILIB WMI path is what crashed with the Qualcomm miniclass).
 */
#include <ntddk.h>
#include <wdf.h>
#include <batclass.h>
#include "../common/f3spmi.h"

/* sid << 8 | peripheral */
#define PPID_BATT_SOC  0x240
#define PPID_BATT_INFO 0x241
#define PPID_CHGR      0x210
#define PPID_USBIN     0x213

#define DESIGN_MWH     17492             /* 4520 mAh * 3.87 V */
#define POLL_MS        5000

/* v4: up to v5 this driver used the arbiter's channels directly, without a common lock with their other users, so a read
 * could return the data of somebody else's transaction. One such read reported 0-2 % with a full battery (3 crash dumps,
 * Dec 2026) and Windows started its critical-battery hibernate. v6 shares qcspmi's lock, which removes the cause; the
 * checks stay, because a wrong level still ends in a hibernate: every byte must read the same twice, and a charge level
 * that jumps is believed only after it has stayed there for JUMP_CONFIRM_MS (real charge moves < 1 % in that time). */
#define READ_TRIES       5
#define JUMP_PCT         2
#define JUMP_CONFIRM_MS  15000
/* v5: a nearly empty level must also fit the cell voltage, or a wrong reading right after boot or one that lasts longer
 * than JUMP_CONFIRM_MS still starts the critical-battery hibernate. Open-circuit voltage = VBATT + discharge current *
 * cell resistance; at LOW_PCT a Li-ion cell is at about 3.65 V, so anything above LOW_OCV_MAX_MV is not that empty. */
#define LOW_PCT          5
#define LOW_OCV_MAX_MV   3800
#define LOW_MV_MIN       2500           /* below this the voltage reading itself is not real (UVLO is higher) */
#define LOW_RES_MOHM     80
#define LOW_READS        3

typedef struct _F3B {
    WDFDEVICE  Device;
    WDFWAITLOCK ClassLock;               /* ClassHandle */
    PVOID      ClassHandle;
    F3SPMI     Spmi;
    WDFTIMER   Timer;
    volatile LONG Stopping;
    ULONG      Tag;
    BOOLEAN    NotifyOn;
    ULONG      LastState, LastPct;
    /* protected by SampleMutex */
    FAST_MUTEX SampleMutex;
    BOOLEAN    HaveGood;
    ULONG      GoodPct;                  /* level last believed */
    BOOLEAN    HaveJump;
    ULONG      JumpPct; ULONGLONG JumpSince;   /* unconfirmed new level, first seen (ms) */
    ULONG      Rejected;                 /* unconfirmed samples so far, see Parameters\RejectedSoc */
} F3B, *PF3B;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(F3B, GetF3B)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD EvtAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE EvtRelease;
EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT EvtIoInit;
EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP EvtIoCleanup;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS EvtIoctlPre;
EVT_WDF_TIMER EvtPoll;
BCLASS_QUERY_TAG_CALLBACK QueryTag;
BCLASS_QUERY_INFORMATION_CALLBACK QueryInformation;
BCLASS_QUERY_STATUS_CALLBACK QueryStatus;
BCLASS_SET_STATUS_NOTIFY_CALLBACK SetStatusNotify;
BCLASS_SET_INFORMATION_CALLBACK SetInformation;
BCLASS_DISABLE_STATUS_NOTIFY_CALLBACK DisableStatusNotify;

/* Read n (1..8) bytes of PMIC peripheral 'ppid' from register 'off'. */
static NTSTATUS SpmiRead(PF3B x, USHORT ppid, UCHAR off, UCHAR n, PUCHAR out)
{
    return F3SpmiRead(&x->Spmi, ((ULONG)ppid << 8) | off, out, n) ? STATUS_IO_DEVICE_ERROR : STATUS_SUCCESS;
}

/* Read until two reads in a row agree in the bits of 'mask'. */
static NTSTATUS ReadStable(PF3B x, USHORT ppid, UCHAR off, UCHAR mask, PUCHAR out)
{
    UCHAR a, b;
    ULONG i;
    NTSTATUS st = SpmiRead(x, ppid, off, 1, &a);
    for (i = 0; NT_SUCCESS(st) && i < READ_TRIES; i++) {
        st = SpmiRead(x, ppid, off, 1, &b);
        if (NT_SUCCESS(st) && ((a ^ b) & mask) == 0) { *out = b; return STATUS_SUCCESS; }
        a = b;
    }
    return NT_SUCCESS(st) ? STATUS_IO_DEVICE_ERROR : st;
}

/* Monotonic SOC with its shadow: both bytes equal, twice in a row. */
static NTSTATUS ReadSoc(PF3B x, PUCHAR soc)
{
    UCHAR v[2], prev = 0;
    BOOLEAN have = FALSE;
    ULONG i;
    for (i = 0; i < 2 * READ_TRIES; i++) {
        if (!NT_SUCCESS(SpmiRead(x, PPID_BATT_SOC, 0x09, 2, v)) || v[0] != v[1]) { have = FALSE; continue; }
        if (have && v[0] == prev) { *soc = v[0]; return STATUS_SUCCESS; }
        prev = v[0]; have = TRUE;
    }
    return STATUS_IO_DEVICE_ERROR;
}

/* Does the cell voltage allow a level of LOW_PCT or less? Every one of LOW_READS readings must say so. */
static BOOLEAN LowIsReal(PF3B x)
{
    UCHAR v[4];
    LONG mv, ma, ocv;
    ULONG i;
    for (i = 0; i < LOW_READS; i++) {
        if (!NT_SUCCESS(SpmiRead(x, PPID_BATT_INFO, 0xA0, 4, v))) return FALSE;
        mv = (LONG)(((ULONGLONG)(v[0] | (v[1] << 8)) * 122070) / 1000000);
        ma = (LONG)(((LONGLONG)(SHORT)(v[2] | (v[3] << 8)) * 488281) / 1000000);          /* + = discharging */
        ocv = mv + ma * LOW_RES_MOHM / 1000;
        if (mv < LOW_MV_MIN || ocv > LOW_OCV_MAX_MV) return FALSE;
    }
    return TRUE;
}

/* Believe a jump in the charge level only after JUMP_CONFIRM_MS. Caller holds SampleMutex. */
static ULONG FilterPct(PF3B x, ULONG pct)
{
    ULONGLONG now = KeQueryInterruptTime() / 10000;
    ULONG d;
    if (!x->HaveGood) { x->HaveGood = TRUE; x->GoodPct = pct; return pct; }
    d = pct > x->GoodPct ? pct - x->GoodPct : x->GoodPct - pct;
    if (d <= JUMP_PCT) { x->HaveJump = FALSE; x->GoodPct = pct; return pct; }
    d = pct > x->JumpPct ? pct - x->JumpPct : x->JumpPct - pct;
    if (!x->HaveJump || d > JUMP_PCT) { x->HaveJump = TRUE; x->JumpPct = pct; x->JumpSince = now; }
    if (now - x->JumpSince >= JUMP_CONFIRM_MS) { x->HaveJump = FALSE; x->GoodPct = pct; return pct; }
    x->Rejected++;
    return x->GoodPct;
}

typedef struct _SNAP { ULONG Pct, mV; LONG mA, mW; BOOLEAN Plugged; ULONG Chg; } SNAP;

static NTSTATUS SampleLocked(PF3B x, SNAP *s)
{
    UCHAR soc, vi[4], chg, usb;
    ULONG pct;
    NTSTATUS st;
    if (!NT_SUCCESS(st = ReadSoc(x, &soc))) return st;
    if (!NT_SUCCESS(st = SpmiRead(x, PPID_BATT_INFO, 0xA0, 4, vi))) return st;
    if (!NT_SUCCESS(st = ReadStable(x, PPID_CHGR, 0x06, 0x07, &chg))) return st;
    if (!NT_SUCCESS(st = ReadStable(x, PPID_USBIN, 0x10, 0x10, &usb))) return st;
    /* monotonic SOC raw -> percent, as Linux fg-gen4 does */
    pct = soc == 0xFF ? 100 : soc == 0 ? 0 : ((ULONG)(soc - 1) * 98 + 252) / 253 + 1;
    if (pct <= LOW_PCT && !LowIsReal(x)) {                   /* keep the last good level; none yet = no answer */
        x->Rejected++;
        x->HaveJump = FALSE;
        if (!x->HaveGood) return STATUS_DEVICE_NOT_READY;
        s->Pct = x->GoodPct;
    } else {
        s->Pct = FilterPct(x, pct);
    }
    s->mV = (ULONG)(((ULONGLONG)(vi[0] | (vi[1] << 8)) * 122070) / 1000000);
    s->mA = (LONG)(((LONGLONG)(SHORT)(vi[2] | (vi[3] << 8)) * 488281) / 1000000);   /* + = discharging */
    s->mW = -(LONG)(((LONGLONG)s->mA * (LONGLONG)s->mV) / 1000);                    /* + = charging (BATTC) */
    s->Plugged = (usb & 0x10) != 0;
    s->Chg = chg & 7;
    return STATUS_SUCCESS;
}

static NTSTATUS Sample(PF3B x, SNAP *s)
{
    NTSTATUS st;
    ULONG before, after;
    if (!NT_SUCCESS(st = F3SpmiConnect(&x->Spmi))) return st;
    ExAcquireFastMutex(&x->SampleMutex);
    before = x->Rejected;
    st = SampleLocked(x, s);
    after = x->Rejected;
    ExReleaseFastMutex(&x->SampleMutex);
    if (after != before) {                                   /* keep a count, so bad gauge data does not go unnoticed */
        (void)RtlCreateRegistryKey(RTL_REGISTRY_SERVICES, L"f3batt\\Parameters");
        (void)RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"f3batt\\Parameters", L"RejectedSoc", REG_DWORD, &after, sizeof(after));
    }
    return st;
}

static ULONG StateOf(const SNAP *s)
{
    ULONG st;
    if (!s->Plugged) st = BATTERY_DISCHARGING;
    else st = BATTERY_POWER_ON_LINE | (s->Chg <= 3 ? BATTERY_CHARGING : 0);
    if (!s->Plugged && s->Pct <= 2) st |= BATTERY_CRITICAL;
    return st;
}

static VOID FillString(PVOID buf, ULONG len, PCWSTR str, PULONG ret, NTSTATUS *st)
{
    ULONG need = (ULONG)((wcslen(str) + 1) * sizeof(WCHAR));
    *ret = need;
    if (len < need) { *st = STATUS_BUFFER_TOO_SMALL; return; }
    RtlCopyMemory(buf, str, need); *st = STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS QueryTag(PVOID Context, PULONG BatteryTag)
{
    PF3B x = (PF3B)Context;
    *BatteryTag = x->Tag;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS QueryInformation(PVOID Context, ULONG BatteryTag, BATTERY_QUERY_INFORMATION_LEVEL Level, LONG AtRate,
                          PVOID Buffer, ULONG BufferLength, PULONG ReturnedLength)
{
    PF3B x = (PF3B)Context;
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;
    SNAP s;
    *ReturnedLength = 0;
    if (BatteryTag != x->Tag) return STATUS_NO_SUCH_DEVICE;
    switch (Level) {
    case BatteryInformation: {
        BATTERY_INFORMATION bi;
        RtlZeroMemory(&bi, sizeof(bi));
        bi.Capabilities = BATTERY_SYSTEM_BATTERY;
        bi.Technology = 1;                                   /* rechargeable */
        RtlCopyMemory(bi.Chemistry, "LION", 4);
        bi.DesignedCapacity = DESIGN_MWH;
        bi.FullChargedCapacity = DESIGN_MWH;
        bi.DefaultAlert1 = DESIGN_MWH * 7 / 100;
        bi.DefaultAlert2 = DESIGN_MWH * 4 / 100;
        bi.CriticalBias = 0;
        bi.CycleCount = 0;
        *ReturnedLength = sizeof(bi);
        if (BufferLength < sizeof(bi)) return STATUS_BUFFER_TOO_SMALL;
        RtlCopyMemory(Buffer, &bi, sizeof(bi));
        return STATUS_SUCCESS;
    }
    case BatteryGranularityInformation: {
        BATTERY_REPORTING_SCALE sc;
        sc.Granularity = DESIGN_MWH / 100; sc.Capacity = DESIGN_MWH;
        *ReturnedLength = sizeof(sc);
        if (BufferLength < sizeof(sc)) return STATUS_BUFFER_TOO_SMALL;
        RtlCopyMemory(Buffer, &sc, sizeof(sc));
        return STATUS_SUCCESS;
    }
    case BatteryEstimatedTime: {
        ULONG t = BATTERY_UNKNOWN_TIME;
        LONG rate;
        if (!NT_SUCCESS(Sample(x, &s))) return STATUS_IO_DEVICE_ERROR;
        rate = AtRate ? AtRate : s.mW;                       /* mW, negative = discharging */
        if (!s.Plugged && rate < 0)
            t = (ULONG)(((ULONGLONG)DESIGN_MWH * s.Pct / 100) * 3600 / (ULONG)(-rate));
        *ReturnedLength = sizeof(t);
        if (BufferLength < sizeof(t)) return STATUS_BUFFER_TOO_SMALL;
        RtlCopyMemory(Buffer, &t, sizeof(t));
        return STATUS_SUCCESS;
    }
    case BatteryDeviceName:     FillString(Buffer, BufferLength, L"Poco F3 battery", ReturnedLength, &st); break;
    case BatteryManufactureName: FillString(Buffer, BufferLength, L"f3proj", ReturnedLength, &st); break;
    case BatteryUniqueID:       FillString(Buffer, BufferLength, L"F3BATT0001", ReturnedLength, &st); break;
    case BatterySerialNumber:   FillString(Buffer, BufferLength, L"0001", ReturnedLength, &st); break;
    default: break;                                          /* temperature, date, charger id: not reported */
    }
    return st;
}

_Use_decl_annotations_
NTSTATUS QueryStatus(PVOID Context, ULONG BatteryTag, PBATTERY_STATUS BatteryStatus)
{
    PF3B x = (PF3B)Context;
    SNAP s;
    if (BatteryTag != x->Tag) return STATUS_NO_SUCH_DEVICE;
    if (!NT_SUCCESS(Sample(x, &s))) return STATUS_IO_DEVICE_ERROR;
    BatteryStatus->PowerState = StateOf(&s);
    BatteryStatus->Capacity = DESIGN_MWH * s.Pct / 100;
    BatteryStatus->Voltage = s.mV;
    BatteryStatus->Rate = s.mW;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS SetStatusNotify(PVOID Context, ULONG BatteryTag, PBATTERY_NOTIFY BatteryNotify)
{
    PF3B x = (PF3B)Context;
    UNREFERENCED_PARAMETER(BatteryNotify);
    if (BatteryTag != x->Tag) return STATUS_NO_SUCH_DEVICE;
    x->NotifyOn = TRUE;                                      /* poll notifies on any state / percent change */
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS DisableStatusNotify(PVOID Context)
{
    ((PF3B)Context)->NotifyOn = FALSE;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS SetInformation(PVOID Context, ULONG BatteryTag, BATTERY_SET_INFORMATION_LEVEL Level, PVOID Buffer)
{
    /* v3: accept the charging-source information CAD (Charge Arbitration Driver) sends after a charger attaches.
     * The input current limit itself is programmed by f3typec (APSD + Rp); here it is acknowledged and recorded in
     * Services\f3batt\Parameters (CadSource = Type, MaxCurrent; CadCharger = Type, Flags, MaxCurrent mA, Voltage mV). */
    ULONG rec[4] = { 0 };
    PCWSTR name = NULL;
    UNREFERENCED_PARAMETER(Context); UNREFERENCED_PARAMETER(BatteryTag);
    if (!Buffer)
        return STATUS_INVALID_PARAMETER;
    switch (Level) {
    case BatteryChargingSource: {
        PBATTERY_CHARGING_SOURCE cs = (PBATTERY_CHARGING_SOURCE)Buffer;
        rec[0] = (ULONG)cs->Type; rec[1] = cs->MaxCurrent; name = L"CadSource";
        break;
    }
    case BatteryChargerStatus: {
        PBATTERY_CHARGER_STATUS cst = (PBATTERY_CHARGER_STATUS)Buffer;
        rec[0] = (ULONG)cst->Type;
        if (cst->Type == BatteryChargingSourceType_USB) {
            PBATTERY_USB_CHARGER_STATUS u = (PBATTERY_USB_CHARGER_STATUS)Buffer;
            rec[1] = u->Flags; rec[2] = u->MaxCurrent; rec[3] = u->Voltage;
        }
        name = L"CadCharger";
        break;
    }
    case BatteryChargerId:
        return STATUS_SUCCESS;
    default:
        return STATUS_NOT_SUPPORTED;
    }
    (void)RtlCreateRegistryKey(RTL_REGISTRY_SERVICES, L"f3batt\\Parameters");
    (void)RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"f3batt\\Parameters", name, REG_BINARY, rec, sizeof(rec));
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
VOID EvtPoll(WDFTIMER Timer)
{
    PF3B x = GetF3B(WdfTimerGetParentObject(Timer));
    SNAP s;
    if (x->Stopping) return;
    if (NT_SUCCESS(Sample(x, &s))) {
        ULONG state = StateOf(&s);
        if (state != x->LastState || s.Pct != x->LastPct) {
            x->LastState = state; x->LastPct = s.Pct;
            WdfWaitLockAcquire(x->ClassLock, NULL);
            if (x->ClassHandle && x->NotifyOn) BatteryClassStatusNotify(x->ClassHandle);
            WdfWaitLockRelease(x->ClassLock);
        }
    }
    if (!x->Stopping) WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(POLL_MS));
}

_Use_decl_annotations_
NTSTATUS EvtPrepare(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Trans)
{
    PF3B x = GetF3B(Device);
    ULONG st;
    UNREFERENCED_PARAMETER(Raw); UNREFERENCED_PARAMETER(Trans);
    /* qcspmi is a boot driver, so it normally runs already; if not, every sample tries again (no battery data until then) */
    st = (ULONG)F3SpmiConnect(&x->Spmi);
    (void)RtlCreateRegistryKey(RTL_REGISTRY_SERVICES, L"f3batt\\Parameters");
    (void)RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"f3batt\\Parameters", L"SpmiConnect", REG_DWORD, &st, sizeof(st));
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS EvtRelease(WDFDEVICE Device, WDFCMRESLIST Trans)
{
    UNREFERENCED_PARAMETER(Trans);
    F3SpmiDisconnect(&GetF3B(Device)->Spmi);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS EvtIoInit(WDFDEVICE Device)
{
    PF3B x = GetF3B(Device);
    BATTERY_MINIPORT_INFO mi;
    NTSTATUS st;
    RtlZeroMemory(&mi, sizeof(mi));
    mi.MajorVersion = BATTERY_CLASS_MAJOR_VERSION;
    mi.MinorVersion = BATTERY_CLASS_MINOR_VERSION;
    mi.Context = x;
    mi.QueryTag = QueryTag;
    mi.QueryInformation = QueryInformation;
    mi.SetInformation = SetInformation;
    mi.QueryStatus = QueryStatus;
    mi.SetStatusNotify = SetStatusNotify;
    mi.DisableStatusNotify = DisableStatusNotify;
    mi.Pdo = WdfDeviceWdmGetPhysicalDevice(Device);
    mi.DeviceName = NULL;
    x->Tag = 1; x->LastState = 0xFFFFFFFF; x->LastPct = 0xFFFFFFFF;
    WdfWaitLockAcquire(x->ClassLock, NULL);
    st = BatteryClassInitializeDevice(&mi, &x->ClassHandle);
    WdfWaitLockRelease(x->ClassLock);
    if (!NT_SUCCESS(st)) return st;
    InterlockedExchange(&x->Stopping, 0);
    WdfTimerStart(x->Timer, WDF_REL_TIMEOUT_IN_MS(POLL_MS));
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
VOID EvtIoCleanup(WDFDEVICE Device)
{
    PF3B x = GetF3B(Device);
    InterlockedExchange(&x->Stopping, 1);
    WdfTimerStop(x->Timer, TRUE);
    WdfWaitLockAcquire(x->ClassLock, NULL);
    if (x->ClassHandle) { BatteryClassUnload(x->ClassHandle); x->ClassHandle = NULL; }
    WdfWaitLockRelease(x->ClassLock);
}

_Use_decl_annotations_
NTSTATUS EvtIoctlPre(WDFDEVICE Device, PIRP Irp)
{
    PF3B x = GetF3B(Device);
    NTSTATUS st = STATUS_NOT_SUPPORTED;
    WdfWaitLockAcquire(x->ClassLock, NULL);
    if (x->ClassHandle) st = BatteryClassIoctl(x->ClassHandle, Irp);
    WdfWaitLockRelease(x->ClassLock);
    if (st == STATUS_NOT_SUPPORTED) {
        IoSkipCurrentIrpStackLocation(Irp);
        st = WdfDeviceWdmDispatchPreprocessedIrp(Device, Irp);
    }
    return st;
}

_Use_decl_annotations_
NTSTATUS EvtAdd(WDFDRIVER Driver, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES a;
    WDF_TIMER_CONFIG tc;
    WDFDEVICE dev;
    PF3B x;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepare;
    pnp.EvtDeviceReleaseHardware = EvtRelease;
    pnp.EvtDeviceSelfManagedIoInit = EvtIoInit;
    pnp.EvtDeviceSelfManagedIoCleanup = EvtIoCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);
    st = WdfDeviceInitAssignWdmIrpPreprocessCallback(Init, EvtIoctlPre, IRP_MJ_DEVICE_CONTROL, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, F3B);
    st = WdfDeviceCreate(&Init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    x = GetF3B(dev);
    x->Device = dev;
    ExInitializeFastMutex(&x->SampleMutex);
    st = F3SpmiInit(&x->Spmi, dev);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = dev;
    st = WdfWaitLockCreate(&a, &x->ClassLock);
    if (!NT_SUCCESS(st)) return st;
    WDF_TIMER_CONFIG_INIT(&tc, EvtPoll);
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = dev; a.ExecutionLevel = WdfExecutionLevelPassive;
    return WdfTimerCreate(&tc, &a, &x->Timer);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    WDF_DRIVER_CONFIG c;
    WDF_DRIVER_CONFIG_INIT(&c, EvtAdd);
    return WdfDriverCreate(Drv, Reg, WDF_NO_OBJECT_ATTRIBUTES, &c, WDF_NO_HANDLE);
}
