/*
 * f3spmi.h - PMIC register access through the SPMI bus owner, Qualcomm's qcspmi8250 (\Device\Spmi), for our drivers.
 *
 * Why: f3batt, f3typec, f3wdt and the PEP used to drive the arbiter's per-peripheral channels themselves, each with a lock
 * of its own, while qcspmi drives the same channels under its lock. A channel holds one transaction, so two users of one
 * channel got each other's data (proven 2026-12-21: 30,360 foreign values in 6 M reads; one of them read as "battery 0 %"
 * and started a hibernate that crashed). With this header every access runs under qcspmi's one lock.
 *
 * Interface (qcspmi8250 1.0.2100, from its code; used the same way as qcpmic8250 does): open \Device\Spmi\SUPERUSER with an
 * I/O target, then query F3SPMI_GUID, size 0x70, version 1, with the I/O target itself as InterfaceSpecificData. The bus
 * driver stores the file object in Handle. Read/Write take it, a priority (0), the PMIC address sid << 16 | peripheral << 8 |
 * register, buffer and length; they hold a WDF spin lock around the transaction, so they work up to DISPATCH_LEVEL, and
 * return 0 or an error code. Queue requests from other clients end in the same functions and the same lock.
 * The stock driver allows 3 SUPERUSER clients (qcpmic, qcpmicgpio, qcpmicext take them): needs tools\patch_qcspmi8250.py (8).
 *
 * Not usable at a bug check (another CPU can be frozen inside the lock).
 */
#pragma once

/* {72c96e71-eb2d-48e3-99ac-9894a59f9c4c} */
static const GUID F3SPMI_GUID = { 0x72c96e71, 0xeb2d, 0x48e3, { 0x99, 0xac, 0x98, 0x94, 0xa5, 0x9f, 0x9c, 0x4c } };

typedef ULONG F3SPMI_READ_FN(PVOID Handle, ULONG Priority, ULONG Address, PUCHAR Buffer, ULONG Length, PULONG Done);
typedef ULONG F3SPMI_WRITE_FN(PVOID Handle, ULONG Priority, ULONG Address, PUCHAR Buffer, ULONG Length);

typedef struct _F3SPMI_IFACE {
    INTERFACE Header;            /* 0x00 */
    PVOID Handle;                /* 0x20 */
    F3SPMI_READ_FN *Read;        /* 0x28 */
    F3SPMI_WRITE_FN *Write;      /* 0x30 */
    PVOID Unused[7];             /* 0x38 read-modify-write, interrupt functions */
} F3SPMI_IFACE;
C_ASSERT(sizeof(F3SPMI_IFACE) == 0x70);
C_ASSERT(FIELD_OFFSET(F3SPMI_IFACE, Read) == 0x28);

#define F3SPMI_TRIES         4
#define F3SPMI_DENIED        6           /* wrong owner */
#define F3SPMI_NO_CHANNEL    0x1B
#define F3SPMI_NOT_CONNECTED 0xFF

typedef struct _F3SPMI {
    WDFIOTARGET Target;
    WDFWAITLOCK Lock;            /* connect / drop */
    EX_RUNDOWN_REF Run;          /* held around each call into qcspmi */
    volatile LONG Ready;
    BOOLEAN RunDown;             /* Run was run down by a drop, re-initialize before the next use */
    F3SPMI_IFACE If;
    NTSTATUS LastStatus;         /* of the last connect attempt */
    volatile LONG Errors, Retries;
} F3SPMI, *PF3SPMI;

typedef struct _F3SPMI_REF { PF3SPMI S; } F3SPMI_REF;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(F3SPMI_REF, F3SpmiRefOf)

static EVT_WDF_IO_TARGET_QUERY_REMOVE F3SpmiQueryRemove;
static EVT_WDF_IO_TARGET_REMOVE_CANCELED F3SpmiRemoveCanceled;
static EVT_WDF_IO_TARGET_REMOVE_COMPLETE F3SpmiRemoveComplete;

/* Stop using the interface: no new calls, wait for running ones, give the reference back. PASSIVE_LEVEL, Lock held. */
static VOID F3SpmiDropLocked(PF3SPMI s)
{
    if (!InterlockedExchange(&s->Ready, 0)) return;
    ExWaitForRundownProtectionRelease(&s->Run);
    s->RunDown = TRUE;
    s->If.Header.InterfaceDereference(s->If.Header.Context);
    RtlZeroMemory(&s->If, sizeof(s->If));
}

static NTSTATUS F3SpmiQueryRemove(WDFIOTARGET Target)
{
    PF3SPMI s = F3SpmiRefOf(Target)->S;
    WdfWaitLockAcquire(s->Lock, NULL);
    F3SpmiDropLocked(s);
    WdfWaitLockRelease(s->Lock);
    WdfIoTargetCloseForQueryRemove(Target);
    return STATUS_SUCCESS;
}

/* Close; the next F3SpmiConnect opens it again. */
static VOID F3SpmiRemoveCanceled(WDFIOTARGET Target) { WdfIoTargetClose(Target); }

static VOID F3SpmiRemoveComplete(WDFIOTARGET Target)
{
    PF3SPMI s = F3SpmiRefOf(Target)->S;
    WdfWaitLockAcquire(s->Lock, NULL);
    F3SpmiDropLocked(s);
    WdfWaitLockRelease(s->Lock);
    WdfIoTargetClose(Target);
}

/* Once per device, before the first F3SpmiConnect. 's' must live as long as the device (device context). */
static NTSTATUS F3SpmiInit(PF3SPMI s, WDFDEVICE Device)
{
    WDF_OBJECT_ATTRIBUTES a;
    NTSTATUS st;
    RtlZeroMemory(s, sizeof(*s));
    s->LastStatus = STATUS_DEVICE_NOT_CONNECTED;
    ExInitializeRundownProtection(&s->Run);
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = Device;
    st = WdfWaitLockCreate(&a, &s->Lock);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, F3SPMI_REF); a.ParentObject = Device;
    st = WdfIoTargetCreate(Device, &a, &s->Target);
    if (NT_SUCCESS(st)) F3SpmiRefOf(s->Target)->S = s;
    return st;
}

/* Connect if not connected. PASSIVE_LEVEL; cheap when connected. */
static NTSTATUS F3SpmiConnect(PF3SPMI s)
{
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\Spmi\\SUPERUSER");
    WDF_IO_TARGET_OPEN_PARAMS p;
    NTSTATUS st = STATUS_SUCCESS;
    if (s->Ready) return STATUS_SUCCESS;
    WdfWaitLockAcquire(s->Lock, NULL);
    if (!s->Ready) {
        WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&p, &name, GENERIC_READ | GENERIC_WRITE);
        p.EvtIoTargetQueryRemove = F3SpmiQueryRemove;
        p.EvtIoTargetRemoveCanceled = F3SpmiRemoveCanceled;
        p.EvtIoTargetRemoveComplete = F3SpmiRemoveComplete;
        st = WdfIoTargetOpen(s->Target, &p);
        if (NT_SUCCESS(st)) {
            RtlZeroMemory(&s->If, sizeof(s->If));
            st = WdfIoTargetQueryForInterface(s->Target, &F3SPMI_GUID, &s->If.Header, sizeof(s->If), 1, s->Target);
            if (NT_SUCCESS(st)) {
                if (s->RunDown) { ExReInitializeRundownProtection(&s->Run); s->RunDown = FALSE; }
                InterlockedExchange(&s->Ready, 1);
            } else {
                WdfIoTargetClose(s->Target);
            }
        }
        s->LastStatus = st;
    }
    WdfWaitLockRelease(s->Lock);
    return st;
}

/* Before the device goes away (ReleaseHardware), after all users stopped. PASSIVE_LEVEL. */
static VOID F3SpmiDisconnect(PF3SPMI s)
{
    BOOLEAN was;
    if (!s->Target || !s->Lock) return;
    WdfWaitLockAcquire(s->Lock, NULL);
    was = s->Ready != 0;
    F3SpmiDropLocked(s);
    WdfWaitLockRelease(s->Lock);
    if (was) WdfIoTargetClose(s->Target);
}

/* 0 = done, else qcspmi's error code or F3SPMI_NOT_CONNECTED. <= DISPATCH_LEVEL. A dropped or failed command was not
 * executed, so it is repeated; the lock is free between the tries. */
static ULONG F3SpmiXfer(PF3SPMI s, BOOLEAN Write, ULONG Address, PUCHAR Buffer, ULONG Length)
{
    ULONG r = F3SPMI_NOT_CONNECTED, n, done;
    if (!ExAcquireRundownProtection(&s->Run)) return r;
    if (s->Ready) {
        for (n = 0; n < F3SPMI_TRIES; n++) {
            if (n) { InterlockedIncrement(&s->Retries); KeStallExecutionProcessor(10); }
            done = 0;
            r = Write ? s->If.Write(s->If.Handle, 0, Address, Buffer, Length)
                      : s->If.Read(s->If.Handle, 0, Address, Buffer, Length, &done);
            if (r == 0 || r == F3SPMI_DENIED || r == F3SPMI_NO_CHANNEL) break;
        }
        if (r) InterlockedIncrement(&s->Errors);
    }
    ExReleaseRundownProtection(&s->Run);
    return r;
}

static __forceinline ULONG F3SpmiRead(PF3SPMI s, ULONG Address, PUCHAR Buffer, ULONG Length)
{
    return F3SpmiXfer(s, FALSE, Address, Buffer, Length);
}

static __forceinline ULONG F3SpmiWrite1(PF3SPMI s, ULONG Address, UCHAR Value)
{
    return F3SpmiXfer(s, TRUE, Address, &Value, 1);
}
