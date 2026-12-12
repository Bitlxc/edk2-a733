#include "aic_wificx_bss.h"

/* WiFiCx TLV identifiers and band IDs from dot11wificxtypes.hpp. */
enum {
    WdiTlvBssid = 0x02,
    WdiTlvBssEntry = 0x08,
    WdiTlvProbeResponse = 0x09,
    WdiTlvBeacon = 0x0A,
    WdiTlvSignal = 0x0B,
    WdiTlvChannel = 0x3A,
    WdiBand24 = 1,
    WdiBand5 = 2,
    TlvHeaderBytes = 4,
    MacHeaderBytes = 24,
    FixedBeaconBodyBytes = 12
};

static uint8_t *PutTlv(uint8_t *Buffer, uint16_t Type, uint16_t ValueBytes)
{
    Buffer[0] = (uint8_t)Type;
    Buffer[1] = (uint8_t)(Type >> 8);
    Buffer[2] = (uint8_t)ValueBytes;
    Buffer[3] = (uint8_t)(ValueBytes >> 8);
    return Buffer + TlvHeaderBytes;
}

static void PutU32(uint8_t *Buffer, uint32_t Value)
{
    unsigned i;
    for (i = 0; i < 4; ++i) Buffer[i] = (uint8_t)(Value >> (8U * i));
}

size_t AicWifiCxEncodeBss(const AIC_D80_SCAN_RESULT *Result,
                         uint32_t LinkQuality, uint8_t *Buffer, size_t Capacity)
{
    const uint8_t *frame;
    uint8_t *p;
    uint16_t mhz, frameType;
    uint32_t channel, band;
    size_t i, frameBytes;
    const size_t fixed = 4U * TlvHeaderBytes + 6U + 8U + 8U;

    if (Result == NULL || Buffer == NULL || Result->Frame == NULL || LinkQuality > 100 ||
        Result->FrameBytes < MacHeaderBytes + FixedBeaconBodyBytes || Result->IsProbeResponse > 1 ||
        !AicD80IsUnicastMac(Result->Bssid)) return 0;
    /* Microsoft's WiFiCx sample exports Timestamp, fixed fields and IEs. */
    frameBytes = Result->FrameBytes - MacHeaderBytes;
    if (frameBytes > UINT16_MAX - fixed || Capacity < TlvHeaderBytes + fixed + frameBytes) return 0;
    frame = Result->Frame;
    frameType = Result->IsProbeResponse ? WdiTlvProbeResponse : WdiTlvBeacon;
    if (frame[0] != (Result->IsProbeResponse ? 0x50U : 0x80U)) return 0;
    for (i = 0; i < sizeof(Result->Bssid); ++i)
        if (frame[16U + i] != Result->Bssid[i]) return 0;

    mhz = Result->FrequencyMhz;
    if (Result->Band == 0 && mhz == 2484) {
        channel = 14;
        band = WdiBand24;
    } else if (Result->Band == 0 && mhz >= 2412 && mhz <= 2472 && (mhz - 2412U) % 5U == 0) {
        channel = 1U + (mhz - 2412U) / 5U;
        band = WdiBand24;
    } else if (Result->Band == 1 && mhz > 5000 && mhz < 5925 && mhz % 5U == 0) {
        channel = (mhz - 5000U) / 5U;
        band = WdiBand5;
    } else return 0;

    p = PutTlv(Buffer, WdiTlvBssEntry, (uint16_t)(fixed + frameBytes));
    p = PutTlv(p, WdiTlvBssid, sizeof(Result->Bssid));
    for (i = 0; i < sizeof(Result->Bssid); ++i) *p++ = Result->Bssid[i];
    p = PutTlv(p, frameType, (uint16_t)frameBytes);
    for (i = 0; i < frameBytes; ++i) *p++ = frame[MacHeaderBytes + i];
    p = PutTlv(p, WdiTlvSignal, 8);
    PutU32(p, (uint32_t)(int32_t)Result->RssiDbm);
    PutU32(p + 4, LinkQuality);
    p = PutTlv(p + 8, WdiTlvChannel, 8);
    PutU32(p, channel);
    PutU32(p + 4, band);
    return TlvHeaderBytes + fixed + frameBytes;
}

int AicWifiCxBssBatchBegin(AIC_WIFICX_BSS_BATCH *Batch,
                          uint8_t *Storage, size_t Capacity)
{
    const AIC_WIFICX_BSS_BATCH empty = {0};
    if (Batch == NULL) return 0;
    *Batch = empty;
    if (Storage == NULL || Capacity == 0) return 0;
    Batch->Buffer = Storage;
    Batch->Capacity = Capacity;
    Batch->Staging = 1;
    return 1;
}

int AicWifiCxBssBatchStage(AIC_WIFICX_BSS_BATCH *Batch, const AIC_D80_SCAN_RESULT *Result,
                          uint32_t LinkQuality)
{
    size_t bytes;
    if (Batch == NULL || !Batch->Staging || Batch->Failed) return 0;
    bytes = AicWifiCxEncodeBss(Result, LinkQuality, Batch->Buffer + Batch->StagedBytes,
                              Batch->Capacity - Batch->StagedBytes);
    if (bytes == 0) {
        Batch->Failed = 1;
        return 0;
    }
    Batch->StagedBytes += bytes;
    ++Batch->StagedCount;
    return 1;
}

int AicWifiCxBssBatchFinish(AIC_WIFICX_BSS_BATCH *Batch, int ScanSucceeded, size_t *Bytes)
{
    const AIC_WIFICX_BSS_BATCH empty = {0};
    int deliver;
    if (Bytes != NULL) *Bytes = 0;
    if (Batch == NULL || !Batch->Staging) return 0;
    deliver = ScanSucceeded && !Batch->Failed && Bytes != NULL;
    if (deliver) *Bytes = Batch->StagedBytes;
    *Batch = empty;
    return deliver;
}
