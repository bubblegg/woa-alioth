

#include "mmio_win.h"
#include "clock_target.h"
#include "dispcc.h"
#include "trace.h"
#include "mmio_win.tmh"

ULONG registry_query_u_long(_In_z_ PCWSTR name, _In_ ULONG default_value); /* driver.h */

static NTSTATUS map_one(mmio_window_t* w, ULONGLONG physical, SIZE_T bytes, ULONG protect)
{
    PHYSICAL_ADDRESS pa;
    PVOID va;
    pa.QuadPart = (LONGLONG)physical;
    va = MmMapIoSpaceEx(pa, bytes, protect);
    if (!va)
        return STATUS_INSUFFICIENT_RESOURCES;
    w->base = (volatile UCHAR*)va;
    w->bytes = bytes;
    w->physical = physical;
    return STATUS_SUCCESS;
}

static VOID unmap_one(mmio_window_t* w)
{
    if (w->base) {
        MmUnmapIoSpace((PVOID)w->base, w->bytes);
        w->base = NULL;
    }
    w->bytes = 0;
}

/* an observed RSC _CRS memory window, GIC IRQ 37, a probe register identity, or
 * MolokaiHwOwners=1 is never a controller grant. The caller used to be able to map
 * writable GCC/TLMM/RSC registers after only checking PEP0 PnP assignment. */

static BOOLEAN production_mmio_ownership_verified(VOID)
{
    return FALSE;
}

NTSTATUS mmio_map(_Out_ mmio_t* mmio)
{
    NTSTATUS st;
    if (!mmio)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(mmio, sizeof(*mmio));
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (!production_mmio_ownership_verified()) {
        TraceEvents(TRACE_LEVEL_VERBOSE, TRACE_RESOURCE,
                    "mmio: mapping rejected reason=owner-unavailable");
        return STATUS_NOT_SUPPORTED;
    }
    st = map_one(&mmio->gcc, GCC_WINDOW_PHYS, GCC_WINDOW_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    if (NT_SUCCESS(st))
        st = map_one(&mmio->tlmm, TLMM_PHYS, TLMM_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    if (NT_SUCCESS(st))
        st = map_one(&mmio->rsc, HLOS_RSC_DRV2_PHYS, RSC_DRV2_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    if (!NT_SUCCESS(st))
        mmio_unmap(mmio);
    return st;
}

VOID mmio_unmap(_Inout_ mmio_t* mmio)
{
    if (!mmio)
        return;
    unmap_one(&mmio->rsc);
    unmap_one(&mmio->tlmm);
    unmap_one(&mmio->videocc);
    unmap_one(&mmio->disp_crm_common);
    unmap_one(&mmio->disp_crm);
    unmap_one(&mmio->dispcc);
    unmap_one(&mmio->gpucc);
    unmap_one(&mmio->tcsr);
    unmap_one(&mmio->gcc);
}

static VOID map_gpucc_vote(mmio_t* mmio)
{
    const clock_window_t* window = clock_window_get(CLOCK_CTL_GPUCC);
    ULONG a = 0u, b = 0u;
    NTSTATUS status;
    if (!window)
        return;
    status = map_one(&mmio->gpucc, window->physical, window->bytes, PAGE_READWRITE | PAGE_NOCACHE);
    /* Verify gpu_cc_cxo_aon_clk CBCR (0x1004) stability on SM8250 GPUCC. */
    if (NT_SUCCESS(status) &&
        (!mmio_read32(&mmio->gpucc, 0x1004u, &a) || !mmio_read32(&mmio->gpucc, 0x1004u, &b) ||
         a == MAXULONG || b == MAXULONG || ((a ^ b) & CBCR_CLK_ENABLE)))
        status = STATUS_DEVICE_HARDWARE_ERROR;
    if (!NT_SUCCESS(status)) {
        unmap_one(&mmio->gpucc);
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_CLOCK,
                    "clock: GPUCC vote mapping unavailable status=%08X", status);
    } else
        TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CLOCK,
                    "clock: GPUCC vote mapped physical=%llX value=%08lX", window->physical, b);
}

#if defined(PEP_TARGET_8250)
static VOID qup_votes(const mmio_t* mmio)
{
    /* SM8250: QUP wrapper common clocks (m_ahb, s_ahb, core, core_2x for wrap0/1/2) are never
     * voted by the Kona descriptors; firmware leaves wrap0 s_ahb off (0x117008 = 0x80000002) and
     * the first SE register access hangs a CPU (0x101). Vote them on in GCC_APCS_CLOCK_BRANCH_ENA
     * (Linux gcc-sm8250.c enable bits) before any QUP client can start. */
    {
        ULONG v8 = 0, v10 = 0;
        const ULONG m8 = (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) |       /* wrap0 common */
                         (1u << 18) | (1u << 19) | (1u << 20) | (1u << 21);     /* wrap1 common */
        const ULONG m10 = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3);        /* wrap2 common (SE clocks: per-device PEP votes) */
        if (mmio_read32(&mmio->gcc, 0x52008u, &v8) && mmio_read32(&mmio->gcc, 0x52010u, &v10)) {
            (void)mmio_write32(&mmio->gcc, 0x52008u, v8 | m8);
            (void)mmio_write32(&mmio->gcc, 0x52010u, v10 | m10);
            (void)mmio_read32(&mmio->gcc, 0x52008u, &v8);
            (void)mmio_read32(&mmio->gcc, 0x52010u, &v10);
        }
        /* Ensure gcc_gpu_gpll0_clk_src (bit 15) and gcc_gpu_gpll0_div_clk_src (bit 16) are
         * enabled in GCC_APCS_CLOCK_BRANCH_ENA_VOTE (0x52000) for GPUCC GMU RCG switching. */
        {
            ULONG v0 = 0;
            if (mmio_read32(&mmio->gcc, 0x52000u, &v0)) {
                (void)mmio_write32(&mmio->gcc, 0x52000u, v0 | (1u << 15) | (1u << 16));
                (void)mmio_read32(&mmio->gcc, 0x52000u, &v0);
            }
        }
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "qcpep: QUP votes 52008=%08lX 52010=%08lX\n", v8, v10);
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_CLOCK, "clock: QUP wrapper votes 52008=%08lX 52010=%08lX",
                    v8, v10);
    }
}

static NTSTATUS video_ahb_on(const mmio_t* mmio)
{
    NTSTATUS video = STATUS_DEVICE_NOT_READY;
    ULONG ahb = 0u, i;
    if (mmio_read32(&mmio->gcc, 0x0B004u, &ahb) && ahb != MAXULONG &&
        ((ahb & CBCR_CLK_ENABLE) || mmio_write32(&mmio->gcc, 0x0B004u, ahb | CBCR_CLK_ENABLE)))
        for (i = 0u; i < 200u; ++i) {
            if (mmio_read32(&mmio->gcc, 0x0B004u, &ahb) && !(ahb & 0x80000000u)) {
                video = STATUS_SUCCESS;
                break;
            }
            KeStallExecutionProcessor(1u);
        }
    return video;
}

/* Resume from hibernation, before any device powers up: the settings above that are made once per start and that no
 * clock record knows about. Registers only, so any IRQL. 1 = the video clock controller can be read. */
int mmio_power_lost(const mmio_t* mmio)
{
    if (!mmio->gcc.base)
        return 0;
    qup_votes(mmio);
    return !mmio->videocc.base || NT_SUCCESS(video_ahb_on(mmio));
}
#endif

/* clock_InitBases and TLMM_DeviceInit map their BSP controller ranges independently of the
 * RPMh DRV2 PnP memory desc. Unlike the obsolete all-or-nothing PrepareHardware mapper
 * above, these peripheral maps are activated at d0 only, after the PEP0 driver's live
 * firmware-configured DRV2/IRQ37. */

NTSTATUS mmio_d0_map_peripherals(_Inout_ mmio_t* mmio)
{
    NTSTATUS st;
    ULONG gcc_a = 0, gcc_b = 0, pin_a = 0, pin_b = 0;
    if (!mmio)
        return STATUS_INVALID_PARAMETER;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if (mmio->gcc.base || mmio->tlmm.base || mmio->gpucc.base || mmio->tcsr.base || mmio->dispcc.base ||
        mmio->disp_crm.base || mmio->disp_crm_common.base || mmio->videocc.base)
        return STATUS_DEVICE_BUSY;
    /* never disturb the separate RSC d0 mapping. */

    if (!mmio->rsc.base || mmio->rsc.physical != HLOS_RSC_DRV2_PHYS ||
        mmio->rsc.bytes != RSC_DRV2_BYTES)
        return STATUS_DEVICE_NOT_READY;
    st = map_one(&mmio->gcc, GCC_WINDOW_PHYS, GCC_WINDOW_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    if (!NT_SUCCESS(st))
        return st;
    st = map_one(&mmio->tlmm, TLMM_PHYS, TLMM_BYTES, PAGE_READWRITE | PAGE_NOCACHE);
    if (!NT_SUCCESS(st))
        goto rollback;
    /* verify two stable GPLL0 and GPIO52 samples without writes. */

    if (!mmio_read32(&mmio->gcc, gcc_gpll0_mode_offset, &gcc_a) ||
        !mmio_read32(&mmio->tlmm, TLMM_CTL(52u), &pin_a) ||
        !mmio_read32(&mmio->gcc, gcc_gpll0_mode_offset, &gcc_b) ||
        !mmio_read32(&mmio->tlmm, TLMM_CTL(52u), &pin_b) || gcc_a != gcc_b || pin_a != pin_b ||
        gcc_a == 0xFFFFFFFFu || pin_a == 0xFFFFFFFFu) {
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_RESOURCE,
                    "mmio: GCC/TLMM identity changed GPLL0=%08lX/%08lX GPIO52=%08lX/%08lX", gcc_a,
                    gcc_b, pin_a, pin_b);
        st = STATUS_DEVICE_HARDWARE_ERROR;
        goto rollback;
    }
    TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_RESOURCE,
                "mmio: GCC/TLMM mapped GPLL0=%08lX GPIO52=%08lX attestation=pending", gcc_a, pin_a);
    map_gpucc_vote(mmio);
#if defined(PEP_TARGET_8250)
    qup_votes(mmio);
#endif
    {
        const clock_window_t* window = clock_window_get(CLOCK_CTL_TCSR);
        NTSTATUS status = window ? map_one(&mmio->tcsr, window->physical, window->bytes,
                                           PAGE_READWRITE | PAGE_NOCACHE)
                                 : STATUS_NOT_FOUND;
        if (!NT_SUCCESS(status))
            TraceEvents(TRACE_LEVEL_WARNING, TRACE_CLOCK,
                        "clock: TCSR mapping unavailable status=%08X", status);
    }
    {
        const clock_window_t* window = clock_window_get(CLOCK_CTL_DISPCC);
        NTSTATUS display = window ? map_one(&mmio->dispcc, window->physical, window->bytes,
                                            PAGE_READWRITE | PAGE_NOCACHE)
                                  : STATUS_NOT_FOUND;
#if !defined(PEP_TARGET_8250)
        /* SM8250 has no display CESTA/CRM; 8845 requires DISP_CRM and DISP_CRM_COMMON. */
        if (NT_SUCCESS(display))
            display = map_one(&mmio->disp_crm, DISP_CRM_PHYS, DISP_CRM_BYTES,
                              PAGE_READWRITE | PAGE_NOCACHE);
        if (NT_SUCCESS(display))
            display = map_one(&mmio->disp_crm_common, DISP_CRM_COMMON_PHYS, DISP_CRM_COMMON_BYTES,
                              PAGE_READWRITE | PAGE_NOCACHE);
#endif
        if (!NT_SUCCESS(display)) {
            unmap_one(&mmio->disp_crm_common);
            unmap_one(&mmio->disp_crm);
            unmap_one(&mmio->dispcc);
            TraceEvents(TRACE_LEVEL_WARNING, TRACE_CLOCK,
                        "clock: display mapping unavailable status=%08X", display);
        }
    }
    {
        /* alioth: the VIDEOCC CBCR probe read (+0xEEC, video_cc_xo_clk) raised an asynchronous SError
         * (WHEA 0x124, pinned by the bc3 ISR_EL1 probe, run 4) because the firmware leaves gcc_video_ahb_clk
         * off (GCC 0x0B004 = 0x80000000; on on pipa). r62: Linux gcc-sm8250.c keeps GCC_VIDEO_AHB_CLK always
         * on (probe: update_bits(0x0b004, BIT(0), BIT(0))) and Qualcomm's GPU0 video sequences assume it, so
         * it is enabled here (CLK_OFF must clear) before VIDEOCC is touched. Still gated by
         * Parameters\VideoCcProbe=1 until verified on alioth; otherwise VIDEOCC stays unmapped. */
        const clock_window_t* window = clock_window_get(CLOCK_CTL_VIDEOCC);
        NTSTATUS video = (window && registry_query_u_long(L"VideoCcProbe", 0u) != 0u)
                             ? STATUS_SUCCESS
                             : STATUS_NOT_SUPPORTED;
#if defined(PEP_TARGET_8250)
        if (NT_SUCCESS(video)) {
            video = video_ahb_on(mmio);
            TraceEvents(TRACE_LEVEL_WARNING, TRACE_CLOCK, "clock: gcc_video_ahb_clk always-on status=%08lX", video);
        }
#endif
        if (NT_SUCCESS(video))
            video = map_one(&mmio->videocc, window->physical, window->bytes, PAGE_READWRITE | PAGE_NOCACHE);
        if (NT_SUCCESS(video)) {
            ULONG a = 0u, b = 0u;
            if (!mmio_read32(&mmio->videocc, 0xEECu, &a) ||
                !mmio_read32(&mmio->videocc, 0xEECu, &b) || a == MAXULONG || b == MAXULONG ||
                ((a ^ b) & CBCR_CLK_ENABLE)) {
                unmap_one(&mmio->videocc);
                video = STATUS_DEVICE_HARDWARE_ERROR;
            }
        }
        if (!NT_SUCCESS(video))
            TraceEvents(TRACE_LEVEL_WARNING, TRACE_CLOCK,
                        "clock: VIDEOCC mapping unavailable status=%08X", video);
        else
            TraceEvents(TRACE_LEVEL_INFORMATION, TRACE_CLOCK,
                        "clock: VIDEOCC mapped physical=%llX", window->physical);
    }
    return STATUS_SUCCESS;
rollback:
    mmio_d0_unmap_peripherals(mmio);
    return st;
}

VOID mmio_d0_unmap_peripherals(_Inout_ mmio_t* mmio)
{
    if (!mmio)
        return;
    unmap_one(&mmio->tlmm);
    unmap_one(&mmio->videocc);
    unmap_one(&mmio->disp_crm_common);
    unmap_one(&mmio->disp_crm);
    unmap_one(&mmio->dispcc);
    unmap_one(&mmio->gpucc);
    unmap_one(&mmio->tcsr);
    unmap_one(&mmio->gcc);
}

int mmio_read32(const mmio_window_t* w, ULONG offset, ULONG* value)
{
    if (!w || !w->base || !value || w->bytes < sizeof(ULONG) || (offset & 3u) ||
        (SIZE_T)offset > w->bytes - sizeof(ULONG))
        return 0;
    *value = READ_REGISTER_ULONG((volatile ULONG*)(w->base + offset));
    return 1;
}

int mmio_write32(const mmio_window_t* w, ULONG offset, ULONG value)
{
    if (!w || !w->base || w->bytes < sizeof(ULONG) || (offset & 3u) ||
        (SIZE_T)offset > w->bytes - sizeof(ULONG))
        return 0;
    WRITE_REGISTER_ULONG((volatile ULONG*)(w->base + offset), value);
    return 1;
}

NTSTATUS mmio_snapshot_command_db(_Outptr_result_maybenull_ UCHAR** copy, _Out_ SIZE_T* bytes)
{
    mmio_window_t w;
    UCHAR* buf;
    NTSTATUS st;
    ULONG version, magic;

    if (!copy || !bytes)
        return STATUS_INVALID_PARAMETER;
    *copy = NULL;
    *bytes = 0;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    RtlZeroMemory(&w, sizeof(w));

    st = map_one(&w, CMDDB_PHYS, CMDDB_MAX_BYTES, PAGE_READONLY | PAGE_NOCACHE);
    if (!NT_SUCCESS(st))
        return st;
    if (!mmio_read32(&w, 0, &version) || !mmio_read32(&w, 4, &magic) || version != CMDDB_VERSION ||
        magic != CMDDB_MAGIC) {
        TraceEvents(TRACE_LEVEL_WARNING, TRACE_RESOURCE,
                    "cmddb: header invalid base=%llX version=%08X magic=%08X",
                    (ULONGLONG)CMDDB_PHYS, version, magic);
        unmap_one(&w);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    buf = (UCHAR*)ExAllocatePool2(POOL_FLAG_NON_PAGED, CMDDB_MAX_BYTES, POOL_TAG);
    if (!buf) {
        unmap_one(&w);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    /* a 32-bit read loop: the window is device-attribute memory, so avoid RtlCopyMemory's
     * unaligned and vector paths. */

    {
        SIZE_T off;
        for (off = 0; off + 4u <= CMDDB_MAX_BYTES; off += 4u)
            *(ULONG*)(buf + off) = READ_REGISTER_ULONG((volatile ULONG*)(w.base + off));
    }
    unmap_one(&w);
    *copy = buf;
    *bytes = CMDDB_MAX_BYTES;
    return STATUS_SUCCESS;
}
