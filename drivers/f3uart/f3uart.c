/*
 * f3uart.c - Poco F3 (alioth) QUP0 SE6 GENI UART (\_SB.UAR7, ACPI\QCOM2516 UID 7) as a SerCx2 PIO controller.
 *
 * SE6 is the 4-wire Bluetooth UART to the QCA6390 (DT qcom,qup_uart@998000, pins gpio16 CTS / gpio17 RTS /
 * gpio18 TX / gpio19 RX, function qup6, north TLMM tile). The v4.2 DSDT has no PEP clock/pin data for any QUP SE,
 * so - like ft3658spi and cs35l41amp - this driver programs gcc_qupv3_wrap0_s6_clk_src itself (the RCG is not in
 * DFS mode), votes the s6 branch only while in D0, muxes the pins in D0 and parks them (GPIO, DT "default" pulls)
 * in D3. It never touches SE6 registers unless the s6 branch reports clock-on (an unclocked SE access = SError).
 * GENI UART programming follows Linux qcom_geni_serial.c (FIFO mode, 4 chars per FIFO word, LSB first).
 * Other QCOM2516 instances (UARD = QUP1 SE4 debug UART) are refused with STATUS_NOT_SUPPORTED.
 * Log: C:\f3dev\logs\f3uart.log (passive level only) + DbgPrint.
 */
#include <ntddk.h>
#include <wdf.h>
#include <ntddser.h>
#include <ntstrsafe.h>
#include <reshub.h>
#include <sercx\2.0\sercx.h>

/* ---------------- logging ---------------- */
static volatile LONG g_logLines;
static VOID UaLog(_In_z_ _Printf_format_string_ PCSTR fmt, ...)
{
    CHAR line[320]; size_t n = 0; va_list ap; LARGE_INTEGER now; TIME_FIELDS tf;
    KeQuerySystemTime(&now); ExSystemTimeToLocalTime(&now, &now); RtlTimeToTimeFields(&now, &tf);
    (VOID)RtlStringCbPrintfA(line, sizeof(line), "%02u:%02u:%02u.%03u ", tf.Hour, tf.Minute, tf.Second, tf.Milliseconds);
    (VOID)RtlStringCbLengthA(line, sizeof(line), &n);
    va_start(ap, fmt);
    (VOID)RtlStringCbVPrintfA(line + n, sizeof(line) - n - 2, fmt, ap);
    va_end(ap);
    (VOID)RtlStringCbCatA(line, sizeof(line), "\r\n");
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "f3uart: %s", line);
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || InterlockedIncrement(&g_logLines) > 3000) return;
    {
        UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f3dev\\logs\\f3uart.log");
        OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; HANDLE h;
        InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF,
                                    FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0))) {
            (VOID)RtlStringCbLengthA(line, sizeof(line), &n);
            (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
            ZwClose(h);
        }
    }
}
#define LOG(fmt, ...) UaLog(fmt, __VA_ARGS__)

/* ---------------- SoC (SM8250) ---------------- */
#define SE6_PHYS        0x00998000ull
#define GCC_P17_PHYS    0x00117000ull     /* QUP wrap0 RCG/CBCR page */
#define GCC_P52_PHYS    0x00152000ull     /* APCS clock branch enable vote */
#define S6_CBCR         0x72Cu            /* 0x11772C gcc_qupv3_wrap0_s6_clk */
#define S6_RCG          0x730u            /* 0x117730 gcc_qupv3_wrap0_s6_clk_src: CMD, CFG +4, M +8, N +C, D +10 */
#define GCC_VOTE        0x008u            /* 0x152008 */
#define S6_VOTE_BIT     (1u << 16)
#define WRAP0_VOTE_BITS ((1u << 6) | (1u << 7) | (1u << 8) | (1u << 9))   /* wrap0 m/s ahb, core, core2x */
#define TLMM_UART_PHYS  0x0F910000ull     /* north tile gpio16..19, stride 0x1000 */
#define CBCR_OFF        (1u << 31)

/* ---------------- GENI ---------------- */
#define GENI_FORCE_DEFAULT_REG   0x020
#define GENI_OUTPUT_CTRL         0x024
#define GENI_CGC_CTRL            0x028
#define GENI_STATUS              0x040
#define GENI_SER_M_CLK_CFG       0x048
#define GENI_SER_S_CLK_CFG       0x04C
#define GENI_FW_REVISION_RO      0x068
#define GENI_CLK_SEL             0x07C
#define SE_UART_LOOPBACK_CFG     0x22C
#define SE_GENI_BYTE_GRAN        0x254
#define SE_GENI_DMA_MODE_EN      0x258
#define SE_UART_TX_TRANS_CFG     0x25C
#define SE_GENI_TX_PACKING_CFG0  0x260
#define SE_GENI_TX_PACKING_CFG1  0x264
#define SE_UART_TX_WORD_LEN      0x268
#define SE_UART_TX_STOP_BIT_LEN  0x26C
#define SE_UART_TX_TRANS_LEN     0x270
#define SE_UART_RX_TRANS_CFG     0x280
#define SE_GENI_RX_PACKING_CFG0  0x284
#define SE_GENI_RX_PACKING_CFG1  0x288
#define SE_UART_RX_WORD_LEN      0x28C
#define SE_UART_RX_STALE_CNT     0x294
#define SE_UART_TX_PARITY_CFG    0x2A4
#define SE_UART_RX_PARITY_CFG    0x2A8
#define SE_UART_MANUAL_RFR       0x2AC
#define SE_GENI_M_CMD0           0x600
#define SE_GENI_M_CMD_CTRL_REG   0x604
#define SE_GENI_M_IRQ_STATUS     0x610
#define SE_GENI_M_IRQ_EN         0x614
#define SE_GENI_M_IRQ_CLEAR      0x618
#define SE_GENI_S_CMD0           0x630
#define SE_GENI_S_CMD_CTRL_REG   0x634
#define SE_GENI_S_IRQ_STATUS     0x640
#define SE_GENI_S_IRQ_EN         0x644
#define SE_GENI_S_IRQ_CLEAR      0x648
#define SE_GENI_TX_FIFOn         0x700
#define SE_GENI_RX_FIFOn         0x780
#define SE_GENI_TX_FIFO_STATUS   0x800
#define SE_GENI_RX_FIFO_STATUS   0x804
#define SE_GENI_TX_WATERMARK_REG 0x80C
#define SE_GENI_RX_WATERMARK_REG 0x810
#define SE_GENI_RX_RFR_WATERMARK_REG 0x814
#define SE_GENI_IOS              0x908
#define SE_DMA_TX_IRQ_CLR        0xC44
#define SE_DMA_RX_IRQ_CLR        0xD44
#define SE_GSI_EVENT_EN          0xE18
#define SE_IRQ_EN                0xE1C
#define SE_HW_PARAM_0            0xE24
#define SE_HW_PARAM_1            0xE28
#define SE_DMA_GENERAL_CFG       0xE30

#define M_CMD_DONE        (1u << 0)
#define M_CMD_CANCEL      (1u << 4)
#define M_CMD_ABORT       (1u << 5)
#define M_TX_FIFO_WM      (1u << 30)
#define S_CMD_DONE        (1u << 0)
#define S_CMD_CANCEL      (1u << 4)
#define S_CMD_ABORT       (1u << 5)
#define S_GP_IRQ_MASK     (0xFu << 9)       /* parity / break / framing */
#define S_RX_FIFO_WR_ERR  (1u << 25)        /* overflow */
#define S_RX_FIFO_WM      (1u << 26)
#define S_RX_FIFO_LAST    (1u << 27)
#define RX_IRQS           (S_RX_FIFO_WM | S_RX_FIFO_LAST)
#define UART_START_TX     (1u << 27)
#define UART_START_READ   (1u << 27)
#define CMD_CANCEL        (1u << 2)
#define CMD_ABORT         (1u << 1)
#define RX_LAST           (1u << 31)
#define UART_CTS_MASK     (1u << 1)
#define UART_TX_PAR_EN    (1u << 0)
#define UART_RX_PAR_EN    (1u << 3)
#define MANUAL_RFR_EN     (1u << 31)
#define RFR_NOT_READY     (1u << 1)
#define TX_WM_WORDS       8u
#define RX_WM_WORDS       16u

#define TXRING 4096u

typedef struct _UART_CTX {
    WDFDEVICE dev;
    PUCHAR se, g17, g52, tlmm;
    WDFINTERRUPT irq;
    SERCX2PIORECEIVE rx;
    SERCX2PIOTRANSMIT tx;
    WDFSPINLOCK lock;
    BOOLEAN supported, clockOn, hwInit;
    ULONG txDepth, rxDepth;              /* FIFO depth in 32-bit words */
    ULONG baud, setRate;                 /* current UART baud, current SE clock */
    UCHAR stopBits, parity, wordLen;     /* SERIAL_LINE_CONTROL encoding */
    SERIAL_HANDFLOW flow;
    BOOLEAN rts;
    /* tx ring + current GENI TX command */
    UCHAR ring[TXRING];
    ULONG rHead, rCount;                 /* head = read position */
    ULONG cmdLeft;                       /* bytes of the active command not yet pushed into the FIFO */
    BOOLEAN txActive, txNotify, drainPending, rxNotify, rxKick;
    /* rx partial word */
    UCHAR rxw[4]; ULONG rxwPos, rxwLeft;
    volatile LONG mPend, sPend;
    /* stats */
    volatile LONG nIsr, nOverflow, nRxErr, nTxCmd;
    ULONG64 rxBytes, txBytes;
} UART_CTX, *PUART_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UART_CTX, Ctx)

typedef struct _PIO_CTX { PUART_CTX c; } PIO_CTX, *PPIO_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(PIO_CTX, PioCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_UNLOAD UaUnload;
EVT_WDF_DRIVER_DEVICE_ADD UaDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE UaPrepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE UaRelease;
EVT_WDF_DEVICE_D0_ENTRY UaD0Entry;
EVT_WDF_DEVICE_D0_EXIT UaD0Exit;
EVT_WDF_INTERRUPT_ISR UaIsr;
EVT_WDF_INTERRUPT_DPC UaDpc;
EVT_WDF_INTERRUPT_ENABLE UaIntEnable;
EVT_WDF_INTERRUPT_DISABLE UaIntDisable;
EVT_SERCX2_FILEOPEN UaFileOpen;
EVT_SERCX2_FILECLOSE UaFileClose;
EVT_SERCX2_APPLY_CONFIG UaApplyConfig;
EVT_SERCX2_CONTROL UaControl;
EVT_SERCX2_PURGE_FIFOS UaPurgeFifos;
EVT_SERCX2_PIO_RECEIVE_READ_BUFFER UaRxRead;
EVT_SERCX2_PIO_RECEIVE_ENABLE_READY_NOTIFICATION UaRxEnable;
EVT_SERCX2_PIO_RECEIVE_CANCEL_READY_NOTIFICATION UaRxCancel;
EVT_SERCX2_PIO_TRANSMIT_WRITE_BUFFER UaTxWrite;
EVT_SERCX2_PIO_TRANSMIT_ENABLE_READY_NOTIFICATION UaTxEnable;
EVT_SERCX2_PIO_TRANSMIT_CANCEL_READY_NOTIFICATION UaTxCancel;
EVT_SERCX2_PIO_TRANSMIT_DRAIN_FIFO UaTxDrain;
EVT_SERCX2_PIO_TRANSMIT_CANCEL_DRAIN_FIFO UaTxCancelDrain;
EVT_SERCX2_PIO_TRANSMIT_PURGE_FIFO UaTxPurge;

static __forceinline ULONG R32(_In_ PUCHAR b, _In_ ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
static __forceinline VOID W32(_In_ PUCHAR b, _In_ ULONG o, _In_ ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }
#define rd(c, o)    R32((c)->se, (o))
#define wr(c, o, v) W32((c)->se, (o), (v))

static VOID SleepMs(_In_ ULONG ms) { LARGE_INTEGER t; t.QuadPart = -(LONGLONG)ms * 10000; KeDelayExecutionThread(KernelMode, FALSE, &t); }
static PUCHAR MapPhys(_In_ ULONGLONG pa, _In_ SIZE_T len)
{
    PHYSICAL_ADDRESS p; p.QuadPart = (LONGLONG)pa;
    return (PUCHAR)MmMapIoSpaceEx(p, len, PAGE_READWRITE | PAGE_NOCACHE);
}

/* ---------------- clocks ----------------
 * SE clock table (Linux ftbl_gcc_qupv3_wrap0_s0_clk_src, sm8250): src 6 = GPLL0_OUT_EVEN 300 MHz, src 0 = XO.
 * Verified on hardware: src 6 * 384/15625 = 7.3728 MHz gives a working 115200 link. Up to 102.4 MHz only
 * (higher SE rates need a higher CX corner, which nothing votes for this SE). GENI oversamples 16x (QUP 2.5). */
typedef struct { ULONG hz; UCHAR src; UCHAR preDiv; USHORT m; USHORT n; } SE_FREQ;
static const SE_FREQ g_freq[] = {
    {   7372800, 6, 1,  384, 15625 }, {  14745600, 6, 1,  768, 15625 }, {  19200000, 0, 1,    0,     0 },
    {  29491200, 6, 1, 1536, 15625 }, {  32000000, 6, 1,    8,    75 }, {  48000000, 6, 1,    4,    25 },
    {  64000000, 6, 1,   16,    75 }, {  80000000, 6, 1,    4,    15 }, {  96000000, 6, 1,    8,    25 },
    { 102400000, 6, 1,  128,   375 },
};
#define OVERSAMPLE 16u

static BOOLEAN PickFreq(_In_ ULONG baud, _Out_ const SE_FREQ **f, _Out_ ULONG *div)
{
    ULONG i, want = baud * OVERSAMPLE;
    *f = NULL; *div = 0;
    if (!baud || baud > 6000000) return FALSE;
    for (i = 0; i < RTL_NUMBER_OF(g_freq); i++) {
        if (g_freq[i].hz % want == 0 && g_freq[i].hz / want <= 0xFFF) { *f = &g_freq[i]; *div = g_freq[i].hz / want; return TRUE; }
    }
    return FALSE;
}

static VOID RcgSet(_In_ PUART_CTX c, _In_ const SE_FREQ *f)
{
    ULONG cfg = (ULONG)(2 * f->preDiv - 1) | ((ULONG)f->src << 8), i;
    if (f->n) {
        ULONG nm = (ULONG)f->n - f->m, d = f->n;
        if (d < f->m) d = f->m;
        if (d > 2 * nm) d = 2 * nm;
        W32(c->g17, S6_RCG + 0x8, f->m);
        W32(c->g17, S6_RCG + 0xC, (~nm) & 0xFFFF);
        W32(c->g17, S6_RCG + 0x10, (~d) & 0xFFFF);
        cfg |= 2u << 12;                               /* dual-edge MND */
    }
    W32(c->g17, S6_RCG + 0x4, cfg);
    W32(c->g17, S6_RCG, R32(c->g17, S6_RCG) | 1u);     /* UPDATE */
    for (i = 0; i < 1000 && (R32(c->g17, S6_RCG) & 1u); i++) KeStallExecutionProcessor(1);
    c->setRate = f->hz;
}

static BOOLEAN ClockOn(_In_ PUART_CTX c)
{
    ULONG v = R32(c->g52, GCC_VOTE), i, cb = 0;
    if ((v & (S6_VOTE_BIT | WRAP0_VOTE_BITS)) != (S6_VOTE_BIT | WRAP0_VOTE_BITS))
        W32(c->g52, GCC_VOTE, v | S6_VOTE_BIT | WRAP0_VOTE_BITS);
    for (i = 0; i < 2000; i++) {
        cb = R32(c->g17, S6_CBCR);
        if (!(cb & CBCR_OFF)) break;
        KeStallExecutionProcessor(10);
    }
    c->clockOn = !(cb & CBCR_OFF);
    LOG("clock on: vote %08X -> %08X cbcr %08X rcg %08X cfg %08X (%lu polls) -> %s", v, R32(c->g52, GCC_VOTE), cb,
        R32(c->g17, S6_RCG), R32(c->g17, S6_RCG + 4), i, c->clockOn ? "ON" : "STILL OFF");
    return c->clockOn;
}

static VOID ClockOff(_In_ PUART_CTX c)
{
    ULONG v = R32(c->g52, GCC_VOTE);
    c->clockOn = FALSE;
    W32(c->g52, GCC_VOTE, v & ~S6_VOTE_BIT);
    LOG("clock off: vote %08X -> %08X cbcr %08X", v, R32(c->g52, GCC_VOTE), R32(c->g17, S6_CBCR));
}

/* TLMM cfg: [1:0] pull (0 none, 1 down, 3 up), [5:2] func, [8:6] drive (mA/2-1), [9] OE.
 * D0 = DT "active" (func 1 qup6), D3 = DT "default" (gpio): CTS no pull / RTS pull-down / TX pull-up / RX pull-down. */
static VOID PinsSet(_In_ PUART_CTX c, _In_ BOOLEAN active)
{
    static const UCHAR pullOn[4] = { 0, 1, 3, 0 }, pullOff[4] = { 0, 1, 3, 1 };
    ULONG p;
    for (p = 0; p < 4; p++)
        W32(c->tlmm, p * 0x1000u, (active ? (1u << 2) : 0u) | (active ? pullOn[p] : pullOff[p]) | (0u << 6));
}

/* ---------------- GENI UART ---------------- */
static VOID GeniCancelM(_In_ PUART_CTX c)
{
    ULONG i;
    if (!(rd(c, GENI_STATUS) & 1u)) return;
    wr(c, SE_GENI_M_CMD_CTRL_REG, CMD_CANCEL);
    for (i = 0; i < 2000 && !(rd(c, SE_GENI_M_IRQ_STATUS) & M_CMD_CANCEL); i++) KeStallExecutionProcessor(5);
    if (rd(c, GENI_STATUS) & 1u) {
        wr(c, SE_GENI_M_CMD_CTRL_REG, CMD_ABORT);
        for (i = 0; i < 2000 && !(rd(c, SE_GENI_M_IRQ_STATUS) & M_CMD_ABORT); i++) KeStallExecutionProcessor(5);
    }
    wr(c, SE_GENI_M_IRQ_CLEAR, M_CMD_CANCEL | M_CMD_ABORT | M_CMD_DONE);
}

static VOID GeniCancelS(_In_ PUART_CTX c)
{
    ULONG i;
    if (!(rd(c, GENI_STATUS) & (1u << 12))) return;
    wr(c, SE_GENI_S_CMD_CTRL_REG, CMD_CANCEL);
    for (i = 0; i < 2000 && !(rd(c, SE_GENI_S_IRQ_STATUS) & S_CMD_CANCEL); i++) KeStallExecutionProcessor(5);
    if (rd(c, GENI_STATUS) & (1u << 12)) {
        wr(c, SE_GENI_S_CMD_CTRL_REG, CMD_ABORT);
        for (i = 0; i < 2000 && !(rd(c, SE_GENI_S_IRQ_STATUS) & S_CMD_ABORT); i++) KeStallExecutionProcessor(5);
    }
    wr(c, SE_GENI_S_IRQ_CLEAR, S_CMD_CANCEL | S_CMD_ABORT | S_CMD_DONE);
}

static VOID RxFlush(_In_ PUART_CTX c)
{
    ULONG n = 0, wc;
    while ((wc = rd(c, SE_GENI_RX_FIFO_STATUS) & 0x1FFFFFFu) != 0 && n < 4096) { (VOID)rd(c, SE_GENI_RX_FIFOn); n++; (VOID)wc; }
    c->rxwLeft = c->rxwPos = 0;
}

static VOID ApplyLine(_In_ PUART_CTX c)
{
    ULONG bits = c->wordLen ? c->wordLen : 8, txc = 0, rxc = 0, par = 0;
    if (c->parity == ODD_PARITY) par = 1; else if (c->parity == MARK_PARITY) par = 3; else if (c->parity == SPACE_PARITY) par = 2;
    if (c->parity != NO_PARITY) { txc |= UART_TX_PAR_EN; rxc |= UART_RX_PAR_EN; }
    if (!(c->flow.ControlHandShake & SERIAL_CTS_HANDSHAKE)) txc |= UART_CTS_MASK;
    wr(c, SE_UART_TX_TRANS_CFG, txc);
    wr(c, SE_UART_RX_TRANS_CFG, rxc);
    wr(c, SE_UART_TX_PARITY_CFG, par); wr(c, SE_UART_RX_PARITY_CFG, par);
    wr(c, SE_UART_TX_WORD_LEN, bits); wr(c, SE_UART_RX_WORD_LEN, bits);
    wr(c, SE_UART_TX_STOP_BIT_LEN, c->stopBits == STOP_BITS_2 ? 2u : 0u);
    wr(c, SE_UART_RX_STALE_CNT, 16u * (bits + 2u));
    /* RTS: hardware RFR when RTS handshake is on, else manual */
    if ((c->flow.FlowReplace & SERIAL_RTS_MASK) == SERIAL_RTS_HANDSHAKE) wr(c, SE_UART_MANUAL_RFR, 0);
    else wr(c, SE_UART_MANUAL_RFR, MANUAL_RFR_EN | (c->rts ? 0u : RFR_NOT_READY));
}

static VOID GeniInit(_In_ PUART_CTX c)
{
    ULONG cfg0, cfg1;
    wr(c, SE_GENI_M_IRQ_EN, 0); wr(c, SE_GENI_S_IRQ_EN, 0);
    wr(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu); wr(c, SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFu);
    wr(c, SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFu); wr(c, SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFu);
    wr(c, GENI_CGC_CTRL, rd(c, GENI_CGC_CTRL) | 0x7F);
    wr(c, SE_DMA_GENERAL_CFG, rd(c, SE_DMA_GENERAL_CFG) | 0xFu);
    wr(c, GENI_OUTPUT_CTRL, 0x7F);
    wr(c, GENI_FORCE_DEFAULT_REG, 1);
    wr(c, SE_IRQ_EN, rd(c, SE_IRQ_EN) | (1u << 2) | (1u << 3));
    wr(c, SE_GENI_DMA_MODE_EN, rd(c, SE_GENI_DMA_MODE_EN) & ~1u);
    wr(c, SE_GSI_EVENT_EN, 0);
    wr(c, SE_GENI_TX_WATERMARK_REG, TX_WM_WORDS);
    wr(c, SE_GENI_RX_WATERMARK_REG, RX_WM_WORDS);
    wr(c, SE_GENI_RX_RFR_WATERMARK_REG, c->rxDepth - 2);
    /* packing: 8-bit chars, 4 per word, LSB first; vector = start<<5 | dir<<4 | (len-1)<<1 | stop */
    cfg0 = ((0u << 5) | (7u << 1)) | (((8u << 5) | (7u << 1)) << 10);
    cfg1 = ((16u << 5) | (7u << 1)) | ((((24u << 5) | (7u << 1)) | 1u) << 10);
    wr(c, SE_GENI_TX_PACKING_CFG0, cfg0); wr(c, SE_GENI_TX_PACKING_CFG1, cfg1);
    wr(c, SE_GENI_RX_PACKING_CFG0, cfg0); wr(c, SE_GENI_RX_PACKING_CFG1, cfg1);
    wr(c, SE_GENI_BYTE_GRAN, 0);
    wr(c, SE_UART_LOOPBACK_CFG, 0);
    wr(c, GENI_CLK_SEL, 0);
    ApplyLine(c);
}

/* Switch baud: RX command stopped, SE clock reprogrammed, RX restarted. Caller drained TX. */
static NTSTATUS SetBaud(_In_ PUART_CTX c, _In_ ULONG baud)
{
    const SE_FREQ *f; ULONG div;
    if (!PickFreq(baud, &f, &div)) return STATUS_INVALID_PARAMETER;
    c->baud = baud;
    if (!c->hwInit) return STATUS_SUCCESS;
    GeniCancelS(c);
    RxFlush(c);
    if (f->hz != c->setRate) RcgSet(c, f);
    wr(c, GENI_SER_M_CLK_CFG, (div << 4) | 1u);
    wr(c, GENI_SER_S_CLK_CFG, (div << 4) | 1u);
    wr(c, SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFu);
    wr(c, SE_GENI_S_CMD0, UART_START_READ);
    return STATUS_SUCCESS;
}

/* ---------------- TX pump (lock held) ---------------- */
static VOID TxPump(_In_ PUART_CTX c)
{
    ULONG wc, room, w, k, n;
    if (!c->hwInit) return;
    if (!c->txActive) {
        if (!c->rCount) return;
        c->cmdLeft = c->rCount;
        wr(c, SE_GENI_M_IRQ_CLEAR, M_CMD_DONE | M_TX_FIFO_WM);
        wr(c, SE_UART_TX_TRANS_LEN, c->cmdLeft);
        wr(c, SE_GENI_M_CMD0, UART_START_TX);
        c->txActive = TRUE;
        InterlockedIncrement(&c->nTxCmd);
    }
    wc = rd(c, SE_GENI_TX_FIFO_STATUS) & 0x0FFFFFFFu;
    room = wc < c->txDepth ? c->txDepth - wc : 0;
    while (room && c->cmdLeft) {
        n = c->cmdLeft < 4 ? c->cmdLeft : 4;
        for (w = 0, k = 0; k < n; k++) { w |= (ULONG)c->ring[c->rHead] << (8 * k); c->rHead = (c->rHead + 1) % TXRING; }
        wr(c, SE_GENI_TX_FIFOn, w);
        c->rCount -= n; c->cmdLeft -= n; c->txBytes += n; room--;
    }
    /* watermark irq only while this command still has bytes for the FIFO */
    wr(c, SE_GENI_M_IRQ_EN, M_CMD_DONE | M_CMD_CANCEL | M_CMD_ABORT | (c->cmdLeft ? M_TX_FIFO_WM : 0u));
}

/* ---------------- interrupt ---------------- */
BOOLEAN UaIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PUART_CTX c = Ctx(WdfInterruptGetDevice(Interrupt));
    ULONG m, s;
    UNREFERENCED_PARAMETER(MessageID);
    if (!c->clockOn) return FALSE;
    m = rd(c, SE_GENI_M_IRQ_STATUS) & rd(c, SE_GENI_M_IRQ_EN);
    s = rd(c, SE_GENI_S_IRQ_STATUS) & rd(c, SE_GENI_S_IRQ_EN);
    if (!m && !s) return FALSE;
    if (m) {
        wr(c, SE_GENI_M_IRQ_CLEAR, m);
        if (m & M_TX_FIFO_WM) wr(c, SE_GENI_M_IRQ_EN, rd(c, SE_GENI_M_IRQ_EN) & ~M_TX_FIFO_WM);  /* pump re-arms */
        InterlockedOr(&c->mPend, (LONG)m);
    }
    if (s) {
        wr(c, SE_GENI_S_IRQ_CLEAR, s);
        if (s & RX_IRQS) wr(c, SE_GENI_S_IRQ_EN, rd(c, SE_GENI_S_IRQ_EN) & ~RX_IRQS);       /* until SerCx2 asks again */
        if (s & S_RX_FIFO_WR_ERR) InterlockedIncrement(&c->nOverflow);
        if (s & S_GP_IRQ_MASK) InterlockedIncrement(&c->nRxErr);
        InterlockedOr(&c->sPend, (LONG)s);
    }
    InterlockedIncrement(&c->nIsr);
    WdfInterruptQueueDpcForIsr(Interrupt);
    return TRUE;
}

VOID UaDpc(_In_ WDFINTERRUPT Interrupt, _In_ WDFOBJECT AssociatedObject)
{
    PUART_CTX c = Ctx(WdfInterruptGetDevice(Interrupt));
    ULONG m = (ULONG)InterlockedExchange(&c->mPend, 0), s = (ULONG)InterlockedExchange(&c->sPend, 0);
    BOOLEAN notifyTx = FALSE, drained = FALSE, notifyRx = FALSE;
    UNREFERENCED_PARAMETER(AssociatedObject);
    WdfSpinLockAcquire(c->lock);
    if (m & (M_CMD_DONE | M_CMD_CANCEL | M_CMD_ABORT)) { if (!c->cmdLeft) c->txActive = FALSE; }
    WdfInterruptAcquireLock(c->irq);
    if (c->clockOn) TxPump(c);
    WdfInterruptReleaseLock(c->irq);
    if (c->txNotify && c->rCount < TXRING) { c->txNotify = FALSE; notifyTx = TRUE; }
    if (c->drainPending && !c->txActive && !c->rCount) { c->drainPending = FALSE; drained = TRUE; }
    if (((s & RX_IRQS) || c->rxKick) && c->rxNotify) { c->rxNotify = FALSE; notifyRx = TRUE; }
    c->rxKick = FALSE;
    WdfSpinLockRelease(c->lock);
    if (notifyRx) SerCx2PioReceiveReady(c->rx);
    if (notifyTx) SerCx2PioTransmitReady(c->tx);
    if (drained) SerCx2PioTransmitDrainFifoComplete(c->tx);
}

NTSTATUS UaIntEnable(_In_ WDFINTERRUPT Interrupt, _In_ WDFDEVICE AssociatedDevice)
{
    PUART_CTX c = Ctx(AssociatedDevice);
    UNREFERENCED_PARAMETER(Interrupt);
    if (c->hwInit) {
        wr(c, SE_GENI_M_IRQ_EN, M_CMD_DONE | M_CMD_CANCEL | M_CMD_ABORT);
        wr(c, SE_GENI_S_IRQ_EN, S_RX_FIFO_WR_ERR | S_GP_IRQ_MASK | (c->rxNotify ? RX_IRQS : 0u));
    }
    return STATUS_SUCCESS;
}

NTSTATUS UaIntDisable(_In_ WDFINTERRUPT Interrupt, _In_ WDFDEVICE AssociatedDevice)
{
    PUART_CTX c = Ctx(AssociatedDevice);
    UNREFERENCED_PARAMETER(Interrupt);
    if (c->hwInit) { wr(c, SE_GENI_M_IRQ_EN, 0); wr(c, SE_GENI_S_IRQ_EN, 0); }
    return STATUS_SUCCESS;
}

/* ---------------- SerCx2 PIO receive ---------------- */
ULONG UaRxRead(_In_ SERCX2PIORECEIVE PioReceive, _Out_writes_(Length) PUCHAR Buffer, _In_ ULONG Length)
{
    PUART_CTX c = PioCtx(PioReceive)->c;
    ULONG n = 0, st, wc, w, cnt, k;
    if (!c->hwInit) return 0;
    while (n < Length) {
        if (c->rxwLeft) { Buffer[n++] = c->rxw[c->rxwPos++]; c->rxwLeft--; continue; }
        st = rd(c, SE_GENI_RX_FIFO_STATUS); wc = st & 0x1FFFFFFu;
        if (!wc) break;
        w = rd(c, SE_GENI_RX_FIFOn);
        cnt = 4;
        if (wc == 1 && (st & RX_LAST)) { cnt = (st >> 28) & 7u; if (!cnt || cnt > 4) cnt = 4; }
        for (k = 0; k < cnt; k++) c->rxw[k] = (UCHAR)(w >> (8 * k));
        c->rxwPos = 0; c->rxwLeft = cnt;
    }
    c->rxBytes += n;
    return n;
}

VOID UaRxEnable(_In_ SERCX2PIORECEIVE PioReceive)
{
    PUART_CTX c = PioCtx(PioReceive)->c;
    BOOLEAN kick;
    WdfSpinLockAcquire(c->lock);
    c->rxNotify = TRUE;
    WdfSpinLockRelease(c->lock);
    WdfInterruptAcquireLock(c->irq);
    if (c->hwInit) {
        wr(c, SE_GENI_S_IRQ_EN, rd(c, SE_GENI_S_IRQ_EN) | RX_IRQS);
        kick = c->rxwLeft || (rd(c, SE_GENI_RX_FIFO_STATUS) & 0x1FFFFFFu);
    } else kick = FALSE;
    WdfInterruptReleaseLock(c->irq);
    if (kick) { WdfSpinLockAcquire(c->lock); c->rxKick = TRUE; WdfSpinLockRelease(c->lock); WdfInterruptQueueDpcForIsr(c->irq); }
}

BOOLEAN UaRxCancel(_In_ SERCX2PIORECEIVE PioReceive)
{
    PUART_CTX c = PioCtx(PioReceive)->c;
    BOOLEAN was;
    WdfSpinLockAcquire(c->lock);
    was = c->rxNotify; c->rxNotify = FALSE;
    WdfSpinLockRelease(c->lock);
    WdfInterruptAcquireLock(c->irq);
    if (c->hwInit) wr(c, SE_GENI_S_IRQ_EN, rd(c, SE_GENI_S_IRQ_EN) & ~RX_IRQS);
    WdfInterruptReleaseLock(c->irq);
    return was;
}

/* ---------------- SerCx2 PIO transmit ---------------- */
ULONG UaTxWrite(_In_ SERCX2PIOTRANSMIT PioTransmit, _In_reads_(Length) PUCHAR Buffer, _In_ ULONG Length)
{
    PUART_CTX c = PioCtx(PioTransmit)->c;
    ULONG n = 0, tail;
    WdfSpinLockAcquire(c->lock);
    if (c->hwInit) {
        tail = (c->rHead + c->rCount) % TXRING;
        while (n < Length && c->rCount < TXRING) { c->ring[tail] = Buffer[n++]; tail = (tail + 1) % TXRING; c->rCount++; }
        WdfInterruptAcquireLock(c->irq);
        TxPump(c);
        WdfInterruptReleaseLock(c->irq);
    }
    WdfSpinLockRelease(c->lock);
    return n;
}

VOID UaTxEnable(_In_ SERCX2PIOTRANSMIT PioTransmit)
{
    PUART_CTX c = PioCtx(PioTransmit)->c;
    BOOLEAN kick;
    WdfSpinLockAcquire(c->lock);
    c->txNotify = TRUE; kick = c->rCount < TXRING;
    WdfSpinLockRelease(c->lock);
    if (kick) WdfInterruptQueueDpcForIsr(c->irq);
}

BOOLEAN UaTxCancel(_In_ SERCX2PIOTRANSMIT PioTransmit)
{
    PUART_CTX c = PioCtx(PioTransmit)->c;
    BOOLEAN was;
    WdfSpinLockAcquire(c->lock);
    was = c->txNotify; c->txNotify = FALSE;
    WdfSpinLockRelease(c->lock);
    return was;
}

VOID UaTxDrain(_In_ SERCX2PIOTRANSMIT PioTransmit)
{
    PUART_CTX c = PioCtx(PioTransmit)->c;
    WdfSpinLockAcquire(c->lock);
    c->drainPending = TRUE;
    WdfSpinLockRelease(c->lock);
    WdfInterruptQueueDpcForIsr(c->irq);
}

BOOLEAN UaTxCancelDrain(_In_ SERCX2PIOTRANSMIT PioTransmit)
{
    PUART_CTX c = PioCtx(PioTransmit)->c;
    BOOLEAN was;
    WdfSpinLockAcquire(c->lock);
    was = c->drainPending; c->drainPending = FALSE;
    WdfSpinLockRelease(c->lock);
    return was;
}

static ULONG TxPurgeLocked(_In_ PUART_CTX c)
{
    ULONG purged = c->rCount + c->cmdLeft;
    if (c->hwInit && c->txActive) {
        WdfInterruptAcquireLock(c->irq);
        GeniCancelM(c);
        WdfInterruptReleaseLock(c->irq);
    }
    c->rCount = 0; c->cmdLeft = 0; c->txActive = FALSE;
    return purged;
}

VOID UaTxPurge(_In_ SERCX2PIOTRANSMIT PioTransmit, _In_ ULONG BytesAlreadyTransmittedToHardware)
{
    PUART_CTX c = PioCtx(PioTransmit)->c;
    ULONG purged;
    UNREFERENCED_PARAMETER(BytesAlreadyTransmittedToHardware);
    WdfSpinLockAcquire(c->lock);
    purged = TxPurgeLocked(c);
    WdfSpinLockRelease(c->lock);
    SerCx2PioTransmitPurgeFifoComplete(PioTransmit, purged);
}

VOID UaPurgeFifos(_In_ WDFDEVICE Device, _In_ BOOLEAN PurgeRxFifo, _In_ BOOLEAN PurgeTxFifo)
{
    PUART_CTX c = Ctx(Device);
    WdfSpinLockAcquire(c->lock);
    if (PurgeTxFifo) (VOID)TxPurgeLocked(c);
    if (PurgeRxFifo && c->hwInit) { WdfInterruptAcquireLock(c->irq); RxFlush(c); WdfInterruptReleaseLock(c->irq); }
    WdfSpinLockRelease(c->lock);
}

/* ---------------- SerCx2 device callbacks ---------------- */
NTSTATUS UaFileOpen(_In_ WDFDEVICE Device)
{
    PUART_CTX c = Ctx(Device);
    LOG("open: baud %lu clock %s stats isr %ld ovf %ld err %ld", c->baud, c->clockOn ? "on" : "off", c->nIsr, c->nOverflow, c->nRxErr);
    return c->supported ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;
}

VOID UaFileClose(_In_ WDFDEVICE Device)
{
    PUART_CTX c = Ctx(Device);
    LOG("close: rx %llu tx %llu bytes, %ld tx cmds, isr %ld, rx overflow %ld, rx line errors %ld",
        c->rxBytes, c->txBytes, c->nTxCmd, c->nIsr, c->nOverflow, c->nRxErr);
}

/* ConnectionParameters = RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER holding the ACPI UartSerialBusV2 descriptor:
 * PNP_SERIAL_BUS_DESCRIPTOR, then ULONG DefaultBaudRate, USHORT RxFifo, USHORT TxFifo, UCHAR Parity, UCHAR Lines. */
NTSTATUS UaApplyConfig(_In_ WDFDEVICE Device, _In_ PVOID ConnectionParameters)
{
    PUART_CTX c = Ctx(Device);
    PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER ob = (PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER)ConnectionParameters;
    PPNP_SERIAL_BUS_DESCRIPTOR d;
    ULONG baud; USHORT tf;
    if (!ob || ob->PropertiesLength < sizeof(PNP_SERIAL_BUS_DESCRIPTOR) + 6) return STATUS_INVALID_PARAMETER;
    d = (PPNP_SERIAL_BUS_DESCRIPTOR)ob->ConnectionProperties;
    if (d->SerialBusType != SERIAL_BUS_UART_DESCRIPTOR_TYPE) return STATUS_INVALID_PARAMETER;
    baud = *(ULONG UNALIGNED *)((PUCHAR)d + sizeof(PNP_SERIAL_BUS_DESCRIPTOR));
    tf = d->TypeSpecificFlags;
    c->wordLen = (UCHAR)(5 + ((tf >> 4) & 7)); if (c->wordLen > 8) c->wordLen = 8;
    c->stopBits = ((tf >> 2) & 3) == 2 ? STOP_BITS_2 : STOP_BIT_1;
    c->parity = NO_PARITY;
    RtlZeroMemory(&c->flow, sizeof(c->flow));
    if ((tf & 3) == 1) { c->flow.ControlHandShake = SERIAL_CTS_HANDSHAKE; c->flow.FlowReplace = SERIAL_RTS_HANDSHAKE; }
    c->rts = TRUE;
    LOG("apply config: baud %lu flags %04X -> %u bits, %s stop, flow %s", baud, tf, c->wordLen,
        c->stopBits == STOP_BITS_2 ? "2" : "1", (tf & 3) == 1 ? "rts/cts" : "none");
    {
        NTSTATUS st;
        WdfInterruptAcquireLock(c->irq);
        if (c->hwInit) ApplyLine(c);
        st = SetBaud(c, baud);
        WdfInterruptReleaseLock(c->irq);
        return st;
    }
}

static BOOLEAN WaitTxIdle(_In_ PUART_CTX c, _In_ ULONG ms)
{
    ULONG i; BOOLEAN idle = FALSE;
    for (i = 0; i <= ms; i++) {
        WdfSpinLockAcquire(c->lock); idle = !c->txActive && !c->rCount; WdfSpinLockRelease(c->lock);
        if (idle) break;
        SleepMs(1);
    }
    return idle;
}

NTSTATUS UaControl(_In_ WDFDEVICE Device, _In_ WDFREQUEST Request, _In_ size_t OutputBufferLength, _In_ size_t InputBufferLength, _In_ ULONG IoControlCode)
{
    PUART_CTX c = Ctx(Device);
    NTSTATUS st = STATUS_SUCCESS; PVOID in = NULL, out = NULL; size_t info = 0;
    UNREFERENCED_PARAMETER(OutputBufferLength); UNREFERENCED_PARAMETER(InputBufferLength);
    switch (IoControlCode) {
    case IOCTL_SERIAL_SET_BAUD_RATE:
        st = WdfRequestRetrieveInputBuffer(Request, sizeof(SERIAL_BAUD_RATE), &in, NULL);
        if (NT_SUCCESS(st)) {
            if (!WaitTxIdle(c, 200)) LOG("set baud: tx not idle after 200 ms (%lu queued)", c->rCount);
            WdfInterruptAcquireLock(c->irq);
            st = SetBaud(c, ((PSERIAL_BAUD_RATE)in)->BaudRate);
            WdfInterruptReleaseLock(c->irq);
            LOG("set baud %lu: %08X (SE clock %lu Hz)", ((PSERIAL_BAUD_RATE)in)->BaudRate, st, c->setRate);
        }
        break;
    case IOCTL_SERIAL_GET_BAUD_RATE:
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(SERIAL_BAUD_RATE), &out, NULL);
        if (NT_SUCCESS(st)) { ((PSERIAL_BAUD_RATE)out)->BaudRate = c->baud; info = sizeof(SERIAL_BAUD_RATE); }
        break;
    case IOCTL_SERIAL_SET_LINE_CONTROL:
        st = WdfRequestRetrieveInputBuffer(Request, sizeof(SERIAL_LINE_CONTROL), &in, NULL);
        if (NT_SUCCESS(st)) {
            PSERIAL_LINE_CONTROL l = (PSERIAL_LINE_CONTROL)in;
            if (l->WordLength < 5 || l->WordLength > 8 || l->StopBits == STOP_BITS_1_5 || l->Parity > SPACE_PARITY) { st = STATUS_INVALID_PARAMETER; break; }
            c->wordLen = l->WordLength; c->stopBits = l->StopBits; c->parity = l->Parity;
            WdfInterruptAcquireLock(c->irq); if (c->hwInit) ApplyLine(c); WdfInterruptReleaseLock(c->irq);
        }
        break;
    case IOCTL_SERIAL_GET_LINE_CONTROL:
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(SERIAL_LINE_CONTROL), &out, NULL);
        if (NT_SUCCESS(st)) { PSERIAL_LINE_CONTROL l = (PSERIAL_LINE_CONTROL)out; l->WordLength = c->wordLen; l->StopBits = c->stopBits; l->Parity = c->parity; info = sizeof(*l); }
        break;
    case IOCTL_SERIAL_SET_HANDFLOW:
        st = WdfRequestRetrieveInputBuffer(Request, sizeof(SERIAL_HANDFLOW), &in, NULL);
        if (NT_SUCCESS(st)) {
            c->flow = *(PSERIAL_HANDFLOW)in;
            WdfInterruptAcquireLock(c->irq); if (c->hwInit) ApplyLine(c); WdfInterruptReleaseLock(c->irq);
            LOG("handflow: ctl %08lX replace %08lX", c->flow.ControlHandShake, c->flow.FlowReplace);
        }
        break;
    case IOCTL_SERIAL_GET_HANDFLOW:
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(SERIAL_HANDFLOW), &out, NULL);
        if (NT_SUCCESS(st)) { *(PSERIAL_HANDFLOW)out = c->flow; info = sizeof(SERIAL_HANDFLOW); }
        break;
    case IOCTL_SERIAL_SET_RTS:
    case IOCTL_SERIAL_CLR_RTS:
        if ((c->flow.FlowReplace & SERIAL_RTS_MASK) == SERIAL_RTS_HANDSHAKE) { st = STATUS_INVALID_PARAMETER; break; }
        c->rts = IoControlCode == IOCTL_SERIAL_SET_RTS;
        WdfInterruptAcquireLock(c->irq); if (c->hwInit) ApplyLine(c); WdfInterruptReleaseLock(c->irq);
        break;
    case IOCTL_SERIAL_SET_DTR:
    case IOCTL_SERIAL_CLR_DTR:
    case IOCTL_SERIAL_SET_QUEUE_SIZE:
    case IOCTL_SERIAL_SET_FIFO_CONTROL:
    case IOCTL_SERIAL_SET_CHARS:
        break;                                       /* no DTR line; FIFO/queue sizes are fixed */
    case IOCTL_SERIAL_GET_CHARS:
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(SERIAL_CHARS), &out, NULL);
        if (NT_SUCCESS(st)) { RtlZeroMemory(out, sizeof(SERIAL_CHARS)); info = sizeof(SERIAL_CHARS); }
        break;
    case IOCTL_SERIAL_GET_DTRRTS:
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), &out, NULL);
        if (NT_SUCCESS(st)) { *(PULONG)out = c->rts ? SERIAL_RTS_STATE : 0; info = sizeof(ULONG); }
        break;
    case IOCTL_SERIAL_GET_MODEMSTATUS:
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), &out, NULL);
        if (NT_SUCCESS(st)) {
            ULONG ios = 0;
            WdfInterruptAcquireLock(c->irq); if (c->hwInit) ios = rd(c, SE_GENI_IOS); WdfInterruptReleaseLock(c->irq);
            *(PULONG)out = (ios & 2u) ? 0u : SERIAL_CTS_STATE;   /* CTS is active low on the wire */
            info = sizeof(ULONG);
        }
        break;
    case IOCTL_SERIAL_GET_COMMSTATUS:
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(SERIAL_STATUS), &out, NULL);
        if (NT_SUCCESS(st)) {
            PSERIAL_STATUS s = (PSERIAL_STATUS)out; RtlZeroMemory(s, sizeof(*s));
            s->AmountInOutQueue = c->rCount; info = sizeof(*s);
        }
        break;
    case IOCTL_SERIAL_GET_PROPERTIES:
        st = WdfRequestRetrieveOutputBuffer(Request, sizeof(SERIAL_COMMPROP), &out, NULL);
        if (NT_SUCCESS(st)) {
            PSERIAL_COMMPROP p = (PSERIAL_COMMPROP)out; RtlZeroMemory(p, sizeof(*p));
            p->PacketLength = sizeof(*p); p->PacketVersion = 2; p->ServiceMask = SERIAL_SP_SERIALCOMM;
            p->MaxTxQueue = TXRING; p->MaxRxQueue = c->rxDepth * 4; p->MaxBaud = SERIAL_BAUD_USER;
            p->ProvSubType = SERIAL_SP_RS232;
            p->ProvCapabilities = SERIAL_PCF_RTSCTS | SERIAL_PCF_PARITY_CHECK | SERIAL_PCF_TOTALTIMEOUTS | SERIAL_PCF_INTTIMEOUTS;
            p->SettableParams = SERIAL_SP_PARITY | SERIAL_SP_BAUD | SERIAL_SP_DATABITS | SERIAL_SP_STOPBITS | SERIAL_SP_HANDSHAKING;
            p->SettableBaud = SERIAL_BAUD_USER | SERIAL_BAUD_115200 | SERIAL_BAUD_57600 | SERIAL_BAUD_9600;
            p->SettableData = SERIAL_DATABITS_7 | SERIAL_DATABITS_8;
            p->SettableStopParity = SERIAL_STOPBITS_10 | SERIAL_STOPBITS_20 | SERIAL_PARITY_NONE | SERIAL_PARITY_ODD | SERIAL_PARITY_EVEN;
            p->CurrentTxQueue = TXRING; p->CurrentRxQueue = c->rxDepth * 4;
            info = sizeof(*p);
        }
        break;
    default:
        st = STATUS_NOT_SUPPORTED;
        break;
    }
    WdfRequestCompleteWithInformation(Request, st, info);
    return st;
}

/* ---------------- PnP / power ---------------- */
NTSTATUS UaPrepare(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Raw, _In_ WDFCMRESLIST Trans)
{
    PUART_CTX c = Ctx(Device);
    ULONG i, n = WdfCmResourceListGetCount(Trans);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR memT = NULL, irqR = NULL, irqT = NULL;
    WDF_INTERRUPT_CONFIG ic; NTSTATUS st;
    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR t = WdfCmResourceListGetDescriptor(Trans, i);
        if (t->Type == CmResourceTypeMemory && !memT) memT = t;
        else if (t->Type == CmResourceTypeInterrupt && !irqT) { irqT = t; irqR = WdfCmResourceListGetDescriptor(Raw, i); }
    }
    if (!memT || !irqT) { LOG("prepare: missing resources (mem %p irq %p)", memT, irqT); return STATUS_DEVICE_CONFIGURATION_ERROR; }
    if ((ULONGLONG)memT->u.Memory.Start.QuadPart != SE6_PHYS) {
        LOG("prepare: %llX is not QUP0 SE6 (BT UART) - not supported", (ULONGLONG)memT->u.Memory.Start.QuadPart);
        return STATUS_NOT_SUPPORTED;
    }
    c->se = MapPhys(SE6_PHYS, 0x4000); c->g17 = MapPhys(GCC_P17_PHYS, 0x1000);
    c->g52 = MapPhys(GCC_P52_PHYS, 0x1000); c->tlmm = MapPhys(TLMM_UART_PHYS, 0x4000);
    if (!c->se || !c->g17 || !c->g52 || !c->tlmm) return STATUS_INSUFFICIENT_RESOURCES;
    WDF_INTERRUPT_CONFIG_INIT(&ic, UaIsr, UaDpc);
    ic.EvtInterruptEnable = UaIntEnable; ic.EvtInterruptDisable = UaIntDisable;
    ic.InterruptRaw = irqR; ic.InterruptTranslated = irqT;
    st = WdfInterruptCreate(Device, &ic, WDF_NO_OBJECT_ATTRIBUTES, &c->irq);
    if (!NT_SUCCESS(st)) { LOG("prepare: WdfInterruptCreate %08X", st); return st; }
    c->supported = TRUE;
    if (!c->baud) c->baud = 115200;
    LOG("prepare: SE6 @%llX irq vector %lu, %lu resources", (ULONGLONG)memT->u.Memory.Start.QuadPart, irqT->u.Interrupt.Vector, n);
    return STATUS_SUCCESS;
}

NTSTATUS UaRelease(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST Trans)
{
    PUART_CTX c = Ctx(Device);
    UNREFERENCED_PARAMETER(Trans);
    if (c->se) MmUnmapIoSpace(c->se, 0x4000);
    if (c->g17) MmUnmapIoSpace(c->g17, 0x1000);
    if (c->g52) MmUnmapIoSpace(c->g52, 0x1000);
    if (c->tlmm) MmUnmapIoSpace(c->tlmm, 0x4000);
    c->se = c->g17 = c->g52 = c->tlmm = NULL;
    return STATUS_SUCCESS;
}

NTSTATUS UaD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUART_CTX c = Ctx(Device);
    const SE_FREQ *f; ULONG div, fw, hw0, hw1;
    if (!c->supported) return STATUS_NOT_SUPPORTED;
    if (!PickFreq(c->baud, &f, &div)) { c->baud = 115200; (VOID)PickFreq(c->baud, &f, &div); }
    RcgSet(c, f);
    if (!ClockOn(c)) return STATUS_DEVICE_NOT_READY;      /* never touch an unclocked SE */
    fw = rd(c, GENI_FW_REVISION_RO); hw0 = rd(c, SE_HW_PARAM_0); hw1 = rd(c, SE_HW_PARAM_1);
    if (((fw >> 8) & 0xFF) != 2) { LOG("D0: SE6 fw %08X is not UART (proto %lu)", fw, (fw >> 8) & 0xFF); ClockOff(c); return STATUS_DEVICE_CONFIGURATION_ERROR; }
    c->txDepth = (hw0 >> 16) & 0x3F; c->rxDepth = (hw1 >> 16) & 0x3F;
    if (!c->txDepth) c->txDepth = 16;
    if (!c->rxDepth) c->rxDepth = 32;
    PinsSet(c, TRUE);
    if (!c->wordLen) { c->wordLen = 8; c->stopBits = STOP_BIT_1; c->parity = NO_PARITY; c->rts = TRUE;
                       c->flow.ControlHandShake = SERIAL_CTS_HANDSHAKE; c->flow.FlowReplace = SERIAL_RTS_HANDSHAKE; }
    GeniInit(c);
    wr(c, GENI_SER_M_CLK_CFG, (div << 4) | 1u);
    wr(c, GENI_SER_S_CLK_CFG, (div << 4) | 1u);
    RxFlush(c);
    c->rCount = c->cmdLeft = 0; c->txActive = FALSE;
    c->hwInit = TRUE;
    wr(c, SE_GENI_S_CMD0, UART_START_READ);
    LOG("D0 from D%d: fw %08X tx depth %lu rx depth %lu, baud %lu (SE %lu Hz /%lu), ios %08X",
        PreviousState - WdfPowerDeviceD0, fw, c->txDepth, c->rxDepth, c->baud, f->hz, div, rd(c, SE_GENI_IOS));
    return STATUS_SUCCESS;
}

NTSTATUS UaD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUART_CTX c = Ctx(Device);
    if (!c->hwInit) return STATUS_SUCCESS;
    WdfSpinLockAcquire(c->lock);
    c->hwInit = FALSE;
    c->rCount = c->cmdLeft = 0; c->txActive = FALSE;
    WdfSpinLockRelease(c->lock);
    GeniCancelM(c); GeniCancelS(c);
    wr(c, SE_GENI_M_IRQ_EN, 0); wr(c, SE_GENI_S_IRQ_EN, 0);
    wr(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFu); wr(c, SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFu);
    PinsSet(c, FALSE);
    ClockOff(c);
    LOG("D0 exit to D%d: rx %llu tx %llu bytes, isr %ld, overflow %ld, line errors %ld",
        TargetState - WdfPowerDeviceD0, c->rxBytes, c->txBytes, c->nIsr, c->nOverflow, c->nRxErr);
    return STATUS_SUCCESS;
}

NTSTATUS UaDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pp; WDF_OBJECT_ATTRIBUTES a; WDFDEVICE dev; PUART_CTX c;
    SERCX2_CONFIG sc; SERCX2_PIO_RECEIVE_CONFIG rc; SERCX2_PIO_TRANSMIT_CONFIG tc; NTSTATUS st;
    UNREFERENCED_PARAMETER(Driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pp);
    pp.EvtDevicePrepareHardware = UaPrepare; pp.EvtDeviceReleaseHardware = UaRelease;
    pp.EvtDeviceD0Entry = UaD0Entry; pp.EvtDeviceD0Exit = UaD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pp);
    st = SerCx2InitializeDeviceInit(DeviceInit);
    if (!NT_SUCCESS(st)) { LOG("SerCx2InitializeDeviceInit %08X", st); return st; }
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, UART_CTX);
    st = WdfDeviceCreate(&DeviceInit, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    c = Ctx(dev); c->dev = dev;
    st = WdfSpinLockCreate(WDF_NO_OBJECT_ATTRIBUTES, &c->lock);
    if (!NT_SUCCESS(st)) return st;
    SERCX2_CONFIG_INIT(&sc, UaApplyConfig, UaControl, UaPurgeFifos);
    sc.EvtSerCx2FileOpen = UaFileOpen; sc.EvtSerCx2FileClose = UaFileClose;
    st = SerCx2InitializeDevice(dev, &sc);
    if (!NT_SUCCESS(st)) { LOG("SerCx2InitializeDevice %08X", st); return st; }
    SERCX2_PIO_RECEIVE_CONFIG_INIT(&rc, UaRxRead, UaRxEnable, UaRxCancel);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, PIO_CTX);
    st = SerCx2PioReceiveCreate(dev, &rc, &a, &c->rx);
    if (!NT_SUCCESS(st)) { LOG("SerCx2PioReceiveCreate %08X", st); return st; }
    PioCtx(c->rx)->c = c;
    SERCX2_PIO_TRANSMIT_CONFIG_INIT(&tc, UaTxWrite, UaTxEnable, UaTxCancel);
    tc.EvtSerCx2PioTransmitDrainFifo = UaTxDrain; tc.EvtSerCx2PioTransmitCancelDrainFifo = UaTxCancelDrain;
    tc.EvtSerCx2PioTransmitPurgeFifo = UaTxPurge;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, PIO_CTX);
    st = SerCx2PioTransmitCreate(dev, &tc, &a, &c->tx);
    if (!NT_SUCCESS(st)) { LOG("SerCx2PioTransmitCreate %08X", st); return st; }
    PioCtx(c->tx)->c = c;
    LOG("device added (1.0.2.0)");
    return STATUS_SUCCESS;
}

VOID UaUnload(_In_ WDFDRIVER Driver) { UNREFERENCED_PARAMETER(Driver); }

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, UaDeviceAdd);
    cfg.EvtDriverUnload = UaUnload;
    cfg.DriverPoolTag = 'trU3';
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
