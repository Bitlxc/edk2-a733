#ifndef AIC_WIFICX_SCAN_H
#define AIC_WIFICX_SCAN_H

#include "aic_sdio_probe.h"
#include "aic_wificx_bss.h"

typedef uint32_t (*AIC_WIFICX_LINK_QUALITY)(PVOID Context, int16_t RssiDbm);

#define AIC_WIFICX_SCAN_HEADER_BYTES 16U
#define AIC_WIFICX_CANDIDATE_CAPACITY 16U

typedef struct _AIC_WIFICX_SCAN_CANDIDATE {
    AIC_D80_OPEN_TARGET Target;
    BOOLEAN Rejected;
} AIC_WIFICX_SCAN_CANDIDATE;

typedef struct _AIC_WIFICX_SCAN {
    AIC_D80_RUNTIME_D0 *Run;
    AIC_WIFICX_BSS_BATCH Batch;
    uint16_t PortId;
    uint32_t TransactionId;
    uint32_t IhvSpecificId;
    NTSTATUS CompletionStatus;
    BOOLEAN CompletionReady;
    ULONGLONG LiveFlushInterval, BatchStart;
    BOOLEAN BatchTimed;
    AIC_D80_RUNTIME_D0 *CandidateOwner;
    AIC_WIFICX_SCAN_CANDIDATE Candidates[AIC_WIFICX_CANDIDATE_CAPACITY];
    size_t CandidateCount;
} AIC_WIFICX_SCAN;

#define AIC_WIFICX_OID_SCAN 0xE4400004U
#define AIC_WIFICX_OID_CONNECT 0xE4400006U

typedef struct _AIC_WIFICX_ABORT {
    uint16_t PortId;
    uint32_t TransactionId;
} AIC_WIFICX_ABORT;

/* Decode the abort property's TLV payload, excluding its message header.
 * Output is written only on success and must not overlap the input.
 * The callback can copy this value to the serialized D0 worker. */
NTSTATUS AicWifiCxDecodeAbort(const uint8_t *Payload, size_t Bytes, uint32_t ExpectedOid, AIC_WIFICX_ABORT *Abort);

typedef struct _AIC_WIFICX_PASSIVE_REQUEST {
    AIC_D80_SCAN_CHANNEL Channels[AIC_D80_SCAN_MAX_CHANNELS];
    size_t ChannelCount;
    uint32_t PassiveDwellMs, MaxScanMs;
    BOOLEAN LiveUpdates;
} AIC_WIFICX_PASSIVE_REQUEST;

/* Decode the task's TLV payload, excluding the WDI header. This lab path
 * accepts one wildcard passive scan and only pre-approved Profile channels.
 * The caller must convert the time budget to a worker deadline; the dwell
 * hint is not sent to firmware. Inputs and Request must not overlap. */
NTSTATUS AicWifiCxDecodePassiveRequest(const uint8_t *Payload, size_t Bytes,
                                      const AIC_D80_SCAN_CHANNEL *Profile, size_t ProfileCount,
                                      AIC_WIFICX_PASSIVE_REQUEST *Request);

/* Zero initialize once. One serialized PASSIVE_LEVEL D0 owner calls these
 * routines. LiveFlushInterval is 500 ms in Clock units, or zero to defer
 * all results until success. Storage is caller-owned and reused in place.
 * Use Step to drain pending cancellation; do not close D0 while it runs. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxScanEnter(AIC_WIFICX_SCAN *Scan, AIC_D80_RUNTIME_D0 *Run,
                           const AIC_D80_SCAN_CHANNEL *Channels, size_t ChannelCount, ULONGLONG Deadline,
                           uint16_t PortId, uint32_t TransactionId, uint32_t IhvSpecificId, ULONGLONG LiveFlushInterval,
                           uint8_t *Storage, size_t Capacity);

/* Admit one OID_WDI_TASK_SCAN request (WDI header + TLVs), without bus I/O.
 * RequestStartMs and the Step clock must use the same monotonic milliseconds.
 * Capture RequestStartMs before queueing the request so queue time counts. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxScanEnterRequest(AIC_WIFICX_SCAN *Scan, AIC_D80_RUNTIME_D0 *Run,
                                  const uint8_t *Message, size_t MessageBytes, ULONGLONG RequestStartMs,
                                  uint8_t *Storage, size_t Capacity);

/* A nonempty success yields WDI_MESSAGE_HEADER followed by BSS_ENTRY TLVs
 * for WDI_INDICATION_BSS_ENTRY_LIST. In live mode, STATUS_PENDING can also
 * yield a message. Consume nonzero Bytes before calling Step again. Output
 * is empty on failure and on success with no remaining entries. Previously
 * delivered live indications are not rolled back on a later failure. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxScanStep(AIC_WIFICX_SCAN *Scan, PMDL TxMdl, AIC_D80_READ_CLOCK Clock,
                          AIC_D80_GET_RX_MDL GetRxMdl, AIC_WIFICX_LINK_QUALITY LinkQuality,
                          PVOID Context, AIC_D80_IO_RESULT *Io, size_t *Bytes);

/* Call only on the serialized worker after decoding the cancel parameters
 * and checking that the original OID is the scan task. Pass the original
 * task IDs, not the abort request's own header IDs. STATUS_NOT_FOUND is
 * a no-op for an unmatched or already finished target, not an OID reply. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxScanCancel(AIC_WIFICX_SCAN *Scan, uint16_t OriginalPortId,
                             uint32_t OriginalTransactionId);

/* Take one header-only WDI_INDICATION_SCAN_COMPLETE. Invalid output or
 * insufficient capacity does not consume it. An OS caller must deliver it
 * after request acknowledgement and any BSS indication for this scan. */
_IRQL_requires_(PASSIVE_LEVEL)
size_t AicWifiCxScanTakeCompletion(AIC_WIFICX_SCAN *Scan, uint8_t *Buffer, size_t Capacity);

/* Copy a candidate only after the successful scan completion was taken.
 * The caller remains on the same serialized D0 owner, and must separately
 * authorize active TX. Reset the scan object at a new D0 session. */
_IRQL_requires_(PASSIVE_LEVEL)
BOOLEAN AicWifiCxScanCopyOpenTarget(const AIC_WIFICX_SCAN *Scan, const AIC_D80_RUNTIME_D0 *Run,
                                   const uint8_t Bssid[6], AIC_D80_OPEN_TARGET *Target);

_IRQL_requires_(PASSIVE_LEVEL)
void AicWifiCxScanClearOpenTargets(AIC_WIFICX_SCAN *Scan);

#endif
