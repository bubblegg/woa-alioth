/*
 * f3tsens - Poco F3 (alioth, SM8250) TSENS temperature sensors for ACPI thermal zones, interrupt driven.
 *
 * Two kinds of device bind to this driver (same image, shared state):
 *   ACPI\F3TS0001  TSENS controller: Memory32Fixed TM0 (0x0C263000), TM1 (0x0C265000) and the two upper/lower
 *                  threshold interrupts (GIC SPI 506/507 = GSIV 538/539). Owns the threshold hardware.
 *   ACPI\F3TZ0001  one sensor device per thermal zone. Name TSCF = bitmask of global TSENS sensors (TM0 0-15 =
 *                  bits 0-15, TM1 0-8 = bits 16-24); the zone temperature is the hottest of them.
 * A ThermalZone (no _HID) returns its sensor device from the Microsoft thermal _DSM (function 2) and lists it in
 * _DEP. acpi.sys sends IOCTL_THERMAL_READ_TEMPERATURE (THERMAL_WAIT_READ, tenths of K): Timeout 0 = now,
 * 0xFFFFFFFF = none, else ms; complete early when the temperature leaves [Low, High].
 *
 * Pending reads are turned into per-sensor TSENS upper/lower thresholds; the threshold interrupt (not a timer)
 * says when to look again. Only request timeouts use a timer.
 *
 * TSENS v2 TM registers (Linux drivers/thermal/qcom/tsens-v2.c, checked on the phone):
 *   +0x04 INT_EN (bit 0 upper/lower)        +0x08 UPPER_LOWER_INT_STATUS  +0x0C .._CLEAR  +0x10 .._MASK
 *         (bits 0-15 lower of sensor n, bits 16-31 upper; mask/clear 1 = disabled, held cleared)
 *   +0x20+4n Sn_UPPER_LOWER_THRESHOLD [11:0] low, [23:12] up (signed deci-degC)
 *   +0xA0+4n Sn_STATUS [11:0] last temperature (signed deci-degC), bit 21 valid
 */
#include <ntddk.h>
#include <wdf.h>
#include <poclass.h>
#include <acpiioct.h>

#define KELVIN_0C     2732          /* tenths of K */
#define NSENS         25u
#define NCTL          2u
#define MAX_ZONES     16u
#define T_MIN         (-2048)
#define T_MAX         2047
#define THR_OFF       0x7FF800u     /* up 0x7FF, low 0x800: never fires */
#define REG_INT_EN    0x04
#define REG_INT_STAT  0x08
#define REG_INT_CLR   0x0C
#define REG_INT_MASK  0x10
#define REG_THR(n)    (0x20 + 4 * (n))
#define REG_STATUS(n) (0xA0 + 4 * (n))
#define MAX_DONE      32u
/* Falling-edge hysteresis (deci-C) for waiting reads: acpi.sys asks "tell me when below <trip>" with no deadband;
 * TSENS noise (+-0.1..0.3 C on several sensors) at the trip would otherwise interrupt on every wobble and
 * re-run the passive-cooling evaluation each time. Rising edges are reported at the exact trip. Immediate
 * reads always return the real temperature. */
#define HYST          20      /* Linux sm8250.dtsi cpu alert trips: hysteresis 2000 mC */

static const ULONG SensCnt[NCTL] = { 16, 9 };

typedef struct _CTL {
    WDFDEVICE    Dev;
    PUCHAR       Base[NCTL];
    SIZE_T       Len[NCTL];
    WDFINTERRUPT Irq[NCTL];
    WDFTIMER     Timer;
    WDFTIMER     Stats;              /* passive, 5 s after activity: publish diagnostics */
    LONG         StatsArmed;
    BOOLEAN      Running;
    ULONG        Thr[NSENS];         /* programmed threshold words */
    ULONG        Mask[NCTL];         /* shadow of INT_MASK / INT_CLEAR (also written by the ISR) */
    LONG         IrqCount;
    LONG         IrqReported;
    LONG         Temp[NSENS];        /* deci-C, last service */
    ULONG        Valid;              /* bitmask */
} CTL;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CTL, CtlCtx)

typedef struct _ZONE {
    WDFDEVICE Dev;
    WDFQUEUE  Pending;
    ULONG     Sensors;               /* bitmask */
    BOOLEAN   Registered;

    ULONG     ImmCount, WaitCount;
    ULONG     Ring[16][4];           /* last waiting reads: timeout, low, high, zone temp at arrival */
    ULONG     RingPos;
    ULONG     Comp[3];               /* waiting reads completed: above High, below Low, timeout */
} ZONE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(ZONE, ZoneCtx)

typedef struct _IRQ_CTX { ULONG Index; } IRQ_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(IRQ_CTX, IrqCtx)

typedef struct _REQ_CTX {
    LONGLONG Due;                    /* interrupt time (100 ns); MAXLONGLONG = never */
    ULONG    Low, High;
    BOOLEAN  Immediate;
} REQ_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(REQ_CTX, RCtx)

typedef struct _DONE { WDFREQUEST Req; NTSTATUS St; ULONG Temp; } DONE;

static KSPIN_LOCK g_Lock;
static CTL *g_Ctl;
static ZONE *g_Zones[MAX_ZONES];

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD EvtAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE CtlPrepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE CtlRelease;
static EVT_WDF_DEVICE_D0_ENTRY CtlD0Entry;
static EVT_WDF_DEVICE_D0_EXIT CtlD0Exit;
static EVT_WDF_DEVICE_PREPARE_HARDWARE ZonePrepare;
static EVT_WDF_DEVICE_D0_ENTRY ZoneD0Entry;
static EVT_WDF_DEVICE_D0_EXIT ZoneD0Exit;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL EvtIoctl;
static EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL EvtInternalIoctl;
static EVT_WDF_INTERRUPT_ISR Isr;
static EVT_WDF_INTERRUPT_DPC Dpc;
static EVT_WDF_TIMER EvtTimer;
static EVT_WDF_TIMER EvtStats;

static LONGLONG Now(void) { return (LONGLONG)KeQueryInterruptTime(); }
static ULONG Rd(PUCHAR b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static void Wr(PUCHAR b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }
static LONG Clamp(LONG v) { return v < T_MIN ? T_MIN : v > T_MAX ? T_MAX : v; }

static void RegULong(WDFDEVICE Dev, PCWSTR Name, ULONG Val)
{
    WDFKEY key; UNICODE_STRING n;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    RtlInitUnicodeString(&n, Name);
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Dev, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        WdfRegistryAssignULong(key, &n, Val);
        WdfRegistryClose(key);
    }
}

/* ---------- hardware (g_Lock held) ---------- */

static void ReadTemps(CTL *c)
{
    ULONG g = 0, k, n;
    c->Valid = 0;
    for (k = 0; k < NCTL; k++)
        for (n = 0; n < SensCnt[k]; n++, g++) {
            ULONG v = Rd(c->Base[k], REG_STATUS(n));
            if (!(v & (1u << 21))) v = Rd(c->Base[k], REG_STATUS(n));        /* mid-update: read once more */
            if (v & (1u << 21)) {
                LONG t = (LONG)(v & 0xFFF);
                if (t & 0x800) t -= 0x1000;
                if (t > -400 && t < 1400) { c->Temp[g] = t; c->Valid |= 1u << g; }   /* -40..140 C */
            }
        }
}

static BOOLEAN ZoneTemp(CTL *c, ULONG Sensors, ULONG *DeciK)
{
    ULONG m = Sensors & c->Valid, g;
    LONG best = T_MIN;
    if (!m) return FALSE;
    for (g = 0; g < NSENS; g++) if ((m & (1u << g)) && c->Temp[g] > best) best = c->Temp[g];
    *DeciK = (ULONG)(best + KELVIN_0C);
    return TRUE;
}

/* Program thresholds of every sensor from the reads still pending, then enable exactly those interrupts. */
static void Rearm(CTL *c)
{
    LONG up[NSENS], low[NSENS];
    BOOLEAN hasUp[NSENS], hasLow[NSENS];
    ULONG g, z, k, n, en[NCTL] = { 0, 0 };
    for (g = 0; g < NSENS; g++) { up[g] = T_MAX; low[g] = T_MIN; hasUp[g] = hasLow[g] = FALSE; }

    for (z = 0; z < MAX_ZONES; z++) {
        ZONE *zn = g_Zones[z];
        WDFREQUEST cur = NULL, next;
        ULONG guard = 0;
        if (!zn) continue;
        for (;;) {
            NTSTATUS st = WdfIoQueueFindRequest(zn->Pending, cur, NULL, NULL, &next);
            if (cur) { WdfObjectDereference(cur); cur = NULL; }
            if (st == STATUS_NOT_FOUND) { if (++guard > 64) break; continue; }
            if (!NT_SUCCESS(st)) break;
            {
                REQ_CTX *rc = RCtx(next);
                LONG hi = rc->High == 0xFFFFFFFFu ? T_MAX + 1 : (LONG)rc->High - KELVIN_0C;
                LONG lo = rc->Low == 0 ? T_MIN - 1 : (LONG)rc->Low - KELVIN_0C - HYST;
                ULONG m = zn->Sensors & c->Valid;
                for (g = 0; g < NSENS; g++) {
                    if (!(m & (1u << g))) continue;
                    if (hi <= T_MAX) {                      /* zone > High  <=>  some sensor > High */
                        LONG a = hi > c->Temp[g] ? hi : c->Temp[g] + 1;
                        if (!hasUp[g] || a < up[g]) up[g] = a;
                        hasUp[g] = TRUE;
                    }
                    if (lo >= T_MIN && c->Temp[g] >= lo) {  /* zone < Low: every sensor must still fall */
                        LONG a = lo < c->Temp[g] ? lo : c->Temp[g] - 1;
                        if (!hasLow[g] || a > low[g]) low[g] = a;
                        hasLow[g] = TRUE;
                    }
                }
            }
            cur = next;
        }
        if (cur) WdfObjectDereference(cur);
    }

    for (g = 0, k = 0; k < NCTL; k++) {
        for (n = 0; n < SensCnt[k]; n++, g++) {
            ULONG u = hasUp[g] ? (ULONG)Clamp(up[g]) & 0xFFF : 0x7FF;
            ULONG l = hasLow[g] ? (ULONG)Clamp(low[g]) & 0xFFF : 0x800;
            ULONG w = (u << 12) | l;
            if (c->Thr[g] != w) { Wr(c->Base[k], REG_THR(n), w); c->Thr[g] = w; }
            if (hasLow[g]) en[k] |= 1u << n;
            if (hasUp[g]) en[k] |= 1u << (16 + n);
        }
        WdfInterruptAcquireLock(c->Irq[k]);
        c->Mask[k] = ~en[k];
        Wr(c->Base[k], REG_INT_CLR, ~en[k]);
        Wr(c->Base[k], REG_INT_MASK, ~en[k]);
        WdfInterruptReleaseLock(c->Irq[k]);
    }
}

/* Re-read the sensors, complete finished reads, re-arm. Any IRQL <= DISPATCH. */
static void Service(void)
{
    ULONG pass;
    for (pass = 0; pass < 8; pass++) {
        DONE d[MAX_DONE];
        ULONG nd = 0, z, i;
        BOOLEAN full = FALSE;
        KIRQL irql;
        CTL *c;
        KeAcquireSpinLock(&g_Lock, &irql);
        c = g_Ctl;
        if (c && c->Running) {
            LONGLONG now = Now(), nearest = MAXLONGLONG;
            ReadTemps(c);
            for (z = 0; z < MAX_ZONES && !full; z++) {
                ZONE *zn = g_Zones[z];
                WDFREQUEST cur = NULL, next, got;
                ULONG temp = 0, guard = 0;
                BOOLEAN ok;
                if (!zn) continue;
                ok = ZoneTemp(c, zn->Sensors, &temp);
                for (;;) {
                    NTSTATUS st = WdfIoQueueFindRequest(zn->Pending, cur, NULL, NULL, &next);
                    if (cur) { WdfObjectDereference(cur); cur = NULL; }
                    if (st == STATUS_NOT_FOUND) { if (++guard > 64) break; continue; }
                    if (!NT_SUCCESS(st)) break;
                    {
                        REQ_CTX *rc = RCtx(next);
                        BOOLEAN done = rc->Immediate || now >= rc->Due ||
                                       (ok && ((rc->Low > HYST && temp < rc->Low - HYST) || temp > rc->High));
                        if (done) {
                            if (nd == MAX_DONE) { full = TRUE; WdfObjectDereference(next); break; }
                            if (!rc->Immediate) zn->Comp[now >= rc->Due ? 2 : temp > rc->High ? 0 : 1]++;
                            if (NT_SUCCESS(WdfIoQueueRetrieveFoundRequest(zn->Pending, next, &got))) {
                                d[nd].Req = got; d[nd].St = ok ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY; d[nd].Temp = temp; nd++;
                                WdfObjectDereference(next);
                                continue;                       /* rescan from the head */
                            }
                        } else if (rc->Due < nearest) nearest = rc->Due;
                        cur = next;
                    }
                }
                if (cur) WdfObjectDereference(cur);
            }
            if (!full) {
                Rearm(c);
                if (nearest != MAXLONGLONG) {
                    LONGLONG w = nearest - now;
                    if (w < 10000) w = 10000;
                    WdfTimerStart(c->Timer, -w);
                }
            }
        }
        KeReleaseSpinLock(&g_Lock, irql);
        for (i = 0; i < nd; i++) {
            PULONG out = NULL;
            NTSTATUS st = d[i].St;
            if (NT_SUCCESS(st)) st = WdfRequestRetrieveOutputBuffer(d[i].Req, sizeof(ULONG), (PVOID *)&out, NULL);
            if (NT_SUCCESS(st)) { *out = d[i].Temp; WdfRequestCompleteWithInformation(d[i].Req, STATUS_SUCCESS, sizeof(ULONG)); }
            else WdfRequestComplete(d[i].Req, st);
        }
        if (!full) break;
    }
}

static BOOLEAN Isr(WDFINTERRUPT Irq, ULONG MessageId)
{
    CTL *c = CtlCtx(WdfInterruptGetDevice(Irq));
    ULONG k = IrqCtx(Irq)->Index, st;
    UNREFERENCED_PARAMETER(MessageId);
    if (!c->Base[k]) return FALSE;
    st = Rd(c->Base[k], REG_INT_STAT) & ~c->Mask[k];
    if (!st) return FALSE;                          /* not ours (line is shared with PEP0's descriptor) */
    c->Mask[k] |= st;                               /* Linux tsens_set_interrupt(.., false): clear=1, mask=1 */
    Wr(c->Base[k], REG_INT_CLR, c->Mask[k]);
    Wr(c->Base[k], REG_INT_MASK, c->Mask[k]);
    InterlockedIncrement(&c->IrqCount);
    WdfInterruptQueueDpcForIsr(Irq);
    return TRUE;
}

/* Any IRQL <= DISPATCH. Registry writes are batched: at most one publish per 5 s while there is activity. */
static void StatsKick(CTL *c)
{
    if (InterlockedCompareExchange(&c->StatsArmed, 1, 0) == 0) WdfTimerStart(c->Stats, WDF_REL_TIMEOUT_IN_SEC(5));
}

static VOID Dpc(WDFINTERRUPT Irq, WDFOBJECT Obj)
{
    CTL *c = CtlCtx(WdfInterruptGetDevice(Irq));
    UNREFERENCED_PARAMETER(Obj);
    Service();
    StatsKick(c);
}

static VOID EvtTimer(WDFTIMER Timer) { UNREFERENCED_PARAMETER(Timer); Service(); }

static void RegBinary(WDFDEVICE Dev, PCWSTR Name, PVOID Data, ULONG Len)
{
    WDFKEY key; UNICODE_STRING n;
    RtlInitUnicodeString(&n, Name);
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Dev, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        WdfRegistryAssignValue(key, &n, REG_BINARY, Len, Data);
        WdfRegistryClose(key);
    }
}

/* Passive: publish diagnostics (IRQ count; per zone: waiting-read ring + completion reasons). */
static VOID EvtStats(WDFTIMER T)
{
    CTL *c = CtlCtx((WDFDEVICE)WdfTimerGetParentObject(T));
    LONG n;
    InterlockedExchange(&c->StatsArmed, 0);
    n = InterlockedCompareExchange(&c->IrqCount, 0, 0);
    ULONG z;
    if (n != c->IrqReported) { c->IrqReported = n; RegULong(c->Dev, L"F3TsIrqCount", (ULONG)n); }
    for (z = 0; z < MAX_ZONES; z++) {
        ULONG ring[16][4], comp[3], pos = 0, imm = 0, wait = 0;
        WDFDEVICE dev = NULL;
        KIRQL irql;
        KeAcquireSpinLock(&g_Lock, &irql);
        if (g_Zones[z]) {
            ZONE *zn = g_Zones[z];
            RtlCopyMemory(ring, zn->Ring, sizeof(ring)); RtlCopyMemory(comp, zn->Comp, sizeof(comp));
            pos = zn->RingPos; dev = zn->Dev; imm = zn->ImmCount; wait = zn->WaitCount;
            WdfObjectReference(dev);
        }
        KeReleaseSpinLock(&g_Lock, irql);
        if (!dev) continue;
        {
            ULONG ordered[16][4], i;
            for (i = 0; i < 16; i++) RtlCopyMemory(ordered[i], ring[(pos + i) & 15], sizeof(ordered[i]));  /* oldest first */
            RegBinary(dev, L"F3TsWaitRing", ordered, sizeof(ordered));
            RegBinary(dev, L"F3TsWaitComp", comp, sizeof(comp));
            RegULong(dev, L"F3TsImmCount", imm);
            RegULong(dev, L"F3TsWaitCount", wait);
        }
        WdfObjectDereference(dev);
    }
}

/* ---------- controller ---------- */

static NTSTATUS CtlPrepare(WDFDEVICE Dev, WDFCMRESLIST Raw, WDFCMRESLIST Trans)
{
    CTL *c = CtlCtx(Dev);
    ULONG i, nm = 0, ni = 0, cnt = WdfCmResourceListGetCount(Trans);
    NTSTATUS st;
    for (i = 0; i < cnt; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t = WdfCmResourceListGetDescriptor(Trans, i);
        if (t->Type == CmResourceTypeMemory && nm < NCTL) {
            c->Base[nm] = (PUCHAR)MmMapIoSpaceEx(t->u.Memory.Start, t->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
            if (!c->Base[nm]) return STATUS_INSUFFICIENT_RESOURCES;
            c->Len[nm++] = t->u.Memory.Length;
        } else if (t->Type == CmResourceTypeInterrupt && ni < NCTL) {
            WDF_INTERRUPT_CONFIG ic;
            WDF_OBJECT_ATTRIBUTES a;
            WDF_INTERRUPT_CONFIG_INIT(&ic, Isr, Dpc);
            ic.InterruptRaw = WdfCmResourceListGetDescriptor(Raw, i);
            ic.InterruptTranslated = t;
            WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, IRQ_CTX);
            st = WdfInterruptCreate(Dev, &ic, &a, &c->Irq[ni]);
            if (!NT_SUCCESS(st)) return st;
            IrqCtx(c->Irq[ni])->Index = ni;
            ni++;
        }
    }
    if (nm != NCTL || ni != NCTL) return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (i = 0; i < NCTL; i++) if (c->Len[i] < 0x100) return STATUS_DEVICE_CONFIGURATION_ERROR;
    return STATUS_SUCCESS;
}

static NTSTATUS CtlRelease(WDFDEVICE Dev, WDFCMRESLIST Trans)
{
    CTL *c = CtlCtx(Dev);
    ULONG i;
    UNREFERENCED_PARAMETER(Trans);
    for (i = 0; i < NCTL; i++) if (c->Base[i]) { MmUnmapIoSpace(c->Base[i], c->Len[i]); c->Base[i] = NULL; }
    return STATUS_SUCCESS;
}

/* Interrupts are connected (D0EntryPostInterruptsEnabled would also do); all sources masked until Rearm. */
static NTSTATUS CtlD0Entry(WDFDEVICE Dev, WDF_POWER_DEVICE_STATE Prev)
{
    CTL *c = CtlCtx(Dev);
    ULONG k, n, g = 0;
    KIRQL irql;
    UNREFERENCED_PARAMETER(Prev);
    for (k = 0; k < NCTL; k++) {
        c->Mask[k] = 0xFFFFFFFFu;
        Wr(c->Base[k], REG_INT_MASK, 0xFFFFFFFFu);
        Wr(c->Base[k], REG_INT_CLR, 0xFFFFFFFFu);
        for (n = 0; n < SensCnt[k]; n++, g++) { Wr(c->Base[k], REG_THR(n), THR_OFF); c->Thr[g] = THR_OFF; }
        Wr(c->Base[k], REG_INT_EN, Rd(c->Base[k], REG_INT_EN) | 1u);
    }
    KeAcquireSpinLock(&g_Lock, &irql);
    c->Running = TRUE;
    g_Ctl = c;
    KeReleaseSpinLock(&g_Lock, irql);
    Service();
    return STATUS_SUCCESS;
}

static NTSTATUS CtlD0Exit(WDFDEVICE Dev, WDF_POWER_DEVICE_STATE Target)
{
    CTL *c = CtlCtx(Dev);
    ULONG k;
    KIRQL irql;
    UNREFERENCED_PARAMETER(Target);
    KeAcquireSpinLock(&g_Lock, &irql);
    c->Running = FALSE;
    g_Ctl = NULL;
    for (k = 0; k < NCTL; k++) {
        WdfInterruptAcquireLock(c->Irq[k]);
        c->Mask[k] = 0xFFFFFFFFu;
        Wr(c->Base[k], REG_INT_MASK, 0xFFFFFFFFu);
        Wr(c->Base[k], REG_INT_CLR, 0xFFFFFFFFu);
        WdfInterruptReleaseLock(c->Irq[k]);
        Wr(c->Base[k], REG_INT_EN, Rd(c->Base[k], REG_INT_EN) & ~1u);
    }
    KeReleaseSpinLock(&g_Lock, irql);
    WdfTimerStop(c->Timer, TRUE);
    WdfTimerStop(c->Stats, TRUE);
    InterlockedExchange(&c->StatsArmed, 0);
    return STATUS_SUCCESS;
}

/* ---------- zone sensor ---------- */

static NTSTATUS ZonePrepare(WDFDEVICE Dev, WDFCMRESLIST Raw, WDFCMRESLIST Trans)
{
    ZONE *zn = ZoneCtx(Dev);
    ACPI_EVAL_INPUT_BUFFER in = { 0 };
    UCHAR outBuf[64];
    PACPI_EVAL_OUTPUT_BUFFER out = (PACPI_EVAL_OUTPUT_BUFFER)outBuf;
    WDF_MEMORY_DESCRIPTOR mi, mo;
    ULONG_PTR got = 0;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Raw); UNREFERENCED_PARAMETER(Trans);
    in.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    in.MethodNameAsUlong = (ULONG)'FCST';   /* "TSCF" */
    RtlZeroMemory(outBuf, sizeof(outBuf));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mi, &in, sizeof(in));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mo, outBuf, sizeof(outBuf));
    st = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(Dev), NULL, IOCTL_ACPI_EVAL_METHOD, &mi, &mo, NULL, &got);
    if (!NT_SUCCESS(st)) return st;
    if (out->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE || out->Count != 1 ||
        out->Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER)
        return STATUS_ACPI_INVALID_DATA;
    zn->Sensors = out->Argument[0].Argument & ((1u << NSENS) - 1);
    return zn->Sensors ? STATUS_SUCCESS : STATUS_ACPI_INVALID_DATA;
}

static NTSTATUS ZoneD0Entry(WDFDEVICE Dev, WDF_POWER_DEVICE_STATE Prev)
{
    ZONE *zn = ZoneCtx(Dev);
    KIRQL irql;
    ULONG z;
    NTSTATUS st = STATUS_INSUFFICIENT_RESOURCES;
    UNREFERENCED_PARAMETER(Prev);
    KeAcquireSpinLock(&g_Lock, &irql);
    for (z = 0; z < MAX_ZONES; z++) if (!g_Zones[z]) { g_Zones[z] = zn; zn->Registered = TRUE; st = STATUS_SUCCESS; break; }
    KeReleaseSpinLock(&g_Lock, irql);
    if (NT_SUCCESS(st)) Service();
    return st;
}

static NTSTATUS ZoneD0Exit(WDFDEVICE Dev, WDF_POWER_DEVICE_STATE Target)
{
    ZONE *zn = ZoneCtx(Dev);
    KIRQL irql;
    ULONG z;
    UNREFERENCED_PARAMETER(Target);
    KeAcquireSpinLock(&g_Lock, &irql);
    for (z = 0; z < MAX_ZONES; z++) if (g_Zones[z] == zn) g_Zones[z] = NULL;
    zn->Registered = FALSE;
    KeReleaseSpinLock(&g_Lock, irql);
    WdfIoQueuePurgeSynchronously(zn->Pending);
    WdfIoQueueStart(zn->Pending);
    Service();
    return STATUS_SUCCESS;
}

static VOID EvtIoctl(WDFQUEUE Q, WDFREQUEST Req, size_t OutLen, size_t InLen, ULONG Code)
{
    WDFDEVICE dev = WdfIoQueueGetDevice(Q);
    ZONE *zn = ZoneCtx(dev);
    if (Code == IOCTL_THERMAL_READ_TEMPERATURE && zn) {
        PTHERMAL_WAIT_READ w;
        REQ_CTX *rc = RCtx(Req);
        NTSTATUS st;
        if (InLen != sizeof(THERMAL_WAIT_READ) || OutLen < sizeof(ULONG)) { WdfRequestComplete(Req, STATUS_INVALID_PARAMETER); return; }
        st = WdfRequestRetrieveInputBuffer(Req, sizeof(THERMAL_WAIT_READ), (PVOID *)&w, NULL);
        if (!NT_SUCCESS(st)) { WdfRequestComplete(Req, st); return; }
        rc->Low = w->LowTemperature;
        rc->High = w->HighTemperature;
        rc->Immediate = (w->Timeout == THERMAL_WAIT_READ_TIMEOUT_IMMEDIATE);
        rc->Due = (w->Timeout == THERMAL_WAIT_READ_TIMEOUT_NONE || rc->Immediate) ? MAXLONGLONG
                                                                                  : Now() + (LONGLONG)w->Timeout * 10000;
        {
            KIRQL irql;
            ULONG zt = 0;
            KeAcquireSpinLock(&g_Lock, &irql);
            if (rc->Immediate) zn->ImmCount++;
            else {
                if (g_Ctl) (VOID)ZoneTemp(g_Ctl, zn->Sensors, &zt);
                zn->Ring[zn->RingPos & 15][0] = w->Timeout; zn->Ring[zn->RingPos & 15][1] = w->LowTemperature;
                zn->Ring[zn->RingPos & 15][2] = w->HighTemperature; zn->Ring[zn->RingPos & 15][3] = zt;
                zn->RingPos++;
                zn->WaitCount++;
            }
            if (g_Ctl) StatsKick(g_Ctl);
            KeReleaseSpinLock(&g_Lock, irql);
        }
        st = WdfRequestForwardToIoQueue(Req, zn->Pending);
        if (!NT_SUCCESS(st)) { WdfRequestComplete(Req, st); return; }
        Service();
        return;
    }
    {   /* not ours: pass down to the ACPI PDO */
        WDF_REQUEST_SEND_OPTIONS so;
        WdfRequestFormatRequestUsingCurrentType(Req);
        WDF_REQUEST_SEND_OPTIONS_INIT(&so, WDF_REQUEST_SEND_OPTION_SEND_AND_FORGET);
        if (!WdfRequestSend(Req, WdfDeviceGetIoTarget(dev), &so)) WdfRequestComplete(Req, WdfRequestGetStatus(Req));
    }
}

static VOID EvtInternalIoctl(WDFQUEUE Q, WDFREQUEST Req, size_t OutLen, size_t InLen, ULONG Code)
{
    WDF_REQUEST_SEND_OPTIONS so;
    UNREFERENCED_PARAMETER(OutLen); UNREFERENCED_PARAMETER(InLen); UNREFERENCED_PARAMETER(Code);
    WdfRequestFormatRequestUsingCurrentType(Req);
    WDF_REQUEST_SEND_OPTIONS_INIT(&so, WDF_REQUEST_SEND_OPTION_SEND_AND_FORGET);
    if (!WdfRequestSend(Req, WdfDeviceGetIoTarget(WdfIoQueueGetDevice(Q)), &so)) WdfRequestComplete(Req, WdfRequestGetStatus(Req));
}

/* ---------- add ---------- */

static BOOLEAN IsController(PWDFDEVICE_INIT Init)
{
    WDFMEMORY m;
    BOOLEAN r = FALSE;
    if (NT_SUCCESS(WdfFdoInitAllocAndQueryProperty(Init, DevicePropertyHardwareID, NonPagedPoolNx, WDF_NO_OBJECT_ATTRIBUTES, &m))) {
        /* multi-sz: ACPI\VEN_F3TS&DEV_0001, ACPI\F3TS0001, *F3TS0001 - look for "F3TS" in any of them */
        size_t len, i;
        PCWSTR s = (PCWSTR)WdfMemoryGetBuffer(m, &len);
        len /= sizeof(WCHAR);
        for (i = 0; i + 4 <= len && !r; i++)
            r = (s[i] == L'F' || s[i] == L'f') && s[i + 1] == L'3' && (s[i + 2] == L'T' || s[i + 2] == L't') &&
                (s[i + 3] == L'S' || s[i + 3] == L's');
        WdfObjectDelete(m);
    }
    return r;
}

static NTSTATUS EvtAdd(WDFDRIVER Drv, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES a;
    WDF_IO_QUEUE_CONFIG qc;
    WDFDEVICE dev;
    NTSTATUS st;
    BOOLEAN ctl = IsController(Init);
    UNREFERENCED_PARAMETER(Drv);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    if (ctl) {
        pnp.EvtDevicePrepareHardware = CtlPrepare;
        pnp.EvtDeviceReleaseHardware = CtlRelease;
        pnp.EvtDeviceD0Entry = CtlD0Entry;
        pnp.EvtDeviceD0Exit = CtlD0Exit;
    } else {
        pnp.EvtDevicePrepareHardware = ZonePrepare;
        pnp.EvtDeviceD0Entry = ZoneD0Entry;
        pnp.EvtDeviceD0Exit = ZoneD0Exit;
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, REQ_CTX);
        WdfDeviceInitSetRequestAttributes(Init, &a);
    }
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);

    if (ctl) { WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, CTL); }
    else { WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, ZONE); }
    st = WdfDeviceCreate(&Init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoDeviceControl = ctl ? NULL : EvtIoctl;
    qc.EvtIoInternalDeviceControl = EvtInternalIoctl;
    qc.PowerManaged = WdfFalse;
    if (ctl) {
        /* the controller answers nothing itself: internal IOCTLs go down to ACPI */
        st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, NULL);
        if (!NT_SUCCESS(st)) return st;
        {
            CTL *c = CtlCtx(dev);
            WDF_TIMER_CONFIG tc;
            c->Dev = dev;
            WDF_TIMER_CONFIG_INIT(&tc, EvtTimer);
            tc.AutomaticSerialization = FALSE;
            WDF_OBJECT_ATTRIBUTES_INIT(&a);
            a.ParentObject = dev;
            st = WdfTimerCreate(&tc, &a, &c->Timer);
            if (!NT_SUCCESS(st)) return st;
            WDF_TIMER_CONFIG_INIT(&tc, EvtStats);
            tc.AutomaticSerialization = FALSE;
            WDF_OBJECT_ATTRIBUTES_INIT(&a);
            a.ParentObject = dev;
            a.ExecutionLevel = WdfExecutionLevelPassive;
            st = WdfTimerCreate(&tc, &a, &c->Stats);
        }
        return st;
    }
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    if (!NT_SUCCESS(st)) return st;
    {
        ZONE *zn = ZoneCtx(dev);
        zn->Dev = dev;
        WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
        qc.PowerManaged = WdfFalse;
        st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &zn->Pending);
    }
    return st;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    WDF_DRIVER_CONFIG c;
    KeInitializeSpinLock(&g_Lock);
    WDF_DRIVER_CONFIG_INIT(&c, EvtAdd);
    return WdfDriverCreate(Drv, Reg, WDF_NO_OBJECT_ATTRIBUTES, &c, WDF_NO_HANDLE);
}
