#ifndef MOLOKAI_GDSC_PHYS_H
#define MOLOKAI_GDSC_PHYS_H
/* SM8250 GDSCR locations (Linux dispcc-sm8250.c / gcc-sm8250.c). */

#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define DISP_CC_PHYS UINT64_C(0x0AF00000)
#define DISP_CC_BYTES 0x00010000u
#define DISP_CORE_GDSCR_OFFSET 0x00003000u
#define DISP_CORE_GDSCR_PHYS UINT64_C(0x0AF03000)
#define GPU_CC_PHYS UINT64_C(0x03D90000)
#define GPU_CC_BYTES 0x0000A000u
#define GPU_CX_GDSCR_OFFSET 0x0000106Cu
#define GPU_CX_GDSCR_PHYS UINT64_C(0x03D9106C)
#define VIDEO_CC_PHYS UINT64_C(0x0ABF0000)
#define VIDEO_CC_BYTES 0x00010000u
#define VIDEO_MVSC_GDSCR_OFFSET 0x00000BF8u
#define VIDEO_MVSC_GDSCR_PHYS UINT64_C(0x0ABF0BF8)
#define VIDEO_MVS0_GDSCR_OFFSET 0x00000D18u
#define VIDEO_MVS0_GDSCR_PHYS UINT64_C(0x0ABF0D18)
#define VIDEO_MVS1_GDSCR_OFFSET 0x00000D98u
#define VIDEO_MVS1_GDSCR_PHYS UINT64_C(0x0ABF0D98)
#define RAIL_VDD_CX 0x01u
#define RAIL_VDD_MM 0x08u
#define RAIL_VDD_MX 0x10u

typedef struct molokai_gdsc_location {
    const char* domain;
    uint32_t native_clock_id;
    uint64_t controller_physical;
    uint32_t controller_bytes;
    uint32_t gdscr_offset;
    uint64_t gdscr_physical;
    uint32_t rail_mask;
    uint8_t required_client;
} molokai_gdsc_location_t;

/* map only address-verified domains; reference BSP addresses require Molokai validation. */

int molokai_gdsc_location(const char* domain, molokai_gdsc_location_t* out);
const molokai_gdsc_location_t* molokai_gdsc_at(uint32_t index);
#ifdef __cplusplus
}
#endif
#endif
