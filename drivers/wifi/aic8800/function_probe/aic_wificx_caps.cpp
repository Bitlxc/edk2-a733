#include "aic_wificx_caps.h"

bool AicWifiCxPhyFitsBand(uint8_t Band, WDI_PHY_TYPE Phy)
{
    if (Band > 1) return false;
    switch (Phy) {
    case WDI_PHY_TYPE_DSSS:
    case WDI_PHY_TYPE_HRDSSS:
    case WDI_PHY_TYPE_ERP: return Band == 0;
    case WDI_PHY_TYPE_OFDM:
    case WDI_PHY_TYPE_VHT: return Band == 1;
    case WDI_PHY_TYPE_HT:
    case WDI_PHY_TYPE_HE: return true;
    default: return false;
    }
}

bool AicWifiCxBuildBandMaps(const AIC_WIFICX_CAP_PROFILE &Profile, AIC_WIFICX_BAND_MAP (&Maps)[2])
{
    if (!Profile.Phys || Profile.PhyCount == 0 || Profile.PhyCount > AicWifiCxMaxPhys ||
        !Profile.FirmwareVersion || Profile.FirmwareVersionBytes == 0 ||
        Profile.FirmwareVersionBytes >= MAX_FIRMWARE_VERSION_LENGTH || !Profile.RxStreams || !Profile.TxStreams ||
        !AicD80ValidateScanChannels(Profile.Channels, Profile.ChannelCount)) return false;
    for (size_t i = 0; i < Profile.FirmwareVersionBytes; ++i)
        if (Profile.FirmwareVersion[i] < 0x20 || Profile.FirmwareVersion[i] > 0x7E) return false;

    unsigned channelBands = 0, phyBands = 0;
    for (size_t i = 0; i < Profile.ChannelCount; ++i) {
        const auto &ch = Profile.Channels[i];
        // 5000 MHz would map to logical channel zero.
        if (ch.Band == 1 && ch.FrequencyMhz <= 5000) return false;
        channelBands |= 1U << ch.Band;
    }
    for (ULONG i = 0; i < Profile.PhyCount; ++i) {
        const auto &phy = Profile.Phys[i];
        const unsigned bands = Profile.PhyBands[i];
        if (!bands || (bands & ~channelBands) || !phy.NumberDataRateEntries ||
            phy.NumberDataRateEntries > WDI_MAX_DATA_RATE_ENTRIES) return false;
        for (uint8_t b = 0; b < 2; ++b)
            if ((bands & (1U << b)) && !AicWifiCxPhyFitsBand(b, phy.PhyType)) return false;
        for (ULONG j = 0; j < i; ++j)
            if (Profile.Phys[j].PhyType == phy.PhyType) return false;
        constexpr unsigned rxTx = WDI_DATA_RATE_RX_RATE | WDI_DATA_RATE_TX_RATE;
        for (size_t r = 0; r < phy.NumberDataRateEntries; ++r) {
            const auto &rate = phy.DataRateList[r];
            if (rate.DataRateValue < 2 || !(rate.DataRateFlag & rxTx) ||
                (rate.DataRateFlag & ~(rxTx | WDI_DATA_RATE_NON_STANDARD))) return false;
        }
        phyBands |= bands;
    }
    if (phyBands != channelBands) return false;

    Maps[0] = {};
    Maps[1] = {};
    for (size_t i = 0; i < Profile.ChannelCount; ++i) {
        const auto &ch = Profile.Channels[i];
        const UINT32 mhz = ch.FrequencyMhz;
        const UINT32 number = ch.Band == 1 ? (mhz - 5000) / 5 : mhz == 2484 ? 14 : 1 + (mhz - 2412) / 5;
        auto &map = Maps[ch.Band];
        map.Channels[map.ChannelCount++] = {number, mhz};
    }
    for (ULONG i = 0; i < Profile.PhyCount; ++i)
        for (unsigned b = 0; b < 2; ++b)
            if (Profile.PhyBands[i] & (1U << b)) Maps[b].Phys[Maps[b].PhyCount++] = Profile.Phys[i].PhyType;
    return true;
}

bool AicWifiCxMatchesLmacChannels(const AIC_WIFICX_BAND_MAP (&Maps)[2], const AIC_D80_PASSIVE_PROFILE &Lmac)
{
    if (!AicD80ValidateScanChannels(Lmac.Channels, Lmac.ChannelCount) ||
        Maps[0].ChannelCount > AIC_D80_SCAN_MAX_CHANNELS || Maps[1].ChannelCount > AIC_D80_SCAN_MAX_CHANNELS ||
        Maps[0].ChannelCount + Maps[1].ChannelCount != Lmac.ChannelCount) return false;
    for (unsigned i = 0; i < Lmac.ChannelCount; ++i) {
        const auto &ch = Lmac.Channels[i];
        const auto &map = Maps[ch.Band];
        ULONG j = 0;
        while (j < map.ChannelCount && map.Channels[j].ChannelCenterFrequency != ch.FrequencyMhz) ++j;
        if (j == map.ChannelCount) return false;
    }
    return true;
}

bool AicWifiCxAdvertisesPhy(const AIC_WIFICX_BAND_MAP (&Maps)[2], uint8_t Band, WDI_PHY_TYPE Phy)
{
    if (!AicWifiCxPhyFitsBand(Band, Phy)) return false;
    const auto &map = Maps[Band];
    if (map.PhyCount > AicWifiCxMaxPhys || !map.ChannelCount) return false;
    for (ULONG i = 0; i < map.PhyCount; ++i)
        if (map.Phys[i] == Phy) return true;
    return false;
}
