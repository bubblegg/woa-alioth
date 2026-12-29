/*
 * f3ptcc - Poco F3 (SM8250 + PM8150B): power-only driver for PTCC (ACPI\QCOM257A), replacing Qualcomm's qcpmictcc.
 *
 * PTCC is the PM8150B Type-C / PD PHY controller node. Its DSDT PEP entry gives one component (F0 only) with two
 * P-states: P0 votes LDO2_A 3.072 V (vdd-pdphy, shared with the USB 2.0 PHY) and LDO12_A 1.8 V; P1 removes both votes.
 * qcpmictcc did two jobs: (1) it held P0 through PoFx, so the rails stay on, and (2) it serviced the PD PHY
 * interrupts for qcusbctcpm, which f3typec replaced. Job (2) made it consume the PD partner's replies before
 * f3typec could read them. Without job (1) (null driver test, 2026-12-15) the USB link died.
 *
 * This driver does job (1) only, exactly the way qcpmictcc does it, with public PoFx calls: register the device
 * (1 component, 1 idle state F0), let PEP describe the component's perf states (PoFxRegisterComponentPerfStates with
 * no input info), start power management, activate the component (never idled) and request perf state index 0.
 * It maps no registers and connects none of PTCC's interrupts: the PD PHY belongs to f3typec alone.
 *
 * Diagnostics (REG_DWORD under the device's "Device Parameters"): RegStatus, PerfStatus, PerfSets, Set0Type,
 * Set0Count, Set0Value0, Set0Value1, PerfDone (1 = PEP reported success, 2 = failure), Active.
 */
#include <ntddk.h>
#include <wdf.h>

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD evt_device_add;
EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT evt_smio_init;
EVT_WDF_DEVICE_SELF_MANAGED_IO_RESTART evt_smio_restart;
EVT_WDF_DEVICE_SELF_MANAGED_IO_CLEANUP evt_smio_cleanup;

typedef struct dev_ctx {
    WDFDEVICE dev;
    POHANDLE po;
    BOOLEAN started;
    BOOLEAN active;
    KEVENT perf_done;
    LONG perf_ok;
    PPO_FX_COMPONENT_PERF_INFO perf_info; /* allocated by PoFx, kept for the device's lifetime */
} dev_ctx_t;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(dev_ctx_t, get_ctx);

static void diag(dev_ctx_t* x, PCWSTR name, ULONG v)
{
    WDFKEY k;
    UNICODE_STRING n;
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(x->dev, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &k)))
        return;
    RtlInitUnicodeString(&n, name);
    (void)WdfRegistryAssignULong(k, &n, v);
    WdfRegistryClose(k);
}

/* ---- PoFx callbacks: the single component is activated once and never idled ---- */
static VOID po_component_active(PVOID ctx, ULONG comp) { UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(comp); }
static VOID po_component_idle(PVOID ctx, ULONG comp) { UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(comp); }

static VOID po_idle_state(PVOID ctx, ULONG comp, ULONG state)
{
    UNREFERENCED_PARAMETER(state);
    PoFxCompleteIdleState(((dev_ctx_t*)ctx)->po, comp);
}

static VOID po_power_required(PVOID ctx)
{
    PoFxReportDevicePoweredOn(((dev_ctx_t*)ctx)->po);
}

static VOID po_power_not_required(PVOID ctx)
{
    PoFxCompleteDevicePowerNotRequired(((dev_ctx_t*)ctx)->po);
}

static NTSTATUS po_power_control(PVOID ctx, LPCGUID code, PVOID in, SIZE_T in_sz, PVOID out, SIZE_T out_sz, PSIZE_T ret)
{
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(code); UNREFERENCED_PARAMETER(in);
    UNREFERENCED_PARAMETER(in_sz); UNREFERENCED_PARAMETER(out); UNREFERENCED_PARAMETER(out_sz);
    if (ret)
        *ret = 0;
    return STATUS_NOT_SUPPORTED;
}

static VOID po_perf_done(PVOID ctx, ULONG comp, BOOLEAN ok, PVOID req)
{
    dev_ctx_t* x = (dev_ctx_t*)ctx;
    UNREFERENCED_PARAMETER(comp); UNREFERENCED_PARAMETER(req);
    InterlockedExchange(&x->perf_ok, ok ? 1 : 2);
    KeSetEvent(&x->perf_done, IO_NO_INCREMENT, FALSE);
}

NTSTATUS evt_smio_init(WDFDEVICE dev)
{
    dev_ctx_t* x = get_ctx(dev);
    PO_FX_COMPONENT_IDLE_STATE f0 = { 0, 0, 0 };
    PO_FX_DEVICE pd;
    PO_FX_PERF_STATE_CHANGE ch;
    LARGE_INTEGER to;
    NTSTATUS st;

    RtlZeroMemory(&pd, sizeof(pd));
    pd.Version = PO_FX_VERSION_V1;
    pd.ComponentCount = 1;
    pd.Components[0].IdleStateCount = 1;
    pd.Components[0].IdleStates = &f0;
    pd.ComponentActiveConditionCallback = po_component_active;
    pd.ComponentIdleConditionCallback = po_component_idle;
    pd.ComponentIdleStateCallback = po_idle_state;
    pd.DevicePowerRequiredCallback = po_power_required;
    pd.DevicePowerNotRequiredCallback = po_power_not_required;
    pd.PowerControlCallback = po_power_control;
    pd.DeviceContext = x;

    st = PoFxRegisterDevice(WdfDeviceWdmGetPhysicalDevice(dev), &pd, &x->po);
    diag(x, L"RegStatus", (ULONG)st);
    if (!NT_SUCCESS(st)) {
        x->po = NULL;
        return STATUS_SUCCESS; /* nothing else depends on this driver's state; keep the device started for UCP0 */
    }

    /* PEP describes the perf sets (the DSDT P-states); PoFx allocates the description */
    st = PoFxRegisterComponentPerfStates(x->po, 0, 0, po_perf_done, NULL, &x->perf_info);
    diag(x, L"PerfStatus", (ULONG)st);
    if (NT_SUCCESS(st) && x->perf_info) {
        diag(x, L"PerfSets", x->perf_info->PerfStateSetsCount);
        if (x->perf_info->PerfStateSetsCount) {
            PPO_FX_COMPONENT_PERF_SET s = &x->perf_info->PerfStateSets[0];
            diag(x, L"Set0Type", (ULONG)s->Type);
            if (s->Type == PoFxPerfStateTypeDiscrete) {
                diag(x, L"Set0Count", s->Discrete.Count);
                if (s->Discrete.Count > 0 && s->Discrete.States)
                    diag(x, L"Set0Value0", (ULONG)s->Discrete.States[0].Value);
                if (s->Discrete.Count > 1 && s->Discrete.States)
                    diag(x, L"Set0Value1", (ULONG)s->Discrete.States[1].Value);
            }
        }
    }

    PoFxStartDevicePowerManagement(x->po);
    x->started = TRUE;
    PoFxActivateComponent(x->po, 0, PO_FX_FLAG_BLOCKING);
    x->active = TRUE;
    diag(x, L"Active", 1);

    if (NT_SUCCESS(st) && x->perf_info && x->perf_info->PerfStateSetsCount &&
        x->perf_info->PerfStateSets[0].Type == PoFxPerfStateTypeDiscrete &&
        x->perf_info->PerfStateSets[0].Discrete.Count) {
        KeInitializeEvent(&x->perf_done, NotificationEvent, FALSE);
        RtlZeroMemory(&ch, sizeof(ch));
        ch.Set = 0;
        ch.StateIndex = 0; /* P0: rails voted on */
        PoFxIssueComponentPerfStateChange(x->po, PO_FX_FLAG_BLOCKING, 0, &ch, NULL);
        to.QuadPart = -10000LL * 2000;
        (void)KeWaitForSingleObject(&x->perf_done, Executive, KernelMode, FALSE, &to);
        diag(x, L"PerfDone", (ULONG)x->perf_ok);
    }
    return STATUS_SUCCESS;
}

/* v2: back in D0 after a system sleep (S4). A driver with its own PoFx registration has to say so: Windows holds the
 * system power-up request of this device, and of everything that depends on it (UCP0, URS0), until it hears it; 0x9F after 2 min. */
NTSTATUS evt_smio_restart(WDFDEVICE dev)
{
    dev_ctx_t* x = get_ctx(dev);
    if (x->po && x->started)
        PoFxReportDevicePoweredOn(x->po);
    return STATUS_SUCCESS;
}

VOID evt_smio_cleanup(WDFDEVICE dev)
{
    dev_ctx_t* x = get_ctx(dev);
    if (!x->po)
        return;
    if (x->active) {
        PoFxIdleComponent(x->po, 0, PO_FX_FLAG_BLOCKING);
        x->active = FALSE;
    }
    PoFxUnregisterDevice(x->po);
    x->po = NULL;
}

NTSTATUS evt_device_add(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attr;
    WDFDEVICE dev;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(drv);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceSelfManagedIoInit = evt_smio_init;
    pnp.EvtDeviceSelfManagedIoRestart = evt_smio_restart;
    pnp.EvtDeviceSelfManagedIoCleanup = evt_smio_cleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, dev_ctx_t);
    st = WdfDeviceCreate(&init, &attr, &dev);
    if (!NT_SUCCESS(st))
        return st;
    get_ctx(dev)->dev = dev;
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, evt_device_add);
    return WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
