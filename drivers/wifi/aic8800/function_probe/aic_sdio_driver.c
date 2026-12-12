#include <ntddk.h>
#include <wdf.h>
#include <initguid.h> /* Instantiate GUID_SDBUS_INTERFACE_STANDARD for sdbus.lib. */
#include "aic_sdio_probe.h"

typedef struct _AIC_PROBE_DEVICE {
    AIC_SDIO_PROBE_CONTEXT BusProbe;
    AIC_SDIO_PROBE_RESULT Identity;
    USHORT BlockSize;
} AIC_PROBE_DEVICE;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AIC_PROBE_DEVICE, AicGetProbeDevice)

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD AicProbeDeviceAdd;
static EVT_WDF_DEVICE_D0_ENTRY AicProbeD0Entry;

static NTSTATUS
AicProbeD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    AIC_PROBE_DEVICE *context = AicGetProbeDevice(Device);
    AIC_SDIO_PROBE_CONTEXT *probe = &context->BusProbe;
    AIC_SDIO_PROBE_RESULT *result = &context->Identity;
    NTSTATUS status, blockStatus, closeStatus;

    UNREFERENCED_PARAMETER(PreviousState);
    PAGED_CODE();

    status = AicSdioProbeOpen(probe, WdfDeviceWdmGetPhysicalDevice(Device),
                              WdfDeviceWdmGetAttachedDevice(Device));
    if (!NT_SUCCESS(status)) {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                   "AicD80SdioProbe: SD bus open failed (status=0x%08lX)\n", (ULONG)status);
        return status;
    }

    status = AicSdioProbeVerifyPdo(probe, 1, result);
    if (NT_SUCCESS(status)) {
        blockStatus = AicSdioD80QueryBlockSize(probe, &context->BlockSize);
        if (!NT_SUCCESS(blockStatus)) {
            context->BlockSize = 0;
            status = blockStatus;
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                       "AicD80SdioProbe: block-size query failed after identity match (status=0x%08lX)\n",
                       (ULONG)blockStatus);
        } else {
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
                       "AicD80SdioProbe: SDIO function %u matched %04lX:%04lX, block size %u\n",
                       (ULONG)result->FunctionNumber, (ULONG)(result->Manfid >> 16),
                       (ULONG)(result->Manfid & 0xFFFFU), (ULONG)context->BlockSize);
        }
    } else {
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                   "AicD80SdioProbe: identity check failed (stage=%u, function=%u, status=0x%08lX)\n",
                   (ULONG)result->Stage, (ULONG)result->FunctionNumber, (ULONG)status);
    }

    /* The probe owns no interface while awaiting further PnP/power callbacks. */
    closeStatus = AicSdioProbeClose(probe);
    return status == STATUS_SUCCESS ? closeStatus : status;
}

static NTSTATUS
AicProbeDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDFDEVICE device;

    UNREFERENCED_PARAMETER(Driver);
    PAGED_CODE();

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceD0Entry = AicProbeD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AIC_PROBE_DEVICE);
    return WdfDeviceCreate(&DeviceInit, &attributes, &device);
}

NTSTATUS
DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;

    WDF_DRIVER_CONFIG_INIT(&config, AicProbeDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                           &config, WDF_NO_HANDLE);
}
