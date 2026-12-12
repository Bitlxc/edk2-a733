#include "aic_netcx_tx_queue.h"

struct AIC_NETCX_TX_QUEUE {
    FAST_MUTEX Gate;
    KEVENT Idle;
    bool Running, InFlight, Armed;
    ULONGLONG Deadline;
    AIC_NETCX_TX_HANDOFF Handoff;
    const NET_RING_COLLECTION *Rings;
    NET_EXTENSION Va;
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AIC_NETCX_TX_QUEUE, AicGetTxQueue)

static EVT_PACKET_QUEUE_ADVANCE AdvanceTx;
static EVT_PACKET_QUEUE_CANCEL CancelTx;
static EVT_PACKET_QUEUE_START StartTx;
static EVT_PACKET_QUEUE_STOP StopTx;
static EVT_PACKET_QUEUE_SET_NOTIFICATION_ENABLED SetTxNotification;

void StartTx(NETPACKETQUEUE Queue)
{
    const auto tx = AicGetTxQueue(Queue);
    ExAcquireFastMutex(&tx->Gate);
    RtlZeroMemory(&tx->Handoff, sizeof(tx->Handoff));
    tx->Deadline = 0;
    tx->Armed = false;
    tx->Running = true;
    ExReleaseFastMutex(&tx->Gate);
}

void AdvanceTx(NETPACKETQUEUE Queue)
{
    const auto tx = AicGetTxQueue(Queue);
    const auto packets = NetRingCollectionGetPacketRing(tx->Rings);
    const auto fragments = NetRingCollectionGetFragmentRing(tx->Rings);
    // Retire locally completed packets, then stage at most one pending TX.
    for (UINT32 n = NetRingGetRangeCount(packets, packets->BeginIndex, packets->EndIndex); n != 0; --n) {
        bool retired;
        NTSTATUS completion;
        const NTSTATUS result = AicNetCxAdvanceTx(&tx->Handoff, packets, fragments, &tx->Va, &retired, &completion);
        if (result != STATUS_MORE_ENTRIES && !retired) break;
    }
}

void SetTxNotification(NETPACKETQUEUE Queue, BOOLEAN Enabled)
{
    const auto tx = AicGetTxQueue(Queue);
    ExAcquireFastMutex(&tx->Gate);
    tx->Armed = tx->Running && Enabled;
    ExReleaseFastMutex(&tx->Gate);
}

void StopTx(NETPACKETQUEUE Queue)
{
    const auto tx = AicGetTxQueue(Queue);
    ExAcquireFastMutex(&tx->Gate);
    tx->Running = tx->Armed = false;
    AicNetCxStopTx(&tx->Handoff);
    ExReleaseFastMutex(&tx->Gate);
    KeWaitForSingleObject(&tx->Idle, Executive, KernelMode, FALSE, nullptr);
}

void CancelTx(NETPACKETQUEUE Queue)
{
    StopTx(Queue);
    const auto tx = AicGetTxQueue(Queue);
    const bool drained = AicNetCxDrainTx(&tx->Handoff, NetRingCollectionGetPacketRing(tx->Rings),
                                         NetRingCollectionGetFragmentRing(tx->Rings));
    NT_ASSERT(drained);
    UNREFERENCED_PARAMETER(drained);
}

NTSTATUS AicNetCxCreateSdioTxQueue(NETTXQUEUE_INIT *Init, NETPACKETQUEUE *Queue)
{
    if (!Init || !Queue) return STATUS_INVALID_PARAMETER;
    *Queue = nullptr;
    NET_PACKET_QUEUE_CONFIG config;
    NET_PACKET_QUEUE_CONFIG_INIT(&config, AdvanceTx, SetTxNotification, CancelTx);
    config.EvtStart = StartTx;
    config.EvtStop = StopTx;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AIC_NETCX_TX_QUEUE);
    NETPACKETQUEUE queue;
    const NTSTATUS status = NetTxQueueCreate(Init, &attributes, &config, &queue);
    if (!NT_SUCCESS(status)) return status;

    const auto tx = AicGetTxQueue(queue);
    ExInitializeFastMutex(&tx->Gate);
    KeInitializeEvent(&tx->Idle, NotificationEvent, TRUE);
    AicNetCxStopTx(&tx->Handoff);
    tx->Rings = NetTxQueueGetRingCollection(queue);
    NET_EXTENSION_QUERY query;
    NET_EXTENSION_QUERY_INIT(&query, NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                             NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1, NetExtensionTypeFragment);
    NetTxQueueGetExtension(queue, &query, &tx->Va);
    if (!tx->Va.Enabled) return STATUS_NOT_SUPPORTED;
    *Queue = queue;
    return STATUS_SUCCESS;
}

NTSTATUS AicNetCxServiceSdioTxQueue(NETPACKETQUEUE Queue, AIC_D80_RUNTIME_D0 *Run,
                                    ULONGLONG Timeout, AIC_D80_READ_CLOCK Clock,
                                    AIC_D80_GET_RX_MDL GetTxMdl, void *Context, AIC_D80_IO_RESULT *Io)
{
    if (!Queue || !Run || !Clock || !GetTxMdl || !Io || Timeout == 0) return STATUS_INVALID_PARAMETER;
    *Io = {};
    const auto tx = AicGetTxQueue(Queue);
    ExAcquireFastMutex(&tx->Gate);
    if (!tx->Running || tx->InFlight) {
        const NTSTATUS status = tx->Running ? STATUS_DEVICE_BUSY : STATUS_CANCELLED;
        ExReleaseFastMutex(&tx->Gate);
        return status;
    }
    tx->InFlight = true;
    KeClearEvent(&tx->Idle);
    ExReleaseFastMutex(&tx->Gate);

    const NTSTATUS status = AicNetCxStepSdioTx(&tx->Handoff, Run, Timeout, &tx->Deadline,
                                               Clock, GetTxMdl, Context, Io);

    ExAcquireFastMutex(&tx->Gate);
    // Check on every service pass, including when the framework armed after
    // the actual completion. Do not notify after disarm or stop returns.
    if (tx->Running && tx->Armed && AicNetCxTxComplete(&tx->Handoff)) {
        tx->Armed = false;
        NetTxQueueNotifyMoreCompletedPacketsAvailable(Queue);
    }
    tx->InFlight = false;
    KeSetEvent(&tx->Idle, IO_NO_INCREMENT, FALSE);
    ExReleaseFastMutex(&tx->Gate);
    return status;
}
