#include "aic_wificx_assoc.h"

NTSTATUS AicWifiCxPublishAssociation(WDFDEVICE Device, uint16_t Port, uint32_t IhvId,
                                     const AIC_D80_OPEN_TARGET *Target, const AIC_D80_OPEN_LINK *Link,
                                     WDI_PHY_TYPE Phy)
{
    WDFMEMORY memory;
    PVOID buffer;
    auto status = WdfMemoryCreate(WDF_NO_OBJECT_ATTRIBUTES, NonPagedPoolNx, 'aDiA',
                                  AicWifiCxAssocMessageBytes, &memory, &buffer);
    if (!NT_SUCCESS(status)) return status;
    if (AicWifiCxEncodeAssociation(Port, IhvId, Target, Link, Phy,
        static_cast<uint8_t *>(buffer), AicWifiCxAssocMessageBytes) == AicWifiCxAssocMessageBytes) {
        WifiDeviceReceiveIndication(Device, WDI_INDICATION_ASSOCIATION_RESULT, memory);
    } else status = STATUS_DEVICE_PROTOCOL_ERROR;
    WdfObjectDelete(memory);
    return status;
}
