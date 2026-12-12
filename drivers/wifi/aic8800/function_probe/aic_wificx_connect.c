#include "aic_wificx_connect.h"

enum {
    HeaderBytes = 16, ConnectParameters = 0x33, ConnectBss = 0x34,
    Settings = 0x3F, Ssid = 0x3B, Auth = 0x3C, GroupCipher = 0x3D,
    PairwiseCipher = 0x3E, Bssid = 2, ProbeResponse = 9, Beacon = 10,
    Signal = 11, Channel = 0x3A, AllowedBssids = 0xC2, DisallowedBssids = 0xC3
};

typedef struct _VIEW { const uint8_t *Value; size_t Bytes; } VIEW;

static uint16_t U16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t U32(const uint8_t *p) { return U16(p) | ((uint32_t)U16(p + 2) << 16); }

static BOOLEAN Take(VIEW *From, uint16_t *Type, VIEW *Tlv)
{
    if (From->Bytes < 4) return FALSE;
    *Type = U16(From->Value);
    Tlv->Bytes = U16(From->Value + 2);
    if (Tlv->Bytes > From->Bytes - 4) return FALSE;
    Tlv->Value = From->Value + 4;
    From->Value = Tlv->Value + Tlv->Bytes;
    From->Bytes -= 4 + Tlv->Bytes;
    return TRUE;
}

static BOOLEAN HasMac(VIEW List, const uint8_t *Mac)
{
    size_t i;
    for (i = 0; i < List.Bytes; i += 6)
        if (RtlCompareMemory(List.Value + i, Mac, 6) == 6) return TRUE;
    return FALSE;
}

static NTSTATUS CheckParameters(VIEW Parameters, const AIC_D80_OPEN_TARGET *Candidate)
{
    unsigned seen = 0;
    VIEW item;
    uint16_t kind;
    static const uint8_t broadcast[] = {255,255,255,255,255,255};
    while (Parameters.Bytes) {
        unsigned bit;
        size_t i;
        if (!Take(&Parameters, &kind, &item)) return STATUS_INVALID_PARAMETER;
        switch (kind) {
        case Settings:
            bit = 1;
            /* Legacy settings plus the documented trailing feature flags. */
            if (item.Bytes < 14 || item.Bytes > 18) return STATUS_NOT_SUPPORTED;
            for (i = 0; i < item.Bytes; ++i) if (item.Value[i]) return STATUS_NOT_SUPPORTED;
            break;
        case Ssid:
            bit = 2;
            if (item.Bytes != Candidate->SsidBytes || RtlCompareMemory(item.Value, Candidate->Ssid, item.Bytes) != item.Bytes)
                return STATUS_NOT_SUPPORTED;
            break;
        case Auth: case GroupCipher: case PairwiseCipher:
            bit = 4U << (kind - Auth);
            if (item.Bytes != 4 || U32(item.Value) != (kind == Auth ? 1U : 0U)) return STATUS_NOT_SUPPORTED;
            break;
        case AllowedBssids: case DisallowedBssids:
            bit = kind == AllowedBssids ? 32 : 64;
            if (item.Bytes % 6 != 0) return STATUS_INVALID_PARAMETER;
            if (kind == AllowedBssids && !HasMac(item, Candidate->Bssid) && !HasMac(item, broadcast))
                return STATUS_NOT_SUPPORTED;
            if (kind == DisallowedBssids && HasMac(item, Candidate->Bssid)) return STATUS_NOT_SUPPORTED;
            break;
        default: return STATUS_NOT_SUPPORTED;
        }
        if (seen & bit) return STATUS_INVALID_PARAMETER;
        seen |= bit;
    }
    return (seen & 31) == 31 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

static NTSTATUS CheckBss(VIEW Bss, const AIC_D80_OPEN_TARGET *Candidate)
{
    unsigned seen = 0;
    VIEW item;
    uint16_t kind;
    const uint32_t band = Candidate->Channel.Band == 0 ? 1 : 2;
    const uint16_t mhz = Candidate->Channel.FrequencyMhz;
    const uint32_t channel = band == 1 ? (mhz == 2484 ? 14U : 1U + (mhz - 2412U) / 5U) : (mhz - 5000U) / 5U;
    while (Bss.Bytes) {
        unsigned bit;
        if (!Take(&Bss, &kind, &item)) return STATUS_INVALID_PARAMETER;
        switch (kind) {
        case Bssid:
            bit = 1;
            if (item.Bytes != 6 || RtlCompareMemory(item.Value, Candidate->Bssid, 6) != 6) return STATUS_NOT_SUPPORTED;
            break;
        case Channel:
            bit = 2;
            if (item.Bytes != 8 || U32(item.Value) != channel || U32(item.Value + 4) != band) return STATUS_NOT_SUPPORTED;
            break;
        case Signal:
            bit = 4;
            if (item.Bytes != 8) return STATUS_INVALID_PARAMETER;
            break;
        case Beacon: case ProbeResponse:
            /* Diagnostic copies only. The validated scan is authoritative. */
            bit = kind == Beacon ? 8 : 16;
            if (item.Bytes < 12) return STATUS_INVALID_PARAMETER;
            break;
        default: return STATUS_NOT_SUPPORTED;
        }
        if (seen & bit) return STATUS_INVALID_PARAMETER;
        seen |= bit;
    }
    return (seen & 7) == 7 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

static NTSTATUS ReadConnect(const uint8_t *Message, size_t Bytes, uint16_t StationPort,
                            ULONGLONG ReceivedMs, ULONGLONG NowMs, VIEW *Parameters, VIEW *Bss)
{
    VIEW payload, tlv;
    uint16_t kind;
    if (!Message || Bytes < HeaderBytes || NowMs < ReceivedMs || U16(Message) != StationPort ||
        U16(Message + 2) || U32(Message + 4) || !U32(Message + 8))
        return STATUS_INVALID_PARAMETER;
    if (ReceivedMs > UINT64_MAX - 10000U || NowMs - ReceivedMs >= 10000U) return STATUS_IO_TIMEOUT;
    payload.Value = Message + HeaderBytes;
    payload.Bytes = Bytes - HeaderBytes;
    while (payload.Bytes) {
        if (!Take(&payload, &kind, &tlv)) return STATUS_INVALID_PARAMETER;
        if (kind == ConnectParameters && !Parameters->Value) *Parameters = tlv;
        else if (kind == ConnectBss && !Bss->Value) *Bss = tlv;
        else return STATUS_NOT_SUPPORTED;
    }
    return Parameters->Value && Bss->Value ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

static NTSTATUS CheckCandidate(VIEW Parameters, VIEW Bss, const AIC_D80_OPEN_TARGET *Candidate)
{
    NTSTATUS status;
    if (!Candidate || !Candidate->SsidBytes || Candidate->SsidBytes > sizeof(Candidate->Ssid) ||
        !AicD80ValidateScanChannels(&Candidate->Channel, 1) || Candidate->Channel.FrequencyMhz == 5000)
        return STATUS_INVALID_PARAMETER;
    status = CheckParameters(Parameters, Candidate);
    return status == STATUS_SUCCESS ? CheckBss(Bss, Candidate) : status;
}

NTSTATUS AicWifiCxEnterOpenConnect(AIC_D80_RUNTIME_D0 *Run, const uint8_t *Message, size_t Bytes,
                                   uint16_t StationPort, const AIC_D80_OPEN_TARGET *Candidate,
                                   BOOLEAN TxApproved, ULONGLONG ReceivedMs, ULONGLONG NowMs)
{
    VIEW parameters = {0}, bss = {0};
    NTSTATUS status;
    if (!Run || !Candidate) return STATUS_INVALID_PARAMETER;
    status = ReadConnect(Message, Bytes, StationPort, ReceivedMs, NowMs, &parameters, &bss);
    if (status != STATUS_SUCCESS) return status;
    if (!TxApproved) return STATUS_NOT_SUPPORTED;
    status = CheckCandidate(parameters, bss, Candidate);
    if (status != STATUS_SUCCESS) return status;
    return AicSdioD80OpenConnectEnter(Run, Candidate, TxApproved, ReceivedMs + 10000U);
}

NTSTATUS AicWifiCxEnterScannedOpenConnect(AIC_D80_RUNTIME_D0 *Run, const AIC_WIFICX_SCAN *Scan,
                                         const uint8_t *Message, size_t Bytes, uint16_t StationPort,
                                         AIC_WIFICX_APPROVE_OPEN_TX Approve, PVOID Context,
                                         ULONGLONG ReceivedMs, ULONGLONG NowMs)
{
    VIEW parameters = {0}, bss = {0}, item, mac = {0}, fields;
    AIC_D80_OPEN_TARGET candidate;
    uint16_t kind;
    NTSTATUS status;
    if (!Run || !Scan || !Approve) return STATUS_INVALID_PARAMETER;
    status = ReadConnect(Message, Bytes, StationPort, ReceivedMs, NowMs, &parameters, &bss);
    if (status != STATUS_SUCCESS) return status;
    fields = bss;
    while (fields.Bytes) {
        if (!Take(&fields, &kind, &item)) return STATUS_INVALID_PARAMETER;
        if (kind == Bssid) {
            if (mac.Value || item.Bytes != 6) return STATUS_INVALID_PARAMETER;
            mac = item;
        }
    }
    if (!mac.Value) return STATUS_INVALID_PARAMETER;
    if (!AicWifiCxScanCopyOpenTarget(Scan, Run, mac.Value, &candidate)) return STATUS_NOT_FOUND;
    status = CheckCandidate(parameters, bss, &candidate);
    if (status != STATUS_SUCCESS) return status;
    if (!Approve(Context, &candidate)) return STATUS_NOT_SUPPORTED;
    return AicSdioD80OpenConnectEnter(Run, &candidate, TRUE, ReceivedMs + 10000U);
}
