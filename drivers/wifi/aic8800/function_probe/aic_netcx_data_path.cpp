#include "aic_netcx_data_path.h"

void AicNetCxStepDataPath(AIC_D80_RUNTIME_D0 *Run, ULONGLONG RxDeadline, ULONGLONG TxTimeout,
                          AIC_NETCX_DATA_RX Rx, AIC_NETCX_DATA_TX Tx, AIC_NETCX_DATA_CLOSE_RX CloseRx,
                          AIC_NETCX_DATA_STOP_REQUESTED StopRequested, void *Context, AIC_NETCX_DATA_RESULT *Result)
{
    *Result = {};
    if (StopRequested(Context)) {
        CloseRx(Context);
        Result->RxStatus = Result->TxStatus = STATUS_CANCELLED;
        Result->Phase = Run->ConnectPhase;
        return;
    }
    Result->RxStatus = STATUS_NO_MORE_ENTRIES;
    if (Run->ConnectPhase == AicD80ConnectComplete) {
        Result->RxStatus = Rx(Context, Run, RxDeadline, &Result->RxIo,
                             &Result->DisconnectReason, &Result->RxFrames);
        Result->HasDisconnectReason = Result->RxStatus == STATUS_SUCCESS &&
                                      Run->ConnectPhase == AicD80ConnectDisconnected;
    }
    const bool wasUpForTx = Run->ConnectPhase == AicD80ConnectComplete;
    if (StopRequested(Context)) {
        CloseRx(Context);
        Result->TxStatus = STATUS_CANCELLED;
        Result->Phase = Run->ConnectPhase;
        return;
    }
    if (!wasUpForTx) CloseRx(Context);

    // On loss this can still complete an OS packet: the SDIO TX helper
    // rejects a disconnected runtime before touching the bus.
    Result->TxStatus = Tx(Context, Run, TxTimeout, &Result->TxIo);
    Result->Phase = Run->ConnectPhase;
    if (wasUpForTx && Result->Phase != AicD80ConnectComplete) CloseRx(Context);
}
