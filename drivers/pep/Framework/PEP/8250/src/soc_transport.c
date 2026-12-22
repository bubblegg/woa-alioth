/*
 * SM8250 CPU performance transport: EPSS (Qualcomm "qcom,cpufreq-epss" hardware DCVS front end).
 *
 * SM8250 has no CPUCP/SCMI. Each CPU frequency domain has an EPSS register block the HLOS drives directly
 * (Linux drivers/cpufreq/qcom-cpufreq-hw.c, epss_soc_data):
 *   +0x020 domain state  [7:0] lval the domain actually runs at (after LMh limits); freq = lval * 19.2 MHz
 *   +0x100 freq LUT      u32 per row: [31:30] src (0 = 300 MHz GPLL0 alternate source), [18:16] core count,
 *                        [7:0] lval; the table ends where a frequency repeats (40 rows max)
 *   +0x200 volt LUT      [11:0] mV (informational)
 *   +0x320 perf state    the LUT row the OS requests; the hardware sequences clocks and voltages itself
 * Domains: 0 silver CPU0-3 (0x18591000), 1 gold CPU4-6 (0x18592000), 2 prime CPU7 (0x18593000).
 * A row whose core-count field differs from row 0 is a boost row (prime 3187.2 MHz): above it "sustained".
 *
 * The rest of the PEP (dcvs.c, ppm.c, soc_model.c) consumes the same scmi_perf_domain_t description the
 * 8845 SCMI transport produced, so only discovery and the set/get accessors differ.
 */
#include "soc_transport.h"
#include "soc_model.h"
#include "perf_target.h"
#include "lpi.h"
#include "trace.h"
#include "cpu_bus_win.h"
#include <arm64intr.h>
#include "soc_transport.tmh"

#define EPSS_BLOCK_BYTES     0x1000u
#define EPSS_DOMAIN_STATE    0x020u
#define EPSS_FREQ_LUT        0x100u
#define EPSS_VOLT_LUT        0x200u
#define EPSS_PERF_STATE      0x320u
#define EPSS_LUT_ROWS        40u
#define EPSS_XO_HZ           19200000u
#define EPSS_ALT_SRC_HZ      300000000u
#define EPSS_LATENCY_US      100u

typedef struct cpu_channel {
    scmi_perf_domain_t firmware;
    volatile UCHAR* base;
    KSPIN_LOCK lock;
    ULONG requested_level;
    BOOLEAN requested;
} cpu_channel_t;

static cpu_channel_t channels[PERF_TARGET_DOMAINS];
static volatile LONG state;
static volatile LONG fault;
static volatile LONG suspended;
static volatile LONG idle_paused;
static ULONGLONG affinities[PERF_TARGET_CPUS];

static ULONG rd(cpu_channel_t* c, ULONG offset)
{
    return READ_REGISTER_ULONG((PULONG)(c->base + offset));
}

static VOID unmap_channels(VOID)
{
    for (ULONG i = 0u; i < PERF_TARGET_DOMAINS; ++i) {
        cpu_channel_t* c = &channels[i];
        PVOID base;
        KIRQL irql;
        KeAcquireSpinLock(&c->lock, &irql);
        base = (PVOID)c->base;
        c->base = NULL;
        KeReleaseSpinLock(&c->lock, irql);
        if (base)
            MmUnmapIoSpace(base, EPSS_BLOCK_BYTES);
    }
}

static ULONG_PTR capture_affinity(ULONG_PTR context)
{
    PROCESSOR_NUMBER number;
    ULONG cpu;
    UNREFERENCED_PARAMETER(context);
    KeGetCurrentProcessorNumberEx(&number);
    cpu = KeGetProcessorIndexFromNumber(&number);
    if (cpu < PERF_TARGET_CPUS)
        affinities[cpu] = _ReadStatusReg(ARM64_SYSREG(3, 0, 0, 0, 5));
    return 0u;
}

/* Build the operating-point table from the hardware LUT (mirrors qcom_cpufreq_hw_read_lut for EPSS). */
static int discover(cpu_channel_t* c, ULONG domain)
{
    scmi_perf_domain_t* f = &c->firmware;
    ULONG previous = 0u, base_cores = 0u, count = 0u;
    RtlZeroMemory(f, sizeof(*f));
    for (ULONG row = 0u; row < EPSS_LUT_ROWS && row < SCMI_PERF_MAX_LEVELS; ++row) {
        ULONG value = rd(c, EPSS_FREQ_LUT + row * 4u);
        ULONG lval = value & 0xffu, cores = (value >> 16) & 7u;
        ULONG frequency = (value >> 30) ? lval * EPSS_XO_HZ : EPSS_ALT_SRC_HZ;
        if (!value || ((value >> 30) && !lval))
            break;
        if (row && frequency == previous)
            break;                                  /* end of table */
        if (row && frequency < previous)
            return 0;                               /* not ascending: do not trust it */
        if (!row)
            base_cores = cores;
        f->levels[count].wire_level = row;
        f->levels[count].frequency_hz = frequency;
        f->levels[count].performance = frequency / 1000u;
        f->levels[count].latency_us = EPSS_LATENCY_US;
        if (cores == base_cores)
            f->sustained_hz = frequency;
        previous = frequency;
        ++count;
    }
    if (count < 2u)
        return 0;
    f->id = domain;
    f->level_count = count;
    f->transition_latency_us = EPSS_LATENCY_US;
    f->rate_limit_us = 0u;
    f->sustained_performance = f->sustained_hz / 1000u;
    f->valid = 1u;
    return 1;
}

/* Row the OS last requested, as a level index. */
static int requested_level(cpu_channel_t* c, ULONG* level)
{
    return c->base && scmi_perf_decode_level(&c->firmware, rd(c, EPSS_PERF_STATE), level);
}

/* Level the domain actually runs at (LMh limits included): highest level not above the delivered lval. */
static int delivered_level(cpu_channel_t* c, ULONG* level)
{
    ULONG hz, i;
    if (!c->base)
        return 0;
    hz = (rd(c, EPSS_DOMAIN_STATE) & 0xffu) * EPSS_XO_HZ;
    for (i = c->firmware.level_count; i > 1u; --i)
        if (c->firmware.levels[i - 1u].frequency_hz <= hz + EPSS_XO_HZ / 2u)
            break;
    *level = i - 1u;
    return 1;
}

BOOLEAN molokai_transport_ready(VOID)
{
    return InterlockedCompareExchange(&state, 0, 0) == 2 &&
           !InterlockedCompareExchange(&fault, 0, 0) &&
           !InterlockedCompareExchange(&suspended, 0, 0) &&
           !InterlockedCompareExchange(&idle_paused, 0, 0);
}

BOOLEAN molokai_transport_idle_begin(VOID)
{
    if (InterlockedCompareExchange(&state, 0, 0) != 2)
        return TRUE;
    if (InterlockedCompareExchange(&fault, 0, 0) || InterlockedCompareExchange(&suspended, 0, 0))
        return FALSE;
    /* EPSS keeps the last request in hardware; nothing is in flight. */
    InterlockedExchange(&idle_paused, 1);
    return TRUE;
}

VOID molokai_transport_idle_end(VOID)
{
    for (ULONG i = 0u; i < PERF_TARGET_DOMAINS; ++i)
        channels[i].requested = FALSE;
    InterlockedExchange(&idle_paused, 0);
}

VOID molokai_transport_suspend(BOOLEAN pause)
{
    KIRQL irql;
    if (InterlockedCompareExchange(&state, 0, 0) != 2)
        return;
    InterlockedExchange(&suspended, 1);
    for (ULONG i = 0u; i < PERF_TARGET_DOMAINS; ++i) {
        cpu_channel_t* c = &channels[i];
        KeAcquireSpinLock(&c->lock, &irql);
        c->requested = FALSE;
        KeReleaseSpinLock(&c->lock, irql);
    }
    if (!pause)
        InterlockedExchange(&suspended, 0);
}

static NTSTATUS init_channels(VOID)
{
    const perf_target_t* target = perf_target();
    PHYSICAL_ADDRESS physical;
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS) != PERF_TARGET_CPUS)
        return STATUS_NOT_SUPPORTED;
    if (InterlockedCompareExchange(&state, 1, 0) != 0)
        return molokai_transport_ready() ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
    molokai_model_reset();
    for (ULONG i = 0u; i < PERF_TARGET_DOMAINS; ++i)
        KeInitializeSpinLock(&channels[i].lock);
    /* Every processor must map to exactly one EPSS domain before any register is touched. */
    KeIpiGenericCall(capture_affinity, 0u);
    for (ULONG cpu = 0u; cpu < PERF_TARGET_CPUS; ++cpu) {
        uint32_t domain, core;
        if (!perf_target_perf_domain(affinities[cpu], &domain, &core))
            goto fail;
        for (ULONG other = 0u; other < cpu; ++other)
            if (affinities[other] == affinities[cpu])
                goto fail;
    }
    for (ULONG i = 0u; i < PERF_TARGET_DOMAINS; ++i) {
        cpu_channel_t* c = &channels[i];
        ULONG level;
        if (!perf_target_channel(target->domain_base[i], EPSS_BLOCK_BYTES, TRUE))
            goto fail;
        physical.QuadPart = (LONGLONG)target->domain_base[i];
        c->base = MmMapIoSpaceEx(physical, EPSS_BLOCK_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
        if (!c->base) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto fail;
        }
        if (!discover(c, i) || !requested_level(c, &level) || !molokai_model_bind(i, &c->firmware))
            goto fail;
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_PPM,
                    "ppm: epss domain=%lu levels=%lu min=%lu max=%lu sustained=%lu current-row=%lu", i,
                    c->firmware.level_count, c->firmware.levels[0].frequency_hz,
                    c->firmware.levels[c->firmware.level_count - 1u].frequency_hz,
                    c->firmware.sustained_hz, level);
    }
    for (ULONG cpu = 0u; cpu < PERF_TARGET_CPUS; ++cpu) {
        uint32_t domain, core;
        if (!perf_target_perf_domain(affinities[cpu], &domain, &core) ||
            !molokai_model_bind_cpu(cpu, domain, core))
            goto fail;
    }
    InterlockedExchange(&state, 2);
    return STATUS_SUCCESS;
fail:
    InterlockedExchange(&state, 3);
    unmap_channels();
    TraceEvents(TRACE_LEVEL_WARNING, TRACE_PPM, "ppm: epss discovery failed status=%08X", status);
    return status;
}

static VOID release_channels(VOID)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || InterlockedCompareExchange(&state, 3, 2) != 2)
        return;
    unmap_channels();
}

NTSTATUS molokai_transport_init(VOID)
{
    NTSTATUS result;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    lpi_io_acquire();
    result = init_channels();
    lpi_io_leave();
    return result;
}

VOID molokai_transport_deinit(VOID)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    lpi_io_acquire();
    release_channels();
    lpi_io_leave();
}

ULONG molokai_transport_latency(ULONG domain)
{
    const scmi_perf_domain_t* d = molokai_transport_domain(domain);
    return d ? d->transition_latency_us * 10u : 0u;   /* 100 ns units */
}

const scmi_perf_domain_t* molokai_transport_domain(ULONG domain)
{
    return molokai_transport_ready() && domain < PERF_TARGET_DOMAINS ? &channels[domain].firmware
                                                                     : NULL;
}

NTSTATUS molokai_transport_get_level(ULONG domain, ULONG* level)
{
    cpu_channel_t* c;
    /* r99: no c->lock here. A DPC per CPU asks this every few ms; dead cores in 4 dumps waited on it. */
    BOOLEAN valid;
    if (!level || domain >= PERF_TARGET_DOMAINS || KeGetCurrentIrql() > DISPATCH_LEVEL ||
        !molokai_transport_ready() || !lpi_io_enter())
        return STATUS_DEVICE_NOT_READY;
    c = &channels[domain];
    /* One aligned 32-bit register read. base stays mapped: dcvs_deinit waits for all dcvs_enter users first. */
    valid = molokai_transport_ready() && delivered_level(c, level);
    KeMemoryBarrier();
    lpi_io_leave();
    return valid ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
}

NTSTATUS molokai_transport_set_level(ULONG domain, ULONG level)
{
    cpu_channel_t* c;
    KIRQL irql;
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    BOOLEAN failed = FALSE;
    ULONG wire, noted = 0u;
    if (domain >= PERF_TARGET_DOMAINS || KeGetCurrentIrql() > DISPATCH_LEVEL ||
        !molokai_transport_ready() || !lpi_io_enter())
        return status;
    c = &channels[domain];
    KeAcquireSpinLock(&c->lock, &irql);
    if (!molokai_transport_ready() || !c->base || level >= c->firmware.level_count)
        goto done;
    wire = c->firmware.levels[level].wire_level;
    if (c->requested && c->requested_level == level && rd(c, EPSS_PERF_STATE) == wire) {
        status = STATUS_SUCCESS;
        goto done;
    }
    WRITE_REGISTER_ULONG((PULONG)(c->base + EPSS_PERF_STATE), wire);
    KeMemoryBarrier();
    if (rd(c, EPSS_PERF_STATE) != wire) {
        failed = InterlockedCompareExchange(&fault, 1, 0) == 0;
        goto done;
    }
    c->requested_level = level;
    c->requested = TRUE;
    status = STATUS_SUCCESS;
    noted = c->firmware.levels[level].frequency_hz;
done:
    KeReleaseSpinLock(&c->lock, irql);
    if (noted)
        cpu_bus_note(domain, noted);    /* r76: L3 + CPU DDR vote follow the cluster clocks */
    lpi_io_leave();
    if (failed)
        TraceEvents(TRACE_LEVEL_ERROR, TRACE_PPM,
                    "ppm: epss perf_state write not accepted domain=%lu level=%lu", domain, level);
    return status;
}
