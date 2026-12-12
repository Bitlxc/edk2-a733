#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
extern "C" {
#include "aic_sdio_probe.h" // Instantiate GUID_SDBUS_INTERFACE_STANDARD.
}
#include "aic_wlan_platform.h"

extern "C" DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD AicWlanDeviceAdd;

static NTSTATUS AicWlanDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Driver);
    AIC_WLAN_PLATFORM platform{};
    const auto status = AicWlanGetPlatform(DeviceInit, &platform);
    if (status != STATUS_SUCCESS) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                   "AicD80Wlan: no platform configuration (0x%08lX)\n", static_cast<ULONG>(status));
        return NT_SUCCESS(status) ? STATUS_DEVICE_PROTOCOL_ERROR : status;
    }
    if (platform.DeviceAttributes.Size != sizeof(platform.DeviceAttributes)) return STATUS_INVALID_PARAMETER;
    WDFDEVICE device = nullptr;
    return AicWifiCxCreateWlanDevice(DeviceInit, &platform.DeviceAttributes, &platform.Pnp,
                                    &platform.Wifi, platform.QueryD0, &device);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AicWlanDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
