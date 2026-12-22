/*
 * spi5stub.c - do-nothing function driver for \_SB.SPI5 (ACPI\QCOM250E, QUP0 SE4).
 * It only makes the SPI5 device "started" so devices depending on it (TSC1 touch, via _DEP / its
 * SpiSerialBus resource) can start. It never touches the hardware: ft3658spi drives SE4 itself.
 */
#include <ntddk.h>
#include <wdf.h>

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD StubDeviceAdd;

_Use_decl_annotations_
NTSTATUS StubDeviceAdd(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDFDEVICE dev;
    UNREFERENCED_PARAMETER(drv);
    return WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &dev);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, StubDeviceAdd);
    return WdfDriverCreate(drv, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
