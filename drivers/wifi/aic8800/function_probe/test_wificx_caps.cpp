#include "aic_wificx_caps.h"
#include <cstdio>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main()
{
    static const uint8_t version[] = "mock";
    AIC_D80_SCAN_CHANNEL channels[] = {{2412, 0}, {5180, 1}, {2484, 0}};
    WIFI_PHY_INFO phys[3] = {};
    phys[0].PhyType = WDI_PHY_TYPE_HRDSSS;
    phys[1].PhyType = WDI_PHY_TYPE_OFDM;
    phys[2].PhyType = WDI_PHY_TYPE_HT;
    for (auto &phy : phys) {
        phy.NumberDataRateEntries = 1;
        phy.DataRateList[0] = {WDI_DATA_RATE_RX_RATE | WDI_DATA_RATE_TX_RATE, 12};
    }
    AIC_WIFICX_CAP_PROFILE profile = {channels, 3, phys, 3, {1, 2, 3}, version, 4, 1, 1, true, true};
    AIC_WIFICX_BAND_MAP maps[2] = {};
    CHECK(AicWifiCxBuildBandMaps(profile, maps));
    CHECK(maps[0].ChannelCount == 2 && maps[1].ChannelCount == 1);
    CHECK(maps[0].Channels[0].ChannelNumber == 1 && maps[0].Channels[1].ChannelNumber == 14);
    CHECK(maps[1].Channels[0].ChannelNumber == 36);
    CHECK(maps[0].PhyCount == 2 && maps[1].PhyCount == 2 && maps[0].Phys[1] == WDI_PHY_TYPE_HT);
    CHECK(maps[1].Channels[0].ChannelCenterFrequency == 5180);

    AIC_D80_PASSIVE_PROFILE lmac = {};
    lmac.ChannelCount = 3;
    lmac.Channels[0] = channels[2];
    lmac.Channels[1] = channels[0];
    lmac.Channels[2] = channels[1];
    CHECK(AicWifiCxMatchesLmacChannels(maps, lmac));
    lmac.ChannelCount = 2;
    CHECK(!AicWifiCxMatchesLmacChannels(maps, lmac));
    lmac.ChannelCount = 3;
    lmac.Channels[2].FrequencyMhz = 5200;
    CHECK(!AicWifiCxMatchesLmacChannels(maps, lmac));
    lmac.Channels[2] = lmac.Channels[0];
    CHECK(!AicWifiCxMatchesLmacChannels(maps, lmac));
    CHECK(AicWifiCxAdvertisesPhy(maps, 1, WDI_PHY_TYPE_OFDM));
    CHECK(AicWifiCxAdvertisesPhy(maps, 0, WDI_PHY_TYPE_HT));
    CHECK(!AicWifiCxAdvertisesPhy(maps, 0, WDI_PHY_TYPE_HE));
    CHECK(!AicWifiCxAdvertisesPhy(maps, 1, WDI_PHY_TYPE_HRDSSS));
    CHECK(!AicWifiCxAdvertisesPhy(maps, 2, WDI_PHY_TYPE_HT));

    profile.PhyBands[0] = 2;
    CHECK(!AicWifiCxBuildBandMaps(profile, maps));
    profile.PhyBands[0] = 1;
    channels[1].FrequencyMhz = 5000;
    CHECK(!AicWifiCxBuildBandMaps(profile, maps));
    channels[1].FrequencyMhz = 5180;
    phys[2].PhyType = phys[0].PhyType;
    profile.PhyBands[2] = 1;
    CHECK(!AicWifiCxBuildBandMaps(profile, maps));
    phys[2].PhyType = WDI_PHY_TYPE_HT;
    phys[0].DataRateList[0].DataRateFlag = 0x80;
    CHECK(!AicWifiCxBuildBandMaps(profile, maps));
    phys[0].DataRateList[0].DataRateFlag = WDI_DATA_RATE_RX_RATE | WDI_DATA_RATE_TX_RATE;
    profile.PhyCount = 1;
    CHECK(!AicWifiCxBuildBandMaps(profile, maps));
    CHECK(maps[1].PhyCount == 2 && maps[1].Channels[0].ChannelNumber == 36);
    std::puts("WiFiCx capability profile mock passed: channel maps, PHY coverage and fail-closed validation.");
    return 0;
}
