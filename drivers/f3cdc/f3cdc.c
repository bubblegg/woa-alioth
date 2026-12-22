/*
 * f3cdc - Poco F3 (alioth) LPASS codec driver (WCD9380 + LPASS TX macro + TX SoundWire) for the microphones.
 *
 * Stage 1 (2026-12-14): LPASS codec clocks through the ADSP.
 *   The TX core / NPL MCLKs belong to the ADSP. They are requested through ADCM (qcadcm8250.sys r3 adds the commands):
 *     device interface {4ee2204f-14ff-4139-9853-0da54d6849d5} (SLM1\...DEV_2524), WdfIoTargetQueryForInterface
 *     {5f51a34c-6834-479d-9ea2-eafa622524ba} size 0x48 version 0x100; +0x40 = int Cmd(ULONG client, ULONG code,
 *     PVOID buf, ULONG size), client 0x100FA (as qcauddev).
 *       0xADAE2F01 clock set  struct afe_clk_set (0x14 bytes)
 *       0xADAE2F0D raw AFE    {wait, rsp_opcode_out, rsp_word0_out, rsp_word1_out, APR packet} (qcadcm r4)
 *   Clock ids (alioth DT audio-ref-clk nodes, 19.2 MHz): TX core 0x30C, TX NPL 0x30D, VA core 0x30B, VA NPL 0x310.
 *   LPASS core HW votes (AFE 0x100F4/0x100F6, sent as raw AFE packets): block 3 = macro, 4 = dcodec, as the alioth DT
 *   (vote_lpass_core_hw / vote_lpass_audio_hw) and upstream sm8250 macros. The phone's ADSP is Xiaomi's
 *   ADSP.HT.5.3-00589-SM8250 (the Android firmware). (r3's 'unsupported for every block' was a f3cdc bug: block always 0.)
 *
 * Stage 2 (2026-12-14): register windows for the SoundWire bring-up, driven from a test script.
 *   LPASS windows (TX macro, TX SoundWire master, VA macro, LPI TLMM pins 0-2, LPI slew) are only touched while this
 *   driver holds the TX core + NPL clocks and both votes (unclocked LPASS MMIO stalls the CPU). The TLMM gpio32 window (WCD938x
 *   reset, south tile) is always accessible.
 *
 * IOCTLs on \\.\F3Cdc (administrators only):
 *   0x8F3E2000 CLK      in F3CDC_CLK {clk_id, freq_hz, attri, root} (freq 0 = off)   out LONG adcm status
 *   0x8F3E2004 VOTE     in ULONG block                                               out F3CDC_VOTE_OUT
 *   0x8F3E2008 DEVOTE   in ULONG block                                               out LONG adcm status
 *   0x8F3E200C STATUS                                                                out F3CDC_STATUS
 *   0x8F3E2010 READ     in {ULONG window, ULONG offset, ULONG count}                 out count ULONGs
 *   0x8F3E2014 WRITE    in {ULONG window, ULONG offset, ULONG value}
 *   0x8F3E2018 AFE      in {ULONG wait, ULONG opcode, payload}  out {LONG status, rsp_opcode, rsp_word0, rsp_word1}
 *   0x8F3E201C TIMERRES in {ULONG hns (0 = release)}  out {ULONG resolution now}  DIAGNOSTIC (capture cadence test)
 *            (qcadcm r4 only: APR packet to the ADSP AFE service, e.g. AFE port set param / device start / stop)
 *   0x8F3E2020 LOG                                                                   out text (codec / capture log ring)
 *   0x8F3E2024 GAIN     in {LONG tx decimator gain dB, -84..40}                       out {LONG previous}
 * Closing the handle releases every clock and vote taken through the IOCTLs (not while a capture owns the codec).
 *
 * r2 (2026-12-14): automatic codec power for Windows capture. f3cdc is an UPPER FILTER of the ADCM device
 *   (SLM1\VEN_QCOM&DEV_2524, service qcadcm). When a client (qcauddev) queries ADCM's command interface
 *   {5f51a34c} (IRP_MN_QUERY_INTERFACE), the completed interface's command function is replaced by CmdWrap, which
 *   forwards everything to ADCM and watches the AFE port commands of the LPASS codec DMA ports (0xB0xx; 0x8C-byte port
 *   record, AFE port id u16 at +0x50, I2S fields at +0x44: +0x54 channel mode, +0x56 mono/stereo):
 *     0xADAE2041 port config -> remember the channel count (= TX decimators)
 *     0xADAE2045 port start  -> CodecUp before ADCM starts the AFE port: LPASS clocks + core HW votes, VA fsgen, TX macro
 *                               MCLK, TX SoundWire master + WCD9380 enumeration, io_init, mic bias 1/3/4, ADC1 + ADC4,
 *                               SoundWire data ports + bank switch, TX decimators; 1 ms timer resolution while capturing
 *                               (qcauddev/qcaudminiport's capture pump loses ~1/3 of the packets at the 15.6 ms default)
 *     0xADAE2049 port stop   -> after ADCM stopped the port: CodecDown (Linux order, SoundWire interrupts masked, WCD in
 *                               reset, clocks + votes released, timer resolution released)
 *   The sequence is f3dev\mic.ps1 (stage 3/4, verified register by register) in C.
 */
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <ntstrsafe.h>
#include <initguid.h>

DEFINE_GUID(GUID_ADCM_DEVIF, 0x4ee2204f, 0x14ff, 0x4139, 0x98, 0x53, 0x0d, 0xa5, 0x4d, 0x68, 0x49, 0xd5);
DEFINE_GUID(GUID_ADCM_IFACE, 0x5f51a34c, 0x6834, 0x479d, 0x9e, 0xa2, 0xea, 0xfa, 0x62, 0x25, 0x24, 0xba);

#define IOCTL_F3CDC_CLK    CTL_CODE(0x8F3E, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_F3CDC_VOTE   CTL_CODE(0x8F3E, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_F3CDC_DEVOTE CTL_CODE(0x8F3E, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_F3CDC_STATUS CTL_CODE(0x8F3E, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_F3CDC_READ   CTL_CODE(0x8F3E, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_F3CDC_WRITE  CTL_CODE(0x8F3E, 0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_F3CDC_AFE    CTL_CODE(0x8F3E, 0x806, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_F3CDC_TIMERRES CTL_CODE(0x8F3E, 0x807, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_F3CDC_LOG    CTL_CODE(0x8F3E, 0x808, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_F3CDC_GAIN   CTL_CODE(0x8F3E, 0x809, METHOD_BUFFERED, FILE_ANY_ACCESS)
static ULONG g_tres;   /* hns requested through TIMERRES, 0 = none */

/* ---- capture (filter) state ---- */
typedef int (*ADCM_CMD_FN2)(ULONG client, ULONG code, PVOID buf, ULONG size);
static ADCM_CMD_FN2 volatile g_orig;   /* ADCM's command function (captured from the first wrapped QUERY_INTERFACE) */
static LONG g_cap;                     /* active codec DMA capture ports (port start minus stop) */
static ULONG g_nch = 2;                /* channels of the last codec DMA port config */
static LONG g_gain_db;                 /* TX decimator digital gain (dB) */
#define ADCM_PORT_CFG   0xADAE2041
#define ADCM_PORT_START 0xADAE2045
#define ADCM_PORT_STOP  0xADAE2049
#define PORTREC_SIZE    0x8C
#define CAP_TIMER_HNS   10000          /* 1 ms */

/* ---- log ring ---- */
static CHAR g_log[16384];
static ULONG g_logpos;
static KSPIN_LOCK g_loglock;
static void LogF(PCSTR fmt, ...)
{
    CHAR b[192];
    va_list a;
    KIRQL irql;
    size_t n, i;
    LARGE_INTEGER t;
    KeQuerySystemTimePrecise(&t);
    n = 0;
    (void)RtlStringCbPrintfA(b, sizeof(b), "%5u.%03u ", (ULONG)((t.QuadPart / 10000000) % 100000), (ULONG)((t.QuadPart / 10000) % 1000));
    (void)RtlStringCbLengthA(b, sizeof(b), &n);
    va_start(a, fmt);
    (void)RtlStringCbVPrintfA(b + n, sizeof(b) - n - 2, fmt, a);
    va_end(a);
    (void)RtlStringCbCatA(b, sizeof(b), "\n");
    (void)RtlStringCbLengthA(b, sizeof(b), &n);
    KeAcquireSpinLock(&g_loglock, &irql);
    for (i = 0; i < n; i++) { g_log[g_logpos % sizeof(g_log)] = b[i]; g_logpos++; }
    KeReleaseSpinLock(&g_loglock, irql);
}

#define ADCM_CLIENT     0x100FA
#define ADCM_CMD_CLK    0xADAE2F01
#define ADCM_CMD_RAW    0xADAE2F0D   /* qcadcm r4: caller-built APR packet to AFE */
#define AFE_MAX_PAYLOAD 256
#define AFE_CMD_HW_VOTE   0x100F4
#define AFE_RSP_HW_VOTE   0x100F5
#define AFE_CMD_HW_DEVOTE 0x100F6
#define VOTE_MACRO  3      /* Q6AFE_LPASS_CORE_HW_MACRO_BLOCK  (alioth DT vote_lpass_core_hw)  */
#define VOTE_DCODEC 4      /* Q6AFE_LPASS_CORE_HW_DCODEC_BLOCK (alioth DT vote_lpass_audio_hw) */

#define CLK_TX_CORE 0x30C
#define CLK_TX_NPL  0x30D
#define NCLK 8
#define NBLOCK 8

typedef struct { ULONGLONG pa; ULONG size; BOOLEAN lpass; ULONG extra_clk; } WIN_DEF;   /* extra_clk: also needs this clock held */
static const WIN_DEF g_win[] = {
    { 0x03220000ULL, 0x1000, TRUE },    /* 0 TX macro */
    { 0x03230000ULL, 0x2000, TRUE },    /* 1 TX SoundWire master (v1.5.1) */
    { 0x03370000ULL, 0x1000, TRUE, 0x30B }, /* 2 VA macro (+ VA core clock, as the alioth DT) */
    { 0x033C0000ULL, 0x3000, TRUE },    /* 3 LPI TLMM pins 0..2 (cfg +0, value +4 per 0x1000) */
    { 0x0355A000ULL, 0x1000, TRUE },    /* 4 LPI slew rate: slew base 0x03550000 + LPI_SLEW_RATE_CTL_REG 0xA000 (base+0 hangs the bus);
                                           2 bits at pin soff: gpio0 0, gpio1 2, gpio2 4 */
    { 0x0F520000ULL, 0x1000, FALSE },   /* 5 TLMM gpio32 (south tile): WCD938x reset */
};
#define NWIN (sizeof(g_win) / sizeof(g_win[0]))

typedef int (*ADCM_CMD_FN)(ULONG client, ULONG code, PVOID buf, ULONG size);
typedef struct _ADCM_IFACE {
    INTERFACE hdr;          /* Size, Version, Context, InterfaceReference, InterfaceDereference (0x20 bytes) */
    PVOID fn[5];            /* +0x20 .. +0x40; fn[4] = command */
} ADCM_IFACE;
C_ASSERT(sizeof(ADCM_IFACE) == 0x48);

#pragma pack(push, 1)
typedef struct { ULONG version, clk_id, freq_hz; USHORT attri, root; ULONG enable; } AFE_CLK_SET;
#pragma pack(pop)
C_ASSERT(sizeof(AFE_CLK_SET) == 0x14);

typedef struct { ULONG clk_id, freq_hz, attri, root; } F3CDC_CLK;
typedef struct { LONG status; ULONG handle, rsp_opcode, rsp_word; } F3CDC_VOTE_OUT;
typedef struct {
    LONG adcm_open_status;
    ULONG vote_held[NBLOCK];
    ULONG vote_handle[NBLOCK];
    ULONG clk_id[NCLK], clk_freq[NCLK];
    ULONG mapped_mask, gate_open;
} F3CDC_STATUS;

typedef struct {
    WDFIOTARGET target;
    ADCM_IFACE iface;
    BOOLEAN have_iface;
    NTSTATUS open_status;
    BOOLEAN vote_held[NBLOCK];
    ULONG vote_handle[NBLOCK];
    ULONG clk_id[NCLK], clk_freq[NCLK];   /* clocks this driver turned on (freq != 0) */
    volatile UCHAR *map[NWIN];
    WDFWAITLOCK lock;
} CDC_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CDC_CTX, GetCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_UNLOAD EvtUnload;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL EvtIoctl;
EVT_WDF_FILE_CLOSE EvtClose;
EVT_WDF_DRIVER_DEVICE_ADD EvtDeviceAdd;
EVT_WDFDEVICE_WDM_IRP_PREPROCESS PreQueryInterface;
IO_COMPLETION_ROUTINE QiDone;

static WDFDEVICE g_dev;

static NTSTATUS AdcmOpen(CDC_CTX *c)
{
    PWSTR list = NULL;
    NTSTATUS st;
    WDF_IO_TARGET_OPEN_PARAMS op;
    UNICODE_STRING name;

    if (c->have_iface) return STATUS_SUCCESS;
    st = IoGetDeviceInterfaces(&GUID_ADCM_DEVIF, NULL, 0, &list);
    if (!NT_SUCCESS(st)) return st;
    if (!*list) { ExFreePool(list); return STATUS_NO_SUCH_DEVICE; }
    if (!c->target) {
        st = WdfIoTargetCreate(g_dev, WDF_NO_OBJECT_ATTRIBUTES, &c->target);
        if (!NT_SUCCESS(st)) { ExFreePool(list); return st; }
    }
    RtlInitUnicodeString(&name, list);
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&op, &name, GENERIC_READ | GENERIC_WRITE);
    st = WdfIoTargetOpen(c->target, &op);
    ExFreePool(list);
    if (!NT_SUCCESS(st)) return st;
    RtlZeroMemory(&c->iface, sizeof(c->iface));
    st = WdfIoTargetQueryForInterface(c->target, &GUID_ADCM_IFACE, (PINTERFACE)&c->iface, sizeof(c->iface), 0x100, NULL);
    if (!NT_SUCCESS(st)) { WdfIoTargetClose(c->target); return st; }
    if (!c->iface.fn[4]) {
        if (c->iface.hdr.InterfaceDereference) c->iface.hdr.InterfaceDereference(c->iface.hdr.Context);
        WdfIoTargetClose(c->target);
        return STATUS_NOT_SUPPORTED;
    }
    c->have_iface = TRUE;
    return STATUS_SUCCESS;
}

static void AdcmClose(CDC_CTX *c)
{
    if (!c->have_iface) return;
    if (c->iface.hdr.InterfaceDereference) c->iface.hdr.InterfaceDereference(c->iface.hdr.Context);
    WdfIoTargetClose(c->target);
    c->have_iface = FALSE;
}

static int Adcm(CDC_CTX *c, ULONG code, PVOID buf, ULONG size)
{
    if (g_orig) return g_orig(ADCM_CLIENT, code, buf, size);     /* straight to ADCM, not through CmdWrap */
    if (!c->have_iface) return -1000;
    return ((ADCM_CMD_FN)c->iface.fn[4])(ADCM_CLIENT, code, buf, size);
}

static BOOLEAN ClkOn(CDC_CTX *c, ULONG id)
{
    int i;
    for (i = 0; i < NCLK; i++) if (c->clk_freq[i] && c->clk_id[i] == id) return TRUE;
    return FALSE;
}

static BOOLEAN GateOpen(CDC_CTX *c)
{
    return ClkOn(c, CLK_TX_CORE) && ClkOn(c, CLK_TX_NPL) && c->vote_held[VOTE_MACRO] && c->vote_held[VOTE_DCODEC];
}

static void UnmapLpass(CDC_CTX *c)
{
    ULONG i;
    for (i = 0; i < NWIN; i++)
        if (g_win[i].lpass && c->map[i]) { MmUnmapIoSpace((PVOID)c->map[i], g_win[i].size); c->map[i] = NULL; }
}

static int ClkSet(CDC_CTX *c, ULONG id, ULONG freq, USHORT attri, USHORT root)
{
    AFE_CLK_SET s = { 1, id, freq, attri, root, freq ? 1u : 0u };
    int i, r, slot = -1, fr = -1;

    for (i = 0; i < NCLK; i++) {
        if (c->clk_freq[i] && c->clk_id[i] == id) slot = i;
        if (!c->clk_freq[i] && fr < 0) fr = i;
    }
    if (freq && slot < 0 && fr < 0) return -1001;       /* table full */
    if (!freq) UnmapLpass(c);   /* close the gates first (remapped on the next access while still allowed) */
    r = Adcm(c, ADCM_CMD_CLK, &s, sizeof(s));
    if (r == 0) {
        if (freq) { i = slot >= 0 ? slot : fr; c->clk_id[i] = id; c->clk_freq[i] = freq; }
        else if (slot >= 0) c->clk_freq[slot] = 0;
    }
    return r;
}

/* APR packet to the ADSP AFE service through qcadcm r4 (ADCM fills the token). rsp = {opcode, word0, word1}. */
static int AfeRaw(CDC_CTX *c, BOOLEAN wait, ULONG opcode, const ULONG *payload, ULONG n, ULONG rsp[3])
{
    ULONG buf[(16 + 20 + AFE_MAX_PAYLOAD) / 4], *pk;
    int r;
    if (n > AFE_MAX_PAYLOAD || (n & 3)) return -1004;
    RtlZeroMemory(buf, sizeof(buf));
    buf[0] = wait ? 1 : 0;
    pk = buf + 4;
    pk[0] = 0x0250 | ((20 + n) << 16);   /* SEQ_CMD, 20-byte header, packet size */
    pk[1] = 0x0503;                       /* src: svc 3, APPS domain 5, port 0 (as ADCM) */
    pk[2] = 0x0404;                       /* dest: AFE svc 4, ADSP domain 4, port 0 */
    pk[4] = opcode;
    if (n) RtlCopyMemory(pk + 5, payload, n);
    r = Adcm(c, ADCM_CMD_RAW, buf, 16 + 20 + n);
    rsp[0] = buf[1]; rsp[1] = buf[2]; rsp[2] = buf[3];
    return r;
}

/* LPASS core HW vote (AFE_CMD_REMOTE_LPASS_CORE_HW_VOTE_REQUEST); response 0x100F5 {client handle}. */
static int Vote(CDC_CTX *c, ULONG block, F3CDC_VOTE_OUT *o)
{
    ULONG p[3] = { block, 0, 0 }, rsp[3];
    int r;
    if (block >= NBLOCK) return -1002;
    if (c->vote_held[block]) { o->status = 0; o->handle = c->vote_handle[block]; return 0; }
    /* The ADSP checks the client name: Android/Linux send "LPASS_HW_MACRO"/"LPASS_HW_DCODEC" into char[8]; any other name
       (e.g. "MACRO", "F3CDC") is answered with ADSP_EUNSUPPORTED. */
    RtlCopyMemory(&p[1], "LPASS_HW", 8);
    r = AfeRaw(c, TRUE, AFE_CMD_HW_VOTE, p, sizeof(p), rsp);
    if (r == 0 && rsp[0] != AFE_RSP_HW_VOTE) r = -(int)(rsp[1] == AFE_CMD_HW_VOTE && rsp[2] ? rsp[2] : 1005);
    o->status = r; o->handle = rsp[1]; o->rsp_opcode = rsp[0]; o->rsp_word = rsp[2];
    if (r == 0) { c->vote_held[block] = TRUE; c->vote_handle[block] = rsp[1]; }
    return r;
}

static int Devote(CDC_CTX *c, ULONG block)
{
    ULONG p[2], rsp[3];
    int r;
    if (block >= NBLOCK || !c->vote_held[block]) return -1003;
    UnmapLpass(c);              /* the macros lose power: close the gate first */
    p[0] = block; p[1] = c->vote_handle[block];
    r = AfeRaw(c, FALSE, AFE_CMD_HW_DEVOTE, p, sizeof(p), rsp);   /* no response (as Linux) */
    if (r == 0) c->vote_held[block] = FALSE;
    return r;
}
static void ReleaseAll(CDC_CTX *c)
{
    int i;
    UnmapLpass(c);
    for (i = NCLK - 1; i >= 0; i--)
        if (c->clk_freq[i]) { (void)ClkSet(c, c->clk_id[i], 0, 1, 0); c->clk_freq[i] = 0; }
    for (i = NBLOCK - 1; i >= 0; i--)
        if (c->vote_held[i]) { (void)Devote(c, (ULONG)i); c->vote_held[i] = FALSE; }
}

/* Map window w if allowed; NULL when the gate is closed or the mapping fails. */
static volatile UCHAR *Win(CDC_CTX *c, ULONG w, NTSTATUS *st)
{
    PHYSICAL_ADDRESS pa;
    if (w >= NWIN) { *st = STATUS_INVALID_PARAMETER; return NULL; }
    if (g_win[w].lpass && !GateOpen(c)) { *st = STATUS_DEVICE_NOT_READY; return NULL; }
    if (g_win[w].extra_clk && !ClkOn(c, g_win[w].extra_clk)) { *st = STATUS_DEVICE_NOT_READY; return NULL; }
    if (!c->map[w]) {
        pa.QuadPart = (LONGLONG)g_win[w].pa;
        c->map[w] = (volatile UCHAR *)MmMapIoSpaceEx(pa, g_win[w].size, PAGE_NOCACHE | PAGE_READWRITE);
        if (!c->map[w]) { *st = STATUS_INSUFFICIENT_RESOURCES; return NULL; }
    }
    return c->map[w];
}

/* =====================================================================================================================
 * Codec sequence (f3dev\mic.ps1 in C). Windows: 0 TX macro, 1 TX SoundWire master, 2 VA macro, 3 LPI pins, 4 slew, 5 gpio32.
 * ===================================================================================================================== */
enum { W_TX = 0, W_SWR = 1, W_VA = 2, W_LPI = 3, W_SLEW = 4, W_GPIO = 5 };
#define WCD 1                      /* WCD938x TX slave = SoundWire device 1 */
typedef struct { CDC_CTX *c; NTSTATUS st; ULONG wrDepth, wid, rid; PCSTR where; } SEQ;
static BOOLEAN g_busUp, g_lpiSaved, g_gpioSaved;
static ULONG g_lpi0[4], g_g0[2];

static void Ms(ULONG ms) { LARGE_INTEGER t; t.QuadPart = -(LONGLONG)ms * 10000; KeDelayExecutionThread(KernelMode, FALSE, &t); }
static ULONG Rd(SEQ *s, ULONG w, ULONG o)
{
    volatile UCHAR *b;
    if (!NT_SUCCESS(s->st)) return 0;
    b = Win(s->c, w, &s->st);
    return b ? READ_REGISTER_ULONG((volatile ULONG *)(b + o)) : 0;
}
static void Wr(SEQ *s, ULONG w, ULONG o, ULONG v)
{
    volatile UCHAR *b;
    if (!NT_SUCCESS(s->st)) return;
    b = Win(s->c, w, &s->st);
    if (b) WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v);
}
static void Upd(SEQ *s, ULONG w, ULONG o, ULONG mask, ULONG val) { ULONG x = Rd(s, w, o); Wr(s, w, o, (x & ~mask) | (val & mask)); }
#define STEP(s, name) ((s)->where = (name))

/* SoundWire command FIFO (qcom.c v1.5.1): WR_CMD 0x300, RD_CMD 0x304, FIFO status 0x30C, RD_FIFO 0x318 */
static void WaitWrFifo(SEQ *s)
{
    int i;
    for (i = 0; i < 50 && NT_SUCCESS(s->st); i++) { if (((Rd(s, W_SWR, 0x30C) >> 8) & 0x1F) < s->wrDepth) return; Ms(1); }
    if (NT_SUCCESS(s->st)) s->st = STATUS_IO_TIMEOUT;
}
static void SwWr(SEQ *s, ULONG dev, ULONG reg, ULONG val)
{
    s->wid = s->wid < 14 ? s->wid + 1 : 0;
    WaitWrFifo(s);
    Wr(s, W_SWR, 0x300, ((val & 0xFF) << 24) | (dev << 20) | (s->wid << 16) | reg);
}
static LONG SwRd(SEQ *s, ULONG dev, ULONG reg)
{
    ULONG cmd, d;
    int tr, t;
    s->rid = s->rid < 14 ? s->rid + 1 : 0;
    WaitWrFifo(s);
    cmd = (1u << 24) | (dev << 20) | (s->rid << 16) | reg;
    for (tr = 0; tr < 3 && NT_SUCCESS(s->st); tr++) {
        Wr(s, W_SWR, 0x304, cmd);
        for (t = 0; t < 20; t++) { if ((Rd(s, W_SWR, 0x30C) >> 16) & 0x1F) break; Ms(1); }
        d = Rd(s, W_SWR, 0x318);
        if (((d >> 8) & 0xF) == s->rid) return (LONG)(d & 0xFF);
        Wr(s, W_SWR, 0x308, 1);                                    /* flush, retry */
    }
    if (NT_SUCCESS(s->st)) s->st = STATUS_IO_DEVICE_ERROR;
    return -1;
}
static BOOLEAN SwBcast(SEQ *s, ULONG reg, ULONG val)
{
    int i;
    Wr(s, W_SWR, 0x208, 0x400);                                     /* clear SPECIAL_CMD_ID_FINISHED */
    WaitWrFifo(s);
    Wr(s, W_SWR, 0x300, ((val & 0xFF) << 24) | (0xFu << 20) | (0xFu << 16) | reg);
    for (i = 0; i < 20 && NT_SUCCESS(s->st); i++) { if (Rd(s, W_SWR, 0x200) & 0x400) { Wr(s, W_SWR, 0x208, 0x400); return TRUE; } Ms(1); }
    return FALSE;
}
static void Wcd(SEQ *s, ULONG reg, ULONG val) { SwWr(s, WCD, reg, val); }
static void WcdUpd(SEQ *s, ULONG reg, ULONG mask, ULONG val) { LONG x = SwRd(s, WCD, reg); if (x >= 0) Wcd(s, reg, ((ULONG)x & ~mask) | (val & mask)); }

static void CodecDown(CDC_CTX *c);

/* Power the handset/array mic path for nch TX decimators (DEC0 <- ADC0 = AMIC1, DEC1 <- ADC3 = AMIC5, DEC2/3 repeat). */
static NTSTATUS CodecUp(CDC_CTX *c, ULONG nch)
{
    static const ULONG clks[] = { 0x30C, 0x30D, 0x30B, 0x310 };
    static const ULONG srcs[] = { 1, 4, 1, 4 };
    SEQ s = { c, STATUS_SUCCESS, 8, 0, 0, "start" };
    F3CDC_VOTE_OUT vo;
    ULONG i, n, bank, nb, o, x;
    LONG r;
    LARGE_INTEGER t0, t1;

    KeQuerySystemTimePrecise(&t0);
    if (nch < 1) nch = 1;
    if (nch > 4) nch = 4;
    STEP(&s, "clocks");
    for (i = 0; i < ARRAYSIZE(clks); i++)
        if ((r = ClkSet(c, clks[i], 19200000, 1, 0)) != 0) { LogF("clock %x: adcm %d", clks[i], r); s.st = STATUS_UNSUCCESSFUL; goto fail; }
    STEP(&s, "votes");
    for (i = VOTE_MACRO; i <= VOTE_DCODEC; i++)
        if ((r = Vote(c, i, &vo)) != 0) { LogF("vote %u: %d", i, r); s.st = STATUS_UNSUCCESSFUL; goto fail; }
    Ms(5);
    g_busUp = TRUE;
    STEP(&s, "fsgen/mclk");
    Upd(&s, W_VA, 0, 1, 1); Upd(&s, W_VA, 4, 3, 3); Upd(&s, W_VA, 4, 3, 1); Upd(&s, W_VA, 0x80, 2, 2);     /* VA fsgen */
    Upd(&s, W_TX, 0x90, 1, 1); Upd(&s, W_TX, 0, 1, 1); Upd(&s, W_TX, 4, 1, 1);                           /* TX mclk */
    Upd(&s, W_TX, 8, 2, 2); Upd(&s, W_TX, 8, 1, 1); Upd(&s, W_TX, 8, 2, 0);                               /* SWR reset/clk */
    Ms(2);
    STEP(&s, "lpi pins");
    if (!g_lpiSaved) {
        g_lpi0[0] = Rd(&s, W_LPI, 0); g_lpi0[1] = Rd(&s, W_LPI, 0x1000); g_lpi0[2] = Rd(&s, W_LPI, 0x2000); g_lpi0[3] = Rd(&s, W_SLEW, 0);
        if (NT_SUCCESS(s.st)) g_lpiSaved = TRUE;
    }
    Upd(&s, W_LPI, 0, 0x3FF, 0x004); Upd(&s, W_LPI, 0x1000, 0x3FF, 0x006); Upd(&s, W_LPI, 0x2000, 0x3FF, 0x006); Upd(&s, W_SLEW, 0, 0x3F, 0x15);
    STEP(&s, "wcd reset");
    if (!g_gpioSaved) { g_g0[0] = Rd(&s, W_GPIO, 0); g_g0[1] = Rd(&s, W_GPIO, 4); if (NT_SUCCESS(s.st)) g_gpioSaved = TRUE; }
    Wr(&s, W_GPIO, 4, 0); Wr(&s, W_GPIO, 0, 0x200); Ms(1); Wr(&s, W_GPIO, 4, 2); Ms(5);
    STEP(&s, "swrm init");
    s.wrDepth = (Rd(&s, W_SWR, 0x100) >> 10) & 0x1F;
    if (!s.wrDepth) s.wrDepth = 8;
    Wr(&s, W_SWR, 0x210, 0); Wr(&s, W_SWR, 0x101C, 0x0F); Wr(&s, W_SWR, 0x500, 1); Wr(&s, W_SWR, 0x204, 0x1FFFF);
    Upd(&s, W_SWR, 0x1048, 0x1Fu << 17, 0x1Fu << 17); Wr(&s, W_SWR, 0x1044, 2); Wr(&s, W_SWR, 0x314, 0x80000007);
    Wr(&s, W_SWR, 4, 1); Wr(&s, W_SWR, 4, 2); Wr(&s, W_SWR, 0x208, 0xFFFFFFFF); Wr(&s, W_SWR, 4, 3);
    for (i = 0; i < 100 && !(Rd(&s, W_SWR, 0x14) & 1); i++) Ms(1);
    STEP(&s, "enumeration");
    for (i = 0; i < 50; i++) { Ms(10); if (Rd(&s, W_SWR, 0x1090) & 0xC) break; }
    x = Rd(&s, W_SWR, 0x1090);
    if (!NT_SUCCESS(s.st)) goto fail;
    if (((x >> 2) & 3) != 1) { LogF("WCD TX slave not attached: slave status %08x", x); s.st = STATUS_NO_SUCH_DEVICE; goto fail; }

    STEP(&s, "io_init");                                                          /* wcd938x_io_init */
    WcdUpd(&s, 0x3103, 0x0E, 0x0E); WcdUpd(&s, 0x3103, 0x80, 0x80); Ms(1);
    WcdUpd(&s, 0x3103, 0x40, 0x40); Ms(1);
    WcdUpd(&s, 0x312A, 0x10, 0x00);
    WcdUpd(&s, 0x3029, 0xF0, 0x80);
    WcdUpd(&s, 0x3001, 0x80, 0x80); WcdUpd(&s, 0x3001, 0x40, 0x40); Ms(10);
    WcdUpd(&s, 0x3001, 0x40, 0x00);
    WcdUpd(&s, 0x3132, 0xF0, 0x00); WcdUpd(&s, 0x3140, 0x1F, 0x15); WcdUpd(&s, 0x3141, 0x1F, 0x15);
    WcdUpd(&s, 0x30DD, 0xC0, 0x80);
    WcdUpd(&s, 0x345B, 0x02, 0x02);
    Wcd(&s, 0x31E1, 0x14); WcdUpd(&s, 0x31DF, 0x1F, 0x08);
    Wcd(&s, 0x34D0, 0x55); Wcd(&s, 0x34D1, 0x44); Wcd(&s, 0x34D2, 0x11); Wcd(&s, 0x34D3, 0x00); Wcd(&s, 0x34D4, 0x00);
    WcdUpd(&s, 0x306B, 0xE0, 0xE0); WcdUpd(&s, 0x306E, 0xE0, 0xE0); WcdUpd(&s, 0x3071, 0xE0, 0xE0); WcdUpd(&s, 0x3074, 0xE0, 0xE0);
    WcdUpd(&s, 0x308F, 0x01, 0x00); WcdUpd(&s, 0x30E2, 0xC0, 0xC0);
    Wcd(&s, 0x3474, 0); Wcd(&s, 0x3475, 0); Wcd(&s, 0x3476, 0);
    WcdUpd(&s, 0x3022, 0x3F, 35); WcdUpd(&s, 0x3023, 0x3F, 35); WcdUpd(&s, 0x3025, 0x3F, 35); WcdUpd(&s, 0x3026, 0x3F, 35);   /* 2750 mV */
    if (!NT_SUCCESS(s.st)) goto fail;

    STEP(&s, "micbias/adc");                                                      /* mic bias 1/3/4, ADC1 + ADC4 (DAPM order) */
    WcdUpd(&s, 0x3409, 0xF0, 0xF0); WcdUpd(&s, 0x3408, 0x10, 0x10); WcdUpd(&s, 0x3417, 0x01, 0x01);
    WcdUpd(&s, 0x3022, 0xC0, 0x40); WcdUpd(&s, 0x3025, 0xC0, 0x40); WcdUpd(&s, 0x3026, 0xC0, 0x40);
    Ms(1);
    WcdUpd(&s, 0x3127, 0x20, 0x00);                                               /* ADC4 MUX = INP5 (AMIC5) */
    WcdUpd(&s, 0x3408, 0x08, 0x08); WcdUpd(&s, 0x3408, 0x10, 0x10);
    WcdUpd(&s, 0x3457, 0x02, 0x02); WcdUpd(&s, 0x3457, 0x01, 0x00);
    WcdUpd(&s, 0x300F, 0x40, 0x40); WcdUpd(&s, 0x3410, 0x0F, 0x03); WcdUpd(&s, 0x3409, 0x10, 0x10); WcdUpd(&s, 0x300F, 0x40, 0x00);
    WcdUpd(&s, 0x3411, 0xF0, 0x30);
    WcdUpd(&s, 0x3011, 0x20, 0x20); WcdUpd(&s, 0x3409, 0x80, 0x80); WcdUpd(&s, 0x3011, 0x20, 0x00);
    WcdUpd(&s, 0x3405, 0xFF, 0x00);                                               /* SWR TX clock rate 9.6 MHz, both banks */
    if (!NT_SUCCESS(s.st)) goto fail;

    STEP(&s, "data ports");                                                       /* SoundWire data ports in the next bank */
    bank = Rd(&s, W_SWR, 0x104C) & 1; nb = 1 - bank;
    Upd(&s, W_SWR, 0x101C + 0x40 * nb, 0xFF, 0x0F);
    {   static const ULONG mp[2][5] = { { 2, 1, 1, 0, 0x1 }, { 3, 1, 0, 1, 0x2 } };   /* master port, si, off1, lane, ch */
        static const ULONG sp[2][4] = { { 1, 1, 1, 0 }, { 2, 1, 0, 1 } };             /* slave port, si, off1, lane */
        for (i = 0; i < 2; i++) {
            n = mp[i][0]; o = 0x100 * (n - 1) + 0x40 * nb;
            Wr(&s, W_SWR, 0x112C + 0x100 * (n - 1), 0);
            Wr(&s, W_SWR, 0x1124 + o, (mp[i][2] << 8) | mp[i][1]);
            Wr(&s, W_SWR, 0x1128 + o, mp[i][3]);
            Wr(&s, W_SWR, 0x1134 + o, 0xF0);
        }
        o = 0x10 * nb;
        for (i = 0; i < 2; i++) {
            n = sp[i][0];
            WcdUpd(&s, 0x100 * n + 0x02, 0x0F, 0x00);
            SwWr(&s, WCD, 0x100 * n + 0x03, 0);
            SwWr(&s, WCD, 0x100 * n + 0x22 + o, sp[i][1]);
            SwWr(&s, WCD, 0x100 * n + 0x24 + o, sp[i][2]);
            SwWr(&s, WCD, 0x100 * n + 0x28 + o, sp[i][3]);
        }
        SwWr(&s, WCD, 0x100 * 1 + 0x20 + o, 0x1);
        SwWr(&s, WCD, 0x100 * 2 + 0x20 + o, 0x2);
        Upd(&s, W_SWR, 0x1124 + 0x100 * 1 + 0x40 * nb, 0xFFu << 24, 0x1u << 24);
        Upd(&s, W_SWR, 0x1124 + 0x100 * 2 + 0x40 * nb, 0xFFu << 24, 0x2u << 24);
        SwWr(&s, WCD, 0xE0 + 0x10 * nb, 0x01);                                  /* SCP_HOST_CLK_DIV2_CTL_BANK */
    }
    Wr(&s, W_SWR, 0x208, 0xFFFFFFFF);
    if (!SwBcast(&s, 0x60 + 0x10 * nb, 0x0F)) { LogF("bank switch broadcast not finished"); if (NT_SUCCESS(s.st)) s.st = STATUS_IO_TIMEOUT; }
    Ms(5);
    x = Rd(&s, W_SWR, 0x104C);
    if (!NT_SUCCESS(s.st)) goto fail;
    if ((x & 1) != nb) LogF("bank switch: mcp status %08x (expected bank %u)", x, nb);

    STEP(&s, "decimators");                                                       /* TX macro decimators */
    Upd(&s, W_TX, 0x42C, 0x3F, 0x0A); Wr(&s, W_TX, 0xD0, 0); Wr(&s, W_TX, 0xD4, 0);
    for (n = 0; n < nch; n++) {
        Wr(&s, W_TX, 0x104 + 8 * n, 1);                                           /* DECn MUX = SWR_MIC */
        Wr(&s, W_TX, 0x100 + 8 * n, srcs[n]);                                     /* SMICn MUX = ADCx */
        Upd(&s, W_TX, 0x404 + 0x80 * n, 0x80, 0x00);
        Upd(&s, W_TX, 0x404 + 0x80 * n, 0x06, 0x00);
        Upd(&s, W_TX, 0x400 + 0x80 * n, 0x10, 0x10);                              /* mute */
        Upd(&s, W_TX, 0x400 + 0x80 * n, 0x0F, 0x04);                              /* 48 kHz */
    }
    for (n = 0; n < nch; n++) {
        Upd(&s, W_TX, 0x400 + 0x80 * n, 0x20, 0x20);                              /* clock */
        Upd(&s, W_TX, 0x404 + 0x80 * n, 0x60, 0x40);                              /* HPF 150 Hz */
        Upd(&s, W_TX, 0x418 + 0x80 * n, 0x03, 0x02); Upd(&s, W_TX, 0x418 + 0x80 * n, 0x03, 0x01);
    }
    Ms(6);
    for (n = 0; n < nch; n++) Wr(&s, W_TX, 0x40C + 0x80 * n, (ULONG)(UCHAR)(CHAR)g_gain_db);   /* digital gain (dB, s8) */
    Ms(100);                                                                      /* AMIC settle, then unmute */
    for (n = 0; n < nch; n++) Upd(&s, W_TX, 0x400 + 0x80 * n, 0x10, 0x00);
    if (!NT_SUCCESS(s.st)) goto fail;
    KeQuerySystemTimePrecise(&t1);
    LogF("codec up: %u decimators, gain %d dB, bank %u, %u ms", nch, g_gain_db, nb, (ULONG)((t1.QuadPart - t0.QuadPart) / 10000));
    return STATUS_SUCCESS;
fail:
    LogF("codec up FAILED at %s: %08x", s.where, s.st);
    CodecDown(c);
    return s.st;
}

/* Power down in Linux order while the clocks and votes are still held, then release them. */
static void CodecDown(CDC_CTX *c)
{
    SEQ s = { c, STATUS_SUCCESS, 8, 0, 0, "down" };
    ULONG n;
    if (g_busUp && GateOpen(c)) {
        for (n = 0; n < 4; n++) Upd(&s, W_TX, 0x400 + 0x80 * n, 0x30, 0x10);     /* decimators: mute, clock off */
        Wr(&s, W_SWR, 0x204, 0); Wr(&s, W_SWR, 0x208, 0xFFFFFFFF);                /* SoundWire interrupts masked + cleared */
        Upd(&s, W_TX, 8, 1, 0);                                                   /* swclk gate */
        Upd(&s, W_TX, 4, 1, 0); Upd(&s, W_TX, 0, 1, 0);                           /* TX mclk */
        Upd(&s, W_VA, 0x80, 2, 0); Upd(&s, W_VA, 4, 1, 0); Upd(&s, W_VA, 0, 1, 0); /* VA fsgen / mclk */
        if (g_lpiSaved) { Wr(&s, W_LPI, 0, g_lpi0[0]); Wr(&s, W_LPI, 0x1000, g_lpi0[1]); Wr(&s, W_LPI, 0x2000, g_lpi0[2]); Wr(&s, W_SLEW, 0, g_lpi0[3]); }
        if (!NT_SUCCESS(s.st)) LogF("codec down: register teardown %08x", s.st);
    }
    g_busUp = FALSE;
    if (g_gpioSaved) {                                                            /* WCD back into reset */
        s.st = STATUS_SUCCESS;
        Wr(&s, W_GPIO, 4, 0); Wr(&s, W_GPIO, 0, g_g0[0]); Wr(&s, W_GPIO, 4, g_g0[1]);
    }
    ReleaseAll(c);
    LogF("codec down");
}

/* Running AFE ports (any ACDB device, playback and capture), keyed by the record's first ACDB device id. While one runs
   the system timer resolution is held at 1 ms: qcaudminiport's stream pump depends on it, but it only requests it for
   streams in its timer mode ([stream+0x58] != 0, SetState RUN at 0x9eae8), not on our path. At the default 15.6 ms
   render logged ~12 "BASE Output Unexpected Buffer Completed" glitches/s (audible crackle) and shared capture lost
   ~35% of its packets; with 1 ms both are clean (2026-12-14). Ports are started/stopped with the streams (2045/2049). */
#define MAX_RUN 16
static ULONG g_runDev[MAX_RUN], g_nrun;
static BOOLEAN g_runTres;

/* ADCM command wrapper: installed into the interface a client gets from ADCM (see QiDone). */
static int CmdWrap(ULONG client, ULONG code, PVOID buf, ULONG size)
{
    ADCM_CMD_FN2 f = g_orig;
    ULONG port = 0, nch = 0, cnt, i, dev, dev0 = 0;
    BOOLEAN rec = FALSE, found;
    CDC_CTX *c;
    NTSTATUS st;
    int r;

    /* Port record (ADCM 2041 handler 0x7f778): u32 count (<= 2), then count 0x44-byte entries, each starting with
       the ACDB device id; ADCM looks the AFE port up in the ACDB. The mic devices of acdb_mic_r3 (TX on codec DMA port
       0xB037): 4 and 11 = handset / internal mic (1 ch), 63 = mic array (channel mode 5 + stereo = 4 ch). */
    if ((code == ADCM_PORT_CFG || code == ADCM_PORT_START || code == ADCM_PORT_STOP) && buf && size >= PORTREC_SIZE) {
        cnt = *(ULONG *)buf;
        for (i = 0; i < cnt && i < 2; i++) {
            dev = *(ULONG *)((UCHAR *)buf + 4 + 0x44 * i);
            if (i == 0) { dev0 = dev; rec = TRUE; }
            if (dev == 4 || dev == 11 || dev == 63) { port = dev; nch = dev == 63 ? 4 : 1; }
        }
    }
    if (!rec || (code == ADCM_PORT_CFG && !nch) || !g_dev || KeGetCurrentIrql() != PASSIVE_LEVEL) return f(client, code, buf, size);
    c = GetCtx(g_dev);
    if (code == ADCM_PORT_CFG) {
        r = f(client, code, buf, size);
        g_nch = nch;
        LogF("acdb dev %u config: %u ch; adcm %d", port, nch, r);
        return r;
    }
    if (code == ADCM_PORT_START) {
        WdfWaitLockAcquire(c->lock, NULL);
        for (found = FALSE, i = 0; i < g_nrun; i++) if (g_runDev[i] == dev0) found = TRUE;
        if (!found && g_nrun < MAX_RUN) g_runDev[g_nrun++] = dev0;
        if (g_nrun && !g_runTres) { (void)ExSetTimerResolution(CAP_TIMER_HNS, TRUE); g_runTres = TRUE; }
        if (nch && !found && g_cap++ == 0) { st = CodecUp(c, g_nch); (void)st; }
        WdfWaitLockRelease(c->lock);
        r = f(client, code, buf, size);
        LogF("acdb dev %u start: adcm %d (ports running %u, captures %d)", dev0, r, g_nrun, g_cap);
        return r;
    }
    r = f(client, code, buf, size);                                               /* stop: AFE first, then the codec */
    WdfWaitLockAcquire(c->lock, NULL);
    for (found = FALSE, i = 0; i < g_nrun; i++)
        if (g_runDev[i] == dev0) { g_runDev[i] = g_runDev[--g_nrun]; found = TRUE; break; }
    if (nch && found && g_cap > 0 && --g_cap == 0) CodecDown(c);
    if (!g_nrun && g_runTres) { (void)ExSetTimerResolution(CAP_TIMER_HNS, FALSE); g_runTres = FALSE; }
    WdfWaitLockRelease(c->lock);
    LogF("acdb dev %u stop: adcm %d (was running %u, ports running %u, captures %d)", dev0, r, found, g_nrun, g_cap);
    return r;
}
/* ---- upper filter on ADCM: wrap the command function of every {5f51a34c} interface handed out ---- */
NTSTATUS QiDone(PDEVICE_OBJECT d, PIRP irp, PVOID ctx)
{
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(irp);
    UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(ctx);
    if (irp->PendingReturned) IoMarkIrpPending(irp);
    if (NT_SUCCESS(irp->IoStatus.Status) && sl->Parameters.QueryInterface.Size >= sizeof(ADCM_IFACE) && sl->Parameters.QueryInterface.Interface) {
        ADCM_IFACE *i = (ADCM_IFACE *)sl->Parameters.QueryInterface.Interface;
        PVOID fn = i->fn[4];
        if (fn && fn != (PVOID)CmdWrap) {
            if (!g_orig) g_orig = (ADCM_CMD_FN2)fn;
            if (fn == (PVOID)g_orig) { i->fn[4] = (PVOID)CmdWrap; LogF("ADCM interface wrapped (cmd %p)", fn); }
            else LogF("ADCM interface with another cmd %p (kept)", fn);
        }
    }
    return STATUS_CONTINUE_COMPLETION;
}

NTSTATUS PreQueryInterface(WDFDEVICE dev, PIRP irp)
{
    PIO_STACK_LOCATION sl = IoGetCurrentIrpStackLocation(irp);
    if (sl->MinorFunction == IRP_MN_QUERY_INTERFACE && sl->Parameters.QueryInterface.InterfaceType &&
        IsEqualGUID(sl->Parameters.QueryInterface.InterfaceType, &GUID_ADCM_IFACE)) {
        /* Forward it ourselves (plain WDM) to the device below. r2 used IoSetNextIrpStackLocation + WdfDevice-
           WdmDispatchPreprocessedIrp: this query came back with an all-zero interface (the size-0x38 ADCM interface on the
           skip path was fine), qcauddev called the NULL command function -> 0x7E PC 0 at boot (dump 2026-12-14 21:56). */
        IoCopyCurrentIrpStackLocationToNext(irp);
        IoSetCompletionRoutine(irp, QiDone, NULL, TRUE, FALSE, FALSE);
        return IoCallDriver(WdfDeviceWdmGetAttachedDevice(dev), irp);
    }
    IoSkipCurrentIrpStackLocation(irp);
    return IoCallDriver(WdfDeviceWdmGetAttachedDevice(dev), irp);
}

NTSTATUS EvtDeviceAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    UCHAR minor = IRP_MN_QUERY_INTERFACE;
    WDFDEVICE dev;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(drv);
    WdfFdoInitSetFilter(init);
    st = WdfDeviceInitAssignWdmIrpPreprocessCallback(init, PreQueryInterface, IRP_MJ_PNP, &minor, 1);
    if (!NT_SUCCESS(st)) return st;
    st = WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &dev);
    LogF("filter on ADCM: %08x", st);
    return st;
}

VOID EvtIoctl(WDFQUEUE q, WDFREQUEST req, size_t outLen, size_t inLen, ULONG code)
{
    CDC_CTX *c = GetCtx(WdfIoQueueGetDevice(q));
    NTSTATUS st = STATUS_SUCCESS;
    PVOID in = NULL, out = NULL;
    ULONG_PTR info = 0;
    LONG r;

    if (inLen) { st = WdfRequestRetrieveInputBuffer(req, inLen, &in, NULL); if (!NT_SUCCESS(st)) goto done; }
    if (outLen) { st = WdfRequestRetrieveOutputBuffer(req, outLen, &out, NULL); if (!NT_SUCCESS(st)) goto done; }
    if (code == IOCTL_F3CDC_LOG) {   /* no lock: the log has its own */
        KIRQL irql; ULONG n, i, start;
        KeAcquireSpinLock(&g_loglock, &irql);
        n = g_logpos < sizeof(g_log) ? g_logpos : sizeof(g_log);
        if (n > outLen) n = (ULONG)outLen;
        start = g_logpos - n;
        for (i = 0; i < n; i++) ((CHAR *)out)[i] = g_log[(start + i) % sizeof(g_log)];
        KeReleaseSpinLock(&g_loglock, irql);
        info = n;
        goto done;
    }
    WdfWaitLockAcquire(c->lock, NULL);
    if (g_cap > 0 && code != IOCTL_F3CDC_READ && code != IOCTL_F3CDC_STATUS && code != IOCTL_F3CDC_GAIN) {
        st = STATUS_DEVICE_BUSY;   /* a Windows capture owns the codec */
        WdfWaitLockRelease(c->lock);
        goto done;
    }
    if ((code == IOCTL_F3CDC_CLK || code == IOCTL_F3CDC_VOTE || code == IOCTL_F3CDC_DEVOTE || code == IOCTL_F3CDC_AFE) && !c->have_iface && !g_orig)
        c->open_status = AdcmOpen(c);
    switch (code) {
    case IOCTL_F3CDC_CLK: {
        F3CDC_CLK *k = (F3CDC_CLK *)in;
        if (inLen < sizeof(*k) || outLen < sizeof(LONG)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        r = ClkSet(c, k->clk_id, k->freq_hz, (USHORT)k->attri, (USHORT)k->root);
        *(LONG *)out = r; info = sizeof(LONG);
        break; }
    case IOCTL_F3CDC_VOTE:
        if (inLen < sizeof(ULONG) || outLen < sizeof(F3CDC_VOTE_OUT)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        {   /* METHOD_BUFFERED: in and out are the same buffer - read the block before clearing the output */
            ULONG block = *(ULONG *)in;
            RtlZeroMemory(out, sizeof(F3CDC_VOTE_OUT));
            (void)Vote(c, block, (F3CDC_VOTE_OUT *)out); info = sizeof(F3CDC_VOTE_OUT);
        }
        break;
    case IOCTL_F3CDC_DEVOTE:
        if (inLen < sizeof(ULONG) || outLen < sizeof(LONG)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        *(LONG *)out = Devote(c, *(ULONG *)in); info = sizeof(LONG);
        break;
    case IOCTL_F3CDC_STATUS: {
        F3CDC_STATUS *s = (F3CDC_STATUS *)out;
        ULONG i;
        if (outLen < sizeof(*s)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        RtlZeroMemory(s, sizeof(*s));
        s->adcm_open_status = c->have_iface ? 0 : (c->open_status ? c->open_status : -1);
        for (i = 0; i < NBLOCK; i++) { s->vote_held[i] = c->vote_held[i]; s->vote_handle[i] = c->vote_handle[i]; }
        for (i = 0; i < NCLK; i++) { s->clk_id[i] = c->clk_id[i]; s->clk_freq[i] = c->clk_freq[i]; }
        for (i = 0; i < NWIN; i++) if (c->map[i]) s->mapped_mask |= 1u << i;
        s->gate_open = GateOpen(c);
        info = sizeof(*s);
        break; }
    case IOCTL_F3CDC_READ: {
        ULONG *a = (ULONG *)in, i, n;
        volatile UCHAR *b;
        if (inLen < 12) { st = STATUS_BUFFER_TOO_SMALL; break; }
        n = a[2];
        if (a[0] >= NWIN || (a[1] & 3) || n == 0 || a[1] >= g_win[a[0]].size || n > (g_win[a[0]].size - a[1]) / 4 ||
            outLen < n * 4ull) { st = STATUS_INVALID_PARAMETER; break; }
        b = Win(c, a[0], &st);
        if (!b) break;
        {   /* METHOD_BUFFERED: out overlays in - take the offset before the first store (writing results over a[1]
               turned the 3rd read of a clocked macro into map + offset + value: misaligned access, 0x3B x4 2026-12-14) */
            volatile ULONG *p = (volatile ULONG *)(b + a[1]);
            for (i = 0; i < n; i++) ((ULONG *)out)[i] = READ_REGISTER_ULONG(p + i);
        }
        info = n * 4;
        break; }
    case IOCTL_F3CDC_WRITE: {
        ULONG *a = (ULONG *)in;
        volatile UCHAR *b;
        if (inLen < 12) { st = STATUS_BUFFER_TOO_SMALL; break; }
        if (a[0] >= NWIN || (a[1] & 3) || a[1] >= g_win[a[0]].size) { st = STATUS_INVALID_PARAMETER; break; }
        b = Win(c, a[0], &st);
        if (!b) break;
        WRITE_REGISTER_ULONG((volatile ULONG *)(b + a[1]), a[2]);
        break; }
    case IOCTL_F3CDC_AFE: {
        ULONG *a = (ULONG *)in, *o = (ULONG *)out;
        if (inLen < 8 || outLen < 16) { st = STATUS_BUFFER_TOO_SMALL; break; }
        o[0] = (ULONG)AfeRaw(c, (BOOLEAN)(a[0] & 1), a[1], a + 2, (ULONG)inLen - 8, o + 1);
        info = 16;
        break; }
    case IOCTL_F3CDC_TIMERRES: {
        ULONG want;
        if (inLen < 4 || outLen < 4) { st = STATUS_BUFFER_TOO_SMALL; break; }
        want = *(ULONG *)in;
        if (g_tres) { (void)ExSetTimerResolution(g_tres, FALSE); g_tres = 0; }
        if (want) { g_tres = want; *(ULONG *)out = ExSetTimerResolution(want, TRUE); }
        else *(ULONG *)out = 0;
        info = 4;
        break; }
    case IOCTL_F3CDC_GAIN: {
        LONG g; ULONG n;
        if (inLen < 4 || outLen < 4) { st = STATUS_BUFFER_TOO_SMALL; break; }
        g = *(LONG *)in;
        if (g < -84 || g > 40) { st = STATUS_INVALID_PARAMETER; break; }
        *(LONG *)out = g_gain_db; info = 4;
        g_gain_db = g;
        if (g_cap > 0 && g_busUp) {
            SEQ s = { c, STATUS_SUCCESS, 8, 0, 0, "gain" };
            for (n = 0; n < g_nch && n < 4; n++) Wr(&s, W_TX, 0x40C + 0x80 * n, (ULONG)(UCHAR)(CHAR)g);
            LogF("gain %d dB applied: %08x", g, s.st);
        }
        break; }
    default:
        st = STATUS_INVALID_DEVICE_REQUEST;
    }
    WdfWaitLockRelease(c->lock);
done:
    WdfRequestCompleteWithInformation(req, st, info);
}

VOID EvtClose(WDFFILEOBJECT fo)
{
    CDC_CTX *c = GetCtx(WdfFileObjectGetDevice(fo));
    ULONG i;
    WdfWaitLockAcquire(c->lock, NULL);
    if (g_cap == 0) ReleaseAll(c);
    if (g_tres) { (void)ExSetTimerResolution(g_tres, FALSE); g_tres = 0; }
    if (g_cap == 0) for (i = 0; i < NWIN; i++) if (c->map[i]) { MmUnmapIoSpace((PVOID)c->map[i], g_win[i].size); c->map[i] = NULL; }
    WdfWaitLockRelease(c->lock);
}

VOID EvtUnload(WDFDRIVER d)
{
    UNREFERENCED_PARAMETER(d);
    if (g_dev) {
        CDC_CTX *c = GetCtx(g_dev);
        ULONG i;
        ReleaseAll(c);
        for (i = 0; i < NWIN; i++) if (c->map[i]) { MmUnmapIoSpace((PVOID)c->map[i], g_win[i].size); c->map[i] = NULL; }
        AdcmClose(c);
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    WDFDRIVER wdrv;
    PWDFDEVICE_INIT init;
    WDF_OBJECT_ATTRIBUTES da;
    WDF_IO_QUEUE_CONFIG qc;
    WDF_FILEOBJECT_CONFIG fc;
    DECLARE_CONST_UNICODE_STRING(dn, L"\\Device\\F3Cdc");
    DECLARE_CONST_UNICODE_STRING(ln, L"\\DosDevices\\F3Cdc");
    NTSTATUS st;
    CDC_CTX *c;

    KeInitializeSpinLock(&g_loglock);
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDeviceAdd);          /* PnP: upper filter of the ADCM device (r2) */
    cfg.EvtDriverUnload = EvtUnload;
    st = WdfDriverCreate(drv, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, &wdrv);
    if (!NT_SUCCESS(st)) return st;
    init = WdfControlDeviceInitAllocate(wdrv, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
    if (!init) return STATUS_INSUFFICIENT_RESOURCES;
    WdfDeviceInitSetExclusive(init, TRUE);
    st = WdfDeviceInitAssignName(init, &dn);
    if (!NT_SUCCESS(st)) { WdfDeviceInitFree(init); return st; }
    WDF_FILEOBJECT_CONFIG_INIT(&fc, WDF_NO_EVENT_CALLBACK, EvtClose, WDF_NO_EVENT_CALLBACK);
    WdfDeviceInitSetFileObjectConfig(init, &fc, WDF_NO_OBJECT_ATTRIBUTES);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&da, CDC_CTX);
    da.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfDeviceCreate(&init, &da, &g_dev);
    if (!NT_SUCCESS(st)) { if (init) WdfDeviceInitFree(init); return st; }
    c = GetCtx(g_dev);
    RtlZeroMemory(c, sizeof(*c));
    st = WdfWaitLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &c->lock);
    if (!NT_SUCCESS(st)) return st;
    st = WdfDeviceCreateSymbolicLink(g_dev, &ln);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchSequential);
    qc.EvtIoDeviceControl = EvtIoctl;
    st = WdfIoQueueCreate(g_dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, NULL);
    if (!NT_SUCCESS(st)) return st;
    WdfControlFinishInitializing(g_dev);
    return STATUS_SUCCESS;
}
