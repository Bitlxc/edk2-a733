#include "aic_wificx_scan.h"

static uint32_t ReadLe32(const uint8_t *Value)
{
    return (uint32_t)Value[0] | ((uint32_t)Value[1] << 8) |
           ((uint32_t)Value[2] << 16) | ((uint32_t)Value[3] << 24);
}

NTSTATUS AicWifiCxDecodeAbort(const uint8_t *Payload, size_t Bytes, uint32_t ExpectedOid, AIC_WIFICX_ABORT *Abort)
{
    uint32_t transaction;
    /* WDI_TLV_CANCEL_PARAMETERS: one 10-byte value (OID, transaction, port).
     * Match the original task OID, not its unprefixed message ID. */
    if (Payload == NULL || Abort == NULL || Bytes != 14 ||
        Payload[0] != 0x2B || Payload[1] != 0 || Payload[2] != 10 || Payload[3] != 0)
        return STATUS_INVALID_PARAMETER;
    if (ReadLe32(Payload + 4) != ExpectedOid) return STATUS_NOT_SUPPORTED;
    transaction = ReadLe32(Payload + 8);
    if (transaction == 0) return STATUS_INVALID_PARAMETER;
    Abort->PortId = (uint16_t)(Payload[12] | ((uint16_t)Payload[13] << 8));
    Abort->TransactionId = transaction;
    return STATUS_SUCCESS;
}

static uint16_t ReadLe16(const uint8_t *Value)
{
    return (uint16_t)(Value[0] | ((uint16_t)Value[1] << 8));
}

/* On success AdvanceTlv returns a bounded view, including zero-length TLVs. */
static BOOLEAN AdvanceTlv(const uint8_t **Cursor, size_t *Remaining, uint16_t *Type,
                          const uint8_t **Value, size_t *Length)
{
    const uint8_t *p = *Cursor;
    if (*Remaining < 4) return FALSE;
    *Length = ReadLe16(p + 2);
    if (*Length > *Remaining - 4) return FALSE;
    *Type = ReadLe16(p);
    *Value = p + 4;
    *Cursor += 4 + *Length;
    *Remaining -= 4 + *Length;
    return TRUE;
}

static NTSTATUS SelectBand(const uint8_t *Value, size_t Length, const AIC_D80_SCAN_CHANNEL *Profile,
                           size_t ProfileCount, uint64_t *Selected)
{
    const uint8_t *list = NULL, *field;
    uint32_t band = 0;
    size_t listBytes = 0, bytes, i, j;
    uint16_t type;
    BOOLEAN hasBand = FALSE;
    while (Length != 0) {
        if (!AdvanceTlv(&Value, &Length, &type, &field, &bytes)) return STATUS_INVALID_PARAMETER;
        if (type == 0x39 && !hasBand && bytes == 4) { /* WDI_TLV_BANDID */
            band = ReadLe32(field);
            hasBand = TRUE;
        } else if (type == 0x41 && list == NULL && bytes % 4 == 0) { /* CHANNEL_INFO_LIST */
            list = field;
            listBytes = bytes;
        } else return STATUS_INVALID_PARAMETER;
    }
    if (!hasBand || list == NULL) return STATUS_INVALID_PARAMETER;
    if (band != 1 && band != 2) return STATUS_NOT_SUPPORTED;
    if (listBytes == 0) {
        uint64_t allInBand = 0;
        for (i = 0; i < ProfileCount; ++i)
            if (Profile[i].Band == band - 1) allInBand |= (uint64_t)1 << i;
        if (!allInBand) return STATUS_NOT_SUPPORTED;
        *Selected |= allInBand;
        return STATUS_SUCCESS;
    }
    if (listBytes / 4 > AIC_D80_SCAN_MAX_CHANNELS) return STATUS_INVALID_PARAMETER;
    for (i = 0; i < listBytes; i += 4) {
        uint32_t channel = ReadLe32(list + i), mhz;
        if (band == 1 && channel >= 1 && channel <= 14)
            mhz = channel == 14 ? 2484U : 2407U + 5U * channel;
        else if (band == 2 && channel >= 1 && channel <= 184)
            mhz = 5000U + 5U * channel;
        else return STATUS_NOT_SUPPORTED;
        for (j = 0; j < ProfileCount; ++j) {
            if (Profile[j].Band == band - 1 && Profile[j].FrequencyMhz == mhz) break;
        }
        if (j == ProfileCount) return STATUS_NOT_SUPPORTED;
        *Selected |= (uint64_t)1 << j;
    }
    return STATUS_SUCCESS;
}

NTSTATUS AicWifiCxDecodePassiveRequest(const uint8_t *Payload, size_t Bytes,
                                      const AIC_D80_SCAN_CHANNEL *Profile, size_t ProfileCount,
                                      AIC_WIFICX_PASSIVE_REQUEST *Request)
{
    AIC_WIFICX_PASSIVE_REQUEST parsed = {0};
    BOOLEAN mode = FALSE, dwell = FALSE, bssid = FALSE, vendorIe = FALSE;
    uint64_t selected = 0;
    const uint8_t *value;
    uint16_t type;
    size_t length, i;
    NTSTATUS status;

    if (Payload == NULL || Request == NULL || !AicD80ValidateScanChannels(Profile, ProfileCount))
        return STATUS_INVALID_PARAMETER;
    while (Bytes != 0) {
        if (!AdvanceTlv(&Payload, &Bytes, &type, &value, &length)) return STATUS_INVALID_PARAMETER;
        switch (type) {
        case 0x05: /* WDI_TLV_VENDOR_SPECIFIC_IE: not used for passive scan. */
            if (vendorIe || length == 0) return STATUS_INVALID_PARAMETER;
            vendorIe = TRUE;
            break;
        case 0x06: { /* WDI_TLV_SCAN_MODE */
            uint32_t scanType;
            if (mode || length != 10 || value[5] > 1) return STATUS_INVALID_PARAMETER;
            scanType = ReadLe32(value + 1);
            /* AUTO permits passive operation; both modes use the same no-IR path. */
            if (value[0] != 1 || (scanType != 2 && scanType != 3)) return STATUS_NOT_SUPPORTED;
            mode = TRUE;
            parsed.LiveUpdates = value[5];
            break;
        }
        case 0x07: /* WDI_TLV_SCAN_DWELL_TIME */
            if (dwell || length != 12) return STATUS_INVALID_PARAMETER;
            dwell = TRUE;
            parsed.PassiveDwellMs = ReadLe32(value + 4);
            parsed.MaxScanMs = ReadLe32(value + 8);
            if (parsed.MaxScanMs == 0) return STATUS_NOT_SUPPORTED;
            break;
        case 0x2C: /* WDI_TLV_BAND_CHANNEL */
            status = SelectBand(value, length, Profile, ProfileCount, &selected);
            if (status != STATUS_SUCCESS) return status;
            break;
        case 0x02: /* WDI_TLV_BSSID */
            if (bssid || length != 6) return STATUS_INVALID_PARAMETER;
            bssid = TRUE;
            for (i = 0; i < length; ++i) if (value[i] != 0xFF) return STATUS_NOT_SUPPORTED;
            break;
        case 0x3B: /* WDI_TLV_SSID */
            if (length > AIC_D80_SCAN_MAX_SSID_BYTES) return STATUS_INVALID_PARAMETER;
            if (length != 0) return STATUS_NOT_SUPPORTED;
            break;
        default:
            return STATUS_NOT_SUPPORTED;
        }
    }
    if (!mode || !dwell) return STATUS_INVALID_PARAMETER;
    for (i = 0; i < ProfileCount; ++i)
        if (!selected || (selected & ((uint64_t)1 << i))) parsed.Channels[parsed.ChannelCount++] = Profile[i];
    *Request = parsed;
    return STATUS_SUCCESS;
}

typedef struct _AIC_WIFICX_SCAN_STEP {
    AIC_WIFICX_SCAN *Scan;
    AIC_D80_READ_CLOCK Clock;
    AIC_D80_GET_RX_MDL GetRxMdl;
    AIC_WIFICX_LINK_QUALITY LinkQuality;
    PVOID Context;
} AIC_WIFICX_SCAN_STEP;

static ULONGLONG ReadClock(PVOID Context)
{
    AIC_WIFICX_SCAN_STEP *step = Context;
    return step->Clock(step->Context);
}

static PMDL GetRx(PVOID Context, ULONG Bytes)
{
    AIC_WIFICX_SCAN_STEP *step = Context;
    return step->GetRxMdl(step->Context, Bytes);
}

static VOID RecordCandidate(AIC_WIFICX_SCAN *Scan, const AIC_D80_SCAN_RESULT *Result)
{
    AIC_D80_OPEN_TARGET open = {0};
    size_t i;
    BOOLEAN eligible;
    AIC_WIFICX_SCAN_CANDIDATE *entry;
    if (Result->VifIndex != 0xFFU && Result->VifIndex != Scan->Run->Lmac.Vif) return;
    eligible = (BOOLEAN)AicD80OpenTargetFromScan(Result, Scan->Run->Lmac.Vif, &open);
    for (i = 0; i < Scan->CandidateCount; ++i) {
        entry = &Scan->Candidates[i];
        if (RtlCompareMemory(entry->Target.Bssid, Result->Bssid, 6) != 6) continue;
        if (!eligible || open.Channel.FrequencyMhz != entry->Target.Channel.FrequencyMhz ||
            open.Channel.Band != entry->Target.Channel.Band || open.SsidBytes != entry->Target.SsidBytes ||
            RtlCompareMemory(open.Ssid, entry->Target.Ssid, open.SsidBytes) != open.SsidBytes)
            entry->Rejected = TRUE;
        return;
    }
    if (Scan->CandidateCount == AIC_WIFICX_CANDIDATE_CAPACITY) return;
    entry = &Scan->Candidates[Scan->CandidateCount++];
    entry->Target = open;
    RtlCopyMemory(entry->Target.Bssid, Result->Bssid, 6);
    entry->Rejected = !eligible;
}

static VOID StageResult(PVOID Context, const AIC_D80_SCAN_RESULT *Result)
{
    AIC_WIFICX_SCAN_STEP *step = Context;
    if (!step->Scan->Batch.Failed &&
        AicWifiCxBssBatchStage(&step->Scan->Batch, Result, step->LinkQuality(step->Context, Result->RssiDbm)))
        RecordCandidate(step->Scan, Result);
}

static VOID WriteHeader(uint8_t *Header, const AIC_WIFICX_SCAN *Scan, NTSTATUS Status, uint32_t TransactionId)
{
    unsigned i;
    Header[0] = (uint8_t)Scan->PortId;
    Header[1] = (uint8_t)(Scan->PortId >> 8);
    Header[2] = Header[3] = 0;
    for (i = 0; i < 4; ++i) {
        Header[4 + i] = (uint8_t)((uint32_t)Status >> (8U * i));
        Header[8 + i] = (uint8_t)(TransactionId >> (8U * i));
        Header[12 + i] = (uint8_t)(Scan->IhvSpecificId >> (8U * i));
    }
}

static VOID FlushLiveBatch(AIC_WIFICX_SCAN *Scan, AIC_D80_READ_CLOCK Clock, PVOID Context, size_t *Bytes)
{
    AIC_WIFICX_BSS_BATCH *batch = &Scan->Batch;
    ULONGLONG now;
    if (!Scan->LiveFlushInterval || !batch->StagedCount || batch->Failed ||
        Scan->Run->ScanPhase != AicD80ScanAwaitRx) return;
    now = Clock(Context);
    if (now >= Scan->Run->Deadline) return;
    if (!Scan->BatchTimed) {
        Scan->BatchStart = now;
        Scan->BatchTimed = TRUE;
    }
    if (batch->StagedCount < 3 && now - Scan->BatchStart < Scan->LiveFlushInterval) return;

    WriteHeader(batch->Buffer - AIC_WIFICX_SCAN_HEADER_BYTES, Scan, STATUS_SUCCESS, 0);
    *Bytes = AIC_WIFICX_SCAN_HEADER_BYTES + batch->StagedBytes;
    batch->StagedBytes = batch->StagedCount = 0;
    Scan->BatchTimed = FALSE;
}

static NTSTATUS FinishScan(AIC_WIFICX_SCAN *Scan, NTSTATUS Status, size_t *Bytes)
{
    uint8_t *header = Scan->Batch.Buffer - AIC_WIFICX_SCAN_HEADER_BYTES;
    int ready = AicWifiCxBssBatchFinish(&Scan->Batch, Status == STATUS_SUCCESS, Bytes);
    if (ready && Bytes != NULL && *Bytes != 0) {
        WriteHeader(header, Scan, STATUS_SUCCESS, 0);
        *Bytes += AIC_WIFICX_SCAN_HEADER_BYTES;
    }
    Scan->CompletionStatus = Status == STATUS_SUCCESS && !ready ? STATUS_UNSUCCESSFUL : Status;
    if (Scan->CompletionStatus == STATUS_SUCCESS) Scan->CandidateOwner = Scan->Run;
    else AicWifiCxScanClearOpenTargets(Scan);
    Scan->Run = NULL;
    Scan->CompletionReady = TRUE;
    return Scan->CompletionStatus;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxScanEnter(AIC_WIFICX_SCAN *Scan, AIC_D80_RUNTIME_D0 *Run,
                           const AIC_D80_SCAN_CHANNEL *Channels, size_t ChannelCount, ULONGLONG Deadline,
                           uint16_t PortId, uint32_t TransactionId, uint32_t IhvSpecificId, ULONGLONG LiveFlushInterval,
                           uint8_t *Storage, size_t Capacity)
{
    NTSTATUS status;
    if (Scan == NULL || Run == NULL || Storage == NULL || Capacity <= AIC_WIFICX_SCAN_HEADER_BYTES ||
        Capacity > UINT32_MAX || TransactionId == 0) return STATUS_INVALID_PARAMETER;
    if (Scan->Run != NULL || Scan->CompletionReady) return STATUS_INVALID_DEVICE_STATE;
    if (!AicWifiCxBssBatchBegin(&Scan->Batch, Storage + AIC_WIFICX_SCAN_HEADER_BYTES,
                               Capacity - AIC_WIFICX_SCAN_HEADER_BYTES)) return STATUS_INVALID_PARAMETER;
    status = AicSdioD80ScanEnter(Run, Channels, ChannelCount, Deadline);
    if (status == STATUS_SUCCESS) {
        AicWifiCxScanClearOpenTargets(Scan);
        Scan->Run = Run;
        Scan->PortId = PortId;
        Scan->TransactionId = TransactionId;
        Scan->IhvSpecificId = IhvSpecificId;
        Scan->LiveFlushInterval = LiveFlushInterval;
        Scan->BatchTimed = FALSE;
    } else (void)AicWifiCxBssBatchFinish(&Scan->Batch, 0, NULL);
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxScanEnterRequest(AIC_WIFICX_SCAN *Scan, AIC_D80_RUNTIME_D0 *Run,
                                  const uint8_t *Message, size_t MessageBytes, ULONGLONG RequestStartMs,
                                  uint8_t *Storage, size_t Capacity)
{
    AIC_WIFICX_PASSIVE_REQUEST request;
    uint32_t transaction;
    NTSTATUS status;
    if (Scan == NULL || Run == NULL || Message == NULL || MessageBytes < AIC_WIFICX_SCAN_HEADER_BYTES)
        return STATUS_INVALID_PARAMETER;
    transaction = ReadLe32(Message + 8);
    if (transaction == 0) return STATUS_INVALID_PARAMETER;
    status = AicWifiCxDecodePassiveRequest(Message + AIC_WIFICX_SCAN_HEADER_BYTES,
                                          MessageBytes - AIC_WIFICX_SCAN_HEADER_BYTES,
                                          Run->Lmac.Profile.Channels, Run->Lmac.Profile.ChannelCount, &request);
    if (status != STATUS_SUCCESS) return status;
    if (RequestStartMs > UINT64_MAX - request.MaxScanMs) return STATUS_INTEGER_OVERFLOW;
    return AicWifiCxScanEnter(Scan, Run, request.Channels, request.ChannelCount,
                             RequestStartMs + request.MaxScanMs, ReadLe16(Message), transaction,
                             ReadLe32(Message + 12), request.LiveUpdates ? 500U : 0U, Storage, Capacity);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxScanStep(AIC_WIFICX_SCAN *Scan, PMDL TxMdl, AIC_D80_READ_CLOCK Clock,
                          AIC_D80_GET_RX_MDL GetRxMdl, AIC_WIFICX_LINK_QUALITY LinkQuality,
                          PVOID Context, AIC_D80_IO_RESULT *Io, size_t *Bytes)
{
    AIC_WIFICX_SCAN_STEP step = {Scan, Clock, GetRxMdl, LinkQuality, Context};
    NTSTATUS status;
    if (Bytes == NULL) return STATUS_INVALID_PARAMETER;
    *Bytes = 0;
    if (Scan == NULL || Clock == NULL || GetRxMdl == NULL || LinkQuality == NULL || Io == NULL)
        return STATUS_INVALID_PARAMETER;
    if (Scan->Run == NULL) return STATUS_INVALID_DEVICE_STATE;
    status = AicSdioD80ScanStep(Scan->Run, TxMdl, ReadClock, GetRx, StageResult, &step, Io);
    /* A bad TX MDL can be corrected without a bus request or phase change. */
    if (status == STATUS_PENDING) {
        FlushLiveBatch(Scan, Clock, Context, Bytes);
        return status;
    }
    if (status == STATUS_INVALID_PARAMETER &&
        (Scan->Run->ScanPhase == AicD80ScanNeedTx || Scan->Run->ScanPhase == AicD80ScanNeedCancelTx)) return status;
    return FinishScan(Scan, status, Bytes);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxScanCancel(AIC_WIFICX_SCAN *Scan, uint16_t OriginalPortId,
                             uint32_t OriginalTransactionId)
{
    NTSTATUS status;
    if (Scan == NULL || OriginalTransactionId == 0) return STATUS_INVALID_PARAMETER;
    if (Scan->Run == NULL || Scan->PortId != OriginalPortId ||
        Scan->TransactionId != OriginalTransactionId) return STATUS_NOT_FOUND;
    status = AicSdioD80ScanCancel(Scan->Run);
    if (status == STATUS_CANCELLED) return FinishScan(Scan, status, NULL);
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
size_t AicWifiCxScanTakeCompletion(AIC_WIFICX_SCAN *Scan, uint8_t *Buffer, size_t Capacity)
{
    if (Scan == NULL || !Scan->CompletionReady || Buffer == NULL || Capacity < AIC_WIFICX_SCAN_HEADER_BYTES)
        return 0;
    WriteHeader(Buffer, Scan, Scan->CompletionStatus, Scan->TransactionId);
    Scan->CompletionReady = FALSE;
    return AIC_WIFICX_SCAN_HEADER_BYTES;
}

BOOLEAN AicWifiCxScanCopyOpenTarget(const AIC_WIFICX_SCAN *Scan, const AIC_D80_RUNTIME_D0 *Run,
                                   const uint8_t Bssid[6], AIC_D80_OPEN_TARGET *Target)
{
    size_t i;
    if (!Scan || !Run || !Bssid || !Target || Run != Scan->CandidateOwner || Scan->CompletionReady ||
        Run->ScanPhase != AicD80ScanComplete || Run->ConnectPhase != AicD80ConnectIdle) return FALSE;
    for (i = 0; i < Scan->CandidateCount; ++i) {
        const AIC_WIFICX_SCAN_CANDIDATE *entry = &Scan->Candidates[i];
        if (!entry->Rejected && RtlCompareMemory(entry->Target.Bssid, Bssid, 6) == 6) {
            *Target = entry->Target;
            return TRUE;
        }
    }
    return FALSE;
}

void AicWifiCxScanClearOpenTargets(AIC_WIFICX_SCAN *Scan)
{
    Scan->CandidateOwner = NULL;
    Scan->CandidateCount = 0;
}
