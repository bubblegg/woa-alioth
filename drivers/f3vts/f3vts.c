/*
 * f3vts - Poco F3 (alioth) PMIC thermistor temperature sensor for ACPI thermal zones.
 *
 * Windows model (Microsoft thermal extensions): a ThermalZone (no _HID) returns this sensor device from
 * _DSM {14d399cd-7a27-4b18-8fb4-7cb7b9f4e500} function 2 and lists it in _DEP. acpi.sys then sends
 * IOCTL_THERMAL_READ_TEMPERATURE (THERMAL_WAIT_READ in, ULONG tenths of Kelvin out) to this device:
 *   Timeout 0 = return now, 0xFFFFFFFF = no timeout, else ms; complete early when the temperature leaves
 *   [LowTemperature, HighTemperature].
 *
 * The temperature comes from Qualcomm's own PMIC ADC driver (qcadc, \??\QCOM_ADC[2|3], which owns the
 * ADC hardware over SPMI) through its client IOCTLs - no direct hardware access here:
 *   0x8ADC2000 GetChannel : in = channel name (ASCII, NUL)  out = ULONG status (0 found), ULONG channel id
 *   0x8ADC2004 ReadChannel: in = ULONG channel id           out = ULONG status (0 ok), LONG physical,
 *                                                                ULONG percent, ULONG microvolts, ULONG code
 * Per-device configuration comes from ACPI method TSCF on the sensor device:
 *   Package { "\\??\\QCOM_ADC", "SYS_THERM1", <divisor: physical units per degree C (1 or 1000)> }
 *
 * The ADC channels have no interrupt here, so pending threshold reads are re-evaluated every SAMPLE_MS.
 */
#include <ntddk.h>
#include <wdf.h>
#include <poclass.h>
#include <acpiioct.h>

#define IOCTL_QCADC_GET_CHANNEL  0x8ADC2000u
#define IOCTL_QCADC_READ_CHANNEL 0x8ADC2004u
#define SAMPLE_MS                2000
#define NOT_READY_FAIL_MS        5000
#define KELVIN_0C                2732  /* tenths of K */

typedef struct _DEV_CTX {
    WDFQUEUE    Pending;
    WDFTIMER    Timer;
    WDFWAITLOCK Lock;
    WDFIOTARGET Adc;
    BOOLEAN     AdcOpen;
    BOOLEAN     HaveChannel;
    BOOLEAN     Valid;
    BOOLEAN     Running;
    ULONG       ChannelId;
    LONG        Divisor;
    ULONG       Temp;          /* tenths of K */
    NTSTATUS    LastStatus;
    WCHAR       AdcName[64];
    CHAR        ChanName[32];
} DEV_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEV_CTX, Ctx)

typedef struct _REQ_CTX {
    LONGLONG Due;              /* system time; MAXLONGLONG = never */
    LONGLONG Queued;
    ULONG    Low, High;
    BOOLEAN  Immediate;
} REQ_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(REQ_CTX, RCtx)

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD EvtAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE EvtRelease;
static EVT_WDF_DEVICE_D0_ENTRY EvtD0Entry;
static EVT_WDF_DEVICE_D0_EXIT EvtD0Exit;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL EvtIoctl;
static EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL EvtInternalIoctl;
static EVT_WDF_TIMER EvtTimer;

static LONGLONG Now(void) { LARGE_INTEGER t; KeQuerySystemTimePrecise(&t); return t.QuadPart; }

static void SetStatus(WDFDEVICE Dev, DEV_CTX *dx, NTSTATUS st)
{
    WDFKEY key; DECLARE_CONST_UNICODE_STRING(v, L"F3VtsLastStatus");
    if (dx->LastStatus == st) return;
    dx->LastStatus = st;
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Dev, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        WdfRegistryAssignULong(key, &v, (ULONG)st);
        WdfRegistryClose(key);
    }
}

/* Evaluate TSCF on our own ACPI device (the PDO below us). */
static NTSTATUS ReadConfig(WDFDEVICE Dev, DEV_CTX *dx)
{
    ACPI_EVAL_INPUT_BUFFER in = { 0 };
    UCHAR outBuf[512];
    PACPI_EVAL_OUTPUT_BUFFER out = (PACPI_EVAL_OUTPUT_BUFFER)outBuf;
    WDF_MEMORY_DESCRIPTOR mi, mo;
    ULONG_PTR got = 0;
    PACPI_METHOD_ARGUMENT a;
    NTSTATUS st;
    ULONG i;
    PUCHAR end;

    in.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE;
    in.MethodNameAsUlong = (ULONG)'FCST';   /* "TSCF" */
    RtlZeroMemory(outBuf, sizeof(outBuf));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mi, &in, sizeof(in));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mo, outBuf, sizeof(outBuf));
    st = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(Dev), NULL, IOCTL_ACPI_EVAL_METHOD, &mi, &mo, NULL, &got);
    if (!NT_SUCCESS(st)) return st;
    if (out->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE || out->Count < 3 || out->Length > sizeof(outBuf))
        return STATUS_ACPI_INVALID_DATA;
    end = outBuf + out->Length;
    a = out->Argument;
    for (i = 0; i < 3; i++) {
        if ((PUCHAR)a + FIELD_OFFSET(ACPI_METHOD_ARGUMENT, Data) > end || (PUCHAR)ACPI_METHOD_NEXT_ARGUMENT(a) > end)
            return STATUS_ACPI_INVALID_DATA;
        if (i < 2) {
            ULONG n = a->DataLength, k;
            if (a->Type != ACPI_METHOD_ARGUMENT_STRING || n < 2) return STATUS_ACPI_INVALID_DATA;
            if (i == 0) {
                if (n > RTL_NUMBER_OF(dx->AdcName)) return STATUS_ACPI_INVALID_DATA;
                for (k = 0; k < n; k++) dx->AdcName[k] = (WCHAR)a->Data[k];
                dx->AdcName[n - 1] = 0;
            } else {
                if (n > sizeof(dx->ChanName)) return STATUS_ACPI_INVALID_DATA;
                RtlCopyMemory(dx->ChanName, a->Data, n);
                dx->ChanName[n - 1] = 0;
            }
        } else {
            if (a->Type != ACPI_METHOD_ARGUMENT_INTEGER || a->Argument == 0 || a->Argument > 1000000)
                return STATUS_ACPI_INVALID_DATA;
            dx->Divisor = (LONG)a->Argument;
        }
        a = ACPI_METHOD_NEXT_ARGUMENT(a);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS AdcIoctl(DEV_CTX *dx, ULONG code, PVOID in, ULONG inLen, PVOID out, ULONG outLen)
{
    WDF_MEMORY_DESCRIPTOR mi, mo;
    WDF_REQUEST_SEND_OPTIONS so;
    ULONG_PTR got = 0;
    NTSTATUS st;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mi, in, inLen);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mo, out, outLen);
    WDF_REQUEST_SEND_OPTIONS_INIT(&so, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&so, WDF_REL_TIMEOUT_IN_SEC(2));
    st = WdfIoTargetSendIoctlSynchronously(dx->Adc, NULL, code, &mi, &mo, &so, &got);
    if (NT_SUCCESS(st) && got != outLen) st = STATUS_INVALID_BUFFER_SIZE;
    return st;
}

/* PASSIVE_LEVEL. Opens the ADC target / resolves the channel on first use, then reads one sample. */
static NTSTATUS Sample(WDFDEVICE Dev, DEV_CTX *dx)
{
    NTSTATUS st;
    ULONG r[5];
    LONGLONG t;
    if (!dx->AdcOpen) {
        WDF_IO_TARGET_OPEN_PARAMS op;
        UNICODE_STRING name;
        RtlInitUnicodeString(&name, dx->AdcName);
        WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&op, &name, GENERIC_READ | GENERIC_WRITE);
        st = WdfIoTargetOpen(dx->Adc, &op);
        if (!NT_SUCCESS(st)) return st;
        dx->AdcOpen = TRUE;
    }
    if (!dx->HaveChannel) {
        ULONG o[2] = { 0, 0 };
        st = AdcIoctl(dx, IOCTL_QCADC_GET_CHANNEL, dx->ChanName, (ULONG)strlen(dx->ChanName) + 1, o, sizeof(o));
        if (!NT_SUCCESS(st)) return st;
        if (o[0] != 0) return STATUS_NOT_FOUND;
        dx->ChannelId = o[1];
        dx->HaveChannel = TRUE;
    }
    RtlZeroMemory(r, sizeof(r));
    st = AdcIoctl(dx, IOCTL_QCADC_READ_CHANNEL, &dx->ChannelId, sizeof(ULONG), r, sizeof(r));
    if (!NT_SUCCESS(st)) return st;
    if (r[0] != 0) return STATUS_DEVICE_NOT_READY;
    t = (LONGLONG)(LONG)r[1] * 10;
    t = t >= 0 ? (t + dx->Divisor / 2) / dx->Divisor : (t - dx->Divisor / 2) / dx->Divisor;
    t += KELVIN_0C;
    if (t < KELVIN_0C - 400 || t > KELVIN_0C + 1500) return STATUS_DEVICE_DATA_ERROR;   /* -40..150 C */
    dx->Temp = (ULONG)t;
    UNREFERENCED_PARAMETER(Dev);
    return STATUS_SUCCESS;
}

static void CompleteRead(WDFREQUEST Req, NTSTATUS st, ULONG temp)
{
    PULONG out;
    if (NT_SUCCESS(st)) {
        st = WdfRequestRetrieveOutputBuffer(Req, sizeof(ULONG), (PVOID *)&out, NULL);
        if (NT_SUCCESS(st)) { *out = temp; WdfRequestCompleteWithInformation(Req, STATUS_SUCCESS, sizeof(ULONG)); return; }
    }
    WdfRequestComplete(Req, st);
}

/* Passive level; Lock keeps a re-armed timer from running two samples at once. */
static VOID EvtTimer(WDFTIMER Timer)
{
    WDFDEVICE dev = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    DEV_CTX *dx = Ctx(dev);
    WDFREQUEST cur = NULL, next = NULL, got;
    LONGLONG now, wait = (LONGLONG)SAMPLE_MS * 10000, nearest = MAXLONGLONG;
    BOOLEAN any = FALSE;
    NTSTATUS st;
    ULONG guard = 0;

    WdfWaitLockAcquire(dx->Lock, NULL);
    if (!dx->Running) { WdfWaitLockRelease(dx->Lock); return; }
    st = Sample(dev, dx);
    dx->Valid = NT_SUCCESS(st);
    SetStatus(dev, dx, st);
    now = Now();

    for (;;) {
        if (++guard > 1000) break;
        st = WdfIoQueueFindRequest(dx->Pending, cur, NULL, NULL, &next);
        if (cur) { WdfObjectDereference(cur); cur = NULL; }
        if (st == STATUS_NOT_FOUND) continue;          /* cur left the queue (cancelled): rescan */
        if (!NT_SUCCESS(st)) break;                    /* STATUS_NO_MORE_ENTRIES */
        {
            REQ_CTX *rc = RCtx(next);
            BOOLEAN done = FALSE; NTSTATUS rs = STATUS_SUCCESS;
            if (dx->Valid) {
                done = rc->Immediate || dx->Temp < rc->Low || dx->Temp > rc->High || now >= rc->Due;
            } else if (now - rc->Queued >= (LONGLONG)NOT_READY_FAIL_MS * 10000 && (rc->Immediate || now >= rc->Due)) {
                done = TRUE; rs = dx->LastStatus;
            }
            if (done && NT_SUCCESS(WdfIoQueueRetrieveFoundRequest(dx->Pending, next, &got))) {
                WdfObjectDereference(next);
                CompleteRead(got, rs, dx->Temp);
                continue;                               /* rescan from the head */
            }
            any = TRUE;
            if (rc->Due != MAXLONGLONG && rc->Due < nearest) nearest = rc->Due;
            cur = next;
        }
    }
    if (cur) WdfObjectDereference(cur);
    if (any) {
        if (!dx->Valid) wait = 1000 * 10000;
        if (nearest != MAXLONGLONG && nearest - now < wait) wait = nearest - now;
        if (wait < 10 * 10000) wait = 10 * 10000;
        WdfTimerStart(Timer, -wait);
    }
    WdfWaitLockRelease(dx->Lock);
}

static VOID EvtIoctl(WDFQUEUE Q, WDFREQUEST Req, size_t OutLen, size_t InLen, ULONG Code)
{
    WDFDEVICE dev = WdfIoQueueGetDevice(Q);
    DEV_CTX *dx = Ctx(dev);
    if (Code == IOCTL_THERMAL_READ_TEMPERATURE) {
        PTHERMAL_WAIT_READ w;
        REQ_CTX *rc = RCtx(Req);
        NTSTATUS st;
        if (InLen != sizeof(THERMAL_WAIT_READ) || OutLen < sizeof(ULONG)) { WdfRequestComplete(Req, STATUS_INVALID_PARAMETER); return; }
        st = WdfRequestRetrieveInputBuffer(Req, sizeof(THERMAL_WAIT_READ), (PVOID *)&w, NULL);
        if (!NT_SUCCESS(st)) { WdfRequestComplete(Req, st); return; }
        rc->Queued = Now();
        rc->Low = w->LowTemperature;
        rc->High = w->HighTemperature;
        rc->Immediate = (w->Timeout == THERMAL_WAIT_READ_TIMEOUT_IMMEDIATE);
        rc->Due = (w->Timeout == THERMAL_WAIT_READ_TIMEOUT_NONE || rc->Immediate) ? MAXLONGLONG
                                                                                  : rc->Queued + (LONGLONG)w->Timeout * 10000;
        st = WdfRequestForwardToIoQueue(Req, dx->Pending);
        if (!NT_SUCCESS(st)) { WdfRequestComplete(Req, st); return; }
        if (dx->Running) WdfTimerStart(dx->Timer, WDF_REL_TIMEOUT_IN_MS(1));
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

static NTSTATUS EvtPrepare(WDFDEVICE Dev, WDFCMRESLIST Raw, WDFCMRESLIST Trans)
{
    DEV_CTX *dx = Ctx(Dev);
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Raw); UNREFERENCED_PARAMETER(Trans);
    st = ReadConfig(Dev, dx);
    SetStatus(Dev, dx, st);
    return st;
}

static NTSTATUS EvtRelease(WDFDEVICE Dev, WDFCMRESLIST Trans)
{
    DEV_CTX *dx = Ctx(Dev);
    UNREFERENCED_PARAMETER(Trans);
    if (dx->AdcOpen) { WdfIoTargetClose(dx->Adc); dx->AdcOpen = FALSE; dx->HaveChannel = FALSE; }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Entry(WDFDEVICE Dev, WDF_POWER_DEVICE_STATE Prev)
{
    DEV_CTX *dx = Ctx(Dev);
    UNREFERENCED_PARAMETER(Prev);
    dx->Running = TRUE;
    WdfTimerStart(dx->Timer, WDF_REL_TIMEOUT_IN_MS(1));
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Exit(WDFDEVICE Dev, WDF_POWER_DEVICE_STATE Target)
{
    DEV_CTX *dx = Ctx(Dev);
    UNREFERENCED_PARAMETER(Target);
    dx->Running = FALSE;
    WdfTimerStop(dx->Timer, TRUE);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtAdd(WDFDRIVER Drv, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES a;
    WDF_IO_QUEUE_CONFIG qc;
    WDF_TIMER_CONFIG tc;
    WDFDEVICE dev;
    DEV_CTX *dx;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(Drv);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepare;
    pnp.EvtDeviceReleaseHardware = EvtRelease;
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    pnp.EvtDeviceD0Exit = EvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, REQ_CTX);
    WdfDeviceInitSetRequestAttributes(Init, &a);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, DEV_CTX);
    st = WdfDeviceCreate(&Init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    dx = Ctx(dev);
    dx->Divisor = 1;
    dx->LastStatus = STATUS_PENDING;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoDeviceControl = EvtIoctl;
    qc.EvtIoInternalDeviceControl = EvtInternalIoctl;
    qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    if (!NT_SUCCESS(st)) return st;

    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
    qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &dx->Pending);
    if (!NT_SUCCESS(st)) return st;

    WDF_TIMER_CONFIG_INIT(&tc, EvtTimer);
    tc.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = dev;
    a.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfTimerCreate(&tc, &a, &dx->Timer);
    if (!NT_SUCCESS(st)) return st;
    st = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &dx->Lock);
    if (!NT_SUCCESS(st)) return st;

    st = WdfIoTargetCreate(dev, WDF_NO_OBJECT_ATTRIBUTES, &dx->Adc);
    return st;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    WDF_DRIVER_CONFIG c;
    WDF_DRIVER_CONFIG_INIT(&c, EvtAdd);
    return WdfDriverCreate(Drv, Reg, WDF_NO_OBJECT_ATTRIBUTES, &c, WDF_NO_HANDLE);
}
