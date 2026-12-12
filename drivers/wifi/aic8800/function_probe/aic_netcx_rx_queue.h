#pragma once

#include "aic_netcx_sdio.h"

// Called by the future adapter's EvtCreateRxQueue, for one copy-mode queue
// with OS-owned, system-mapped fragment buffers of at least 1514 bytes.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxCreateSdioRxQueue(NETRXQUEUE_INIT *Init, NETPACKETQUEUE *Queue);

// Called by the passive SDIO owner on association loss or worker exit. It
// suppresses further delivery but does not join a callback already in flight.
_IRQL_requires_(PASSIVE_LEVEL)
void AicNetCxCloseSdioRxDelivery(NETPACKETQUEUE Queue);

// The serialized D0 SDIO owner calls this after association with a live,
// referenced queue handle. Stop/drain its scheduler before releasing that
// reference or closing the SDIO session. No queue pointers are retained by
// the worker API. Service on a bounded cadence even without a new bus IRQ:
// a frame staged before notification was enabled can still need a wakeup.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxServiceSdioRxQueue(NETPACKETQUEUE Queue, AIC_D80_RUNTIME_D0 *Run,
                                    ULONGLONG Deadline, AIC_D80_READ_CLOCK Clock,
                                    AIC_D80_GET_RX_MDL GetRxMdl, void *Context,
                                    AIC_D80_IO_RESULT *Io, uint16_t *Reason,
                                    AIC_NETCX_RX_POLL_RESULT *Poll);
