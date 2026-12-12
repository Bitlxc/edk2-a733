#include "aic_netcx_data_worker.h"
#include "aic_netcx_data_loop.h"
#include "aic_netcx_rx_queue.h"

static KSTART_ROUTINE RunDataWorker;

static void PublishMediaState(NETADAPTER Adapter, NET_IF_MEDIA_CONNECT_STATE Media)
{
    NET_ADAPTER_LINK_STATE state;
    NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&state);
    state.MediaConnectState = Media;
    NetAdapterSetLinkState(Adapter, &state);
}

void RunDataWorker(void *Context)
{
    // A newly created system thread begins inside a critical region.
    KeLeaveCriticalRegion();
    const auto worker = static_cast<AIC_NETCX_DATA_WORKER *>(Context);
    const auto &config = worker->Config;
    const auto ready = KeWaitForSingleObject(&worker->Ready, Executive, KernelMode, FALSE, nullptr);
    LARGE_INTEGER delay;
    delay.QuadPart = -static_cast<LONGLONG>(config.IntervalMs) * 10000;
    const auto status = AicNetCxRunDataLoop(ready, [&] {
        return KeReadStateEvent(&worker->Stop) != 0;
    }, [&](AIC_NETCX_DATA_RESULT *result) {
        constexpr ULONGLONG maxDeadline = ~static_cast<ULONGLONG>(0);
        const ULONGLONG now = config.Clock(config.Context);
        const ULONGLONG expires = config.RxTimeout > maxDeadline - now ? maxDeadline : now + config.RxTimeout;
        return AicNetCxServiceSdioQueues(config.Rx, config.Tx, config.Run, expires, config.TxTimeout,
                                        config.Clock, config.GetRxMdl, config.GetTxMdl,
                                        &worker->Stop, config.Context, config.MdlContext, result);
    }, [&] {
        return KeWaitForSingleObject(&worker->Stop, Executive, KernelMode, FALSE, &delay);
    }, [&] {
        AicNetCxCloseSdioRxDelivery(config.Rx);
    }, [&](bool connected) {
        PublishMediaState(config.Adapter, connected ? MediaConnectStateConnected : MediaConnectStateDisconnected);
    }, [&](const AIC_NETCX_DATA_RESULT *result) {
        if (config.LinkLost) config.LinkLost(config.LinkLostContext, result);
    });
    PsTerminateSystemThread(status);
}

NTSTATUS AicNetCxPrepareDataWorker(AIC_NETCX_DATA_WORKER *Worker, const AIC_NETCX_DATA_WORKER_CONFIG *Config)
{
    if (!Worker || !Config || !Config->Adapter || !Config->Rx || !Config->Tx || Config->Rx == Config->Tx || !Config->Run ||
        !Config->Clock || !Config->GetRxMdl || !Config->GetTxMdl || !Config->RxTimeout || !Config->TxTimeout ||
        !Config->IntervalMs || Config->IntervalMs > 1000) return STATUS_INVALID_PARAMETER;
    if (Worker->Thread || Config->Run->ConnectPhase != AicD80ConnectComplete) return STATUS_INVALID_DEVICE_STATE;

    Worker->Config = *Config;
    KeInitializeEvent(&Worker->Ready, NotificationEvent, FALSE);
    KeInitializeEvent(&Worker->Stop, NotificationEvent, FALSE);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, nullptr, OBJ_KERNEL_HANDLE, nullptr, nullptr);
    HANDLE thread = nullptr;
    const NTSTATUS status = PsCreateSystemThread(&thread, SYNCHRONIZE, &attributes, nullptr, nullptr,
                                                  RunDataWorker, Worker);
    if (NT_SUCCESS(status)) Worker->Thread = thread;
    else Worker->Config = {};
    return status;
}

void AicNetCxReleaseDataWorker(AIC_NETCX_DATA_WORKER *Worker)
{
    KeSetEvent(&Worker->Ready, IO_NO_INCREMENT, FALSE);
}

void AicNetCxSignalDataStop(AIC_NETCX_DATA_WORKER *Worker)
{
    KeSetEvent(&Worker->Stop, IO_NO_INCREMENT, FALSE);
}

NTSTATUS AicNetCxStopDataWorker(AIC_NETCX_DATA_WORKER *Worker)
{
    if (!Worker) return STATUS_INVALID_PARAMETER;
    if (!Worker->Thread) return STATUS_SUCCESS;
    AicNetCxSignalDataStop(Worker);
    // Also wake a prepared worker that never received ownership.
    KeSetEvent(&Worker->Ready, IO_NO_INCREMENT, FALSE);
    PVOID thread = nullptr;
    const NTSTATUS referenced = ObReferenceObjectByHandle(Worker->Thread, SYNCHRONIZE,
                                                          *PsThreadType, KernelMode, &thread, nullptr);
    if (!NT_SUCCESS(referenced)) return referenced;
    const NTSTATUS joined = KeWaitForSingleObject(thread, Executive, KernelMode, FALSE, nullptr);
    ObDereferenceObject(thread);
    if (joined != STATUS_SUCCESS) return joined;
    const NTSTATUS closed = ZwClose(Worker->Thread);
    if (NT_SUCCESS(closed)) {
        Worker->Thread = nullptr;
        Worker->Config = {};
    }
    return closed;
}
