/*
 * f3ipcc - Poco F3 (alioth) IPCC interrupt demultiplexer (KMDF), ACPI\QCOM25C2 (\_SB.IPCC).
 *
 * The SM8250 firmware of the audio (LPASS) and sensor (SLPI) processors signals the CPU through the IPCC (inter processor
 * communication controller, 0x408000; Linux qcom-ipcc): one interrupt, GSIV 0x105, and a register that tells who signalled
 * what. Qualcomm's Windows drivers for this platform (qcglink) come from the SM8150 generation and wait for one direct
 * interrupt per signal, which nothing raises here. This driver takes the IPCC interrupt, reads the signals and sets the
 * interrupt that qcglink waits for pending in the GIC distributor. Replaces the 1 ms polling thread in the PEP (IpccBridge).
 * The other direction needs no driver: qcglink writes a value to an address from its tables (tools\patch_qcglink8250.py).
 *
 * v2: not the power policy owner, so it has no D3 during a system sleep. The audio driver sends the DSP a last message on the
 * way down and waits for the answer without a limit; v1 was already asleep by then and hibernation hung. After the resume from
 * hibernation the IPCC starts from reset, its enables are written again with the system power IRP.
 *
 * IOCTL 0x8F412000 on \\.\F3Ipcc (administrators): F3IPCC_STATUS.
 */
#include <ntddk.h>
#include <wdf.h>

#define IPCC_PA        0x00408000ULL
#define RECV_ID        0x10        /* next pending signal, 0xFFFFFFFF = none */
#define RECV_ENABLE    0x14
#define RECV_DISABLE   0x18
#define RECV_CLEAR     0x1C
#define IPCC_NONE      0xFFFFFFFFu
#define ID(client, signal) (((ULONG)(client) << 16) | (signal))
#define LPASS          3
#define SLPI           4
#define SIG_GLINK      0
#define SIG_SMP2P      2
#define GICD_PA        0x17A00000ULL
#define GICD_ISPENDR   0x200

static const struct { ULONG Id, Gsiv; } g_Map[] = {     /* GSIVs: _CRS of \_SB.GLNK */
    { ID(LPASS, SIG_GLINK), 0xBC }, { ID(LPASS, SIG_SMP2P), 0xBE },
    { ID(SLPI,  SIG_GLINK), 0xCA }, { ID(SLPI,  SIG_SMP2P), 0xCC } };
#define NMAP RTL_NUMBER_OF(g_Map)

#define IOCTL_F3IPCC_STATUS 0x8F412000u
typedef struct _F3IPCC_STATUS {
    ULONG Version;
    ULONG Interrupts;
    ULONG Count[NMAP];        /* adsp glink, adsp smp2p, slpi glink, slpi smp2p */
    ULONG Other, LastOther;
    ULONG Empty;              /* interrupts without a signal */
    ULONG MaxPerInterrupt;
} F3IPCC_STATUS;

typedef struct _DEV_CTX {
    volatile UCHAR *Ipcc, *Gicd;
    WDFINTERRUPT Int;
    F3IPCC_STATUS S;
} DEV_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEV_CTX, Ctx)

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD EvtAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE EvtRelease;
static EVT_WDF_INTERRUPT_ISR EvtIsr;
static EVT_WDF_INTERRUPT_ENABLE EvtEnable;
static EVT_WDF_INTERRUPT_DISABLE EvtDisable;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL EvtIoctl;
static EVT_WDFDEVICE_WDM_IRP_PREPROCESS EvtSetPower;

static ULONG R32(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static VOID W32(volatile UCHAR *b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }

/* At DIRQL (ISR or with the interrupt lock held). The interrupt is handled as an edge, so everything is taken out. */
static ULONG Drain(DEV_CTX *c)
{
    ULONG n, i, id;
    for (n = 0; n < 4096; n++) {
        id = R32(c->Ipcc, RECV_ID);
        if (id == IPCC_NONE) break;
        W32(c->Ipcc, RECV_CLEAR, id);        /* clear first: a new signal after this is a new one */
        for (i = 0; i < NMAP; i++)
            if (g_Map[i].Id == id) {
                c->S.Count[i]++;
                W32(c->Gicd, GICD_ISPENDR + (g_Map[i].Gsiv / 32) * 4, 1u << (g_Map[i].Gsiv % 32));
                break;
            }
        if (i == NMAP) { c->S.Other++; c->S.LastOther = id; }
    }
    if (n > c->S.MaxPerInterrupt) c->S.MaxPerInterrupt = n;
    return n;
}

static BOOLEAN EvtIsr(WDFINTERRUPT Int, ULONG Msg)
{
    DEV_CTX *c = Ctx(WdfInterruptGetDevice(Int));
    UNREFERENCED_PARAMETER(Msg);
    c->S.Interrupts++;
    if (!Drain(c)) { c->S.Empty++; return FALSE; }
    return TRUE;
}

static NTSTATUS EvtEnable(WDFINTERRUPT Int, WDFDEVICE Dev)
{
    DEV_CTX *c = Ctx(Dev); ULONG i;
    UNREFERENCED_PARAMETER(Int);
    for (i = 0; i < NMAP; i++) W32(c->Ipcc, RECV_ENABLE, g_Map[i].Id);
    (void)Drain(c);                          /* sent before we were here */
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDisable(WDFINTERRUPT Int, WDFDEVICE Dev)
{
    DEV_CTX *c = Ctx(Dev); ULONG i;
    UNREFERENCED_PARAMETER(Int);
    for (i = 0; i < NMAP; i++) W32(c->Ipcc, RECV_DISABLE, g_Map[i].Id);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtSetPower(WDFDEVICE Dev, PIRP Irp)
{
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(Irp);
    DEV_CTX *c = Ctx(Dev);
    if (sl->Parameters.Power.Type == SystemPowerState && sl->Parameters.Power.State.SystemState == PowerSystemWorking &&
        c->Ipcc && c->Gicd) {
        WdfInterruptAcquireLock(c->Int);
        (void)EvtEnable(c->Int, Dev);
        WdfInterruptReleaseLock(c->Int);
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(Dev, Irp);
}

static PVOID MapPa(ULONGLONG pa, SIZE_T len)
{
    PHYSICAL_ADDRESS p; p.QuadPart = (LONGLONG)pa;
    return MmMapIoSpaceEx(p, len, PAGE_READWRITE | PAGE_NOCACHE);
}

static NTSTATUS EvtPrepare(WDFDEVICE Dev, WDFCMRESLIST Raw, WDFCMRESLIST Xlat)
{
    DEV_CTX *c = Ctx(Dev);
    UNREFERENCED_PARAMETER(Raw); UNREFERENCED_PARAMETER(Xlat);
    c->Ipcc = (volatile UCHAR *)MapPa(IPCC_PA, 0x1000);
    c->Gicd = (volatile UCHAR *)MapPa(GICD_PA, 0x1000);
    return c->Ipcc && c->Gicd ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

static NTSTATUS EvtRelease(WDFDEVICE Dev, WDFCMRESLIST Xlat)
{
    DEV_CTX *c = Ctx(Dev);
    UNREFERENCED_PARAMETER(Xlat);
    if (c->Ipcc) { MmUnmapIoSpace((PVOID)c->Ipcc, 0x1000); c->Ipcc = NULL; }
    if (c->Gicd) { MmUnmapIoSpace((PVOID)c->Gicd, 0x1000); c->Gicd = NULL; }
    return STATUS_SUCCESS;
}

static VOID EvtIoctl(WDFQUEUE Q, WDFREQUEST Req, size_t OutLen, size_t InLen, ULONG Code)
{
    F3IPCC_STATUS *o; NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST; ULONG_PTR n = 0;
    UNREFERENCED_PARAMETER(OutLen); UNREFERENCED_PARAMETER(InLen);
    if (Code == IOCTL_F3IPCC_STATUS) {
        st = WdfRequestRetrieveOutputBuffer(Req, sizeof(*o), (PVOID *)&o, NULL);
        if (NT_SUCCESS(st)) { *o = Ctx(WdfIoQueueGetDevice(Q))->S; o->Version = 2; n = sizeof(*o); }
    }
    WdfRequestCompleteWithInformation(Req, st, n);
}

static NTSTATUS EvtAdd(WDFDRIVER Drv, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp; WDF_OBJECT_ATTRIBUTES a; WDF_INTERRUPT_CONFIG ic; WDF_IO_QUEUE_CONFIG qc;
    WDFDEVICE dev; NTSTATUS st; UCHAR minor = IRP_MN_SET_POWER; DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\F3Ipcc");
    UNREFERENCED_PARAMETER(Drv);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepare;
    pnp.EvtDeviceReleaseHardware = EvtRelease;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &pnp);
    WdfDeviceInitSetPowerPolicyOwnership(Init, FALSE);
    st = WdfDeviceInitAssignWdmIrpPreprocessCallback(Init, EvtSetPower, IRP_MJ_POWER, &minor, 1);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, DEV_CTX);
    st = WdfDeviceCreate(&Init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    WDF_INTERRUPT_CONFIG_INIT(&ic, EvtIsr, NULL);        /* the first interrupt of _CRS (0x105); the others belong to other hosts */
    ic.EvtInterruptEnable = EvtEnable;
    ic.EvtInterruptDisable = EvtDisable;
    st = WdfInterruptCreate(dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &Ctx(dev)->Int);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchSequential);
    qc.EvtIoDeviceControl = EvtIoctl;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    if (!NT_SUCCESS(st)) return st;
    return WdfDeviceCreateSymbolicLink(dev, &link);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
