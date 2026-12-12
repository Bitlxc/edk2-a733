#pragma once

#include "aic_wificx_scan_d0.h"

struct AIC_WLAN_PLATFORM {
    WDF_PNPPOWER_EVENT_CALLBACKS Pnp;
    WDF_OBJECT_ATTRIBUTES DeviceAttributes;
    WIFI_DEVICE_CONFIG Wifi;
    AIC_WIFICX_QUERY_WLAN_D0 QueryD0;
};

// Fill the creation parameters for a supported board. Do not start power,
// access the bus, or modify DeviceInit here. Failure leaves DeviceInit alone.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicWlanGetPlatform(PWDFDEVICE_INIT DeviceInit, AIC_WLAN_PLATFORM *Platform);
