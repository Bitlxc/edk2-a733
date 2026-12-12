#pragma once

#include "aic_netcx_sdio.h"

// Single copy-mode TX queue, no offloads. The future adapter owns scheduling
// and retains a queue reference until its serialized D0 worker is joined.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxCreateSdioTxQueue(NETTXQUEUE_INIT *Init, NETPACKETQUEUE *Queue);

// Service periodically alongside RX/control on the same passive SDIO owner.
// Timeout uses the same units as Clock and starts at the first worker attempt,
// not at OS enqueue. Keep Clock and Context stable throughout retries.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxServiceSdioTxQueue(NETPACKETQUEUE Queue, AIC_D80_RUNTIME_D0 *Run,
                                    ULONGLONG Timeout, AIC_D80_READ_CLOCK Clock,
                                    AIC_D80_GET_RX_MDL GetTxMdl, void *Context, AIC_D80_IO_RESULT *Io);
