#include "aic_netcx_queue_service.h"
#include "aic_netcx_rx_queue.h"
#include "aic_netcx_tx_queue.h"

struct AIC_QUEUE_ROUND {
    NETPACKETQUEUE Rx, Tx;
    AIC_D80_READ_CLOCK Clock;
    AIC_D80_GET_RX_MDL GetRxMdl, GetTxMdl;
    PRKEVENT Stop;
    void *ClockContext, *MdlContext;
};

static ULONGLONG Clock(void *Context)
{
    const auto round = static_cast<const AIC_QUEUE_ROUND *>(Context);
    return round->Clock(round->ClockContext);
}

static PMDL RxMdl(void *Context, ULONG Bytes)
{
    const auto round = static_cast<const AIC_QUEUE_ROUND *>(Context);
    return round->GetRxMdl(round->MdlContext, Bytes);
}

static PMDL TxMdl(void *Context, ULONG Bytes)
{
    const auto round = static_cast<const AIC_QUEUE_ROUND *>(Context);
    return round->GetTxMdl(round->MdlContext, Bytes);
}

static NTSTATUS PollRx(void *Context, AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline,
                       AIC_D80_IO_RESULT *Io, uint16_t *Reason, AIC_NETCX_RX_POLL_RESULT *Poll)
{
    const auto round = static_cast<const AIC_QUEUE_ROUND *>(Context);
    return AicNetCxServiceSdioRxQueue(round->Rx, Run, Deadline, Clock, RxMdl, Context, Io, Reason, Poll);
}

static NTSTATUS StepTx(void *Context, AIC_D80_RUNTIME_D0 *Run, ULONGLONG Timeout, AIC_D80_IO_RESULT *Io)
{
    const auto round = static_cast<const AIC_QUEUE_ROUND *>(Context);
    return AicNetCxServiceSdioTxQueue(round->Tx, Run, Timeout, Clock, TxMdl, Context, Io);
}

static void CloseRx(void *Context)
{
    const auto round = static_cast<const AIC_QUEUE_ROUND *>(Context);
    AicNetCxCloseSdioRxDelivery(round->Rx);
}

static bool StopRequested(void *Context)
{
    return KeReadStateEvent(static_cast<const AIC_QUEUE_ROUND *>(Context)->Stop) != 0;
}

NTSTATUS AicNetCxServiceSdioQueues(NETPACKETQUEUE Rx, NETPACKETQUEUE Tx, AIC_D80_RUNTIME_D0 *Run,
                                 ULONGLONG RxDeadline, ULONGLONG TxTimeout, AIC_D80_READ_CLOCK Clock,
                                 AIC_D80_GET_RX_MDL GetRxMdl, AIC_D80_GET_RX_MDL GetTxMdl,
                                 PRKEVENT Stop, void *ClockContext, void *MdlContext, AIC_NETCX_DATA_RESULT *Result)
{
    if (!Rx || !Tx || Rx == Tx || !Run || RxDeadline == 0 || TxTimeout == 0 || !Clock ||
        !GetRxMdl || !GetTxMdl || !Stop || !Result) return STATUS_INVALID_PARAMETER;
    AIC_QUEUE_ROUND round = {Rx, Tx, Clock, GetRxMdl, GetTxMdl, Stop, ClockContext, MdlContext};
    AicNetCxStepDataPath(Run, RxDeadline, TxTimeout, PollRx, StepTx, CloseRx, StopRequested, &round, Result);
    return STATUS_SUCCESS;
}
