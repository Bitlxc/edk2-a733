#include "aic_wificx_bss.h"
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; \
} } while (0)

int main(void)
{
    static const uint8_t beacon[] = {
        0x08, 0, 53, 0, 0x02, 0, 6, 0, 2, 0, 0, 0, 0, 9, 0x0A, 0, 15, 0,
        0x11, 0x22, 0, 0, 0, 0, 0, 0, 100, 0, 0x11, 0, 0, 1, 'A',
        0x0B, 0, 8, 0, 0xCD, 0xFF, 0xFF, 0xFF, 70, 0, 0, 0,
        0x3A, 0, 8, 0, 36, 0, 0, 0, 2, 0, 0, 0
    };
    static const uint8_t probe[] = {
        0x08, 0, 53, 0, 0x02, 0, 6, 0, 2, 0, 0, 0, 0, 9, 0x09, 0, 15, 0,
        0x11, 0x22, 0, 0, 0, 0, 0, 0, 100, 0, 0x11, 0, 0, 1, 'A',
        0x0B, 0, 8, 0, 0xCD, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0,
        0x3A, 0, 8, 0, 14, 0, 0, 0, 1, 0, 0, 0
    };
    uint8_t params[56] = {39, 0, 0x80, 0, 0x3C, 0x14, 1, 0, 1, 205};
    uint8_t out[sizeof(beacon) + 1];
    uint8_t storage[2 * sizeof(beacon) + 1];
    AIC_D80_SCAN_RESULT result;
    AIC_WIFICX_BSS_BATCH batch;
    size_t i, bytes;

    params[12] = 0x80; params[28] = 2; params[33] = 9;
    memcpy(params + 36, beacon + 18, 15);
    memset(params + 51, 0xDE, 5); /* Padding is not part of the frame. */
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, params, sizeof(params), &result) == AicD80Ok);
    memset(out, 0xA5, sizeof(out));
    CHECK(AicWifiCxEncodeBss(&result, 101, out, sizeof(out)) == 0);
    CHECK(AicWifiCxEncodeBss(&result, 70, out, sizeof(beacon) - 1) == 0);
    ++result.Bssid[5];
    CHECK(AicWifiCxEncodeBss(&result, 70, out, sizeof(out)) == 0);
    --result.Bssid[5];
    result.FrequencyMhz = 5181;
    CHECK(AicWifiCxEncodeBss(&result, 70, out, sizeof(out)) == 0);
    result.FrequencyMhz = 5180;
    for (i = 0; i < sizeof(out); ++i) CHECK(out[i] == 0xA5);
    CHECK(AicWifiCxEncodeBss(&result, 70, out, sizeof(beacon)) == sizeof(beacon));
    CHECK(memcmp(out, beacon, sizeof(beacon)) == 0 && out[sizeof(beacon)] == 0xA5);

    params[2] = params[12] = 0x50;
    params[4] = 0xB4; params[5] = 0x09; params[6] = 0; /* 2484 MHz, channel 14. */
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, params, sizeof(params), &result) == AicD80Ok);
    memset(out, 0xA5, sizeof(out));
    CHECK(AicWifiCxEncodeBss(&result, 0, out, sizeof(probe)) == sizeof(probe));
    CHECK(memcmp(out, probe, sizeof(probe)) == 0 && out[sizeof(probe)] == 0xA5);
    puts("WiFiCx BSS TLV mock passed: beacon/probe golden vectors, exact lengths and atomic rejection.");

    memset(storage, 0xA5, sizeof(storage));
    CHECK(AicWifiCxBssBatchBegin(&batch, storage, 2 * sizeof(probe)));
    CHECK(AicWifiCxBssBatchStage(&batch, &result, 0));
    params[2] = params[12] = 0x80;
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, params, sizeof(params), &result) == AicD80Ok);
    CHECK(AicWifiCxBssBatchStage(&batch, &result, 0));
    memset(params, 0, sizeof(params)); /* Reuse the RX loan before delivery. */
    CHECK(AicWifiCxBssBatchFinish(&batch, 1, &bytes) && bytes == 2 * sizeof(probe));
    CHECK(memcmp(storage, probe, sizeof(probe)) == 0);
    CHECK(storage[sizeof(probe) + 14] == 0x0A);
    CHECK(memcmp(storage + sizeof(probe) + 18, probe + 18, sizeof(probe) - 18) == 0);
    CHECK(storage[bytes] == 0xA5);
    CHECK(!AicWifiCxBssBatchFinish(&batch, 1, &bytes) && bytes == 0);
    CHECK(!AicWifiCxBssBatchStage(&batch, &result, 0));

    params[0] = 39; params[2] = 0x80; params[4] = 0x6C; params[5] = 0x09;
    params[12] = 0x80; params[28] = 2; params[33] = 9;
    memcpy(params + 36, beacon + 18, 15);
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, params, sizeof(params), &result) == AicD80Ok);
    CHECK(AicWifiCxBssBatchBegin(&batch, storage, sizeof(beacon)));
    CHECK(AicWifiCxBssBatchStage(&batch, &result, 70));
    CHECK(!AicWifiCxBssBatchStage(&batch, &result, 70));
    CHECK(!AicWifiCxBssBatchFinish(&batch, 1, &bytes) && bytes == 0);
    CHECK(AicWifiCxBssBatchBegin(&batch, storage, sizeof(storage)));
    CHECK(AicWifiCxBssBatchStage(&batch, &result, 70));
    CHECK(!AicWifiCxBssBatchFinish(&batch, 0, &bytes) && bytes == 0);
    CHECK(AicWifiCxBssBatchBegin(&batch, storage, sizeof(storage)));
    CHECK(AicWifiCxBssBatchFinish(&batch, 1, &bytes) && bytes == 0);
    puts("WiFiCx BSS batch mock passed: RX reuse, one delivery, overflow discard, abort and empty success.");
    return 0;
}
