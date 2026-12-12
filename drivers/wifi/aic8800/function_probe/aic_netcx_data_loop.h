#pragma once

#include "aic_netcx_data_path.h"

// Run on the exclusive data owner. A wake for stop can bypass Step entirely.
template<class Stop, class Step, class Wait, class Close, class Media, class Lost>
NTSTATUS AicNetCxRunDataLoop(NTSTATUS ready, Stop stop, Step step, Wait wait,
                            Close closeRx, Media setMedia, Lost reportLoss)
{
    auto status = ready;
    bool mediaUp = false;
    bool lossReported = false;
    while (status == STATUS_SUCCESS && !stop()) {
        AIC_NETCX_DATA_RESULT result{};
        status = step(&result);
        if (status != STATUS_SUCCESS) break;
        if (!lossReported && result.Phase != AicD80ConnectComplete) {
            lossReported = true;
            if (mediaUp) {
                setMedia(false);
                mediaUp = false;
            }
            reportLoss(&result);
        } else if (!mediaUp && !lossReported && !stop()) {
            setMedia(true);
            mediaUp = true;
        }
        // After link loss, Step can still retire TX without bus traffic.
        const auto waited = wait();
        if (waited != STATUS_TIMEOUT) {
            status = waited;
            break;
        }
    }
    closeRx();
    if (mediaUp) setMedia(false);
    return status;
}
