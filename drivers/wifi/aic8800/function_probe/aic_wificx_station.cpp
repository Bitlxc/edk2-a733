#include "aic_wificx_station.h"
#include "aic_netcx_rx_queue.h"
#include "aic_netcx_tx_queue.h"
#include <wificx.h>

struct AIC_WIFICX_STATION {
    FAST_MUTEX QueueGate;
    NETPACKETQUEUE Rx, Tx;
    bool CreatingRx, CreatingTx, Closing;
    UCHAR Mac[6];
    AIC_NETCX_DATA_WORKER Worker;
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AIC_WIFICX_STATION, AicGetStation)

static EVT_NET_ADAPTER_CREATE_TXQUEUE CreateStationTx;
static EVT_NET_ADAPTER_CREATE_RXQUEUE CreateStationRx;

template <typename INIT>
static NTSTATUS CreateQueue(AIC_WIFICX_STATION *Station, NETPACKETQUEUE &Slot, bool &Creating,
                            INIT *Init, NTSTATUS (*Create)(INIT *, NETPACKETQUEUE *))
{
    ExAcquireFastMutex(&Station->QueueGate);
    if (Station->Closing || Slot || Creating) {
        ExReleaseFastMutex(&Station->QueueGate);
        return STATUS_INVALID_DEVICE_STATE;
    }
    Creating = true;
    ExReleaseFastMutex(&Station->QueueGate);

    NETPACKETQUEUE queue = nullptr;
    NTSTATUS status = Create(Init, &queue);
    ExAcquireFastMutex(&Station->QueueGate);
    if (NT_SUCCESS(status)) {
        if (Station->Closing) {
            status = STATUS_CANCELLED;
        } else {
            WdfObjectReference(queue);
            Slot = queue;
        }
    }
    Creating = false;
    ExReleaseFastMutex(&Station->QueueGate);
    return status;
}

NTSTATUS CreateStationTx(NETADAPTER Adapter, NETTXQUEUE_INIT *Init)
{
    const auto station = AicGetStation(Adapter);
    return CreateQueue(station, station->Tx, station->CreatingTx, Init, AicNetCxCreateSdioTxQueue);
}

NTSTATUS CreateStationRx(NETADAPTER Adapter, NETRXQUEUE_INIT *Init)
{
    const auto station = AicGetStation(Adapter);
    return CreateQueue(station, station->Rx, station->CreatingRx, Init, AicNetCxCreateSdioRxQueue);
}

static void ReleaseStationQueues(AIC_WIFICX_STATION *Station)
{
    ExAcquireFastMutex(&Station->QueueGate);
    const auto rx = Station->Rx;
    const auto tx = Station->Tx;
    Station->Rx = Station->Tx = nullptr;
    ExReleaseFastMutex(&Station->QueueGate);
    if (rx) WdfObjectDereference(rx);
    if (tx) WdfObjectDereference(tx);
}

NTSTATUS AicWifiCxCreateStation(NETADAPTER_INIT *Init, const UCHAR *Mac,
                                ULONGLONG MaxTxBps, ULONGLONG MaxRxBps, NETADAPTER *Adapter)
{
    if (!Adapter) return STATUS_INVALID_PARAMETER;
    *Adapter = nullptr;
    if (!Init || !Mac || (Mac[0] & 1) || !MaxTxBps || !MaxRxBps ||
        MaxTxBps == NET_ADAPTER_LINK_SPEED_UNKNOWN || MaxRxBps == NET_ADAPTER_LINK_SPEED_UNKNOWN)
        return STATUS_INVALID_PARAMETER;
    const UCHAR zero[6] = {};
    if (RtlCompareMemory(Mac, zero, sizeof(zero)) == sizeof(zero)) return STATUS_INVALID_PARAMETER;
    if (WifiAdapterInitGetType(Init) != WIFI_ADAPTER_EXTENSIBLE_STATION) return STATUS_NOT_SUPPORTED;

    NET_ADAPTER_DATAPATH_CALLBACKS callbacks;
    NET_ADAPTER_DATAPATH_CALLBACKS_INIT(&callbacks, CreateStationTx, CreateStationRx);
    NetAdapterInitSetDatapathCallbacks(Init, &callbacks);
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AIC_WIFICX_STATION);
    NETADAPTER adapter;
    NTSTATUS status = NetAdapterCreate(Init, &attributes, &adapter);
    if (!NT_SUCCESS(status)) return status;

    const auto station = AicGetStation(adapter);
    ExInitializeFastMutex(&station->QueueGate);
    RtlCopyMemory(station->Mac, Mac, sizeof(station->Mac));
    status = WifiAdapterInitialize(adapter);
    if (!NT_SUCCESS(status)) return status;

    NET_ADAPTER_LINK_LAYER_ADDRESS address;
    NET_ADAPTER_LINK_LAYER_ADDRESS_INIT(&address, sizeof(station->Mac), station->Mac);
    NetAdapterSetPermanentLinkLayerAddress(adapter, &address);
    NetAdapterSetCurrentLinkLayerAddress(adapter, &address);
    NET_ADAPTER_LINK_LAYER_CAPABILITIES link;
    NET_ADAPTER_LINK_LAYER_CAPABILITIES_INIT(&link, MaxTxBps, MaxRxBps);
    NetAdapterSetLinkLayerCapabilities(adapter, &link);
    NetAdapterSetLinkLayerMtuSize(adapter, AIC_D80_OPEN_ETHERNET_MTU);

    NET_ADAPTER_RX_CAPABILITIES rx;
    NET_ADAPTER_TX_CAPABILITIES tx;
    NET_ADAPTER_RX_CAPABILITIES_INIT_SYSTEM_MANAGED(&rx, AIC_D80_OPEN_ETHERNET_MAX_BYTES, 1);
    NET_ADAPTER_TX_CAPABILITIES_INIT(&tx, 1);
    NetAdapterSetDataPathCapabilities(adapter, &tx, &rx);
    NET_ADAPTER_LINK_STATE media;
    NET_ADAPTER_LINK_STATE_INIT_DISCONNECTED(&media);
    NetAdapterSetLinkState(adapter, &media);
    status = NetAdapterStart(adapter);
    if (!NT_SUCCESS(status)) {
        ExAcquireFastMutex(&station->QueueGate);
        station->Closing = true;
        ExReleaseFastMutex(&station->QueueGate);
        ReleaseStationQueues(station);
        return status; // WiFiCx owns the adapter object.
    }
    *Adapter = adapter;
    return STATUS_SUCCESS;
}

NTSTATUS AicWifiCxPrepareStationData(NETADAPTER Adapter, const AIC_NETCX_DATA_WORKER_CONFIG *Config)
{
    if (!Adapter || !Config || !Config->Run) return STATUS_INVALID_PARAMETER;
    const auto station = AicGetStation(Adapter);
    if (station->Worker.Thread) return STATUS_INVALID_DEVICE_STATE;
    if (RtlCompareMemory(station->Mac, Config->Run->Lmac.Mac, sizeof(station->Mac)) != sizeof(station->Mac))
        return STATUS_INVALID_DEVICE_STATE;
    AIC_NETCX_DATA_WORKER_CONFIG current = *Config;
    ExAcquireFastMutex(&station->QueueGate);
    const bool closing = station->Closing;
    current.Adapter = Adapter;
    current.Rx = station->Rx;
    current.Tx = station->Tx;
    ExReleaseFastMutex(&station->QueueGate);
    if (closing) return STATUS_INVALID_DEVICE_STATE;
    if (!current.Rx || !current.Tx) return STATUS_DEVICE_NOT_READY;
    return AicNetCxPrepareDataWorker(&station->Worker, &current);
}

void AicWifiCxReleaseStationData(NETADAPTER Adapter)
{
    AicNetCxReleaseDataWorker(&AicGetStation(Adapter)->Worker);
}

void AicWifiCxSignalStationDataStop(NETADAPTER Adapter)
{
    AicNetCxSignalDataStop(&AicGetStation(Adapter)->Worker);
}

NTSTATUS AicWifiCxStopStationData(NETADAPTER Adapter)
{
    if (!Adapter) return STATUS_INVALID_PARAMETER;
    return AicNetCxStopDataWorker(&AicGetStation(Adapter)->Worker);
}

NTSTATUS AicWifiCxStopStation(NETADAPTER Adapter)
{
    if (!Adapter) return STATUS_INVALID_PARAMETER;
    const auto station = AicGetStation(Adapter);
    ExAcquireFastMutex(&station->QueueGate);
    station->Closing = true;
    ExReleaseFastMutex(&station->QueueGate);
    const NTSTATUS status = AicNetCxStopDataWorker(&station->Worker);
    if (!NT_SUCCESS(status)) return status;
    NetAdapterStop(Adapter);
    ReleaseStationQueues(station);
    return STATUS_SUCCESS;
}
