#pragma once

#include "aic_netcx_rings.h"

extern "C" {
#include "aic_sdio_probe.h"
}

// Run only on the serialized SDIO D0 owner. GetTxMdl lends exact-sized
// nonpaged storage until return. Deadline is the packet's absolute deadline
// and must remain unchanged on credit retries. No queue or ring is accessed.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxRunSdioTx(AIC_NETCX_TX_HANDOFF *Tx, AIC_D80_RUNTIME_D0 *Run,
                          ULONGLONG Deadline, AIC_D80_READ_CLOCK Clock,
                          AIC_D80_GET_RX_MDL GetTxMdl, void *Context, AIC_D80_IO_RESULT *Io);

// DeadlineStorage starts at zero and belongs to the serialized worker.
// Preserve its value only while a staged frame is waiting for credits.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxStepSdioTx(AIC_NETCX_TX_HANDOFF *Tx, AIC_D80_RUNTIME_D0 *Run,
                           ULONGLONG Timeout, ULONGLONG *DeadlineStorage, AIC_D80_READ_CLOCK Clock,
                           AIC_D80_GET_RX_MDL GetTxMdl, void *Context, AIC_D80_IO_RESULT *Io);

// Nonpaged and zero initialized for one queue/association. One passive SDIO
// producer, one serialized framework consumer. Seven usable entries.
struct AIC_NETCX_RX_HANDOFF {
    static constexpr LONG Slots = 8;
    volatile LONG Read, Write, Closed;
    struct {
        UINT32 Bytes;
        UCHAR Frame[AIC_D80_OPEN_ETHERNET_MAX_BYTES];
    } Pending[Slots];
    UCHAR Scratch[AIC_D80_OPEN_ETHERNET_MAX_BYTES];
};

struct AIC_NETCX_RX_POLL_RESULT {
    UINT32 Staged, Dropped;
};

// STATUS_PENDING includes both an empty FIFO and successful frame staging.
// Staged and Dropped describe this poll, not total queued frames.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxPollSdioRx(AIC_NETCX_RX_HANDOFF *Rx, AIC_D80_RUNTIME_D0 *Run,
                           ULONGLONG Deadline, AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                           void *Context, AIC_D80_IO_RESULT *Io, uint16_t *Reason,
                           AIC_NETCX_RX_POLL_RESULT *Poll);

UINT32 AicNetCxAdvanceSdioRx(AIC_NETCX_RX_HANDOFF *Rx, NET_RING *Packets, NET_RING *Fragments,
                             const NET_EXTENSION *Va);
// Close packet delivery. The passive owner can still drain control traffic.
// Copies already in flight can finish; quiesce both sides before reset/free.
void AicNetCxStopSdioRx(AIC_NETCX_RX_HANDOFF *Rx);
bool AicNetCxHasSdioRx(AIC_NETCX_RX_HANDOFF *Rx);
