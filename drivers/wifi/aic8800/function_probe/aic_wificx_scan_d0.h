#pragma once

#include "aic_wificx_scan_request.h"
#include "aic_wificx_station.h"
#include "aic_wificx_caps.h"
extern "C" {
#include "aic_wificx_connect.h"
}

// Supply established-link evidence for a successful outcome. Do not infer
// from the band, QoS, or advertised capabilities. No SDIO, handoff, or worker
// stop from this callback; the target and firmware IE views are borrowed.
using AIC_WIFICX_RESOLVE_ASSOC_PHY = WDI_PHY_TYPE (*)(void *,
    const AIC_D80_OPEN_TARGET *, const AIC_D80_OPEN_LINK *);

struct AIC_WIFICX_SCAN_D0_CONFIG {
    AIC_WIFICX_LINK_QUALITY LinkQuality;
    void *Context;
    uint8_t *Storage;
    size_t Capacity;
    uint16_t StationPort;
    AIC_WIFICX_APPROVE_OPEN_TX ApproveOpenTx;
    AIC_WIFICX_RESOLVE_ASSOC_PHY ResolveAssociationPhy;
    // Optional for scan-only. Adapter is a started station; the station
    // supplies its queues and D0 supplies the runtime and MDLs. Leave Data.Run null.
    AIC_NETCX_DATA_WORKER_CONFIG Data;
};

// After WdfDeviceCreate, supplies the scan/connect SendCommand callback.
// Caller supplies the other WiFiCx callbacks and capabilities.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxInitializeScanDevice(WDFDEVICE Device, WIFI_DEVICE_CONFIG *Config);

// Pair hardware preparation and release; serialize with D0 start/stop.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxPrepareScanDevice(WDFDEVICE Device, const AIC_WIFICX_CAP_PROFILE &Profile);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxReleaseScanDevice(WDFDEVICE Device);

struct AIC_WIFICX_WLAN_D0_CONFIG {
    AIC_D80_CONFIGURE_F0 ConfigureF0;
    void *F0Context;
    AIC_D80_ROM_F0_PAD_SETUP F0PadSetup;
    const AIC_D80_PATCH_SETTINGS *Settings;
    const AIC_D80_RUNTIME_POWER_PROFILE *Power;
    const AIC_D80_PASSIVE_PROFILE *Lmac;
    ULONGLONG RomDeadlineUs, RuntimeDeadlineUs, LmacDeadlineUs; // Absolute KeQueryInterruptTime()/10.
    AIC_WIFICX_SCAN_D0_CONFIG Scan;
};

// Called at PASSIVE_LEVEL for each D0 entry. Provide a snapshot of already
// prepared resources; success certifies a fresh ROM-ready chip state from the
// platform owner, not merely an SD host reset or an interface reopen.
// Do not open the function driver's SD bus interface in this callback.
// Pointers borrowed by the workers must remain valid until a successful exit.
using AIC_WIFICX_QUERY_WLAN_D0 = NTSTATUS (*)(WDFDEVICE, WDF_POWER_DEVICE_STATE,
                                            AIC_WIFICX_WLAN_D0_CONFIG *);

// Before WdfDeviceCreate, fill the D0 slots in an initialized callback table.
// The caller still registers that table and supplies prepare/release callbacks.
NTSTATUS AicWifiCxSetWlanD0Callbacks(WDF_PNPPOWER_EVENT_CALLBACKS *Callbacks);

// After InitializeScanDevice, before first D0 entry; install once.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxSetWlanD0Provider(WDFDEVICE Device, AIC_WIFICX_QUERY_WLAN_D0 Query);

// For EvtDriverDeviceAdd. The supplied prepare/release pair and provider
// own all board resources. On failure return the status from DeviceAdd so
// the framework unwinds any device object created in this call.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWifiCxCreateWlanDevice(PWDFDEVICE_INIT DeviceInit, PWDF_OBJECT_ATTRIBUTES Attributes,
                                   const WDF_PNPPOWER_EVENT_CALLBACKS *PlatformCallbacks,
                                   const WIFI_DEVICE_CONFIG *WifiConfig, AIC_WIFICX_QUERY_WLAN_D0 Query,
                                   WDFDEVICE *Device);
