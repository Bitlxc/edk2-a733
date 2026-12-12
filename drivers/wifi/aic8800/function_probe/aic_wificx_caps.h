#pragma once

#include "aic_wificx_scan_request.h"

constexpr ULONG AicWifiCxMaxPhys = 7;

struct AIC_WIFICX_CAP_PROFILE {
    const AIC_D80_SCAN_CHANNEL *Channels;
    size_t ChannelCount;
    WIFI_PHY_INFO *Phys;
    ULONG PhyCount;
    // For each PHY: bit 0 for 2.4 GHz, bit 1 for 5 GHz.
    uint8_t PhyBands[AicWifiCxMaxPhys];
    const uint8_t *FirmwareVersion;
    size_t FirmwareVersionBytes; // Bytes before NUL.
    uint8_t RxStreams, TxStreams;
    bool HardwareRadioOn, SoftwareRadioOn;
};

struct AIC_WIFICX_BAND_MAP {
    ULONG ChannelCount, PhyCount;
    WDI_CHANNEL_MAPPING_ENTRY Channels[AIC_D80_SCAN_MAX_CHANNELS];
    WDI_PHY_TYPE Phys[AicWifiCxMaxPhys];
};

bool AicWifiCxPhyFitsBand(uint8_t Band, WDI_PHY_TYPE Phy);
bool AicWifiCxBuildBandMaps(const AIC_WIFICX_CAP_PROFILE &Profile, AIC_WIFICX_BAND_MAP (&Maps)[2]);
bool AicWifiCxMatchesLmacChannels(const AIC_WIFICX_BAND_MAP (&Maps)[2], const AIC_D80_PASSIVE_PROFILE &Lmac);
bool AicWifiCxAdvertisesPhy(const AIC_WIFICX_BAND_MAP (&Maps)[2], uint8_t Band, WDI_PHY_TYPE Phy);

// Call from the WiFiCx hardware-prepare path after device initialization.
// Pass the same approved channel set used by LMAC; nothing here grants TX
// approval or proves a link's negotiated PHY. Abort device start on failure.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxPublishCapabilities(WDFDEVICE Device, const AIC_WIFICX_CAP_PROFILE &Profile,
                                      AIC_WIFICX_BAND_MAP (&Published)[2]);
