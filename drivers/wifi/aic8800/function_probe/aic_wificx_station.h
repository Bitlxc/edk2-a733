#pragma once

#include "aic_netcx_data_worker.h"

// Use from EvtWifiDeviceCreateAdapter after the device-level WiFiCx setup.
// The caller supplies a verified permanent MAC and board/firmware rate limits.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxCreateStation(NETADAPTER_INIT *Init, const UCHAR *Mac,
                                ULONGLONG MaxTxBps, ULONGLONG MaxRxBps, NETADAPTER *Adapter);

// Lifecycle calls are serialized by the device owner. This prototype supports
// one queue epoch; stop before device power-down/removal or queue replacement.
// Inputs Adapter/Rx/Tx in Config are ignored and set from the station context.
// Retry STATUS_DEVICE_NOT_READY after both framework queue callbacks succeed.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxPrepareStationData(NETADAPTER Adapter, const AIC_NETCX_DATA_WORKER_CONFIG *Config);

_IRQL_requires_max_(DISPATCH_LEVEL)
void AicWifiCxReleaseStationData(NETADAPTER Adapter);

_IRQL_requires_max_(DISPATCH_LEVEL)
void AicWifiCxSignalStationDataStop(NETADAPTER Adapter);

// Join before allowing any teardown of the shared D0 state.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxStopStationData(NETADAPTER Adapter);

// Terminal for this station instance. A failed worker join must be retried
// before releasing the SDIO session, MDLs, or the framework-owned adapter.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxStopStation(NETADAPTER Adapter);
