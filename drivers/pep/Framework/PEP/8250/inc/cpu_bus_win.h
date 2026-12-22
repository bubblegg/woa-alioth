#pragma once
#include "driver.h"

/* SM8250 CPU-driven memory scaling (r76): L3 (EPSS L3) and CPU->DDR bandwidth follow the CPU clusters'
 * operating points, as Linux sm8250 does through its CPU OPP tables. See cpu_bus_win.c. */
NTSTATUS cpu_bus_prepare(WDFDEVICE dev);
VOID cpu_bus_start(WDFDEVICE dev);
VOID cpu_bus_stop(WDFDEVICE dev);
VOID cpu_bus_release(WDFDEVICE dev);
/* a CPU domain (0 silver, 1 gold, 2 prime) now runs at frequency_hz; callable at <= DISPATCH_LEVEL */
VOID cpu_bus_note(ULONG domain, ULONG frequency_hz);
