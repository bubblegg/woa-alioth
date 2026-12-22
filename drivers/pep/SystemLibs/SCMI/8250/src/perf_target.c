#include "perf_target.h"

/* SM8250 EPSS blocks (Linux sm8250.dtsi cpufreq_hw "freq-domain0..2"). */
static const perf_target_t target = {
    {UINT64_C(0x18591000), UINT64_C(0x18592000), UINT64_C(0x18593000)}};

const perf_target_t* perf_target(void)
{
    return &target;
}

/* Relative per-MHz capacity (Linux sm8250.dtsi capacity-dmips-mhz): Cortex-A55 448, Cortex-A77 1024. */
uint32_t perf_target_capacity(uint32_t domain)
{
    static const uint32_t capacity[PERF_TARGET_DOMAINS] = {448u, 1024u, 1024u};
    return domain < PERF_TARGET_DOMAINS ? capacity[domain] : 0u;
}

/* Every hardware LUT level is offered to Windows. */
uint32_t perf_target_minimum_hz(uint32_t domain)
{
    return domain < PERF_TARGET_DOMAINS ? 1u : 0u;
}

static int decode_mpidr(uint64_t mpidr, uint32_t* number)
{
    /* alioth r46: SM8250 is one DynamIQ cluster. MPIDR (MT=1) has Aff0 = 0, Aff1 = CPU 0..7, Aff2 = 0
     * (Linux sm8250.dtsi cpu reg 0x0..0x700). */
    uint64_t affinity = mpidr & UINT64_C(0xff00ffffff);
    *number = (uint32_t)((affinity >> 8) & 0xffu);
    return !(affinity & 0xffu) && (uint32_t)(affinity >> 16) == 0u && *number < 8u;
}

/* Must match Resources\CCGP: domain 0 = silver CPU0-3, domain 1 = gold CPU4-6 + prime CPU7. */
int perf_target_core(uint64_t mpidr, uint32_t* domain, uint32_t* core)
{
    uint32_t number;
    if (!domain || !core || !decode_mpidr(mpidr, &number))
        return 0;
    *domain = number >= 4u ? 1u : 0u;
    *core = number & 3u;
    return 1;
}

int perf_target_perf_domain(uint64_t mpidr, uint32_t* domain, uint32_t* core)
{
    uint32_t number;
    if (!domain || !core || !decode_mpidr(mpidr, &number))
        return 0;
    if (number < 4u) {
        *domain = 0u;
        *core = number;
    } else if (number < 7u) {
        *domain = 1u;
        *core = number - 4u;
    } else {
        *domain = 2u;
        *core = 0u;
    }
    return 1;
}

/* Only the three EPSS blocks may be mapped by the performance transport. */
int perf_target_channel(uint64_t address, uint32_t bytes, int write)
{
    uint32_t i;
    (void)write;
    if (!bytes || address > UINT64_MAX - bytes)
        return 0;
    for (i = 0u; i < PERF_TARGET_DOMAINS; ++i)
        if (address >= target.domain_base[i] && address + bytes <= target.domain_base[i] + 0x1000u)
            return 1;
    return 0;
}
