#include "aic_wificx_caps.h"

NTSTATUS AicWifiCxPublishCapabilities(WDFDEVICE Device, const AIC_WIFICX_CAP_PROFILE &Profile,
                                      AIC_WIFICX_BAND_MAP (&Published)[2])
{
    AIC_WIFICX_BAND_MAP maps[2];
    if (!Device || !AicWifiCxBuildBandMaps(Profile, maps)) return STATUS_INVALID_PARAMETER;

    WIFI_DEVICE_CAPABILITIES device;
    WIFI_DEVICE_CAPABILITIES_INIT(&device);
    device.HardwareRadioState = Profile.HardwareRadioOn;
    device.SoftwareRadioState = Profile.SoftwareRadioOn;
    device.NumRxStreams = Profile.RxStreams;
    device.NumTxStreams = Profile.TxStreams;
    RtlCopyMemory(device.FirmwareVersion, Profile.FirmwareVersion, Profile.FirmwareVersionBytes);

    WIFI_STATION_CAPABILITIES station;
    WIFI_STATION_CAPABILITIES_INIT(&station);
    DOT11_AUTH_CIPHER_PAIR open = {DOT11_AUTH_ALGO_80211_OPEN, DOT11_CIPHER_ALGO_NONE};
    station.ScanSSIDListSize = 1;
    station.DesiredSSIDListSize = 1;
    station.NumSupportedUnicastAlgorithms = station.NumSupportedMulticastDataAlgorithms = 1;
    station.UnicastAlgorithmsList = station.MulticastDataAlgorithmsList = &open;

    UINT32 width = 20;
    WIFI_BAND_INFO info[2] = {};
    ULONG count = 0;
    for (unsigned b = 0; b < 2; ++b) {
        if (!maps[b].ChannelCount) continue;
        info[count++] = {b == 0 ? WDI_BAND_ID_2400 : WDI_BAND_ID_5000, TRUE,
                         maps[b].PhyCount, maps[b].Phys, maps[b].ChannelCount, maps[b].Channels, 1, &width};
    }
    WIFI_BAND_CAPABILITIES bands = {sizeof(bands), count, info};
    WIFI_PHY_CAPABILITIES phys = {sizeof(phys), Profile.PhyCount, Profile.Phys};
    auto status = WifiDeviceSetDeviceCapabilities(Device, &device);
    if (status == STATUS_SUCCESS) status = WifiDeviceSetStationCapabilities(Device, &station);
    if (status == STATUS_SUCCESS) status = WifiDeviceSetPhyCapabilities(Device, &phys);
    if (status == STATUS_SUCCESS) status = WifiDeviceSetBandCapabilities(Device, &bands);
    if (status == STATUS_SUCCESS) {
        Published[0] = maps[0];
        Published[1] = maps[1];
    }
    return status;
}
