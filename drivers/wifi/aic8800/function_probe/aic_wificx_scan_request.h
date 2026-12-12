#pragma once

#include "aic_netcx_rings.h"
#include <wificx.h>

extern "C" {
#include "aic_wificx_scan.h"
}

struct AIC_WIFICX_SCAN_REQUEST {
    AIC_WIFICX_SCAN Scan;
    WIFIREQUEST PendingStart;
    WDFMEMORY Completion;
    WDFDEVICE Device;
    uint8_t *Storage;
    bool LostResults;
};

// All entry points run on one serialized PASSIVE_LEVEL D0 owner. Zero the
// context before first use. The command callback must queue the request and
// timestamp; this API takes the still-uncompleted request from that queue.
// Run and storage must outlive the task. The caller drains before teardown.
_IRQL_requires_(PASSIVE_LEVEL)
void AicWifiCxDispatchScanRequest(AIC_WIFICX_SCAN_REQUEST *Task, WDFDEVICE Device, uint16_t StationPort,
                                  AIC_D80_RUNTIME_D0 *Run, WIFIREQUEST Request, ULONGLONG ReceivedMs,
                                  uint8_t *Storage, size_t Capacity);

// Call periodically for an admitted scan, without concurrent SDIO consumers.
// TxMdl is the control owner's reusable 512-byte nonpaged MDL.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxServiceScanRequest(AIC_WIFICX_SCAN_REQUEST *Task, PMDL TxMdl, AIC_D80_READ_CLOCK Clock,
                                    AIC_D80_GET_RX_MDL GetRxMdl, AIC_WIFICX_LINK_QUALITY LinkQuality,
                                    void *Context, AIC_D80_IO_RESULT *Io);

// Terminal D0 teardown only. Completes the OS task without further SDIO I/O.
// The owner must discard the D0 session and reset as required before reuse.
_IRQL_requires_(PASSIVE_LEVEL)
void AicWifiCxDiscardScanRequest(AIC_WIFICX_SCAN_REQUEST *Task);
