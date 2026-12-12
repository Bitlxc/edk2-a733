#include "aic_wificx_assoc.h"
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; \
} } while (0)

int main()
{
    // Golden wire image, intentionally independent of the WDK macros.
    const uint8_t golden[] = {
        0x34, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x78, 0x56, 0x34, 0x12,
        0x35, 0, 70, 0,
        0x02, 0, 6, 0, 2, 1, 2, 3, 4, 5,
        0x2D, 0, 48, 0,
        0, 0, 0, 0, 0, 0, 0, 0,
        0, // Reassociation.
        1, 0, 0, 0, // Open authentication.
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // Ciphers.
        0, 0, 1, // Bridging, port authorization, WMM.
        3, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x19, 0, 4, 0, 10, 0, 0, 0,
    };
    static_assert(sizeof(golden) == AicWifiCxAssocMessageBytes);
    AIC_D80_OPEN_TARGET target = {{5180, 1}, {2, 1, 2, 3, 4, 5}, {'A'}, 1, 0};
    static const uint8_t ies[] = {0xDD, 0x02, 0x12, 0x34};
    AIC_D80_OPEN_LINK link = {0, 1, 1, 1, sizeof(ies), sizeof(ies), ies, ies};
    uint8_t out[sizeof(golden) + 1];
    memset(out, 0xA5, sizeof(out));
    auto encode = [&](WDI_PHY_TYPE phy, size_t length = AicWifiCxAssocMessageBytes, uint16_t port = 0x1234) {
        return AicWifiCxEncodeAssociation(port, 0x12345678, &target, &link, phy, out, length);
    };
    CHECK(encode(WDI_PHY_TYPE_UNKNOWN) == 0);
    CHECK(encode(WDI_PHY_TYPE_HE, sizeof(golden) - 1) == 0);
    CHECK(encode(WDI_PHY_TYPE_HE, sizeof(golden), WDI_PORT_ID_ADAPTER) == 0);
    CHECK(encode(WDI_PHY_TYPE_ERP) == 0);
    target.Bssid[0] = 1;
    CHECK(encode(WDI_PHY_TYPE_HE) == 0);
    target.Bssid[0] = 2;
    target.Channel.FrequencyMhz = 5181;
    CHECK(encode(WDI_PHY_TYPE_HE) == 0);
    target.Channel.FrequencyMhz = 5180;
    link.Qos = 2;
    CHECK(encode(WDI_PHY_TYPE_HE) == 0);
    for (uint8_t byte : out) CHECK(byte == 0xA5);
    link.Qos = 1;
    CHECK(encode(WDI_PHY_TYPE_HE) == sizeof(golden));
    CHECK(memcmp(out, golden, sizeof(golden)) == 0 && out[sizeof(golden)] == 0xA5);

    uint8_t rejection[sizeof(golden)];
    memcpy(rejection, golden, sizeof(rejection));
    rejection[34] = 1; // Generic firmware failure, not falsely attributed to an auth/assoc stage.
    rejection[38] = 0x34;
    rejection[39] = 0x12;
    rejection[43] = 0; // No negotiated authentication.
    rejection[61] = 0; // No negotiated WMM.
    rejection[70] = 0; // No established band.
    rejection[86] = 0; // No established PHY.
    link.StatusCode = 0x1234;
    CHECK(encode(WDI_PHY_TYPE_HE) == 0);
    CHECK(encode(WDI_PHY_TYPE_UNKNOWN) == sizeof(rejection));
    CHECK(memcmp(out, rejection, sizeof(rejection)) == 0 && out[sizeof(rejection)] == 0xA5);
    const uint8_t disconnect[] = {
        0x34, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x78, 0x56, 0x34, 0x12,
        0xBC, 0, 10, 0, 2, 1, 2, 3, 4, 5, 61, 0, 0, 0,
    };
    static_assert(sizeof(disconnect) == AicWifiCxDisassocMessageBytes);
    memset(out, 0xA5, sizeof(out));
    auto encodeLoss = [&](uint16_t port, size_t capacity) {
        return AicWifiCxEncodeDisassociation(port, 0x12345678, target.Bssid, out, capacity);
    };
    CHECK(encodeLoss(WDI_PORT_ID_ADAPTER, sizeof(disconnect)) == 0);
    CHECK(encodeLoss(0x1234, sizeof(disconnect) - 1) == 0);
    target.Bssid[0] = 1;
    CHECK(encodeLoss(0x1234, sizeof(disconnect)) == 0);
    for (uint8_t byte : out) CHECK(byte == 0xA5);
    target.Bssid[0] = 2;
    CHECK(encodeLoss(0x1234, sizeof(disconnect)) == sizeof(disconnect));
    CHECK(memcmp(out, disconnect, sizeof(disconnect)) == 0 && out[sizeof(disconnect)] == 0xA5);
    puts("WiFiCx disassociation wire mock passed (generic loss, no fabricated 802.11 reason).");
    puts("WiFiCx association wire mock passed (success, rejection, fail-closed inputs).");
    return 0;
}
