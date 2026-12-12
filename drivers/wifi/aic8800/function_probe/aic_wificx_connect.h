#ifndef AIC_WIFICX_CONNECT_H
#define AIC_WIFICX_CONNECT_H

#include "aic_wificx_scan.h"

/* Strict lab subset of OID_WDI_TASK_CONNECT. Candidate must come from this
 * D0 session's validated scan, not from the WDI request. TxApproved is an
 * independent platform decision. No I/O is performed by this entry point. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxEnterOpenConnect(AIC_D80_RUNTIME_D0 *Run, const uint8_t *Message, size_t Bytes,
                                   uint16_t StationPort, const AIC_D80_OPEN_TARGET *Candidate,
                                   BOOLEAN TxApproved, ULONGLONG ReceivedMs, ULONGLONG NowMs);

typedef BOOLEAN (*AIC_WIFICX_APPROVE_OPEN_TX)(PVOID Context, const AIC_D80_OPEN_TARGET *Target);

/* Same strict request subset, selecting the candidate from a completed scan.
 * The owner serializes this call with scan and connect service. Approve is a
 * synchronous policy check only; it must not perform SDIO or retain Target. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxEnterScannedOpenConnect(AIC_D80_RUNTIME_D0 *Run, const AIC_WIFICX_SCAN *Scan,
                                         const uint8_t *Message, size_t Bytes, uint16_t StationPort,
                                         AIC_WIFICX_APPROVE_OPEN_TX Approve, PVOID Context,
                                         ULONGLONG ReceivedMs, ULONGLONG NowMs);

#endif
