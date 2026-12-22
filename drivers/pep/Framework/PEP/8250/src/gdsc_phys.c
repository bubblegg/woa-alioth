#include "gdsc_phys.h"
#include "gcc.h"
#include "domains.h"
#include <string.h>
static const molokai_gdsc_location_t verified[] = {
    {"ufs_phy_gdsc", OEM_UFS_PHY_DOMAIN_ID, GCC_WINDOW_PHYS, GCC_WINDOW_BYTES, 0x77004u,
     UINT64_C(0x00177004), RAIL_VDD_CX | RAIL_VDD_MX, 1u},
    {"usb30_prim_gdsc", 0x00020029u, GCC_WINDOW_PHYS, GCC_WINDOW_BYTES, 0xF004u,
     UINT64_C(0x0010F004), RAIL_VDD_CX | RAIL_VDD_MX, 0u},
    {"disp_cc_mdss_core_gdsc", 0x00020006u, DISP_CC_PHYS, DISP_CC_BYTES, DISP_CORE_GDSCR_OFFSET,
     DISP_CORE_GDSCR_PHYS, RAIL_VDD_MM | RAIL_VDD_MX, 0u},
    {"mdss_core_gdsc", 0x00020006u, DISP_CC_PHYS, DISP_CC_BYTES, DISP_CORE_GDSCR_OFFSET,
     DISP_CORE_GDSCR_PHYS, RAIL_VDD_MM | RAIL_VDD_MX, 0u},
    {"cx_gdsc", 0x00020034u, GPU_CC_PHYS, GPU_CC_BYTES, GPU_CX_GDSCR_OFFSET, GPU_CX_GDSCR_PHYS,
     RAIL_VDD_CX | RAIL_VDD_MX, 0u},
    {"mvsc_gdsc", 0x00020038u, VIDEO_CC_PHYS, VIDEO_CC_BYTES, VIDEO_MVSC_GDSCR_OFFSET,
     VIDEO_MVSC_GDSCR_PHYS, RAIL_VDD_MM | RAIL_VDD_MX, 0u},
    {"mvs0_gdsc", 0x00020037u, VIDEO_CC_PHYS, VIDEO_CC_BYTES, VIDEO_MVS0_GDSCR_OFFSET,
     VIDEO_MVS0_GDSCR_PHYS, RAIL_VDD_MM | RAIL_VDD_MX, 0u},
    {"mvs1_gdsc", 0x00020039u, VIDEO_CC_PHYS, VIDEO_CC_BYTES, VIDEO_MVS1_GDSCR_OFFSET,
     VIDEO_MVS1_GDSCR_PHYS, RAIL_VDD_MM | RAIL_VDD_MX, 0u},
    {"pcie_0_gdsc", 0xC1C9C0D4u, GCC_WINDOW_PHYS, GCC_WINDOW_BYTES, 0x6B004u,
     UINT64_C(0x0016B004), RAIL_VDD_CX | RAIL_VDD_MX, 0u}};  /* SM8250 has no separate PCIe0 PHY GDSC */

const molokai_gdsc_location_t* molokai_gdsc_at(uint32_t index)
{
    return index < sizeof(verified) / sizeof(verified[0]) ? &verified[index] : NULL;
}

int molokai_gdsc_location(const char* domain, molokai_gdsc_location_t* out)
{
    unsigned i;
    oem_power_domain_t oem;
    if (!domain || !*domain || !out)
        return 0;
    for (i = 0u; i < sizeof(verified) / sizeof(verified[0]); ++i) {
        const molokai_gdsc_location_t* p = &verified[i];
        if (strcmp(domain, p->domain))
            continue;
        if (!oem_get_power_domain(domain, &oem) || oem.id != p->native_clock_id ||
            !p->controller_bytes || p->gdscr_offset > p->controller_bytes - 4u ||
            p->gdscr_physical != p->controller_physical + (uint64_t)p->gdscr_offset)
            return 0;
        /* reference HAL addresses require independent validation against the Molokai map. */

        *out = *p;
        return 1;
    }
    return 0;
}
