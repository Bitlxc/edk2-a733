#pragma once

#include "aic_netcx_queue_service.h"

// Called once on transition away from an established link, on the worker.
// Must not reenter SDIO or synchronously stop the worker or adapter.
using AIC_NETCX_LINK_LOST = void (*)(void *, const AIC_NETCX_DATA_RESULT *);

struct AIC_NETCX_DATA_WORKER_CONFIG {
    NETADAPTER Adapter;
    NETPACKETQUEUE Rx, Tx;
    AIC_D80_RUNTIME_D0 *Run;
    AIC_D80_READ_CLOCK Clock;
    AIC_D80_GET_RX_MDL GetRxMdl, GetTxMdl;
    void *MdlContext;
    AIC_NETCX_LINK_LOST LinkLost;
    void *LinkLostContext;
    void *Context;
    ULONGLONG RxTimeout, TxTimeout; // Same units as Clock.
    ULONG IntervalMs;
};

// Zero-initialize nonpaged storage. Prepare, release and stop are serialized.
// Prepare creates a parked thread; release transfers exclusive ownership.
// Stop/join before tearing down the adapter, queues, runtime or MDL providers.
struct AIC_NETCX_DATA_WORKER {
    HANDLE Thread;
    KEVENT Ready;
    KEVENT Stop;
    AIC_NETCX_DATA_WORKER_CONFIG Config;
};

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxPrepareDataWorker(AIC_NETCX_DATA_WORKER *Worker, const AIC_NETCX_DATA_WORKER_CONFIG *Config);

// Nonblocking commit after successful prepare. Also callable under the D0
// admission spin lock, so power-down and the first release are ordered.
_IRQL_requires_max_(DISPATCH_LEVEL)
void AicNetCxReleaseDataWorker(AIC_NETCX_DATA_WORKER *Worker);

// Signal at D0 exit if ownership has already been released. Joining remains
// mandatory. This does not interrupt an in-flight data round.
_IRQL_requires_max_(DISPATCH_LEVEL)
void AicNetCxSignalDataStop(AIC_NETCX_DATA_WORKER *Worker);

// Must not be called from this worker or while holding anything it needs.
// Waits for in-flight synchronous SDIO; does not cancel a lower bus request.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxStopDataWorker(AIC_NETCX_DATA_WORKER *Worker);
