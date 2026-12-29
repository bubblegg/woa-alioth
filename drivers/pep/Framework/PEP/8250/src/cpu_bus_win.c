/*
 * SM8250 CPU-driven memory scaling (r76).
 *
 * Linux sm8250 ties two memory-side votes to every CPU operating point (sm8250.dtsi cpuN_opp_table,
 * opp-peak-kBps = <DDR L3>; CPU nodes: interconnects = <gem_noc MASTER_AMPSS_M0 -> mc_virt SLAVE_EBI_CH0>,
 * <epss_l3 MASTER_OSM_L3_APPS -> SLAVE_OSM_L3>):
 *   - DDR: a peak-bandwidth vote on chm_apps -> qns_llcc -> llcc_mc -> ebi (BCMs SH*, MC0, ACV) through RPMh,
 *   - L3:  the EPSS L3 block (0x18590000, Linux osm-l3.c "qcom,epss-l3") perf_state register +0x320, row picked
 *          as the lowest LUT frequency >= peak kBps * 1000 / 32 (buswidth 32).
 * The vote is the maximum over the three CPU domains of the OPP row at or below each domain's requested clock.
 * Without this the CPUs ride on whatever other clients voted for DDR, and L3 stays where UEFI left it.
 *
 * cpu_bus_note() runs from the EPSS transport at <= DISPATCH_LEVEL: L3 is written there (one MMIO write),
 * a DDR raise queues the work item at once, a DDR drop is deferred by CPU_BUS_DROP_MS so short dips do not
 * cost an RPMh transaction each. The work item (PASSIVE) owns all RPMh traffic.
 *
 * DcvsConfig switches (device key, read at prepare): CpuBusL3 (default 1), CpuBusDdr (default 1).
 */
#include "cpu_bus_win.h"
#include "hw_backend.h"
#include "hw_backend_windows_wdf.h"
#include "lpi.h"
#include "trace.h"
#include "cpu_bus_win.tmh"

#define CPU_BUS_DOMAINS     3u
#define L3_BASE             0x18590000ull
#define L3_BYTES            0x1000u
#define L3_FREQ_LUT         0x100u
#define L3_PERF_STATE       0x320u
#define L3_LUT_ROWS         40u
#define L3_XO_HZ            19200000u
#define L3_ALT_HZ           300000000u      /* GPLL0 / 2 (Linux osm-l3.c: alternate clock / CLK_HW_DIV) */
#define L3_BUSWIDTH         32u
#define CPU_BUS_DROP_MS     50
#define CPU_BUS_CLIENT      "\\_SB.PEP0#CPUBW"
#define CPU_BUS_MASTER      "ICBID_MASTER_APPSS_PROC"
#define CPU_BUS_SLAVE       "ICBID_SLAVE_EBI1"

typedef struct cpu_opp {
    ULONG mhz10;        /* CPU clock in units of 100 kHz */
    ULONG ddr_kbps;
    ULONG l3_kbps;
} cpu_opp_t;

#define OPP(hz, ddr, l3) {(ULONG)((hz) / 100000u), (ddr), (l3)}

/* sm8250.dtsi cpu0_opp_table (silver, CPU0-3) */
static const cpu_opp_t opp_silver[] = {
    OPP(300000000u, 800000u, 9600000u),    OPP(403200000u, 800000u, 9600000u),
    OPP(518400000u, 800000u, 16588800u),   OPP(614400000u, 800000u, 16588800u),
    OPP(691200000u, 800000u, 19660800u),   OPP(787200000u, 1804000u, 19660800u),
    OPP(883200000u, 1804000u, 23347200u),  OPP(979200000u, 1804000u, 26419200u),
    OPP(1075200000u, 1804000u, 29491200u), OPP(1171200000u, 1804000u, 32563200u),
    OPP(1248000000u, 1804000u, 36249600u), OPP(1344000000u, 2188000u, 36249600u),
    OPP(1420800000u, 2188000u, 39321600u), OPP(1516800000u, 3072000u, 42393600u),
    OPP(1612800000u, 3072000u, 42393600u), OPP(1708800000u, 4068000u, 42393600u),
    OPP(1804800000u, 4068000u, 42393600u),
};

/* cpu4_opp_table (gold, CPU4-6) */
static const cpu_opp_t opp_gold[] = {
    OPP(710400000u, 1804000u, 19660800u),  OPP(825600000u, 2188000u, 23347200u),
    OPP(940800000u, 2188000u, 26419200u),  OPP(1056000000u, 3072000u, 26419200u),
    OPP(1171200000u, 3072000u, 29491200u), OPP(1286400000u, 4068000u, 29491200u),
    OPP(1382400000u, 4068000u, 32563200u), OPP(1478400000u, 4068000u, 32563200u),
    OPP(1574400000u, 5412000u, 39321600u), OPP(1670400000u, 5412000u, 42393600u),
    OPP(1766400000u, 5412000u, 45465600u), OPP(1862400000u, 6220000u, 45465600u),
    OPP(1958400000u, 6220000u, 48537600u), OPP(2054400000u, 7216000u, 48537600u),
    OPP(2150400000u, 7216000u, 51609600u), OPP(2246400000u, 7216000u, 51609600u),
    OPP(2342400000u, 8368000u, 51609600u), OPP(2419200000u, 8368000u, 51609600u),
};

/* cpu7_opp_table (prime, CPU7); the 3187.2 MHz boost row of this LUT falls on the last entry */
static const cpu_opp_t opp_prime[] = {
    OPP(844800000u, 2188000u, 19660800u),  OPP(960000000u, 2188000u, 26419200u),
    OPP(1075200000u, 3072000u, 26419200u), OPP(1190400000u, 3072000u, 29491200u),
    OPP(1305600000u, 4068000u, 32563200u), OPP(1401600000u, 4068000u, 32563200u),
    OPP(1516800000u, 4068000u, 36249600u), OPP(1632000000u, 5412000u, 39321600u),
    OPP(1747200000u, 5412000u, 42393600u), OPP(1862400000u, 6220000u, 45465600u),
    OPP(1977600000u, 6220000u, 48537600u), OPP(2073600000u, 7216000u, 48537600u),
    OPP(2169600000u, 7216000u, 51609600u), OPP(2265600000u, 7216000u, 51609600u),
    OPP(2361600000u, 8368000u, 51609600u), OPP(2457600000u, 8368000u, 51609600u),
    OPP(2553600000u, 8368000u, 51609600u), OPP(2649600000u, 8368000u, 51609600u),
    OPP(2745600000u, 8368000u, 51609600u), OPP(2841600000u, 8368000u, 51609600u),
    OPP(3091200000u, 8368000u, 51609600u),
};

static const struct {
    const cpu_opp_t* rows;
    ULONG count;
} opp_tables[CPU_BUS_DOMAINS] = {
    {opp_silver, RTL_NUMBER_OF(opp_silver)},
    {opp_gold, RTL_NUMBER_OF(opp_gold)},
    {opp_prime, RTL_NUMBER_OF(opp_prime)},
};

typedef struct cpu_bus {
    KSPIN_LOCK lock;
    WDFWORKITEM work;
    WDFTIMER timer;
    volatile UCHAR* l3;
    ULONG l3_rows;
    ULONG l3_hz[L3_LUT_ROWS];
    ULONG l3_boot_row;      /* perf_state UEFI left, restored on stop */
    ULONG l3_row;           /* last row written; L3_LUT_ROWS = none yet */
    ULONG domain_mhz10[CPU_BUS_DOMAINS]; /* 0 = no request seen yet */
    BOOLEAN use_l3;
    BOOLEAN use_ddr;
    BOOLEAN present;        /* lock: objects + mapping valid */
    BOOLEAN running;        /* lock */
    BOOLEAN paused;         /* lock: system sleep transition */
    volatile LONG drop_armed;
    ULONG voted_kbps;       /* work item only */
    uint64_t voted_epoch;   /* work item only; 0 = no vote held */
    ULONG failures;         /* work item only; consecutive refused votes */
    BOOLEAN reported;
    BOOLEAN l3_reported;
} cpu_bus_t;

/* Static, never freed: the EPSS transport may call cpu_bus_note() at any time; it only acts while
 * present && running, both checked under the lock. */
static cpu_bus_t g_cpu_bus;    /* a zeroed KSPIN_LOCK is a valid, released lock */
static EVT_WDF_WORKITEM cpu_bus_work;
static EVT_WDF_TIMER cpu_bus_timer;

static ULONG setting(WDFDEVICE dev, PCWSTR name, ULONG fallback)
{
    WDFKEY device_key = NULL, config_key = NULL;
    UNICODE_STRING config, value;
    ULONG result = fallback;
    RtlInitUnicodeString(&config, L"DcvsConfig");
    RtlInitUnicodeString(&value, name);
    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(dev, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                            WDF_NO_OBJECT_ATTRIBUTES, &device_key))) {
        if (NT_SUCCESS(WdfRegistryOpenKey(device_key, &config, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES,
                                          &config_key))) {
            (void)WdfRegistryQueryULong(config_key, &value, &result);
            WdfRegistryClose(config_key);
        }
        WdfRegistryClose(device_key);
    }
    return result;
}

/* OPP row at or below the requested clock (the lowest row when the clock is below the table). */
static const cpu_opp_t* opp_for(ULONG domain, ULONG mhz10)
{
    const cpu_opp_t* rows = opp_tables[domain].rows;
    ULONG i = opp_tables[domain].count;
    while (i > 1u && rows[i - 1u].mhz10 > mhz10 + 1u)   /* +100 kHz: LUT lvals round to 19.2 MHz */
        --i;
    return &rows[i - 1u];
}

/* Aggregate over the domains that have requested a clock. Lock held. */
static int aggregate(cpu_bus_t* b, ULONG* ddr_kbps, ULONG* l3_kbps)
{
    int any = 0;
    *ddr_kbps = 0u;
    *l3_kbps = 0u;
    for (ULONG d = 0u; d < CPU_BUS_DOMAINS; ++d) {
        const cpu_opp_t* o;
        if (!b->domain_mhz10[d])
            continue;
        o = opp_for(d, b->domain_mhz10[d]);
        if (o->ddr_kbps > *ddr_kbps)
            *ddr_kbps = o->ddr_kbps;
        if (o->l3_kbps > *l3_kbps)
            *l3_kbps = o->l3_kbps;
        any = 1;
    }
    return any;
}

static ULONG l3_row_for(cpu_bus_t* b, ULONG l3_kbps)
{
    ULONGLONG hz = (ULONGLONG)l3_kbps * 1000u / L3_BUSWIDTH;
    for (ULONG r = 0u; r < b->l3_rows; ++r)
        if (b->l3_hz[r] >= hz)
            return r;
    return b->l3_rows - 1u;
}

/* Build the L3 LUT like Linux qcom_osm_l3_probe; refuse anything that is not a clean ascending table. */
static int l3_discover(cpu_bus_t* b)
{
    ULONG previous = 0u;
    b->l3_rows = 0u;
    b->l3_boot_row = READ_REGISTER_ULONG((PULONG)(b->l3 + L3_PERF_STATE));
    for (ULONG r = 0u; r < L3_LUT_ROWS; ++r) {
        ULONG v = READ_REGISTER_ULONG((PULONG)(b->l3 + L3_FREQ_LUT + r * 4u));
        ULONG hz = (v >> 30) ? (v & 0xffu) * L3_XO_HZ : L3_ALT_HZ;
        if (!v || !hz)
            break;
        if (r && hz == previous)
            break;
        if (r && hz < previous)
            return 0;
        b->l3_hz[r] = hz;
        previous = hz;
        ++b->l3_rows;
    }
    return b->l3_rows >= 2u && b->l3_boot_row < b->l3_rows;
}

NTSTATUS cpu_bus_prepare(WDFDEVICE dev)
{
    p_dev_ctx_t ctx = get_dev_ctx(dev);
    cpu_bus_t* b = &g_cpu_bus;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_WORKITEM_CONFIG work_config;
    WDF_TIMER_CONFIG timer_config;
    PHYSICAL_ADDRESS physical;
    WDFWORKITEM work = NULL;
    WDFTIMER timer = NULL;
    NTSTATUS status;
    ULONG use_l3, use_ddr;
    KIRQL irql;
    if (!ctx || ctx->is_control_dev || b->present)
        return STATUS_SUCCESS;
    use_l3 = setting(dev, L"CpuBusL3", 1u);
    use_ddr = setting(dev, L"CpuBusDdr", 1u);
    if (!use_l3 && !use_ddr)
        return STATUS_SUCCESS;
    WDF_WORKITEM_CONFIG_INIT(&work_config, cpu_bus_work);
    work_config.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = dev;
    status = WdfWorkItemCreate(&work_config, &attributes, &work);
    if (!NT_SUCCESS(status))
        return status;
    WDF_TIMER_CONFIG_INIT(&timer_config, cpu_bus_timer);
    timer_config.AutomaticSerialization = FALSE;
    status = WdfTimerCreate(&timer_config, &attributes, &timer);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(work);
        return status;
    }
    /* not present yet: nothing else reads these fields */
    b->work = work;
    b->timer = timer;
    b->l3 = NULL;
    b->l3_rows = 0u;
    b->l3_row = L3_LUT_ROWS;
    b->use_l3 = FALSE;
    b->use_ddr = use_ddr != 0u;
    b->voted_kbps = 0u;
    b->voted_epoch = 0u;
    b->drop_armed = 0;
    b->failures = 0u;
    b->reported = FALSE;
    b->l3_reported = FALSE;
    RtlZeroMemory(b->domain_mhz10, sizeof(b->domain_mhz10));
    if (use_l3) {
        physical.QuadPart = (LONGLONG)L3_BASE;
        b->l3 = MmMapIoSpaceEx(physical, L3_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
        if (b->l3 && l3_discover(b))
            b->use_l3 = TRUE;
        else
            TraceEvents(TRACE_LEVEL_WARNING, TRACE_PPM, "cpubus: L3 LUT not usable rows=%lu boot=%lu",
                        b->l3_rows, b->l3_boot_row);
    }
    KeAcquireSpinLock(&b->lock, &irql);
    b->running = FALSE;
    b->present = TRUE;
    KeReleaseSpinLock(&b->lock, irql);
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_PPM, "cpubus: prepared l3=%u rows=%lu boot-row=%lu ddr=%u",
                (unsigned)b->use_l3, b->l3_rows, b->l3_boot_row, (unsigned)b->use_ddr);
    return STATUS_SUCCESS;
}

VOID cpu_bus_start(WDFDEVICE dev)
{
    cpu_bus_t* b = &g_cpu_bus;
    KIRQL irql;
    UNREFERENCED_PARAMETER(dev);
    KeAcquireSpinLock(&b->lock, &irql);
    if (b->present) {
        b->running = TRUE;
        /* the votes follow the next CPU request; this one covers domains that already have one */
        WdfWorkItemEnqueue(b->work);
    }
    KeReleaseSpinLock(&b->lock, irql);
}

static int ddr_vote(cpu_bus_t* b, ULONG kbps, bus_request_op_t op)
{
    power_action_t action;
    uint64_t epoch = op == BUS_REQUEST_RELEASE ? b->voted_epoch : hw_backend_verified_serial();
    if (!epoch)
        return 0;
    RtlZeroMemory(&action, sizeof(action));
    action.kind = POWER_ICB;
    if (!NT_SUCCESS(RtlStringCchCopyA(action.u.icb.master, RTL_NUMBER_OF(action.u.icb.master),
                                      CPU_BUS_MASTER)) ||
        !NT_SUCCESS(RtlStringCchCopyA(action.u.icb.slave, RTL_NUMBER_OF(action.u.icb.slave),
                                      CPU_BUS_SLAVE)))
        return 0;
    action.u.icb.average = 0u;                              /* Linux CPU OPPs vote peak only */
    action.u.icb.peak = (uint64_t)kbps * 1000u;             /* bytes/s */
    if (!hw_backend_win_bus_requests(epoch, CPU_BUS_CLIENT, &action, 1u, op))
        return 0;
    b->voted_epoch = op == BUS_REQUEST_RELEASE ? 0u : epoch;
    return 1;
}

static VOID cpu_bus_work(WDFWORKITEM work)
{
    cpu_bus_t* b = &g_cpu_bus;
    ULONG ddr, l3;
    KIRQL irql;
    BOOLEAN running;
    int any;
    UNREFERENCED_PARAMETER(work);
    if (!b->use_ddr)
        return;
    KeAcquireSpinLock(&b->lock, &irql);
    running = b->present && b->running && !b->paused;
    any = aggregate(b, &ddr, &l3);
    KeReleaseSpinLock(&b->lock, irql);
    if (!running || !any || (ddr == b->voted_kbps && b->voted_epoch &&
                             b->voted_epoch == hw_backend_verified_serial()))
        return;
    if (ddr_vote(b, ddr, BUS_REQUEST_UPDATE_ACTIVE_ONLY)) {
        if (!b->reported) {
            b->reported = TRUE;
            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_PPM, "cpubus: DDR vote %lu kBps", ddr);
        }
        b->voted_kbps = ddr;
        b->failures = 0u;
    } else if (++b->failures >= 3u) {
        /* do not hammer the RPMh path on every CPU clock change: no DDR votes until the next prepare */
        b->use_ddr = FALSE;
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_PPM, "cpubus: DDR vote %lu kBps refused 3x, DDR off", ddr);
    }
}

static VOID cpu_bus_timer(WDFTIMER timer)
{
    cpu_bus_t* b = &g_cpu_bus;
    KIRQL irql;
    UNREFERENCED_PARAMETER(timer);
    InterlockedExchange(&b->drop_armed, 0);
    KeAcquireSpinLock(&b->lock, &irql);
    if (b->present && b->running)
        WdfWorkItemEnqueue(b->work);
    KeReleaseSpinLock(&b->lock, irql);
}

/* Called by the EPSS transport after a perf_state write, inside its lpi_io_enter window. */
VOID cpu_bus_note(ULONG domain, ULONG frequency_hz)
{
    cpu_bus_t* b = &g_cpu_bus;
    ULONG ddr = 0u, l3 = 0u;
    KIRQL irql;
    if (domain >= CPU_BUS_DOMAINS || !frequency_hz)
        return;
    KeAcquireSpinLock(&b->lock, &irql);
    if (b->present) {
        b->domain_mhz10[domain] = frequency_hz / 100000u;
        if (b->running && aggregate(b, &ddr, &l3)) {
            if (b->use_l3) {
                ULONG row = l3_row_for(b, l3);
                if (row != b->l3_row) {
                    WRITE_REGISTER_ULONG((PULONG)(b->l3 + L3_PERF_STATE), row);
                    b->l3_row = row;
                    if (!b->l3_reported) {
                        b->l3_reported = TRUE;
                        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_PPM, "cpubus: L3 row %lu (%lu Hz)", row,
                                    b->l3_hz[row]);
                    }
                }
            }
            if (b->use_ddr && !b->paused) {
                if (ddr > b->voted_kbps || !b->voted_epoch)
                    WdfWorkItemEnqueue(b->work);            /* raise now */
                else if (ddr < b->voted_kbps && !InterlockedExchange(&b->drop_armed, 1))
                    (void)WdfTimerStart(b->timer, WDF_REL_TIMEOUT_IN_MS(CPU_BUS_DROP_MS));
            }
        }
    }
    KeReleaseSpinLock(&b->lock, irql);
}

VOID cpu_bus_pause(BOOLEAN pause)
{
    cpu_bus_t* b = &g_cpu_bus;
    KIRQL irql;
    KeAcquireSpinLock(&b->lock, &irql);
    b->paused = pause;
    if (!pause && b->present && b->running)
        WdfWorkItemEnqueue(b->work);
    KeReleaseSpinLock(&b->lock, irql);
}

/* Resume from hibernation: the L3 clock and the DDR vote are the boot firmware's again. Only forget ours, the next CPU
 * clock change writes both; the DDR vote also at once. */
VOID cpu_bus_power_lost(VOID)
{
    cpu_bus_t* b = &g_cpu_bus;
    KIRQL irql;
    KeAcquireSpinLock(&b->lock, &irql);
    b->l3_row = L3_LUT_ROWS;
    b->voted_kbps = 0u;             /* the epoch stays: the client still holds its request, the next vote updates it */
    if (b->present && b->running)
        WdfWorkItemEnqueue(b->work);
    KeReleaseSpinLock(&b->lock, irql);
}

VOID cpu_bus_stop(WDFDEVICE dev)
{
    cpu_bus_t* b = &g_cpu_bus;
    KIRQL irql;
    BOOLEAN present;
    UNREFERENCED_PARAMETER(dev);
    lpi_io_acquire();
    KeAcquireSpinLock(&b->lock, &irql);
    present = b->present;
    b->running = FALSE;
    if (present && b->use_l3 && b->l3_row != L3_LUT_ROWS) {
        WRITE_REGISTER_ULONG((PULONG)(b->l3 + L3_PERF_STATE), b->l3_boot_row);
        b->l3_row = L3_LUT_ROWS;
    }
    KeReleaseSpinLock(&b->lock, irql);
    lpi_io_leave();
    if (!present)
        return;
    (void)WdfTimerStop(b->timer, TRUE);
    InterlockedExchange(&b->drop_armed, 0);
    WdfWorkItemFlush(b->work);
    if (b->voted_epoch && !ddr_vote(b, 0u, BUS_REQUEST_RELEASE))
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_PPM, "cpubus: DDR vote release failed");
    b->voted_epoch = 0u;
    b->voted_kbps = 0u;
}

VOID cpu_bus_release(WDFDEVICE dev)
{
    cpu_bus_t* b = &g_cpu_bus;
    KIRQL irql;
    BOOLEAN present;
    cpu_bus_stop(dev);
    KeAcquireSpinLock(&b->lock, &irql);
    present = b->present;
    b->present = FALSE;
    KeReleaseSpinLock(&b->lock, irql);
    if (!present)
        return;
    WdfObjectDelete(b->timer);
    WdfObjectDelete(b->work);
    b->timer = NULL;
    b->work = NULL;
    if (b->l3)
        MmUnmapIoSpace((PVOID)b->l3, L3_BYTES);
    b->l3 = NULL;
}
