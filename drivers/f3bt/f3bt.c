/*
 * f3bt.c - Poco F3 (alioth) QCA6390 Bluetooth over UART (\_SB.BTH0, ACPI\QCOM256B) as a Bluetooth extensible
 * transport (BthX) bus driver. The inbox BthMini (bth.inf, hardware ID MS_BTHX_BTHMINI) loads on our child PDO
 * and drives the standard Windows Bluetooth stack through IOCTL_BTHX_*.
 *
 * Resources (DSDT BTH0 _CRS): UartSerialBusV2 115200 RTS/CTS on \_SB.UAR7 (f3uart, QUP0 SE6), GpioIo gpio21 =
 * BT_EN (qca,bt-reset-gpio). Bring-up follows Linux btqca/hci_qca for QCA6390 (soc id 0x400A0200, ROM 2.0):
 *   BT_EN low -> high, 115200: EDL_PATCH_VER_REQ, vendor baud switch (0xFC48) to the operating rate, rampatch
 *   htbtfw<rom>.tlv + NVM htnv<rom>.bin in 243-byte EDL_PATCH_TLV_REQ segments (only the last one is acked for
 *   download mode 3), NVM tag 2 = our BD_ADDR, tag 17 baud = operating rate, then HCI_Reset.
 * The controller runs QCA in-band sleep (IBS) after the NVM is loaded: the driver acks its WAKE_IND, wakes it before
 * host writes (WAKE_IND/WAKE_ACK) and announces host sleep after 2 s without writes.
 * Per-packet tracing (HCI commands/events, IBS, 1 s counters) only with Services\f3bt\Parameters\Trace = 1.
 * Firmware comes from the phone's own bluetooth_a partition (packaged next to the driver).
 * Log: C:\f3dev\logs\f3bt.log (passive) + DbgPrint.
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntddser.h>
#include <ntstrsafe.h>
#include <gpio.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <bthxddi.h>

/* ---------------- logging ----------------
 * Lines from any IRQL <= DISPATCH go into a ring; a passive timer (and every passive LOG) appends them to
 * C:\f3dev\logs\f3bt.log. */
#define TR_LINES 512
#define TR_LEN 200
static CHAR g_tr[TR_LINES][TR_LEN];
static ULONG g_trHead, g_trCount, g_trLost;
static KSPIN_LOCK g_trLock;
static volatile LONG g_logLines;

static BOOLEAN g_trace;          /* per-packet tracing (registry Parameters\Trace) */
static VOID TrFlush(VOID)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f3dev\\logs\\f3bt.log");
    OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; KIRQL ir; CHAR line[TR_LEN]; size_t n;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !g_trCount) return;
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF,
                                 FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) return;
    for (;;) {
        KeAcquireSpinLock(&g_trLock, &ir);
        if (!g_trCount) { KeReleaseSpinLock(&g_trLock, ir); break; }
        RtlCopyMemory(line, g_tr[g_trHead], TR_LEN); g_trHead = (g_trHead + 1) % TR_LINES; g_trCount--;
        KeReleaseSpinLock(&g_trLock, ir);
        if (InterlockedIncrement(&g_logLines) > 20000) continue;
        n = strnlen(line, TR_LEN);
        (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
    }
    ZwClose(h);
}

static VOID BtLog(_In_z_ _Printf_format_string_ PCSTR fmt, ...)
{
    CHAR line[TR_LEN]; size_t n = 0; va_list ap; LARGE_INTEGER now; TIME_FIELDS tf; KIRQL ir;
    KeQuerySystemTime(&now); ExSystemTimeToLocalTime(&now, &now); RtlTimeToTimeFields(&now, &tf);
    (VOID)RtlStringCbPrintfA(line, sizeof(line), "%02u:%02u:%02u.%03u ", tf.Hour, tf.Minute, tf.Second, tf.Milliseconds);
    (VOID)RtlStringCbLengthA(line, sizeof(line), &n);
    va_start(ap, fmt);
    (VOID)RtlStringCbVPrintfA(line + n, sizeof(line) - n - 2, fmt, ap);
    va_end(ap);
    (VOID)RtlStringCbCatA(line, sizeof(line), "\r\n");
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "f3bt: %s", line);
    KeAcquireSpinLock(&g_trLock, &ir);
    if (g_trCount == TR_LINES) { g_trHead = (g_trHead + 1) % TR_LINES; g_trCount--; g_trLost++; }
    RtlCopyMemory(g_tr[(g_trHead + g_trCount) % TR_LINES], line, TR_LEN); g_trCount++;
    KeReleaseSpinLock(&g_trLock, ir);
    TrFlush();
}
#define LOG(fmt, ...) BtLog(fmt, __VA_ARGS__)

static VOID HexStr(_Out_writes_(cap) PCHAR out, _In_ size_t cap, _In_reads_(len) const UCHAR *b, _In_ ULONG len)
{
    static const CHAR hx[] = "0123456789ABCDEF";
    size_t o = 0; ULONG i;
    for (i = 0; i < len && o + 4 < cap; i++) { out[o++] = hx[b[i] >> 4]; out[o++] = hx[b[i] & 15]; out[o++] = ' '; }
    if (i < len && o + 4 < cap) { out[o++] = '.'; out[o++] = '.'; }
    out[o < cap ? o : cap - 1] = 0;
}

/* ---------------- HCI / QCA constants ---------------- */
#define H4_CMD 0x01
#define H4_ACL 0x02
#define H4_SCO 0x03
#define H4_EVT 0x04
/* QCA in-band sleep (IBS) single-byte messages, outside H4 packets */
#define IBS_SLEEP_IND 0xFE
#define IBS_WAKE_IND  0xFD
#define IBS_WAKE_ACK  0xFC
#define TX_AWAKE  0
#define TX_WAKING 1                     /* WAKE_IND sent, writes held until WAKE_ACK */
#define TX_DRAIN  2                     /* releasing held writes in order; new writes still queue behind them */
#define TX_ASLEEP 3
#define IBS_TX_IDLE_MS     2000         /* host announces sleep after this long without HCI writes (hci_qca value) */
#define IBS_WAKE_RETRANS_MS 100
#define IBS_WAKE_TRIES      20
#define EV_CMD_COMPLETE 0x0E
#define EV_CMD_STATUS   0x0F
#define EV_VENDOR       0xFF
#define OP_RESET        0x0C03
#define EDL_PATCH_CMD   0xFC00
#define EDL_SET_BAUD    0xFC48
#define EDL_PATCH_VER_REQ 0x19
#define EDL_PATCH_TLV_REQ 0x1E
#define TLV_SEG 243u
#define MAX_PKT (4 + 1024 + 4)          /* largest ACL we accept from the controller */
#define MAX_ACL_IN 1024u

/* QCA UART baud rate indices (enum qca_baudrate) */
static UCHAR QcaBaudIndex(_In_ ULONG baud)
{
    switch (baud) {
    case 115200: return 0;   case 57600: return 1;    case 230400: return 5;   case 460800: return 7;
    case 921600: return 10;  case 1000000: return 11; case 2000000: return 13; case 3000000: return 14;
    case 4000000: return 15; case 3200000: return 17;
    default: return 0xFF;
    }
}

/* ---------------- context ---------------- */
#define EVQ 8
#define BUFQ 48
typedef struct _PKT { ULONG len; UCHAR type; UCHAR data[MAX_PKT]; } PKT;

typedef struct _FDO_CTX {
    WDFDEVICE dev, pdo;
    LARGE_INTEGER uartId, gpioId; BOOLEAN haveUart, haveGpio;
    WDFIOTARGET uart, gpio;
    /* reader */
    WDFREQUEST rdReq[2]; WDFMEMORY rdMem[2];
    volatile LONG readsOut; volatile LONG stopping; KEVENT readsIdle;
    /* H4 parser (reader completions are serialized by SerCx2's sequential read queue) */
    UCHAR pType; ULONG pLen, pNeed; BOOLEAN pHdr; UCHAR pBuf[MAX_PKT];
    ULONG64 junk, rxPkts, txPkts;
    /* init-mode event queue */
    volatile LONG running;
    KSPIN_LOCK wLock; KEVENT wEvent; ULONG wHead, wCount; UCHAR wBuf[EVQ][260]; ULONG wLen[EVQ];
    /* runtime packet buffering for BthMini */
    WDFSPINLOCK qLock; WDFQUEUE evtQ, aclQ;
    PKT *bufEvt, *bufAcl; ULONG evHead, evCount, acHead, acCount; ULONG64 dropped;
    /* config */
    ULONG operBaud, curBaud; UCHAR bdaddr[6]; BOOLEAN initOk;
    ULONG socId; USHORT romVer, patchVer; ULONG nReads; volatile LONG nTrW, nTrE, nIoctl, nWd, nRd, nIbs; ULONG64 ibsWake, ibsSleep, ibsAck, hostSleep, hostWake, wakeFail; BOOLEAN ctlAwake;
    /* host TX side of in-band sleep */
    WDFSPINLOCK ibsLock; WDFQUEUE holdQ; WDFTIMER idleTimer, wakeTimer; UCHAR txIbs; ULONG wakeTries; LONG wrOut; ULONG64 lastStat; WDFTIMER flushTimer, pdoTimer;
} FDO_CTX, *PFDO_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FDO_CTX, FdoCtx)

typedef struct _PDO_CTX { PFDO_CTX f; } PDO_CTX, *PPDO_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PDO_CTX, PdoCtx)

typedef struct _WR_CTX { WDFREQUEST orig; ULONG len; } WR_CTX, *PWR_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WR_CTX, WrCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_UNLOAD BtUnload;
EVT_WDF_DRIVER_DEVICE_ADD BtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE BtPrepare;
EVT_WDF_DEVICE_D0_ENTRY BtD0Entry;
EVT_WDF_DEVICE_D0_EXIT BtD0Exit;
EVT_WDF_REQUEST_COMPLETION_ROUTINE BtReadDone;
EVT_WDF_REQUEST_COMPLETION_ROUTINE BtWriteDone;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL BtPdoIoctl;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL BtPdoInternalIoctl;
EVT_WDF_OBJECT_CONTEXT_CLEANUP BtCleanup;

static VOID SleepMs(_In_ ULONG ms) { LARGE_INTEGER t; t.QuadPart = -(LONGLONG)ms * 10000; KeDelayExecutionThread(KernelMode, FALSE, &t); }

/* ---------------- targets ---------------- */
static NTSTATUS OpenTarget(_In_ PFDO_CTX f, _In_ LARGE_INTEGER id, _In_ ACCESS_MASK acc, _Out_ WDFIOTARGET *t)
{
    WCHAR buf[RESOURCE_HUB_PATH_CHARS]; UNICODE_STRING path; WDF_IO_TARGET_OPEN_PARAMS op; NTSTATUS st;
    *t = NULL;
    RtlInitEmptyUnicodeString(&path, buf, sizeof(buf));
    st = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, id.LowPart, id.HighPart);
    if (!NT_SUCCESS(st)) return st;
    st = WdfIoTargetCreate(f->dev, WDF_NO_OBJECT_ATTRIBUTES, t);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&op, &path, acc);
    st = WdfIoTargetOpen(*t, &op);
    if (!NT_SUCCESS(st)) { WdfObjectDelete(*t); *t = NULL; }
    return st;
}

static NTSTATUS Ioctl(_In_ WDFIOTARGET t, _In_ ULONG code, _In_opt_ PVOID in, _In_ ULONG inLen, _In_opt_ PVOID out, _In_ ULONG outLen)
{
    WDF_MEMORY_DESCRIPTOR mi, mo; WDF_REQUEST_SEND_OPTIONS so;
    WDF_REQUEST_SEND_OPTIONS_INIT(&so, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    so.Timeout = WDF_REL_TIMEOUT_IN_MS(2000);
    if (in) WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mi, in, inLen);
    if (out) WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&mo, out, outLen);
    return WdfIoTargetSendIoctlSynchronously(t, NULL, code, in ? &mi : NULL, out ? &mo : NULL, &so, NULL);
}

static NTSTATUS BtEnable(_In_ PFDO_CTX f, _In_ BOOLEAN on)
{
    UCHAR v = on ? 1 : 0;
    NTSTATUS st = Ioctl(f->gpio, IOCTL_GPIO_WRITE_PINS, &v, 1, &v, 1);
    if (!NT_SUCCESS(st)) LOG("BT_EN <- %u failed %08X", on, st);
    return st;
}

static NTSTATUS UartBaud(_In_ PFDO_CTX f, _In_ ULONG baud)
{
    SERIAL_BAUD_RATE b; NTSTATUS st;
    b.BaudRate = baud;
    st = Ioctl(f->uart, IOCTL_SERIAL_SET_BAUD_RATE, &b, sizeof(b), NULL, 0);
    if (NT_SUCCESS(st)) f->curBaud = baud;
    return st;
}

static NTSTATUS UartSetup(_In_ PFDO_CTX f)
{
    SERIAL_LINE_CONTROL lc = { STOP_BIT_1, NO_PARITY, 8 };
    SERIAL_HANDFLOW hf = { SERIAL_CTS_HANDSHAKE, SERIAL_RTS_HANDSHAKE, 0, 0 };
    SERIAL_TIMEOUTS to = { 1, 0, 0, 0, 2000 };   /* framed reads complete when full; the 1 ms gap only ends malformed ones (SerCx2 rejects MAXULONG/MAXULONG/x) */
    NTSTATUS st = UartBaud(f, 115200);
    if (!NT_SUCCESS(st)) { LOG("uart: set baud %08X", st); return st; }
    st = Ioctl(f->uart, IOCTL_SERIAL_SET_LINE_CONTROL, &lc, sizeof(lc), NULL, 0);
    if (!NT_SUCCESS(st)) { LOG("uart: line control %08X", st); return st; }
    st = Ioctl(f->uart, IOCTL_SERIAL_SET_HANDFLOW, &hf, sizeof(hf), NULL, 0);
    if (!NT_SUCCESS(st)) { LOG("uart: handflow %08X", st); return st; }
    st = Ioctl(f->uart, IOCTL_SERIAL_SET_TIMEOUTS, &to, sizeof(to), NULL, 0);
    if (!NT_SUCCESS(st)) LOG("uart: timeouts %08X", st);
    return st;
}

static NTSTATUS UartWrite(_In_ PFDO_CTX f, _In_reads_(len) const UCHAR *b, _In_ ULONG len)
{
    WDF_MEMORY_DESCRIPTOR m; WDF_REQUEST_SEND_OPTIONS so; ULONG_PTR done = 0; NTSTATUS st;
    WDF_REQUEST_SEND_OPTIONS_INIT(&so, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    so.Timeout = WDF_REL_TIMEOUT_IN_MS(3000);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&m, (PVOID)b, len);
    st = WdfIoTargetSendWriteSynchronously(f->uart, NULL, &m, NULL, &so, &done);
    if (NT_SUCCESS(st) && done != len) st = STATUS_IO_TIMEOUT;
    f->txPkts++;
    return st;
}

/* ---------------- packet delivery ---------------- */
static VOID CompleteRead(_In_ WDFREQUEST r, _In_ const PKT *p, _Out_ NTSTATUS *cs, _Out_ ULONG_PTR *info)
{
    PIRP irp = WdfRequestWdmGetIrp(r);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
    ULONG outLen = s->Parameters.DeviceIoControl.OutputBufferLength;
    PBTHX_HCI_READ_WRITE_CONTEXT o = (PBTHX_HCI_READ_WRITE_CONTEXT)irp->UserBuffer;
    ULONG need = FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + p->len;
    if (!o || outLen < need) { *cs = STATUS_INVALID_BUFFER_SIZE; *info = 0; return; }
    o->DataLen = p->len; o->Type = p->type;
    RtlCopyMemory(o->Data, p->data, p->len);
    *cs = STATUS_SUCCESS; *info = need;
}

/* Serve buffered packets to pending BthMini reads. The packet is copied under qLock, the request is completed
 * outside it (BthMini may send the next read from its completion routine, which re-enters PdoIoctl). */
static VOID Serve(_In_ PFDO_CTX f)
{
    if (!f->evtQ || !f->aclQ) return;               /* radio PDO not created yet: keep buffering */
    for (;;) {
        WDFREQUEST r = NULL; NTSTATUS cs = STATUS_SUCCESS; ULONG_PTR info = 0; ULONG k;
        WdfSpinLockAcquire(f->qLock);
        for (k = 0; k < 2 && !r; k++) {
            PKT *ring = k ? f->bufAcl : f->bufEvt; ULONG *head = k ? &f->acHead : &f->evHead, *cnt = k ? &f->acCount : &f->evCount;
            if (*cnt && NT_SUCCESS(WdfIoQueueRetrieveNextRequest(k ? f->aclQ : f->evtQ, &r))) {
                CompleteRead(r, &ring[*head], &cs, &info); *head = (*head + 1) % BUFQ; (*cnt)--;
            }
        }
        WdfSpinLockRelease(f->qLock);
        if (!r) return;
        WdfRequestCompleteWithInformation(r, cs, info);
    }
}

static VOID Deliver(_In_ PFDO_CTX f, _In_ UCHAR type, _In_reads_(len) const UCHAR *d, _In_ ULONG len)
{
    f->rxPkts++;
    if (!f->running) {
        KIRQL ir;
        if (type != H4_EVT || len > 260) return;
        KeAcquireSpinLock(&f->wLock, &ir);
        if (f->wCount == EVQ) { f->wHead = (f->wHead + 1) % EVQ; f->wCount--; }
        {
            ULONG i = (f->wHead + f->wCount) % EVQ;
            RtlCopyMemory(f->wBuf[i], d, len); f->wLen[i] = len; f->wCount++;
        }
        KeReleaseSpinLock(&f->wLock, ir);
        KeSetEvent(&f->wEvent, IO_NO_INCREMENT, FALSE);
        return;
    }
    if (type != H4_EVT && type != H4_ACL) return;       /* no SCO over HCI */
    if (type == H4_EVT && ((g_trace && InterlockedIncrement(&f->nTrE) <= 400) || d[0] == 0x05 || d[0] == 0x03 ||
        (d[0] == 0x3E && len > 2 && d[2] != 0x02 && d[2] != 0x0D))) {   /* link events always (not adv reports) */
        CHAR hx[80]; HexStr(hx, sizeof(hx), d, len > 20 ? 20 : len); LOG("evt  %s", hx);
    }
    WdfSpinLockAcquire(f->qLock);
    {
        PKT *ring = type == H4_EVT ? f->bufEvt : f->bufAcl;
        ULONG *head = type == H4_EVT ? &f->evHead : &f->acHead, *cnt = type == H4_EVT ? &f->evCount : &f->acCount;
        if (*cnt == BUFQ) { *head = (*head + 1) % BUFQ; (*cnt)--; f->dropped++; }
        {
            PKT *p = &ring[(*head + *cnt) % BUFQ];
            p->type = type; p->len = len; RtlCopyMemory(p->data, d, len); (*cnt)++;
        }
    }
    WdfSpinLockRelease(f->qLock);
    Serve(f);
}

/* ---------------- QCA in-band sleep ----------------
 * The controller announces its own TX side going idle with SLEEP_IND and, when it has something to send again,
 * repeats WAKE_IND until the host answers WAKE_ACK; only then does the event/ACL data follow. */
EVT_WDF_REQUEST_COMPLETION_ROUTINE BtIbsDone;
VOID BtIbsDone(_In_ WDFREQUEST Request, _In_ WDFIOTARGET Target, _In_ PWDF_REQUEST_COMPLETION_PARAMS Params, _In_ WDFCONTEXT Context)
{
    UNREFERENCED_PARAMETER(Target); UNREFERENCED_PARAMETER(Context);
    if (!NT_SUCCESS(Params->IoStatus.Status)) LOG("ibs write failed %08X", Params->IoStatus.Status);
    WdfObjectDelete(Request);
}

static VOID IbsSend(_In_ PFDO_CTX f, _In_ UCHAR b)
{
    WDF_OBJECT_ATTRIBUTES a; WDFREQUEST r = NULL; WDFMEMORY m = NULL; PUCHAR p = NULL; NTSTATUS st;
    if (!f->uart || f->stopping) return;
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    st = WdfRequestCreate(&a, f->uart, &r);
    if (!NT_SUCCESS(st)) return;
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = r;
    st = WdfMemoryCreate(&a, NonPagedPoolNx, 'iB3f', 1, &m, (PVOID *)&p);
    if (NT_SUCCESS(st)) { *p = b; st = WdfIoTargetFormatRequestForWrite(f->uart, r, m, NULL, NULL); }
    if (NT_SUCCESS(st)) {
        WdfRequestSetCompletionRoutine(r, BtIbsDone, NULL);
        if (WdfRequestSend(r, f->uart, WDF_NO_SEND_OPTIONS)) return;
        st = WdfRequestGetStatus(r);
    }
    LOG("ibs send %02X failed %08X", b, st);
    WdfObjectDelete(r);
}

static VOID IbsWakeAcked(_In_ PFDO_CTX f, _In_ BOOLEAN timedOut);
static VOID IbsRx(_In_ PFDO_CTX f, _In_ UCHAR x)
{
    if (g_trace && InterlockedIncrement(&f->nIbs) <= 40) LOG("ibs rx %02X (controller was %s)", x, f->ctlAwake ? "awake" : "asleep");
    switch (x) {
    case IBS_WAKE_IND: f->ibsWake++; f->ctlAwake = TRUE; IbsSend(f, IBS_WAKE_ACK); break;
    case IBS_SLEEP_IND: f->ibsSleep++; f->ctlAwake = FALSE; break;
    default: f->ibsAck++; IbsWakeAcked(f, FALSE); break; /* WAKE_ACK for our WAKE_IND */
    }
}

/* H4 byte stream -> packets */
static VOID Parse(_In_ PFDO_CTX f, _In_reads_(n) const UCHAR *b, _In_ ULONG n)
{
    ULONG i;
    for (i = 0; i < n; i++) {
        UCHAR x = b[i];
        if (!f->pType) {
            if (x == H4_EVT) { f->pNeed = 2; } else if (x == H4_ACL) { f->pNeed = 4; } else if (x == H4_SCO) { f->pNeed = 3; }
            else if (x == IBS_WAKE_IND || x == IBS_SLEEP_IND || x == IBS_WAKE_ACK) { IbsRx(f, x); continue; }
            else { if (f->junk++ < 40) LOG("junk byte %02X", x); continue; }
            f->pType = x; f->pLen = 0; f->pHdr = TRUE;
            continue;
        }
        f->pBuf[f->pLen++] = x;
        if (f->pLen < f->pNeed) continue;
        if (f->pHdr) {
            ULONG plen = f->pType == H4_EVT ? f->pBuf[1] : f->pType == H4_ACL ? (ULONG)(f->pBuf[2] | (f->pBuf[3] << 8)) : f->pBuf[2];
            f->pHdr = FALSE;
            f->pNeed += plen;
            if (f->pNeed > MAX_PKT) { f->junk += f->pLen; f->pType = 0; continue; }
            if (plen) continue;
        }
        Deliver(f, f->pType, f->pBuf, f->pLen);
        f->pType = 0;
    }
}

/* ---------------- framed reader ----------------
 * One read at a time, sized to exactly what the H4 parser needs next (1 type byte, then the header, then the
 * payload), so each read completes the moment its bytes are in instead of on the interval timeout (timer-tick
 * granularity, ~16 ms per event). While no read is pending the GENI hardware RFR holds the controller off. */
#define RD_BUF 2048u
static NTSTATUS PostRead(_In_ PFDO_CTX f, _In_ ULONG i)
{
    WDF_REQUEST_REUSE_PARAMS rp; NTSTATUS st; WDFMEMORY_OFFSET off;
    ULONG need = f->pType ? f->pNeed - f->pLen : 1;
    if (!need || need > RD_BUF) need = need ? RD_BUF : 1;
    off.BufferOffset = 0; off.BufferLength = need;
    WDF_REQUEST_REUSE_PARAMS_INIT(&rp, WDF_REQUEST_REUSE_NO_FLAGS, STATUS_SUCCESS);
    (VOID)WdfRequestReuse(f->rdReq[i], &rp);
    st = WdfIoTargetFormatRequestForRead(f->uart, f->rdReq[i], f->rdMem[i], &off, NULL);
    if (!NT_SUCCESS(st)) return st;
    WdfRequestSetCompletionRoutine(f->rdReq[i], BtReadDone, (WDFCONTEXT)(ULONG_PTR)i);
    InterlockedIncrement(&f->readsOut);
    KeClearEvent(&f->readsIdle);
    if (!WdfRequestSend(f->rdReq[i], f->uart, WDF_NO_SEND_OPTIONS)) {
        st = WdfRequestGetStatus(f->rdReq[i]);
        if (InterlockedDecrement(&f->readsOut) == 0) KeSetEvent(&f->readsIdle, IO_NO_INCREMENT, FALSE);
        return st;
    }
    return STATUS_SUCCESS;
}

VOID BtReadDone(_In_ WDFREQUEST Request, _In_ WDFIOTARGET Target, _In_ PWDF_REQUEST_COMPLETION_PARAMS Params, _In_ WDFCONTEXT Context)
{
    PFDO_CTX f = FdoCtx(WdfIoTargetGetDevice(Target));
    ULONG i = (ULONG)(ULONG_PTR)Context;
    NTSTATUS st = Params->IoStatus.Status; LONG n0;
    UNREFERENCED_PARAMETER(Request);
    if (f->running && !NT_SUCCESS(st) && st != STATUS_TIMEOUT && (n0 = InterlockedIncrement(&f->nRd)) <= 40)
        LOG("rd%lu %08X n %Iu", i, st, Params->IoStatus.Information);
    if (NT_SUCCESS(st) || st == STATUS_TIMEOUT) {
        ULONG n = (ULONG)Params->IoStatus.Information;
        if (n) Parse(f, (PUCHAR)WdfMemoryGetBuffer(f->rdMem[i], NULL), n);
    }
    if (!f->stopping && (NT_SUCCESS(st) || st == STATUS_TIMEOUT) && NT_SUCCESS(PostRead(f, i))) {
        if (InterlockedDecrement(&f->readsOut) == 0) KeSetEvent(&f->readsIdle, IO_NO_INCREMENT, FALSE);
        return;
    }
    if (!f->stopping) DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "f3bt: read %lu stopped %08X\n", i, st);
    if (InterlockedDecrement(&f->readsOut) == 0) KeSetEvent(&f->readsIdle, IO_NO_INCREMENT, FALSE);
}

static NTSTATUS StartReader(_In_ PFDO_CTX f)
{
    ULONG i; NTSTATUS st = STATUS_SUCCESS; WDF_OBJECT_ATTRIBUTES a;
    f->stopping = 0; f->pType = 0;
    for (i = 0; i < 1 && NT_SUCCESS(st); i++) {
        if (!f->rdReq[i]) {
            WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = f->dev;
            st = WdfRequestCreate(&a, f->uart, &f->rdReq[i]);
            if (NT_SUCCESS(st)) {
                WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = f->rdReq[i];
                st = WdfMemoryCreate(&a, NonPagedPoolNx, 'rB3f', RD_BUF, &f->rdMem[i], NULL);
            }
        }
        if (NT_SUCCESS(st)) st = PostRead(f, i);
    }
    return st;
}

static VOID StopReader(_In_ PFDO_CTX f)
{
    ULONG i; LARGE_INTEGER to;
    InterlockedExchange(&f->stopping, 1);
    for (i = 0; i < 2; i++) if (f->rdReq[i]) (VOID)WdfRequestCancelSentRequest(f->rdReq[i]);
    to.QuadPart = -10000LL * 2000;
    if (f->readsOut && KeWaitForSingleObject(&f->readsIdle, Executive, KernelMode, FALSE, &to) == STATUS_TIMEOUT)
        LOG("reader: %ld reads still out after 2 s", f->readsOut);
    for (i = 0; i < 2; i++) if (f->rdReq[i]) { WdfObjectDelete(f->rdReq[i]); f->rdReq[i] = NULL; f->rdMem[i] = NULL; }
}

/* ---------------- init-mode HCI helpers ---------------- */
static VOID FlushEvents(_In_ PFDO_CTX f)
{
    KIRQL ir; KeAcquireSpinLock(&f->wLock, &ir); f->wCount = 0; KeClearEvent(&f->wEvent); KeReleaseSpinLock(&f->wLock, ir);
}

/* Wait for an event: Command Complete/Status for `op`, or (if vendorOk) any vendor event. Returns length or 0. */
static ULONG WaitEvent(_In_ PFDO_CTX f, _In_ USHORT op, _In_ BOOLEAN vendorOk, _In_ ULONG ms, _Out_writes_(260) PUCHAR out)
{
    LARGE_INTEGER start, now, to; KIRQL ir; CHAR hx[200];
    KeQuerySystemTimePrecise(&start);
    for (;;) {
        ULONG len = 0;
        KeAcquireSpinLock(&f->wLock, &ir);
        if (f->wCount) {
            len = f->wLen[f->wHead]; RtlCopyMemory(out, f->wBuf[f->wHead], len);
            f->wHead = (f->wHead + 1) % EVQ; f->wCount--;
        } else KeClearEvent(&f->wEvent);
        KeReleaseSpinLock(&f->wLock, ir);
        if (len) {
            if ((out[0] == EV_CMD_COMPLETE && len >= 5 && (out[3] | (out[4] << 8)) == op) ||
                (out[0] == EV_CMD_STATUS && len >= 6 && (out[4] | (out[5] << 8)) == op) ||
                (vendorOk && out[0] == EV_VENDOR))
                return len;
            HexStr(hx, sizeof(hx), out, len > 40 ? 40 : len);
            LOG("  (unexpected event while waiting for %04X: %s)", op, hx);
            continue;
        }
        KeQuerySystemTimePrecise(&now);
        if ((ULONG)((now.QuadPart - start.QuadPart) / 10000) >= ms) return 0;
        to.QuadPart = -10000LL * (LONGLONG)(ms - (ULONG)((now.QuadPart - start.QuadPart) / 10000));
        (VOID)KeWaitForSingleObject(&f->wEvent, Executive, KernelMode, FALSE, &to);
    }
}

static NTSTATUS SendCmd(_In_ PFDO_CTX f, _In_ USHORT op, _In_reads_(plen) const UCHAR *p, _In_ UCHAR plen)
{
    UCHAR b[4 + 255];
    b[0] = H4_CMD; b[1] = (UCHAR)op; b[2] = (UCHAR)(op >> 8); b[3] = plen;
    if (plen) RtlCopyMemory(b + 4, p, plen);
    return UartWrite(f, b, 4u + plen);
}

/* Command and wait for its Command Complete; returns HCI status in *hci (0xFF = timeout). */
static NTSTATUS CmdSync(_In_ PFDO_CTX f, _In_ USHORT op, _In_reads_(plen) const UCHAR *p, _In_ UCHAR plen, _In_ ULONG ms,
                        _Out_writes_(260) PUCHAR ev, _Out_ PULONG evLen)
{
    NTSTATUS st = SendCmd(f, op, p, plen);
    *evLen = 0;
    if (!NT_SUCCESS(st)) return st;
    *evLen = WaitEvent(f, op, FALSE, ms, ev);
    if (!*evLen) return STATUS_IO_TIMEOUT;
    return (ev[0] == EV_CMD_COMPLETE && *evLen >= 6 && ev[5] == 0) ? STATUS_SUCCESS : STATUS_DEVICE_PROTOCOL_ERROR;
}

static NTSTATUS ReadVersion(_In_ PFDO_CTX f, _In_ ULONG ms)
{
    UCHAR ev[260], c = EDL_PATCH_VER_REQ; ULONG n; CHAR hx[200];
    NTSTATUS st = CmdSync(f, EDL_PATCH_CMD, &c, 1, ms, ev, &n);
    if (!NT_SUCCESS(st)) { LOG("version request: %08X (%lu byte event)", st, n); return st; }
    HexStr(hx, sizeof(hx), ev, n);
    /* CC: 0E len ncmd op op status | 19 len product(4) patch(2) rom(2) soc(4) */
    if (n < 6 + 2 + 12 || ev[6] != EDL_PATCH_VER_REQ) { LOG("version: unexpected reply %s", hx); return STATUS_DEVICE_PROTOCOL_ERROR; }
    f->patchVer = (USHORT)(ev[12] | (ev[13] << 8));
    f->romVer = (USHORT)(ev[14] | (ev[15] << 8));
    f->socId = (ULONG)ev[16] | ((ULONG)ev[17] << 8) | ((ULONG)ev[18] << 16) | ((ULONG)ev[19] << 24);
    LOG("controller: product %02X%02X%02X%02X patch %04X rom %04X soc %08lX @%lu baud", ev[11], ev[10], ev[9], ev[8],
        f->patchVer, f->romVer, f->socId, f->curBaud);
    return STATUS_SUCCESS;
}

/* ---------------- firmware files ---------------- */
static NTSTATUS LoadFile(_In_ PCUNICODE_STRING dir, _In_z_ PCWSTR name, _Outptr_result_bytebuffer_(*len) PUCHAR *data, _Out_ PULONG len)
{
    WCHAR pb[400]; UNICODE_STRING p; OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h; NTSTATUS st;
    FILE_STANDARD_INFORMATION fi;
    *data = NULL; *len = 0;
    RtlInitEmptyUnicodeString(&p, pb, sizeof(pb));
    st = RtlUnicodeStringCopy(&p, dir);
    if (NT_SUCCESS(st)) st = RtlUnicodeStringCatString(&p, name);
    if (!NT_SUCCESS(st)) return st;
    InitializeObjectAttributes(&oa, &p, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&h, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    st = ZwQueryInformationFile(h, &io, &fi, sizeof(fi), FileStandardInformation);
    if (NT_SUCCESS(st) && (fi.EndOfFile.QuadPart < 8 || fi.EndOfFile.QuadPart > 1024 * 1024)) st = STATUS_INVALID_IMAGE_FORMAT;
    if (NT_SUCCESS(st)) {
        *data = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, (SIZE_T)fi.EndOfFile.QuadPart, 'wF3f');
        if (!*data) st = STATUS_INSUFFICIENT_RESOURCES;
        else {
            st = ZwReadFile(h, NULL, NULL, NULL, &io, *data, (ULONG)fi.EndOfFile.QuadPart, NULL, NULL);
            if (NT_SUCCESS(st)) *len = (ULONG)io.Information;
            else { ExFreePool(*data); *data = NULL; }
        }
    }
    ZwClose(h);
    return st;
}

/* Firmware lives next to the driver in the DriverStore (INF DIRID 13); C:\f3dev\bt\fw\ is the test fallback. */
static NTSTATUS LoadFw(_In_z_ PCWSTR name, _Outptr_result_bytebuffer_(*len) PUCHAR *data, _Out_ PULONG len)
{
    UNICODE_STRING full = { 0 }, dir; NTSTATUS st;
    DECLARE_CONST_UNICODE_STRING(fallback, L"\\??\\C:\\f3dev\\bt\\fw\\");
    st = IoQueryFullDriverPath(WdfDriverWdmGetDriverObject(WdfGetDriver()), &full);
    if (NT_SUCCESS(st)) {
        USHORT i = full.Length / sizeof(WCHAR);
        while (i && full.Buffer[i - 1] != L'\\') i--;
        dir.Buffer = full.Buffer; dir.Length = dir.MaximumLength = (USHORT)(i * sizeof(WCHAR));
        st = LoadFile(&dir, name, data, len);
        if (NT_SUCCESS(st)) LOG("firmware %ws: %lu bytes from %wZ", name, *len, &dir);
        ExFreePool(full.Buffer);
        if (NT_SUCCESS(st)) return st;
    }
    st = LoadFile(&fallback, name, data, len);
    if (NT_SUCCESS(st)) LOG("firmware %ws: %lu bytes from C:\\f3dev\\bt\\fw", name, *len);
    else LOG("firmware %ws: not found (%08X)", name, st);
    return st;
}

/* NVM (TLV type 2): tag entries { u16 id, u16 len, u32, u32, data[len] }. Tag 2 = BD_ADDR (LSB first), tag 17 = HCI
 * transport (data[1] = UART baud index on QCA6390-class chips). */
static ULONG RegDword(_In_ PFDO_CTX f, _In_z_ PCWSTR name, _In_ ULONG def);
static VOID PatchNvm(_In_ PFDO_CTX f, _Inout_updates_(len) PUCHAR d, _In_ ULONG len, _In_ UCHAR baudIdx)
{
    ULONG tl = d[1] | (d[2] << 8) | (d[3] << 16), i = 4, end = 4 + tl;
    if ((d[0] & 0xFF) != 2 || end > len) { LOG("NVM: not a type-2 TLV (type %u len %lu/%lu)", d[0], tl, len); return; }
    while (i + 12 <= end) {
        USHORT tag = (USHORT)(d[i] | (d[i + 1] << 8)), tl2 = (USHORT)(d[i + 2] | (d[i + 3] << 8));
        PUCHAR v = d + i + 12;
        if (i + 12 + tl2 > end) break;
        if (tag == 2 && tl2 == 6) { ULONG k; for (k = 0; k < 6; k++) v[k] = f->bdaddr[5 - k]; }
        if (tag == 17 && tl2 >= 3) {
            LOG("NVM tag 17: %02X %02X %02X -> baud index %u (in-band sleep %s)", v[0], v[1], v[2], baudIdx, (v[0] & 0x80) ? "on" : "off");
            v[1] = baudIdx;
        }
        if (tag == 27 && tl2 >= 1) {
            ULONG ds = RegDword(f, L"DeepSleep", 2);         /* 2 = as shipped, 0 = clear, 1 = set (diagnostic) */
            UCHAR o = v[0];
            if (ds == 0) v[0] &= (UCHAR)~0x01; else if (ds == 1) v[0] |= 0x01;
            LOG("NVM tag 27 (deep sleep): %02X -> %02X", o, v[0]);
        }
        i += 12 + tl2;
    }
}

static NTSTATUS Download(_In_ PFDO_CTX f, _In_z_ PCWSTR name, _In_ BOOLEAN nvm, _In_ UCHAR baudIdx)
{
    PUCHAR d; ULONG len, off = 0, segs = 0, n; NTSTATUS st; UCHAR ev[260]; CHAR hx[120];
    LARGE_INTEGER t0, t1;
    st = LoadFw(name, &d, &len);
    if (!NT_SUCCESS(st)) return st;
    if (nvm) PatchNvm(f, d, len, baudIdx);
    else if (d[0] == 1 && len > 16)
        LOG("rampatch: total %lu data %lu dl_mode %u product %02X%02X rom %02X%02X patch %02X%02X", d[4] | (d[5] << 8) | (d[6] << 16),
            d[8] | (d[9] << 8) | (d[10] << 16), d[14], d[17], d[16], d[19], d[18], d[21], d[20]);
    FlushEvents(f);
    KeQuerySystemTimePrecise(&t0);
    while (off < len) {
        UCHAR seg[2 + TLV_SEG];
        ULONG sz = len - off < TLV_SEG ? len - off : TLV_SEG;
        seg[0] = EDL_PATCH_TLV_REQ; seg[1] = (UCHAR)sz;
        RtlCopyMemory(seg + 2, d + off, sz);
        st = SendCmd(f, EDL_PATCH_CMD, seg, (UCHAR)(sz + 2));
        if (!NT_SUCCESS(st)) { LOG("%ws: segment %lu write failed %08X", name, segs, st); break; }
        off += sz; segs++;
    }
    if (NT_SUCCESS(st)) {
        /* the last segment is always acked (vendor event and/or Command Complete) */
        n = WaitEvent(f, EDL_PATCH_CMD, TRUE, 3000, ev);
        KeQuerySystemTimePrecise(&t1);
        if (!n) { LOG("%ws: no ack for the last segment", name); st = STATUS_IO_TIMEOUT; }
        else {
            HexStr(hx, sizeof(hx), ev, n > 30 ? 30 : n);
            LOG("%ws: %lu bytes in %lu segments, %lu ms, ack %s", name, len, segs, (ULONG)((t1.QuadPart - t0.QuadPart) / 10000), hx);
            if (ev[0] == EV_CMD_COMPLETE && n >= 6 && ev[5] != 0) st = STATUS_DEVICE_PROTOCOL_ERROR;
            /* swallow a second ack (VSE + CC) */
            if (ev[0] == EV_VENDOR) (VOID)WaitEvent(f, EDL_PATCH_CMD, FALSE, 100, ev);
        }
    }
    ExFreePool(d);
    return st;
}

static VOID LoadBdAddr(_In_ PFDO_CTX f)
{
    WDFKEY k; NTSTATUS st; DECLARE_CONST_UNICODE_STRING(name, L"BdAddr"); ULONG got = 0, type = 0;
    st = WdfDeviceOpenRegistryKey(f->dev, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &k);
    if (!NT_SUCCESS(st)) { LOG("BdAddr: open key %08X", st); return; }
    st = WdfRegistryQueryValue(k, &name, sizeof(f->bdaddr), f->bdaddr, &got, &type);
    if (!NT_SUCCESS(st) || got != 6 || type != REG_BINARY) {
        LARGE_INTEGER pc = KeQueryPerformanceCounter(NULL), now; ULONG seed, i;
        KeQuerySystemTimePrecise(&now);
        seed = (pc.LowPart ^ now.LowPart ^ (ULONG)KeQueryInterruptTime()) | 1u;
        for (i = 0; i < 6; i++) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; f->bdaddr[i] = (UCHAR)(seed >> 8); }
        f->bdaddr[0] = (UCHAR)((f->bdaddr[0] & 0xFC) | 0x02);       /* locally administered, unicast */
        st = WdfRegistryAssignValue(k, &name, REG_BINARY, 6, f->bdaddr);
        LOG("BdAddr: generated %02X:%02X:%02X:%02X:%02X:%02X (saved %08X)", f->bdaddr[0], f->bdaddr[1], f->bdaddr[2],
            f->bdaddr[3], f->bdaddr[4], f->bdaddr[5], st);
    }
    WdfRegistryClose(k);
}

static ULONG RegDword(_In_ PFDO_CTX f, _In_z_ PCWSTR nm, _In_ ULONG def)
{
    WDFKEY k; UNICODE_STRING n; ULONG v = def;
    RtlInitUnicodeString(&n, nm);
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(f->dev, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &k))) {
        if (!NT_SUCCESS(WdfRegistryQueryULong(k, &n, &v))) v = def;
        WdfRegistryClose(k);
    }
    return v;
}

/* ---------------- controller bring-up ---------------- */
static NTSTATUS SwitchBaud(_In_ PFDO_CTX f, _In_ ULONG baud)
{
    UCHAR idx = QcaBaudIndex(baud), cmd[5] = { H4_CMD, EDL_SET_BAUD & 0xFF, (EDL_SET_BAUD >> 8) & 0xFF, 1, 0 };
    NTSTATUS st;
    if (idx == 0xFF) return STATUS_INVALID_PARAMETER;
    cmd[4] = idx;
    FlushEvents(f);
    st = UartWrite(f, cmd, sizeof(cmd));
    if (NT_SUCCESS(st)) st = UartBaud(f, baud);        /* f3uart drains TX before switching */
    if (!NT_SUCCESS(st)) return st;
    SleepMs(50);                                      /* controller switches after the command; drop the noise */
    FlushEvents(f); f->pType = 0;
    st = ReadVersion(f, 500);
    LOG("baud switch to %lu: %08X", baud, st);
    return st;
}

static NTSTATUS PowerCycle(_In_ PFDO_CTX f)
{
    NTSTATUS st = BtEnable(f, FALSE);
    if (!NT_SUCCESS(st)) return st;
    SleepMs(50);
    (VOID)UartBaud(f, 115200);
    st = BtEnable(f, TRUE);
    SleepMs(150);                                     /* hci_qca: controller boot time */
    FlushEvents(f); f->pType = 0;
    return st;
}

static NTSTATUS ControllerUp(_In_ PFDO_CTX f)
{
    NTSTATUS st; UCHAR ev[260]; ULONG n; WCHAR fw[32], nv[32]; UCHAR rom, idx;
    LARGE_INTEGER t0, t1;
    KeQuerySystemTimePrecise(&t0);
    f->running = 0;
    st = PowerCycle(f);
    if (NT_SUCCESS(st)) st = ReadVersion(f, 1000);
    if (!NT_SUCCESS(st)) {                            /* one retry: the very first edge after boot can be missed */
        SleepMs(100);
        st = PowerCycle(f);
        if (NT_SUCCESS(st)) st = ReadVersion(f, 1000);
        if (!NT_SUCCESS(st)) return st;
    }
    if (f->patchVer && f->patchVer != 0xFFFF) LOG("note: controller reports patch %04X before download", f->patchVer);
    rom = (UCHAR)(((f->romVer & 0xF00) >> 4) | (f->romVer & 0xF));
    (VOID)RtlStringCbPrintfW(fw, sizeof(fw), L"htbtfw%02x.tlv", rom);
    (VOID)RtlStringCbPrintfW(nv, sizeof(nv), L"htnv%02x.bin", rom);
    if (f->operBaud != 115200 && !NT_SUCCESS(SwitchBaud(f, f->operBaud))) {
        LOG("operating baud %lu failed - power cycle and stay at 115200", f->operBaud);
        st = PowerCycle(f);
        if (NT_SUCCESS(st)) st = ReadVersion(f, 1000);
        if (!NT_SUCCESS(st)) return st;
    }
    idx = QcaBaudIndex(f->curBaud);
    st = Download(f, fw, FALSE, idx);
    if (NT_SUCCESS(st)) st = Download(f, nv, TRUE, idx);
    if (!NT_SUCCESS(st)) return st;
    SleepMs(10);
    FlushEvents(f);
    st = CmdSync(f, OP_RESET, NULL, 0, 2000, ev, &n);
    if (!NT_SUCCESS(st)) { LOG("HCI_Reset after download: %08X", st); return st; }
    st = ReadVersion(f, 1000);
    KeQuerySystemTimePrecise(&t1);
    LOG("controller up in %lu ms at %lu baud, bd %02X:%02X:%02X:%02X:%02X:%02X, junk bytes %llu",
        (ULONG)((t1.QuadPart - t0.QuadPart) / 10000), f->curBaud, f->bdaddr[0], f->bdaddr[1], f->bdaddr[2], f->bdaddr[3],
        f->bdaddr[4], f->bdaddr[5], f->junk);
    return st;
}

/* ---------------- PnP / power ---------------- */
NTSTATUS BtPrepare(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Raw, _In_ WDFCMRESLIST Trans)
{
    PFDO_CTX f = FdoCtx(Device); ULONG i, n = WdfCmResourceListGetCount(Trans);
    UNREFERENCED_PARAMETER(Raw);
    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Trans, i);
        if (d->Type != CmResourceTypeConnection) continue;
        if (d->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL && d->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_UART) {
            f->uartId.LowPart = d->u.Connection.IdLowPart; f->uartId.HighPart = (LONG)d->u.Connection.IdHighPart; f->haveUart = TRUE;
        } else if (d->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO && d->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO) {
            f->gpioId.LowPart = d->u.Connection.IdLowPart; f->gpioId.HighPart = (LONG)d->u.Connection.IdHighPart; f->haveGpio = TRUE;
        }
    }
    LOG("prepare (1.0.2.1): %lu resources, uart %u gpio %u", n, f->haveUart, f->haveGpio);
    return (f->haveUart && f->haveGpio) ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

NTSTATUS BtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PFDO_CTX f = FdoCtx(Device); NTSTATUS st;
    LOG("D0 entry from D%d", PreviousState - WdfPowerDeviceD0);
    f->operBaud = RegDword(f, L"OperBaud", 3200000);
    if (QcaBaudIndex(f->operBaud) == 0xFF) f->operBaud = 3200000;
    LoadBdAddr(f);
    st = OpenTarget(f, f->gpioId, GENERIC_WRITE, &f->gpio);
    if (!NT_SUCCESS(st)) { LOG("open BT_EN gpio: %08X", st); return st; }
    st = OpenTarget(f, f->uartId, GENERIC_READ | GENERIC_WRITE, &f->uart);
    if (!NT_SUCCESS(st)) { LOG("open uart: %08X", st); goto fail; }
    st = UartSetup(f);
    if (!NT_SUCCESS(st)) { LOG("uart setup: %08X", st); goto fail; }
    st = StartReader(f);
    if (!NT_SUCCESS(st)) { LOG("reader: %08X", st); goto fail; }
    st = ControllerUp(f);
    if (!NT_SUCCESS(st)) { LOG("controller bring-up failed: %08X", st); goto fail; }
    WdfSpinLockAcquire(f->qLock); f->evCount = f->acCount = 0; WdfSpinLockRelease(f->qLock);
    WdfSpinLockAcquire(f->ibsLock); f->txIbs = TX_AWAKE; f->wrOut = 0; WdfSpinLockRelease(f->ibsLock);   /* fresh controller: host side awake */
    f->initOk = TRUE;
    InterlockedExchange(&f->running, 1);
    (VOID)WdfTimerStart(f->idleTimer, WDF_REL_TIMEOUT_IN_MS(IBS_TX_IDLE_MS));
    if (!f->pdo) {
        ULONG radio = RegDword(f, L"Radio", 1), delay = RegDword(f, L"RadioDelaySec", 0);
        /* the radio (BthMini) is only reported once the controller runs its firmware */
        if (radio) (VOID)WdfTimerStart(f->pdoTimer, delay ? WDF_REL_TIMEOUT_IN_SEC(delay) : WDF_REL_TIMEOUT_IN_MS(10));
        LOG("radio PDO: %s (delay %lu s)", radio ? "scheduled" : "disabled by Radio=0", delay);
    }
    return STATUS_SUCCESS;
fail:
    if (f->uart) { StopReader(f); WdfIoTargetClose(f->uart); WdfObjectDelete(f->uart); f->uart = NULL; }
    if (f->gpio) { (VOID)BtEnable(f, FALSE); WdfIoTargetClose(f->gpio); WdfObjectDelete(f->gpio); f->gpio = NULL; }
    return st;
}

NTSTATUS BtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PFDO_CTX f = FdoCtx(Device);
    InterlockedExchange(&f->running, 0);
    f->initOk = FALSE;
    (VOID)WdfTimerStop(f->idleTimer, TRUE); (VOID)WdfTimerStop(f->wakeTimer, TRUE);
    if (f->holdQ) { WdfIoQueuePurgeSynchronously(f->holdQ); WdfIoQueueStart(f->holdQ); }   /* held writes: cancelled */
    if (f->uart) { StopReader(f); WdfIoTargetClose(f->uart); WdfObjectDelete(f->uart); f->uart = NULL; }
    if (f->gpio) { (VOID)BtEnable(f, FALSE); WdfIoTargetClose(f->gpio); WdfObjectDelete(f->gpio); f->gpio = NULL; }
    LOG("D0 exit to D%d: rx packets %llu tx packets %llu, dropped %llu, junk bytes %llu", TargetState - WdfPowerDeviceD0,
        f->rxPkts, f->txPkts, f->dropped, f->junk);
    return STATUS_SUCCESS;
}

/* ---------------- BthX (child PDO) ---------------- */
/* one HCI write finished (or failed to start): when nothing is left in flight, (re)arm the host TX idle timer */
static VOID WriteDoneCount(_In_ PFDO_CTX f)
{
    BOOLEAN idle;
    WdfSpinLockAcquire(f->ibsLock);
    idle = (--f->wrOut == 0) && f->txIbs == TX_AWAKE;
    WdfSpinLockRelease(f->ibsLock);
    if (idle && f->running) (VOID)WdfTimerStart(f->idleTimer, WDF_REL_TIMEOUT_IN_MS(IBS_TX_IDLE_MS));
}

/* [type][data] of a BthX write context -> one UART write; Request completes in BtWriteDone */
static NTSTATUS SendHci(_In_ PFDO_CTX f, _In_ WDFREQUEST Request)
{
    PIRP irp = WdfRequestWdmGetIrp(Request);
    PBTHX_HCI_READ_WRITE_CONTEXT w = (PBTHX_HCI_READ_WRITE_CONTEXT)IoGetCurrentIrpStackLocation(irp)->Parameters.DeviceIoControl.Type3InputBuffer;
    WDF_OBJECT_ATTRIBUTES a; WDFREQUEST r = NULL; WDFMEMORY m = NULL; PUCHAR b = NULL; NTSTATUS st;
    if (!f->uart) return STATUS_DEVICE_NOT_READY;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, WR_CTX);
    st = WdfRequestCreate(&a, f->uart, &r);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = r;
    st = WdfMemoryCreate(&a, NonPagedPoolNx, 'wB3f', 1 + w->DataLen, &m, (PVOID *)&b);
    if (NT_SUCCESS(st)) {
        b[0] = w->Type; RtlCopyMemory(b + 1, w->Data, w->DataLen);
        st = WdfIoTargetFormatRequestForWrite(f->uart, r, m, NULL, NULL);
    }
    if (!NT_SUCCESS(st)) { WdfObjectDelete(r); return st; }
    WrCtx(r)->orig = Request; WrCtx(r)->len = w->DataLen;
    WdfRequestSetCompletionRoutine(r, BtWriteDone, NULL);
    f->txPkts++;
    if (!WdfRequestSend(r, f->uart, WDF_NO_SEND_OPTIONS)) { st = WdfRequestGetStatus(r); WdfObjectDelete(r); return st; }
    return STATUS_SUCCESS;
}

/* controller acknowledged our wake (or never will): send the held writes in arrival order, then go AWAKE */
static VOID TxDrain(_In_ PFDO_CTX f)
{
    for (;;) {
        WDFREQUEST r = NULL; NTSTATUS st;
        WdfSpinLockAcquire(f->ibsLock);
        st = f->holdQ ? WdfIoQueueRetrieveNextRequest(f->holdQ, &r) : STATUS_NO_MORE_ENTRIES;
        if (!NT_SUCCESS(st)) {
            BOOLEAN idle = f->txIbs == TX_DRAIN && f->wrOut == 0;
            f->txIbs = TX_AWAKE;
            WdfSpinLockRelease(f->ibsLock);
            if (idle && f->running) (VOID)WdfTimerStart(f->idleTimer, WDF_REL_TIMEOUT_IN_MS(IBS_TX_IDLE_MS));
            return;
        }
        f->wrOut++;
        WdfSpinLockRelease(f->ibsLock);
        st = SendHci(f, r);
        if (!NT_SUCCESS(st)) { LOG("held write failed %08X", st); WdfRequestComplete(r, st); WriteDoneCount(f); }
    }
}

static VOID IbsWakeAcked(_In_ PFDO_CTX f, _In_ BOOLEAN timedOut)
{
    BOOLEAN go;
    WdfSpinLockAcquire(f->ibsLock);
    go = f->txIbs == TX_WAKING;
    if (go) f->txIbs = TX_DRAIN;
    WdfSpinLockRelease(f->ibsLock);
    if (!go) return;
    if (!timedOut) (VOID)WdfTimerStop(f->wakeTimer, FALSE);
    TxDrain(f);
}

EVT_WDF_TIMER BtIdleTimer;
VOID BtIdleTimer(_In_ WDFTIMER Timer)
{
    PFDO_CTX f = FdoCtx((WDFDEVICE)WdfTimerGetParentObject(Timer));
    BOOLEAN sleep;
    WdfSpinLockAcquire(f->ibsLock);
    sleep = f->running && f->txIbs == TX_AWAKE && f->wrOut == 0;
    if (sleep) f->txIbs = TX_ASLEEP;
    WdfSpinLockRelease(f->ibsLock);
    if (sleep) { f->hostSleep++; IbsSend(f, IBS_SLEEP_IND); }
}

EVT_WDF_TIMER BtWakeTimer;
VOID BtWakeTimer(_In_ WDFTIMER Timer)
{
    PFDO_CTX f = FdoCtx((WDFDEVICE)WdfTimerGetParentObject(Timer));
    BOOLEAN again = FALSE, giveUp = FALSE;
    WdfSpinLockAcquire(f->ibsLock);
    if (f->txIbs == TX_WAKING) { if (++f->wakeTries < IBS_WAKE_TRIES) again = TRUE; else giveUp = TRUE; }
    WdfSpinLockRelease(f->ibsLock);
    if (again) { IbsSend(f, IBS_WAKE_IND); (VOID)WdfTimerStart(f->wakeTimer, WDF_REL_TIMEOUT_IN_MS(IBS_WAKE_RETRANS_MS)); }
    if (giveUp) { f->wakeFail++; LOG("ibs: no WAKE_ACK after %u tries - sending anyway", IBS_WAKE_TRIES); IbsWakeAcked(f, TRUE); }
}

VOID BtWriteDone(_In_ WDFREQUEST Request, _In_ WDFIOTARGET Target, _In_ PWDF_REQUEST_COMPLETION_PARAMS Params, _In_ WDFCONTEXT Context)
{
    PWR_CTX w = WrCtx(Request);
    WDFREQUEST orig = w->orig;
    NTSTATUS st = Params->IoStatus.Status;
    UNREFERENCED_PARAMETER(Target); UNREFERENCED_PARAMETER(Context);
    if (!NT_SUCCESS(st)) LOG("uart write failed %08X (%lu bytes)", st, w->len);
    {
        PIRP irp = WdfRequestWdmGetIrp(orig);
        PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
        ULONG_PTR info = 0;
        if (NT_SUCCESS(st) && irp->UserBuffer && s->Parameters.DeviceIoControl.OutputBufferLength >= sizeof(ULONG)) {
            *(PULONG)irp->UserBuffer = w->len; info = sizeof(ULONG);
        }
        WdfObjectDelete(Request);
        WdfRequestCompleteWithInformation(orig, st, info);
        WriteDoneCount(FdoCtx(WdfIoTargetGetDevice(Target)));
    }
}

static VOID PdoIoctl(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request, _In_ ULONG code)
{
    PFDO_CTX f = PdoCtx(WdfIoQueueGetDevice(Queue))->f;
    PIRP irp = WdfRequestWdmGetIrp(Request);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
    PVOID in = s->Parameters.DeviceIoControl.Type3InputBuffer, out = irp->UserBuffer;
    ULONG inLen = s->Parameters.DeviceIoControl.InputBufferLength, outLen = s->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS st = STATUS_SUCCESS; ULONG_PTR info = 0;
    if (irp->RequestorMode != KernelMode) { WdfRequestComplete(Request, STATUS_ACCESS_DENIED); return; }
    if (code != IOCTL_BTHX_WRITE_HCI && code != IOCTL_BTHX_READ_HCI && InterlockedIncrement(&f->nIoctl) <= 50)
        LOG("ioctl %08lX in %lu out %lu (irql %u)", code, inLen, outLen, KeGetCurrentIrql());
    switch (code) {
    case IOCTL_BTHX_GET_VERSION:
        if (!out || outLen < sizeof(BTHX_VERSION)) { st = STATUS_INVALID_BUFFER_SIZE; break; }
        ((PBTHX_VERSION)out)->Version = BTHX_DDI_VERSION_1; info = sizeof(BTHX_VERSION);
        break;
    case IOCTL_BTHX_SET_VERSION:
        if (!in || inLen < sizeof(BTHX_VERSION)) { st = STATUS_INVALID_BUFFER_SIZE; break; }
        if (((PBTHX_VERSION)in)->Version != BTHX_DDI_VERSION_1) st = STATUS_NOT_SUPPORTED;
        LOG("BthMini set version %lu", ((PBTHX_VERSION)in)->Version);
        break;
    case IOCTL_BTHX_QUERY_CAPABILITIES:
        if (!out || outLen < sizeof(BTHX_CAPABILITIES)) { st = STATUS_INVALID_BUFFER_SIZE; break; }
        {
            PBTHX_CAPABILITIES c = (PBTHX_CAPABILITIES)out;
            RtlZeroMemory(c, sizeof(*c));
            c->MaxAclTransferInSize = MAX_ACL_IN; c->ScoSupport = ScoSupportHCIBypass; c->MaxScoChannels = 1;   /* required values (MS docs); SCO audio runs over the QCA6390 slimbus/PCM side, not HCI */
            c->IsDeviceIdleCapable = FALSE; c->IsDeviceWakeCapable = FALSE;
            info = sizeof(*c);
        }
        LOG("BthMini query capabilities (controller %s)", f->initOk ? "up" : "DOWN");
        break;
    case IOCTL_BTHX_WRITE_HCI: {
        PBTHX_HCI_READ_WRITE_CONTEXT w = (PBTHX_HCI_READ_WRITE_CONTEXT)in;
        BOOLEAN wake = FALSE;
        if (!w || inLen < (ULONG)FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) || inLen < (ULONG)FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data) + w->DataLen ||
            (w->Type != HciPacketCommand && w->Type != HciPacketAclData) || !w->DataLen || w->DataLen > 4096) { st = STATUS_INVALID_PARAMETER; break; }
        if (g_trace && InterlockedIncrement(&f->nTrW) <= 400 && w->Type == HciPacketCommand) {
            CHAR hx[80]; HexStr(hx, sizeof(hx), w->Data, w->DataLen > 20 ? 20 : w->DataLen); LOG("cmd  %s", hx);
        }
        if (!f->initOk || !f->uart) { st = STATUS_DEVICE_NOT_READY; LOG("write while controller down"); break; }
        WdfSpinLockAcquire(f->ibsLock);
        if (f->txIbs == TX_AWAKE) {
            f->wrOut++;
            WdfSpinLockRelease(f->ibsLock);
            st = SendHci(f, Request);
            if (NT_SUCCESS(st)) return;                   /* completed in BtWriteDone */
            WriteDoneCount(f);
            break;
        }
        st = WdfRequestForwardToIoQueue(Request, f->holdQ);
        if (NT_SUCCESS(st) && f->txIbs == TX_ASLEEP) { f->txIbs = TX_WAKING; f->wakeTries = 0; wake = TRUE; }
        WdfSpinLockRelease(f->ibsLock);
        if (wake) { f->hostWake++; IbsSend(f, IBS_WAKE_IND); (VOID)WdfTimerStart(f->wakeTimer, WDF_REL_TIMEOUT_IN_MS(IBS_WAKE_RETRANS_MS)); }
        if (NT_SUCCESS(st)) return;                       /* held until WAKE_ACK */
        break;
    }
    case IOCTL_BTHX_READ_HCI: {
        UCHAR type;
        if (!in || inLen < 1 || !out || outLen < (ULONG)FIELD_OFFSET(BTHX_HCI_READ_WRITE_CONTEXT, Data)) { st = STATUS_INVALID_PARAMETER; break; }
        type = *(PUCHAR)in;
        if (type != HciPacketEvent && type != HciPacketAclData) { st = STATUS_INVALID_PARAMETER; break; }
        if (!f->nReads++) LOG("BthMini first read: in %lu bytes (type %u), out %lu bytes", inLen, type, outLen);
        st = WdfRequestForwardToIoQueue(Request, type == HciPacketEvent ? f->evtQ : f->aclQ);
        if (NT_SUCCESS(st)) { Serve(f); return; }
        break;
    }
    default:
        st = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }
    WdfRequestCompleteWithInformation(Request, st, info);
}

VOID BtPdoIoctl(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request, _In_ size_t OutputBufferLength, _In_ size_t InputBufferLength, _In_ ULONG IoControlCode)
{
    UNREFERENCED_PARAMETER(OutputBufferLength); UNREFERENCED_PARAMETER(InputBufferLength);
    PdoIoctl(Queue, Request, IoControlCode);
}

VOID BtPdoInternalIoctl(_In_ WDFQUEUE Queue, _In_ WDFREQUEST Request, _In_ size_t OutputBufferLength, _In_ size_t InputBufferLength, _In_ ULONG IoControlCode)
{
    UNREFERENCED_PARAMETER(OutputBufferLength); UNREFERENCED_PARAMETER(InputBufferLength);
    PdoIoctl(Queue, Request, IoControlCode);
}

static NTSTATUS CreatePdo(_In_ PFDO_CTX f)
{
    PWDFDEVICE_INIT pi; WDF_OBJECT_ATTRIBUTES a; WDF_IO_QUEUE_CONFIG qc; NTSTATUS st; WDFDEVICE pdo;
    DECLARE_CONST_UNICODE_STRING(id, L"F3BT\\QCA6390_UART");      /* device ID needs an enumerator part */
    DECLARE_CONST_UNICODE_STRING(hwid, L"MS_BTHX_BTHMINI");      /* inbox bth.inf -> BthMini */
    DECLARE_CONST_UNICODE_STRING(inst, L"0");
    DECLARE_CONST_UNICODE_STRING(desc, L"Qualcomm QCA6390 Bluetooth (f3bt UART transport)");
    DECLARE_CONST_UNICODE_STRING(loc, L"QUP0 SE6 UART");
    pi = WdfPdoInitAllocate(f->dev);
    if (!pi) return STATUS_INSUFFICIENT_RESOURCES;
    st = WdfPdoInitAssignDeviceID(pi, &id);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddHardwareID(pi, &id);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddHardwareID(pi, &hwid);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddCompatibleID(pi, &hwid);
    if (NT_SUCCESS(st)) st = WdfPdoInitAssignInstanceID(pi, &inst);
    if (NT_SUCCESS(st)) st = WdfPdoInitAddDeviceText(pi, &desc, &loc, 0x409);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(pi); return st; }
    WdfPdoInitSetDefaultLocale(pi, 0x409);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, PDO_CTX);
    st = WdfDeviceCreate(&pi, &a, &pdo);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(pi); return st; }
    PdoCtx(pdo)->f = f;
    /* not power-managed: BthMini (power policy owner of this PDO) sends IOCTLs from its own start/power paths and
     * the transport work happens on the FDO anyway, so nothing here depends on the PDO's D-state */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoDeviceControl = BtPdoIoctl; qc.EvtIoInternalDeviceControl = BtPdoInternalIoctl; qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(pdo, &qc, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    if (NT_SUCCESS(st)) { WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual); qc.PowerManaged = WdfFalse; st = WdfIoQueueCreate(pdo, &qc, WDF_NO_OBJECT_ATTRIBUTES, &f->evtQ); }
    if (NT_SUCCESS(st)) { WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual); qc.PowerManaged = WdfFalse; st = WdfIoQueueCreate(pdo, &qc, WDF_NO_OBJECT_ATTRIBUTES, &f->aclQ); }
    if (NT_SUCCESS(st)) { WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual); qc.PowerManaged = WdfFalse; st = WdfIoQueueCreate(pdo, &qc, WDF_NO_OBJECT_ATTRIBUTES, &f->holdQ); }
    if (NT_SUCCESS(st)) {
        WdfFdoLockStaticChildListForIteration(f->dev);   /* added after start: lock/unlock re-reports bus relations */
        st = WdfFdoAddStaticChild(f->dev, pdo);
        WdfFdoUnlockStaticChildListFromIteration(f->dev);
    }
    if (!NT_SUCCESS(st)) { WdfObjectDelete(pdo); f->evtQ = f->aclQ = f->holdQ = NULL; return st; }
    f->pdo = pdo;
    return STATUS_SUCCESS;
}

EVT_WDF_TIMER BtFlushTimer;
VOID BtFlushTimer(_In_ WDFTIMER Timer)
{
    PFDO_CTX f = FdoCtx((WDFDEVICE)WdfTimerGetParentObject(Timer));
    ULONG64 s = f->rxPkts * 1000003ull + f->txPkts * 1009ull + f->junk * 7ull + f->dropped * 31ull + f->ibsWake * 131ull + f->ibsSleep * 17ull + f->hostSleep * 257ull + f->hostWake * 263ull;
    if (g_trace && f->running && s != f->lastStat) {
        f->lastStat = s;
        LOG("stat rx %llu tx %llu readsOut %ld junk %llu dropped %llu evq %lu aclq %lu pType %u pLen %lu ibs ctl wake %llu sleep %llu, host sleep %llu wake %llu ack %llu fail %llu",
            f->rxPkts, f->txPkts, f->readsOut, f->junk, f->dropped, f->evCount, f->acCount, f->pType, f->pLen, f->ibsWake, f->ibsSleep, f->hostSleep, f->hostWake, f->ibsAck, f->wakeFail);
    }
    TrFlush();
    (VOID)WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(1000));
}

static NTSTATUS CreatePdo(_In_ PFDO_CTX f);
EVT_WDF_TIMER BtPdoTimer;
VOID BtPdoTimer(_In_ WDFTIMER Timer)
{
    PFDO_CTX f = FdoCtx((WDFDEVICE)WdfTimerGetParentObject(Timer));
    NTSTATUS st;
    if (f->pdo || !f->initOk) return;
    st = CreatePdo(f);
    LOG("radio PDO (BthMini) created: %08X", st);
}

VOID BtCleanup(_In_ WDFOBJECT Object)
{
    PFDO_CTX f = FdoCtx((WDFDEVICE)Object);
    if (f->bufEvt) { ExFreePool(f->bufEvt); f->bufEvt = NULL; }
    if (f->bufAcl) { ExFreePool(f->bufAcl); f->bufAcl = NULL; }
}

NTSTATUS BtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pp; WDF_OBJECT_ATTRIBUTES a; WDFDEVICE dev; PFDO_CTX f; NTSTATUS st;
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pp);
    pp.EvtDevicePrepareHardware = BtPrepare;
    pp.EvtDeviceD0Entry = BtD0Entry; pp.EvtDeviceD0Exit = BtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pp);
    WdfDeviceInitSetPowerPageable(DeviceInit);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, FDO_CTX);
    a.EvtCleanupCallback = BtCleanup;
    st = WdfDeviceCreate(&DeviceInit, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    f = FdoCtx(dev); f->dev = dev; f->curBaud = 115200;
    KeInitializeSpinLock(&f->wLock);
    KeInitializeEvent(&f->wEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&f->readsIdle, NotificationEvent, TRUE);
    st = WdfSpinLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &f->qLock);
    if (!NT_SUCCESS(st)) return st;
    f->bufEvt = (PKT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(PKT) * BUFQ, 'qB3f');
    f->bufAcl = (PKT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(PKT) * BUFQ, 'qB3f');
    if (!f->bufEvt || !f->bufAcl) return STATUS_INSUFFICIENT_RESOURCES;   /* freed in BtCleanup */
    {
        WDF_TIMER_CONFIG tc; WDF_OBJECT_ATTRIBUTES ta;
        NTSTATUS ts;
        WDF_TIMER_CONFIG_INIT(&tc, BtFlushTimer);          /* passive timers cannot be periodic: re-armed in the callback */
        WDF_OBJECT_ATTRIBUTES_INIT(&ta); ta.ParentObject = dev; ta.ExecutionLevel = WdfExecutionLevelPassive;
        ts = WdfTimerCreate(&tc, &ta, &f->flushTimer);
        if (NT_SUCCESS(ts)) (VOID)WdfTimerStart(f->flushTimer, WDF_REL_TIMEOUT_IN_MS(1000));
        else LOG("flush timer: %08X", ts);
    }
    {
        WDF_TIMER_CONFIG tc; WDF_OBJECT_ATTRIBUTES ta;
        WDF_TIMER_CONFIG_INIT(&tc, BtPdoTimer);
        WDF_OBJECT_ATTRIBUTES_INIT(&ta); ta.ParentObject = dev; ta.ExecutionLevel = WdfExecutionLevelPassive;
        st = WdfTimerCreate(&tc, &ta, &f->pdoTimer);
        if (!NT_SUCCESS(st)) return st;
        WDF_TIMER_CONFIG_INIT(&tc, BtIdleTimer);
        WDF_OBJECT_ATTRIBUTES_INIT(&ta); ta.ParentObject = dev;
        st = WdfTimerCreate(&tc, &ta, &f->idleTimer);
        if (!NT_SUCCESS(st)) return st;
        WDF_TIMER_CONFIG_INIT(&tc, BtWakeTimer);
        st = WdfTimerCreate(&tc, &ta, &f->wakeTimer);
        if (!NT_SUCCESS(st)) return st;
        st = WdfSpinLockCreate(&ta, &f->ibsLock);
        if (!NT_SUCCESS(st)) return st;
    }
    LOG("device added (1.0.2.1)%s", g_trace ? ", tracing on" : "");
    return STATUS_SUCCESS;
}

VOID BtUnload(_In_ WDFDRIVER Driver) { UNREFERENCED_PARAMETER(Driver); }

/* Services\f3bt\Parameters\Trace (DWORD, default 0) */
static VOID ReadTraceSetting(_In_ PUNICODE_STRING RegistryPath)
{
    WCHAR buf[256]; UNICODE_STRING p, v = RTL_CONSTANT_STRING(L"Trace"); OBJECT_ATTRIBUTES oa; HANDLE h;
    UCHAR kv[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)]; ULONG got;
    RtlInitEmptyUnicodeString(&p, buf, sizeof(buf));
    if (!NT_SUCCESS(RtlAppendUnicodeStringToString(&p, RegistryPath)) || !NT_SUCCESS(RtlAppendUnicodeToString(&p, L"\\Parameters"))) return;
    InitializeObjectAttributes(&oa, &p, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&h, KEY_QUERY_VALUE, &oa))) return;
    if (NT_SUCCESS(ZwQueryValueKey(h, &v, KeyValuePartialInformation, kv, sizeof(kv), &got))) {
        PKEY_VALUE_PARTIAL_INFORMATION i = (PKEY_VALUE_PARTIAL_INFORMATION)kv;
        if (i->Type == REG_DWORD && i->DataLength == sizeof(ULONG)) g_trace = *(PULONG)i->Data != 0;
    }
    ZwClose(h);
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    KeInitializeSpinLock(&g_trLock);
    ReadTraceSetting(RegistryPath);
    WDF_DRIVER_CONFIG_INIT(&cfg, BtDeviceAdd);
    cfg.EvtDriverUnload = BtUnload;
    cfg.DriverPoolTag = 'tB3f';
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
