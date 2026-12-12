#pragma once

#include "aic_netcx_sdio.h"

struct AIC_NETCX_DATA_RESULT {
    NTSTATUS RxStatus, TxStatus;
    AIC_D80_IO_RESULT RxIo, TxIo;
    AIC_NETCX_RX_POLL_RESULT RxFrames;
    AIC_D80_CONNECT_PHASE Phase;
    bool HasDisconnectReason;
    uint16_t DisconnectReason;
};

using AIC_NETCX_DATA_RX = NTSTATUS (*)(void *, AIC_D80_RUNTIME_D0 *, ULONGLONG,
    AIC_D80_IO_RESULT *, uint16_t *, AIC_NETCX_RX_POLL_RESULT *);
using AIC_NETCX_DATA_TX = NTSTATUS (*)(void *, AIC_D80_RUNTIME_D0 *, ULONGLONG, AIC_D80_IO_RESULT *);
using AIC_NETCX_DATA_CLOSE_RX = void (*)(void *);
using AIC_NETCX_DATA_STOP_REQUESTED = bool (*)(void *);

// One connected-data tick on the exclusive passive SDIO owner. Call only
// after association; continue after loss to retire staged TX without I/O.
// Control workers for startup/scan/association must not run concurrently.
// StopRequested is checked before RX and again before admitting TX. A stop
// does not cancel an operation already admitted to the lower bus.
_IRQL_requires_(PASSIVE_LEVEL)
void AicNetCxStepDataPath(AIC_D80_RUNTIME_D0 *Run, ULONGLONG RxDeadline, ULONGLONG TxTimeout,
                          AIC_NETCX_DATA_RX Rx, AIC_NETCX_DATA_TX Tx, AIC_NETCX_DATA_CLOSE_RX CloseRx,
                          AIC_NETCX_DATA_STOP_REQUESTED StopRequested, void *Context, AIC_NETCX_DATA_RESULT *Result);
