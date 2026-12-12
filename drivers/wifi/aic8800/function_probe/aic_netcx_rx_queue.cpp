#include "aic_netcx_rx_queue.h"

struct AIC_NETCX_RX_QUEUE {
    FAST_MUTEX Gate;
    KEVENT Idle;
    bool Running, InFlight, Armed;
    AIC_NETCX_RX_HANDOFF Handoff;
    const NET_RING_COLLECTION *Rings;
    NET_EXTENSION Va;
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AIC_NETCX_RX_QUEUE, AicGetRxQueue)

void AicNetCxCloseSdioRxDelivery(NETPACKETQUEUE Queue)
{
    const auto rx = AicGetRxQueue(Queue);
    AicNetCxStopSdioRx(&rx->Handoff);
}

static EVT_PACKET_QUEUE_ADVANCE AdvanceRx;
static EVT_PACKET_QUEUE_CANCEL CancelRx;
static EVT_PACKET_QUEUE_START StartRx;
static EVT_PACKET_QUEUE_STOP StopRx;
static EVT_PACKET_QUEUE_SET_NOTIFICATION_ENABLED SetRxNotification;

void StartRx(NETPACKETQUEUE Queue)
{
    const auto rx = AicGetRxQueue(Queue);
    ExAcquireFastMutex(&rx->Gate);
    // Stop/Cancel waited for the prior producer before this queue can start.
    rx->Handoff.Read = rx->Handoff.Write = rx->Handoff.Closed = 0;
    rx->Armed = false;
    rx->Running = true;
    ExReleaseFastMutex(&rx->Gate);
}

void AdvanceRx(NETPACKETQUEUE Queue)
{
    const auto rx = AicGetRxQueue(Queue);
    AicNetCxAdvanceSdioRx(&rx->Handoff, NetRingCollectionGetPacketRing(rx->Rings),
                         NetRingCollectionGetFragmentRing(rx->Rings), &rx->Va);
}

void SetRxNotification(NETPACKETQUEUE Queue, BOOLEAN Enabled)
{
    const auto rx = AicGetRxQueue(Queue);
    ExAcquireFastMutex(&rx->Gate);
    rx->Armed = rx->Running && Enabled;
    ExReleaseFastMutex(&rx->Gate);
}

void StopRx(NETPACKETQUEUE Queue)
{
    const auto rx = AicGetRxQueue(Queue);
    ExAcquireFastMutex(&rx->Gate);
    rx->Running = rx->Armed = false;
    AicNetCxStopSdioRx(&rx->Handoff);
    ExReleaseFastMutex(&rx->Gate);
    // Never wait with the gate held. The SDIO owner may still need it.
    KeWaitForSingleObject(&rx->Idle, Executive, KernelMode, FALSE, nullptr);
}

void CancelRx(NETPACKETQUEUE Queue)
{
    StopRx(Queue);
    const auto rx = AicGetRxQueue(Queue);
    AicNetCxCancelRx(NetRingCollectionGetPacketRing(rx->Rings), NetRingCollectionGetFragmentRing(rx->Rings));
}

NTSTATUS AicNetCxCreateSdioRxQueue(NETRXQUEUE_INIT *Init, NETPACKETQUEUE *Queue)
{
    if (!Init || !Queue) return STATUS_INVALID_PARAMETER;
    *Queue = nullptr;
    NET_PACKET_QUEUE_CONFIG config;
    NET_PACKET_QUEUE_CONFIG_INIT(&config, AdvanceRx, SetRxNotification, CancelRx);
    config.EvtStart = StartRx;
    config.EvtStop = StopRx;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AIC_NETCX_RX_QUEUE);
    NETPACKETQUEUE queue;
    const NTSTATUS status = NetRxQueueCreate(Init, &attributes, &config, &queue);
    if (!NT_SUCCESS(status)) return status;

    const auto rx = AicGetRxQueue(queue);
    ExInitializeFastMutex(&rx->Gate);
    KeInitializeEvent(&rx->Idle, NotificationEvent, TRUE);
    AicNetCxStopSdioRx(&rx->Handoff);
    rx->Rings = NetRxQueueGetRingCollection(queue);
    NET_EXTENSION_QUERY query;
    NET_EXTENSION_QUERY_INIT(&query, NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_NAME,
                             NET_FRAGMENT_EXTENSION_VIRTUAL_ADDRESS_VERSION_1, NetExtensionTypeFragment);
    NetRxQueueGetExtension(queue, &query, &rx->Va);
    if (!rx->Va.Enabled) return STATUS_NOT_SUPPORTED; // NetAdapterCx owns the queue.
    *Queue = queue;
    return STATUS_SUCCESS;
}

NTSTATUS AicNetCxServiceSdioRxQueue(NETPACKETQUEUE Queue, AIC_D80_RUNTIME_D0 *Run,
                                    ULONGLONG Deadline, AIC_D80_READ_CLOCK Clock,
                                    AIC_D80_GET_RX_MDL GetRxMdl, void *Context,
                                    AIC_D80_IO_RESULT *Io, uint16_t *Reason,
                                    AIC_NETCX_RX_POLL_RESULT *Poll)
{
    if (!Queue || !Run || !Clock || !GetRxMdl || !Io || !Reason || !Poll || Deadline == 0)
        return STATUS_INVALID_PARAMETER;
    *Io = {};
    *Poll = {};
    const auto rx = AicGetRxQueue(Queue);
    ExAcquireFastMutex(&rx->Gate);
    if (!rx->Running || rx->InFlight) {
        const NTSTATUS status = rx->Running ? STATUS_DEVICE_BUSY : STATUS_CANCELLED;
        ExReleaseFastMutex(&rx->Gate);
        return status;
    }
    rx->InFlight = true;
    KeClearEvent(&rx->Idle);
    ExReleaseFastMutex(&rx->Gate);

    const NTSTATUS status = AicNetCxPollSdioRx(&rx->Handoff, Run, Deadline, Clock, GetRxMdl,
                                               Context, Io, Reason, Poll);

    // Notification is permitted at elevated IRQL; synchronous SDIO is not.
    ExAcquireFastMutex(&rx->Gate);
    if (rx->Running && rx->Armed && AicNetCxHasSdioRx(&rx->Handoff)) {
        rx->Armed = false;
        NetRxQueueNotifyMoreReceivedPacketsAvailable(Queue);
    }
    rx->InFlight = false;
    KeSetEvent(&rx->Idle, IO_NO_INCREMENT, FALSE);
    ExReleaseFastMutex(&rx->Gate);
    return status;
}
