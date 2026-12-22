/*
 * ft3658spi.c - Poco F3 (alioth) FocalTech FT3658U touch over QUP0 SE4 GENI SPI, exposed as a HID touch screen.
 *
 * Binds ACPI\FTTS3658 (\_SB.TSC1) as a lower filter below mshidkmdf. QualcommPEP runs TSC1's DSDT D0 sequence
 * (LDO10C 3.0 V + LDO1C 1.8 V, GPIO39 irq input, GPIO33 reset low -> 100 ms -> high). The Mu-Silicium v4.2 DSDT
 * has no PEP entry for the SPI engine itself, so this driver votes the GCC QUP0 clocks and muxes gpio8-11 to
 * qup4 on its own, and never touches SE4 (0x990000) unless every needed GCC branch reports clock-on first
 * (an unclocked access raises an SError -> 0x124, as VIDEOCC did for the PEP).
 * GENI SPI programming is taken from woa-pipa nt36532spi (Linux spi-geni-qcom). FT3658U protocol from the
 * Xiaomi alioth kernel focaltech_spi.c / focaltech_core.c (firmware lives in the chip's flash: no download).
 * Diagnostics go to C:\f3dev\logs\ft3658.log (collected by the test loop) and DbgPrint.
 */
#include <ntddk.h>
#include <wdf.h>
#include <hidport.h>
#include <ntstrsafe.h>

/* ---------------- logging ---------------- */
static volatile LONG g_logLines;
static VOID FtLog(_In_z_ _Printf_format_string_ PCSTR fmt, ...)
{
    CHAR line[320]; size_t n = 0; va_list ap; LARGE_INTEGER now; TIME_FIELDS tf;
    KeQuerySystemTime(&now); ExSystemTimeToLocalTime(&now, &now); RtlTimeToTimeFields(&now, &tf);
    (VOID)RtlStringCbPrintfA(line, sizeof(line), "%02u:%02u:%02u.%03u ", tf.Hour, tf.Minute, tf.Second, tf.Milliseconds);
    (VOID)RtlStringCbLengthA(line, sizeof(line), &n);
    va_start(ap, fmt);
    (VOID)RtlStringCbVPrintfA(line + n, sizeof(line) - n - 2, fmt, ap);
    va_end(ap);
    (VOID)RtlStringCbCatA(line, sizeof(line), "\r\n");
    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "ft3658: %s", line);
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || InterlockedIncrement(&g_logLines) > 4000) return;
    {
        UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f3dev\\logs\\ft3658.log");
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
#define LOG(fmt, ...) FtLog(fmt, __VA_ARGS__)

/* ---------------- SoC addresses (SM8250) ---------------- */
#define SE4_PHYS        0x00990000ull   /* QUP0 SE4 (DSDT \_SB.SPI5 _CRS) */
#define SE4_LEN         0x4000u
#define GCC_PHYS        0x00100000ull
#define GCC_P17         (GCC_PHYS + 0x17000ull)
#define GCC_P23         (GCC_PHYS + 0x23000ull)
#define GCC_P52         (GCC_PHYS + 0x52000ull)
#define GCC_M_AHB_CBCR  0x004u          /* 0x17004 gcc_qupv3_wrap_0_m_ahb_clk */
#define GCC_S_AHB_CBCR  0x008u          /* 0x17008 gcc_qupv3_wrap_0_s_ahb_clk */
#define GCC_S4_CBCR     0x4CCu          /* 0x174CC gcc_qupv3_wrap0_s4_clk */
#define GCC_S4_RCGR     0x4D0u          /* 0x174D0 gcc_qupv3_wrap0_s4_clk_src (DFS) */
#define GCC_CORE_CBCR   0x000u          /* 0x23000 gcc_qupv3_wrap0_core_clk */
#define GCC_CORE2X_CBCR 0x008u          /* 0x23008 gcc_qupv3_wrap0_core_2x_clk */
#define GCC_VOTE        0x008u          /* 0x52008 APCS clock branch enable vote */
#define VOTE_BITS       ((1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 14))
#define CBCR_OFF        (1u << 31)
#define TLMM_SPI_PHYS   0x0F908000ull   /* gpio8..11 (NORTH tile), stride 0x1000 */
#define TLMM_RST_PHYS   0x0F521000ull   /* gpio33 reset (SOUTH) */
#define TLMM_IRQ_PHYS   0x0F527000ull   /* gpio39 irq (SOUTH) */

/* ---------------- GENI (see nt36532spi / spi-geni-qcom) ---------------- */
#define GENI_FORCE_DEFAULT_REG   0x020
#define GENI_OUTPUT_CTRL         0x024
#define GENI_CGC_CTRL            0x028
#define GENI_STATUS              0x040
#define GENI_SER_M_CLK_CFG       0x048
#define GENI_SER_S_CLK_CFG       0x04C
#define GENI_FW_REVISION_RO      0x068
#define GENI_CLK_SEL             0x07C
#define SE_GENI_BYTE_GRAN        0x254
#define SE_GENI_DMA_MODE_EN      0x258
#define SE_GENI_TX_PACKING_CFG0  0x260
#define SE_GENI_TX_PACKING_CFG1  0x264
#define SE_GENI_RX_PACKING_CFG0  0x284
#define SE_GENI_RX_PACKING_CFG1  0x288
#define SE_GENI_M_CMD0           0x600
#define SE_GENI_M_CMD_CTRL_REG   0x604
#define SE_GENI_M_IRQ_STATUS     0x610
#define SE_GENI_M_IRQ_EN         0x614
#define SE_GENI_M_IRQ_CLEAR      0x618
#define SE_GENI_S_IRQ_CLEAR      0x648
#define SE_GENI_TX_FIFOn         0x700
#define SE_GENI_RX_FIFOn         0x780
#define SE_GENI_TX_FIFO_STATUS   0x800
#define SE_GENI_RX_FIFO_STATUS   0x804
#define SE_GENI_RX_WATERMARK_REG 0x810
#define SE_GENI_RX_RFR_WATERMARK_REG 0x814
#define SE_GSI_EVENT_EN          0xE18
#define SE_IRQ_EN                0xE1C
#define SE_HW_PARAM_0            0xE24
#define SE_DMA_GENERAL_CFG       0xE30
#define SE_DMA_TX_IRQ_CLR        0xC44
#define SE_DMA_RX_IRQ_CLR        0xD44
#define SE_SPI_CPHA              0x224
#define SE_SPI_LOOPBACK          0x22C
#define SE_SPI_CPOL              0x230
#define SE_SPI_DEMUX_OUTPUT_INV  0x24C
#define SE_SPI_DEMUX_SEL         0x250
#define SE_SPI_TRANS_CFG         0x25C
#define SE_SPI_WORD_LEN          0x268
#define SE_SPI_TX_TRANS_LEN      0x26C
#define SE_SPI_RX_TRANS_LEN      0x270
#define SE_SPI_PRE_POST_CMD_DLY  0x274
#define M_CMD_DONE        (1u << 0)
#define M_CMD_ERR_MASK    (0x3Eu)
#define M_RX_FIFO_WM      (1u << 26)
#define M_RX_FIFO_LAST    (1u << 27)
#define M_TX_FIFO_WM      (1u << 30)
#define SPI_FULL_DUPLEX   3u
#define RX_FIFO_WC_MSK    0x01FFFFFFu
#define TX_FIFO_WC_MSK    0x0FFFFFFFu
#define FIFO_DEPTH        16u

/* ---------------- FocalTech ---------------- */
#define FT_READ_CMD   0xA0   /* 0x80 read | 0x20 CRC */
#define FT_DUMMY      3u
#define FT_REG_DATA   0x01
#define FT_REG_ID     0xA3
#define FT_REG_ID2    0x9F
#define FT_REG_FWVER  0xA6
#define FT_DATA_LEN   62u    /* FTS_TOUCH_DATA_LEN 63 - cmd byte */

/* ---------------- HID ---------------- */
#define MAX_CONTACTS 10
#define RID_TOUCH    1
#define RID_MAXCOUNT 2
#define LX 8639      /* raw FT coordinates are 1/8 pixel: 1080 x 2400 panel -> 8640 x 19200 */
#define LY 19199
#define PX 692       /* 6.67" 20:9 panel, 0.01 cm */
#define PY 1537
#pragma pack(push, 1)
typedef struct { UCHAR tip; UCHAR cid; USHORT x; USHORT y; } CONTACT;
typedef struct { UCHAR rid; CONTACT c[MAX_CONTACTS]; USHORT scan; UCHAR count; } TOUCH_REPORT;
#pragma pack(pop)
#define FINGER_COLL \
    0x05,0x0D, 0x09,0x22, 0xA1,0x02, \
      0x09,0x42, 0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x01, 0x81,0x02, \
      0x95,0x07, 0x81,0x03, \
      0x09,0x51, 0x75,0x08, 0x95,0x01, 0x25,0x0F, 0x81,0x02, \
      0x05,0x01, 0x75,0x10, 0x55,0x0E, 0x65,0x11, \
      0x09,0x30, 0x26,(LX & 0xFF),(LX >> 8), 0x46,(PX & 0xFF),(PX >> 8), 0x81,0x02, \
      0x09,0x31, 0x26,(LY & 0xFF),(LY >> 8), 0x46,(PY & 0xFF),(PY >> 8), 0x81,0x02, \
      0x55,0x00, 0x65,0x00, 0x35,0x00, 0x45,0x00, \
    0xC0
static const UCHAR g_ReportDesc[] = {
    0x05,0x0D, 0x09,0x04, 0xA1,0x01, 0x85,RID_TOUCH,
    FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL,
    FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL, FINGER_COLL,
    0x05,0x0D, 0x55,0x0C, 0x66,0x01,0x10, 0x47,0xFF,0xFF,0x00,0x00, 0x27,0xFF,0xFF,0x00,0x00,
    0x75,0x10, 0x95,0x01, 0x09,0x56, 0x81,0x02,
    0x55,0x00, 0x66,0x00,0x00, 0x45,0x00,
    0x09,0x54, 0x15,0x00, 0x25,0x7F, 0x75,0x08, 0x95,0x01, 0x81,0x02,
    0x85,RID_MAXCOUNT, 0x09,0x55, 0x25,MAX_CONTACTS, 0x75,0x08, 0x95,0x01, 0xB1,0x02,
    0xC0
};
static const HID_DESCRIPTOR g_HidDesc = {
    sizeof(HID_DESCRIPTOR), 0x21, 0x0100, 0x00, 0x01, { 0x22, sizeof(g_ReportDesc) }
};

typedef struct _DEV_CTX {
    PUCHAR se, g17, g23, g52, tSpi, tRst, tIrq;
    WDFWAITLOCK ioLock;
    WDFTIMER poll;
    WDFQUEUE readQ;
    WDFINTERRUPT irq;
    BOOLEAN ready, irqConnected;
    volatile BOOLEAN polling;
    USHORT scan; ULONGLONG lastScanTime;
    UCHAR down[MAX_CONTACTS]; USHORT lx[MAX_CONTACTS], ly[MAX_CONTACTS];
    ULONG maxSeenX, maxSeenY, failRun, logTouches, lastStatus;
    ULONG hbPolls, hbReads, hbFail, hbReports, hbDropped, hbTouch;
    LONG volatile hbIrq, irqTotal;
    ULONGLONG lastHb;
} DEV_CTX, *PDEV_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEV_CTX, GetCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD FtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE FtPrepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE FtRelease;
EVT_WDF_DEVICE_D0_ENTRY FtD0Entry;
EVT_WDF_DEVICE_D0_EXIT FtD0Exit;
EVT_WDF_TIMER FtPoll;
EVT_WDF_INTERRUPT_ISR FtIsr;
EVT_WDF_INTERRUPT_WORKITEM FtIrqWork;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL FtIoctl;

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

/* CBCR bit 1 = HW_CTL: the branch is hardware-gated on demand and CLK_OFF only means "idle" (run 4: s_ahb read
 * 80000002 with its vote set). Linux clk-branch skips the halt check in that mode; so do we. */
static ULONG CbcrOff(_In_ ULONG v) { return ((v & CBCR_OFF) && !(v & 2u)) ? 1u : 0u; }

/* GCC is always clocked, so reading/voting it is safe. Returns TRUE only when every branch SE4 needs is on. */
static BOOLEAN ClocksOn(_Inout_ PDEV_CTX c)
{
    ULONG v = R32(c->g52, GCC_VOTE), i, m = 0, s = 0, s4 = 0, co = 0, c2 = 0;
    LOG("gcc vote 0x52008=%08X (need %08X) cbcr m_ahb=%08X s_ahb=%08X core=%08X core2x=%08X s4=%08X rcg=%08X/%08X dfs0=%08X",
        v, VOTE_BITS, R32(c->g17, GCC_M_AHB_CBCR), R32(c->g17, GCC_S_AHB_CBCR), R32(c->g23, GCC_CORE_CBCR),
        R32(c->g23, GCC_CORE2X_CBCR), R32(c->g17, GCC_S4_CBCR), R32(c->g17, GCC_S4_RCGR), R32(c->g17, GCC_S4_RCGR + 4),
        R32(c->g17, GCC_S4_RCGR + 0x1C));
    if ((v & VOTE_BITS) != VOTE_BITS) W32(c->g52, GCC_VOTE, v | VOTE_BITS);
    for (i = 0; i < 2000; i++) {
        m = R32(c->g17, GCC_M_AHB_CBCR); s = R32(c->g17, GCC_S_AHB_CBCR); s4 = R32(c->g17, GCC_S4_CBCR);
        co = R32(c->g23, GCC_CORE_CBCR); c2 = R32(c->g23, GCC_CORE2X_CBCR);
        if (!(CbcrOff(m) | CbcrOff(s) | CbcrOff(s4) | CbcrOff(co) | CbcrOff(c2))) break;
        KeStallExecutionProcessor(10);
    }
    LOG("after vote (%lu polls): vote=%08X m_ahb=%08X s_ahb=%08X core=%08X core2x=%08X s4=%08X",
        i, R32(c->g52, GCC_VOTE), m, s, co, c2, s4);
    return !(CbcrOff(m) | CbcrOff(s) | CbcrOff(s4) | CbcrOff(co) | CbcrOff(c2));
}

/* TLMM cfg: [1:0] pull, [5:2] func, [8:6] drive (mA/2-1), [9] OE. qup4 = func 1, 6 mA, no pull (alioth dts). */
static VOID PinsMux(_Inout_ PDEV_CTX c)
{
    ULONG p;
    for (p = 0; p < 4; p++) {
        ULONG cfg = R32(c->tSpi, p * 0x1000u);
        if (((cfg >> 2) & 0xF) != 1u) W32(c->tSpi, p * 0x1000u, (1u << 2) | (2u << 6));
        LOG("gpio%lu cfg %08X -> %08X", 8 + p, cfg, R32(c->tSpi, p * 0x1000u));
    }
    LOG("gpio33 (rst) cfg=%08X io=%08X  gpio39 (irq) cfg=%08X io=%08X",
        R32(c->tRst, 0), R32(c->tRst, 4), R32(c->tIrq, 0), R32(c->tIrq, 4));
}

/* Manual reset through gpio33 (normally done by the PEP from TSC1's D0 package). */
static VOID ChipReset(_Inout_ PDEV_CTX c)
{
    W32(c->tRst, 0, (1u << 9) | (0u << 6));   /* gpio, output, 2 mA, no pull */
    W32(c->tRst, 4, 0); SleepMs(5);
    W32(c->tRst, 4, 2); SleepMs(250);
    LOG("manual reset done: gpio33 cfg=%08X io=%08X", R32(c->tRst, 0), R32(c->tRst, 4));
}

static VOID GeniPacking8(_In_ PDEV_CTX c)
{
    ULONG cfg[4] = { 0 }, i, idx = 7, cfg0, cfg1;
    for (i = 0; i < 4; i++) { cfg[i] = (idx << 5) | (1u << 4) | (7u << 1); idx = ((i + 1) * 8) + 7; }
    cfg[3] |= 1u;
    cfg0 = cfg[0] | (cfg[1] << 10); cfg1 = cfg[2] | (cfg[3] << 10);
    wr(c, SE_GENI_TX_PACKING_CFG0, cfg0); wr(c, SE_GENI_TX_PACKING_CFG1, cfg1);
    wr(c, SE_GENI_RX_PACKING_CFG0, cfg0); wr(c, SE_GENI_RX_PACKING_CFG1, cfg1);
    wr(c, SE_GENI_BYTE_GRAN, 0);
}

static NTSTATUS GeniInit(_In_ PDEV_CTX c)
{
    ULONG fw = rd(c, GENI_FW_REVISION_RO), proto = (fw >> 8) & 0xFF, hw0 = rd(c, SE_HW_PARAM_0);
    LOG("SE4 fw_rev=%08X proto=%lu hw_param0=%08X status=%08X clk_sel=%08X m_clk=%08X",
        fw, proto, hw0, rd(c, GENI_STATUS), rd(c, GENI_CLK_SEL), rd(c, GENI_SER_M_CLK_CFG));
    if (proto != 1) { LOG("SE4 is not loaded with SPI firmware - stop"); return STATUS_DEVICE_CONFIGURATION_ERROR; }
    wr(c, GENI_CGC_CTRL, rd(c, GENI_CGC_CTRL) | 0x7F);
    wr(c, SE_DMA_GENERAL_CFG, rd(c, SE_DMA_GENERAL_CFG) | 0xFu);
    wr(c, GENI_OUTPUT_CTRL, 0x7F);
    wr(c, GENI_FORCE_DEFAULT_REG, 1);
    wr(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF); wr(c, SE_GENI_S_IRQ_CLEAR, 0xFFFFFFFF);
    wr(c, SE_DMA_TX_IRQ_CLR, 0xFFFFFFFF); wr(c, SE_DMA_RX_IRQ_CLR, 0xFFFFFFFF);
    wr(c, SE_GENI_RX_WATERMARK_REG, 1);
    wr(c, SE_GENI_RX_RFR_WATERMARK_REG, 14);
    wr(c, SE_GSI_EVENT_EN, 0);
    wr(c, SE_GENI_DMA_MODE_EN, rd(c, SE_GENI_DMA_MODE_EN) & ~1u);
    wr(c, SE_IRQ_EN, rd(c, SE_IRQ_EN) | (1u << 2) | (1u << 3));
    wr(c, SE_GENI_M_IRQ_EN, rd(c, SE_GENI_M_IRQ_EN) | M_CMD_DONE | M_CMD_ERR_MASK | M_RX_FIFO_WM | M_RX_FIFO_LAST | M_TX_FIFO_WM);
    wr(c, SE_SPI_LOOPBACK, 0);
    wr(c, SE_SPI_DEMUX_SEL, 0);
    wr(c, SE_SPI_DEMUX_OUTPUT_INV, 0);
    wr(c, SE_SPI_CPHA, 0);                       /* mode 0 (DSDT: ClockPolarityLow, ClockPhaseFirst) */
    wr(c, SE_SPI_CPOL, 0);
    wr(c, SE_SPI_WORD_LEN, 8 - 4);
    wr(c, SE_SPI_TRANS_CFG, rd(c, SE_SPI_TRANS_CFG) & ~(1u << 1));
    wr(c, SE_SPI_PRE_POST_CMD_DLY, 0);
    GeniPacking8(c);
    wr(c, GENI_CLK_SEL, 0);                      /* DFS level 0 (19.2 MHz on pipa) */
    wr(c, GENI_SER_M_CLK_CFG, (4u << 4) | 1u);   /* /4 -> 4.8 MHz, below the DSDT's 8 MHz */
    wr(c, GENI_SER_S_CLK_CFG, (4u << 4) | 1u);
    LOG("SE4 init done: m_clk=%08X trans_cfg=%08X word_len=%08X", rd(c, GENI_SER_M_CLK_CFG), rd(c, SE_SPI_TRANS_CFG), rd(c, SE_SPI_WORD_LEN));
    return STATUS_SUCCESS;
}

/* Polled full-duplex transfer, CS held for the whole transfer. */
static NTSTATUS GeniXfer(_In_ PDEV_CTX c, _In_reads_bytes_(len) const UCHAR *tx, _Out_writes_bytes_(len) UCHAR *rx, _In_ ULONG len)
{
    ULONG txw = 0, words = (len + 3) / 4, got = 0, st, spin = 0;
    wr(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF);
    wr(c, SE_SPI_TX_TRANS_LEN, len);
    wr(c, SE_SPI_RX_TRANS_LEN, len);
    wr(c, SE_GENI_M_CMD0, SPI_FULL_DUPLEX << 27);
    for (;;) {
        while (txw < words && (rd(c, SE_GENI_TX_FIFO_STATUS) & TX_FIFO_WC_MSK) < FIFO_DEPTH - 1) {
            ULONG w = 0, b;
            for (b = 0; b < 4 && txw * 4 + b < len; b++) w |= (ULONG)tx[txw * 4 + b] << (8 * b);
            wr(c, SE_GENI_TX_FIFOn, w); txw++;
        }
        st = rd(c, SE_GENI_M_IRQ_STATUS);
        {
            ULONG wc = rd(c, SE_GENI_RX_FIFO_STATUS) & RX_FIFO_WC_MSK, k;
            for (k = 0; k < wc; k++) {
                ULONG w = rd(c, SE_GENI_RX_FIFOn), b;
                for (b = 0; b < 4 && got < len; b++, got++) rx[got] = (UCHAR)(w >> (8 * b));
            }
            if (st & (M_RX_FIFO_WM | M_RX_FIFO_LAST)) wr(c, SE_GENI_M_IRQ_CLEAR, st & (M_RX_FIFO_WM | M_RX_FIFO_LAST));
        }
        if (st & M_TX_FIFO_WM) wr(c, SE_GENI_M_IRQ_CLEAR, M_TX_FIFO_WM);
        if (st & M_CMD_ERR_MASK) { wr(c, SE_GENI_M_IRQ_CLEAR, st); c->lastStatus = st; return STATUS_IO_DEVICE_ERROR; }
        if ((st & M_CMD_DONE) && txw >= words && got >= len) { wr(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF); return STATUS_SUCCESS; }
        if (++spin > 200000) break;
        KeStallExecutionProcessor(1);
    }
    LOG("xfer timeout len=%lu txw=%lu got=%lu m_irq=%08X rxfs=%08X txfs=%08X", len, txw, got,
        rd(c, SE_GENI_M_IRQ_STATUS), rd(c, SE_GENI_RX_FIFO_STATUS), rd(c, SE_GENI_TX_FIFO_STATUS));
    wr(c, SE_GENI_M_CMD_CTRL_REG, 1u << 2);   /* abort */
    KeStallExecutionProcessor(100);
    wr(c, SE_GENI_M_IRQ_CLEAR, 0xFFFFFFFF);
    return STATUS_IO_TIMEOUT;
}

static USHORT Crc16(_In_reads_bytes_(n) const UCHAR *d, _In_ ULONG n)
{
    USHORT crc = 0xFFFF; ULONG i, j;
    for (i = 0; i < n; i++) { crc ^= d[i]; for (j = 0; j < 8; j++) crc = (crc & 1) ? (USHORT)((crc >> 1) ^ 0x8408) : (USHORT)(crc >> 1); }
    return crc;
}

/* FocalTech SPI read: [reg, 0xA0, lenH, lenL, 3 dummy] then len data + CRC16 (LSB first). */
static NTSTATUS FtRead(_Inout_ PDEV_CTX c, _In_ UCHAR reg, _Out_writes_bytes_(n) UCHAR *out, _In_ ULONG n)
{
    UCHAR tx[96], rx[96]; ULONG dp = 4 + FT_DUMMY, total = dp + n + 2, i; NTSTATUS st = STATUS_UNSUCCESSFUL;
    if (n == 0 || total > sizeof(tx)) return STATUS_INVALID_PARAMETER;
    for (i = 0; i < 3; i++) {
        RtlZeroMemory(tx, total); RtlZeroMemory(rx, total);
        tx[0] = reg; tx[1] = FT_READ_CMD; tx[2] = (UCHAR)(n >> 8); tx[3] = (UCHAR)n;
        st = GeniXfer(c, tx, rx, total);
        c->lastStatus = rx[3];
        if (NT_SUCCESS(st) && (rx[3] & 0xA0) == 0) {
            USHORT crc = Crc16(&rx[dp], n), got = (USHORT)((rx[dp + n + 1] << 8) | rx[dp + n]);
            if (crc == got) { RtlCopyMemory(out, &rx[dp], n); KeStallExecutionProcessor(150); return STATUS_SUCCESS; }
            st = STATUS_CRC_ERROR;
        } else if (NT_SUCCESS(st)) st = STATUS_DEVICE_BUSY;
        KeStallExecutionProcessor(150);
    }
    RtlCopyMemory(out, &rx[dp], n);   /* raw bytes for diagnostics */
    return st;
}

static NTSTATUS FtWriteReg(_Inout_ PDEV_CTX c, _In_ UCHAR reg, _In_ UCHAR val)
{
    UCHAR tx[8] = { reg, 0x00, 0x00, 0x01, 0, 0, 0, val }, rx[8]; ULONG i; NTSTATUS st = STATUS_UNSUCCESSFUL;
    for (i = 0; i < 3; i++) {
        st = GeniXfer(c, tx, rx, sizeof(tx));
        KeStallExecutionProcessor(150);
        if (NT_SUCCESS(st) && (rx[3] & 0xA0) == 0) return STATUS_SUCCESS;
        if (NT_SUCCESS(st)) st = STATUS_DEVICE_BUSY;
    }
    return st;
}

static BOOLEAN ReadIds(_Inout_ PDEV_CTX c)
{
    UCHAR id = 0, id2 = 0, ver = 0; NTSTATUS s1, s2, s3;
    s1 = FtRead(c, FT_REG_ID, &id, 1); s2 = FtRead(c, FT_REG_ID2, &id2, 1); s3 = FtRead(c, FT_REG_FWVER, &ver, 1);
    LOG("chip id A3=%02X (%08X) 9F=%02X (%08X) fwver A6=%02X (%08X) status=%02X", id, s1, id2, s2, ver, s3, c->lastStatus);
    return NT_SUCCESS(s1) && id == 0x56;
}

static NTSTATUS CopyOut(_In_ WDFREQUEST r, _In_reads_bytes_(len) const VOID *src, _In_ size_t len)
{
    WDFMEMORY m; size_t cap; NTSTATUS st = WdfRequestRetrieveOutputMemory(r, &m);
    if (!NT_SUCCESS(st)) return st;
    WdfMemoryGetBuffer(m, &cap);
    if (cap < len) return STATUS_INVALID_BUFFER_SIZE;
    st = WdfMemoryCopyFromBuffer(m, 0, (PVOID)src, len);
    if (NT_SUCCESS(st)) WdfRequestSetInformation(r, len);
    return st;
}

static VOID SendReport(_Inout_ PDEV_CTX c, _In_ const TOUCH_REPORT *rep)
{
    WDFREQUEST r; NTSTATUS st;
    if (!NT_SUCCESS(WdfIoQueueRetrieveNextRequest(c->readQ, &r))) { c->hbDropped++; return; }
    c->hbReports++;
    st = CopyOut(r, rep, sizeof(*rep));
    WdfRequestComplete(r, st);
}

static USHORT ScanTime(_Inout_ PDEV_CTX c)
{
    ULONGLONG now = KeQueryInterruptTime(), d;
    d = (c->lastScanTime == 0 || now <= c->lastScanTime) ? 100 : (now - c->lastScanTime) / 1000ULL;
    if (d < 10) d = 10; else if (d > 65535) d = 65535;
    c->lastScanTime = now; c->scan = (USHORT)(c->scan + (USHORT)d);
    return c->scan;
}

static VOID LiftAll(_Inout_ PDEV_CTX c)
{
    TOUCH_REPORT rep; ULONG k, m = 0;
    RtlZeroMemory(&rep, sizeof(rep)); rep.rid = RID_TOUCH;
    for (k = 0; k < MAX_CONTACTS; k++)
        if (c->down[k]) { rep.c[m].cid = (UCHAR)k; rep.c[m].x = c->lx[k]; rep.c[m].y = c->ly[k]; m++; c->down[k] = 0; }
    if (m) { rep.count = (UCHAR)m; rep.scan = ScanTime(c); SendReport(c, &rep); }
}

/* Caller holds ioLock. Reads one FT frame and reports it. */
static VOID ServiceTouch(_Inout_ PDEV_CTX c)
{
    UCHAR b[1 + FT_DATA_LEN]; TOUCH_REPORT rep; BOOLEAN seen[MAX_CONTACTS] = { 0 }; ULONG i, m = 0, pts; NTSTATUS st;
    if (!c->ready) return;
    c->hbReads++;
    b[0] = FT_REG_DATA;
    st = FtRead(c, FT_REG_DATA, b + 1, FT_DATA_LEN);
    if (!NT_SUCCESS(st)) {
        c->hbFail++;
        if (++c->failRun == 50) { LOG("50 failed frames in a row (st=%08X status=%02X) - releasing contacts", st, c->lastStatus); LiftAll(c); }
        return;
    }
    pts = b[2] & 0x0F;
    if (pts == 0x0F && b[3] == 0xFF && b[4] == 0xFF && b[5] == 0xFF && b[6] == 0xFF) {   /* chip needs recovery */
        if (++c->failRun == 50) { LOG("touch buffer all FF (chip reset?)"); LiftAll(c); }
        return;
    }
    c->failRun = 0;
    if (pts > MAX_CONTACTS) return;
    RtlZeroMemory(&rep, sizeof(rep)); rep.rid = RID_TOUCH;
    for (i = 0; i < MAX_CONTACTS; i++) {
        ULONG base = 6 * i, id = b[5 + base] >> 4, flag = b[3 + base] >> 6;
        USHORT x, y;
        if (id >= MAX_CONTACTS) break;
        x = (USHORT)(((b[3 + base] & 0x0F) << 11) + (b[4 + base] << 3) + ((b[7 + base] & 0xE0) >> 5));
        y = (USHORT)(((b[5 + base] & 0x0F) << 11) + (b[6 + base] << 3) + ((b[7 + base] & 0x1C) >> 2));
        if (x > c->maxSeenX) c->maxSeenX = x;
        if (y > c->maxSeenY) c->maxSeenY = y;
        if (x > LX) x = LX;
        if (y > LY) y = LY;
        seen[id] = TRUE;
        if (flag == 0 || flag == 2) {
            if (!c->down[id] && c->logTouches < 40) { c->logTouches++; LOG("down id=%lu x=%u y=%u pts=%lu", id, x, y, pts); }
            rep.c[m].tip = 1; rep.c[m].cid = (UCHAR)id; rep.c[m].x = x; rep.c[m].y = y; m++;
            c->down[id] = 1; c->lx[id] = x; c->ly[id] = y; c->hbTouch++;
        } else if (c->down[id]) {
            rep.c[m].cid = (UCHAR)id; rep.c[m].x = x; rep.c[m].y = y; m++; c->down[id] = 0;
        }
    }
    for (i = 0; i < MAX_CONTACTS && m < MAX_CONTACTS; i++)
        if (c->down[i] && !seen[i]) { rep.c[m].cid = (UCHAR)i; rep.c[m].x = c->lx[i]; rep.c[m].y = c->ly[i]; m++; c->down[i] = 0; }
    if (m) { rep.count = (UCHAR)m; rep.scan = ScanTime(c); SendReport(c, &rep); }
}

static VOID Heartbeat(_Inout_ PDEV_CTX c)
{
    ULONGLONG now = KeQueryInterruptTime();
    if (now - c->lastHb < 30ULL * 10000000ULL) return;
    c->lastHb = now;
    LOG("hb polls=%lu reads=%lu fail=%lu irq=%ld touch=%lu reports=%lu dropped=%lu maxseen x=%lu y=%lu status=%02X",
        c->hbPolls, c->hbReads, c->hbFail, c->hbIrq, c->hbTouch, c->hbReports, c->hbDropped, c->maxSeenX, c->maxSeenY, c->lastStatus);
    c->hbPolls = c->hbReads = c->hbFail = c->hbReports = c->hbDropped = c->hbTouch = 0; InterlockedExchange(&c->hbIrq, 0);
}

_Use_decl_annotations_
VOID FtPoll(WDFTIMER t)
{
    PDEV_CTX c = GetCtx(WdfTimerGetParentObject(t));
    if (!c->polling) return;
    WdfWaitLockAcquire(c->ioLock, NULL);
    c->hbPolls++;
    ServiceTouch(c);
    Heartbeat(c);
    WdfWaitLockRelease(c->ioLock);
    /* the IRQ drives reporting once it is seen working; the timer stays as a slow safety net */
    if (c->polling) WdfTimerStart(t, WDF_REL_TIMEOUT_IN_MS(c->irqTotal > 20 ? 100 : 10));
}

_Use_decl_annotations_
BOOLEAN FtIsr(WDFINTERRUPT i, ULONG msg)
{
    PDEV_CTX c = GetCtx(WdfInterruptGetDevice(i));
    UNREFERENCED_PARAMETER(msg);
    InterlockedIncrement(&c->hbIrq); InterlockedIncrement(&c->irqTotal);
    if (c->ready) WdfInterruptQueueWorkItemForIsr(i);
    return TRUE;
}

_Use_decl_annotations_
VOID FtIrqWork(WDFINTERRUPT i, WDFOBJECT o)
{
    PDEV_CTX c = GetCtx(WdfInterruptGetDevice(i));
    UNREFERENCED_PARAMETER(o);
    if (!c->polling) return;
    WdfWaitLockAcquire(c->ioLock, NULL);
    ServiceTouch(c);
    WdfWaitLockRelease(c->ioLock);
}

_Use_decl_annotations_
VOID FtIoctl(WDFQUEUE q, WDFREQUEST r, size_t outLen, size_t inLen, ULONG code)
{
    PDEV_CTX c = GetCtx(WdfIoQueueGetDevice(q)); NTSTATUS st;
    UNREFERENCED_PARAMETER(outLen); UNREFERENCED_PARAMETER(inLen);
    switch (code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR: st = CopyOut(r, &g_HidDesc, sizeof(g_HidDesc)); break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR: st = CopyOut(r, g_ReportDesc, sizeof(g_ReportDesc)); break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES: {
        HID_DEVICE_ATTRIBUTES a = { sizeof(a), 0x2808 /* FocalTech */, 0x3658, 0x0001 };
        st = CopyOut(r, &a, sizeof(a)); break; }
    case IOCTL_HID_READ_REPORT:
        st = WdfRequestForwardToIoQueue(r, c->readQ);
        if (NT_SUCCESS(st)) return;
        break;
    case IOCTL_HID_GET_FEATURE: {
        WDFMEMORY om; UCHAR *ob; size_t ol;
        st = WdfRequestRetrieveOutputMemory(r, &om);
        if (NT_SUCCESS(st)) {
            ob = (UCHAR *)WdfMemoryGetBuffer(om, &ol);
            if (ol >= 2 && ob[0] == RID_MAXCOUNT) { ob[1] = MAX_CONTACTS; WdfRequestSetInformation(r, 2); st = STATUS_SUCCESS; }
            else st = STATUS_INVALID_PARAMETER;
        }
        break; }
    case IOCTL_HID_GET_STRING: {
        static const WCHAR name[] = L"Poco F3 Touch Screen (FT3658U)";
        st = CopyOut(r, name, sizeof(name)); break; }
    case IOCTL_HID_SET_FEATURE:
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
        st = STATUS_SUCCESS; break;
    default:   /* incl. IOCTL_HID_SEND_IDLE_NOTIFICATION_REQUEST: no selective suspend */
        st = STATUS_NOT_SUPPORTED; break;
    }
    WdfRequestComplete(r, st);
}

_Use_decl_annotations_
NTSTATUS FtPrepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST xl)
{
    PDEV_CTX c = GetCtx(dev); ULONG i, n = WdfCmResourceListGetCount(xl); NTSTATUS st;
    LOG("prepare: %lu resources", n);
    for (i = 0; i < n; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(xl, i), rr = WdfCmResourceListGetDescriptor(raw, i);
        LOG("  res %lu type=%u flags=%04X", i, r->Type, r->Flags);
        if (r->Type == CmResourceTypeInterrupt && !c->irq) {
            WDF_INTERRUPT_CONFIG ic;
            WDF_INTERRUPT_CONFIG_INIT(&ic, FtIsr, NULL);
            ic.InterruptRaw = rr; ic.InterruptTranslated = r;
            ic.AutomaticSerialization = FALSE; ic.PassiveHandling = TRUE; ic.EvtInterruptWorkItem = FtIrqWork;
            st = WdfInterruptCreate(dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &c->irq);
            if (!NT_SUCCESS(st)) { ic.PassiveHandling = FALSE; st = WdfInterruptCreate(dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &c->irq); }
            c->irqConnected = NT_SUCCESS(st);
            LOG("  touch irq vec=%lX latched=%lu create st=%08X passive=%lu", r->u.Interrupt.Vector,
                (ULONG)((r->Flags & CM_RESOURCE_INTERRUPT_LATCHED) != 0), st, (ULONG)ic.PassiveHandling);
        }
    }
    c->g17 = MapPhys(GCC_P17, PAGE_SIZE); c->g23 = MapPhys(GCC_P23, PAGE_SIZE); c->g52 = MapPhys(GCC_P52, PAGE_SIZE);
    c->tSpi = MapPhys(TLMM_SPI_PHYS, 4 * PAGE_SIZE); c->tRst = MapPhys(TLMM_RST_PHYS, PAGE_SIZE); c->tIrq = MapPhys(TLMM_IRQ_PHYS, PAGE_SIZE);
    c->se = MapPhys(SE4_PHYS, SE4_LEN);
    LOG("maps gcc %p %p %p tlmm %p %p %p se4 %p", c->g17, c->g23, c->g52, c->tSpi, c->tRst, c->tIrq, c->se);
    return STATUS_SUCCESS;   /* never fail start: the HID stack and the rest of the system must not care */
}

_Use_decl_annotations_
NTSTATUS FtRelease(WDFDEVICE dev, WDFCMRESLIST xl)
{
    PDEV_CTX c = GetCtx(dev);
    UNREFERENCED_PARAMETER(xl);
    c->polling = FALSE;
    if (c->poll) WdfTimerStop(c->poll, TRUE);
    WdfWaitLockAcquire(c->ioLock, NULL);
    c->ready = FALSE;
    WdfWaitLockRelease(c->ioLock);
    if (c->se) MmUnmapIoSpace(c->se, SE4_LEN);
    if (c->g17) MmUnmapIoSpace(c->g17, PAGE_SIZE);
    if (c->g23) MmUnmapIoSpace(c->g23, PAGE_SIZE);
    if (c->g52) MmUnmapIoSpace(c->g52, PAGE_SIZE);
    if (c->tSpi) MmUnmapIoSpace(c->tSpi, 4 * PAGE_SIZE);
    if (c->tRst) MmUnmapIoSpace(c->tRst, PAGE_SIZE);
    if (c->tIrq) MmUnmapIoSpace(c->tIrq, PAGE_SIZE);
    c->se = c->g17 = c->g23 = c->g52 = c->tSpi = c->tRst = c->tIrq = NULL;
    return STATUS_SUCCESS;
}

/* Caller holds ioLock. */
static VOID BringUp(_Inout_ PDEV_CTX c)
{
    ULONG tries;
    c->ready = FALSE;
    if (!c->se || !c->g17 || !c->g23 || !c->g52 || !c->tSpi || !c->tRst || !c->tIrq) { LOG("mapping missing - stop"); return; }
    if (!ClocksOn(c)) { LOG("QUP0 SE4 clocks not on - NOT touching SE4"); return; }
    PinsMux(c);
    if (!NT_SUCCESS(GeniInit(c))) return;
    /* QualcommPEP rejects TSC1's D0 package (its vrm graph only knows pipa's L4B), so it never releases reset:
     * rails come from its TouchKeepOn vote, the reset pulse is ours (run 5: gpio33 was a low input). */
    ChipReset(c);
    for (tries = 0; tries < 4; tries++) {
        if (ReadIds(c)) { c->ready = TRUE; break; }
        if (tries == 1) ChipReset(c); else SleepMs(300);
    }
    if (!c->ready) { LOG("FT3658 not answering - touch disabled"); return; }
    {
        UCHAR b[1 + FT_DATA_LEN]; NTSTATUS st = FtRead(c, FT_REG_DATA, b + 1, FT_DATA_LEN);
        LOG("first frame st=%08X: %02X %02X %02X %02X %02X %02X %02X %02X", st, b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8]);
    }
    RtlZeroMemory(c->down, sizeof(c->down));
    c->failRun = 0; c->lastScanTime = KeQueryInterruptTime(); c->lastHb = c->lastScanTime;
}

_Use_decl_annotations_
NTSTATUS FtD0Entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE prev)
{
    PDEV_CTX c = GetCtx(dev);
    LOG("D0 entry (from D%d) irq=%lu", (int)prev - 1, (ULONG)c->irqConnected);
    WdfWaitLockAcquire(c->ioLock, NULL);
    BringUp(c);
    WdfWaitLockRelease(c->ioLock);
    if (c->ready) {
        c->polling = TRUE;
        if (c->poll) WdfTimerStart(c->poll, WDF_REL_TIMEOUT_IN_MS(50));
        LOG("touch ready - polling started");
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS FtD0Exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE target)
{
    PDEV_CTX c = GetCtx(dev);
    LOG("D0 exit -> D%d", (int)target - 1);
    c->polling = FALSE;
    if (c->poll) WdfTimerStop(c->poll, TRUE);
    WdfWaitLockAcquire(c->ioLock, NULL);
    LiftAll(c);
    c->ready = FALSE;
    WdfWaitLockRelease(c->ioLock);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS FtDeviceAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp; WDF_OBJECT_ATTRIBUTES a; WDFDEVICE dev; NTSTATUS st; PDEV_CTX c;
    WDF_TIMER_CONFIG tc; WDF_IO_QUEUE_CONFIG qc; WDFQUEUE q;
    UNREFERENCED_PARAMETER(drv);
    WdfFdoInitSetFilter(init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = FtPrepare; pnp.EvtDeviceReleaseHardware = FtRelease;
    pnp.EvtDeviceD0Entry = FtD0Entry; pnp.EvtDeviceD0Exit = FtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, DEV_CTX);
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) { LOG("WdfDeviceCreate %08X", st); return st; }
    c = GetCtx(dev);
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = dev;
    st = WdfWaitLockCreate(&a, &c->ioLock);
    if (!NT_SUCCESS(st)) return st;
    WDF_TIMER_CONFIG_INIT(&tc, FtPoll); tc.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = dev; a.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfTimerCreate(&tc, &a, &c->poll);
    if (!NT_SUCCESS(st)) { LOG("timer create %08X", st); c->poll = NULL; }
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoInternalDeviceControl = FtIoctl;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &q);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual); qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &c->readQ);
    LOG("device added st=%08X", st);
    return st;
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, FtDeviceAdd);
    return WdfDriverCreate(drv, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
