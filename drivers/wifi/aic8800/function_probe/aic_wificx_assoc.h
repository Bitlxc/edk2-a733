#pragma once

#include "aic_wificx_scan_request.h"

constexpr size_t AicWifiCxAssocMessageBytes = sizeof(WDI_MESSAGE_HEADER) + 74;
constexpr size_t AicWifiCxDisassocMessageBytes = sizeof(WDI_MESSAGE_HEADER) + 14;

// The open path cannot distinguish an AP frame from an implicit link loss.
size_t AicWifiCxEncodeDisassociation(uint16_t Port, uint32_t IhvId, const uint8_t *Bssid,
                                     uint8_t *Buffer, size_t Capacity);

// Successful results require the established PHY. Rejections have no link
// and use UNKNOWN. Borrowed firmware IEs are not complete frame bodies.
size_t AicWifiCxEncodeAssociation(uint16_t Port, uint32_t IhvId,
                                  const AIC_D80_OPEN_TARGET *Target, const AIC_D80_OPEN_LINK *Link,
                                  WDI_PHY_TYPE Phy, uint8_t *Buffer, size_t Capacity);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxPublishAssociation(WDFDEVICE Device, uint16_t Port, uint32_t IhvId,
                                     const AIC_D80_OPEN_TARGET *Target, const AIC_D80_OPEN_LINK *Link,
                                     WDI_PHY_TYPE Phy);
