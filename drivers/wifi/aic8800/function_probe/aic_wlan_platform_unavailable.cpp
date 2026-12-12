#include "aic_wlan_platform.h"

NTSTATUS AicWlanGetPlatform(PWDFDEVICE_INIT DeviceInit, AIC_WLAN_PLATFORM *Platform)
{
    UNREFERENCED_PARAMETER(DeviceInit);
    UNREFERENCED_PARAMETER(Platform);
    // Offline validation only. There is no confirmed Windows resource owner.
    return STATUS_NOT_SUPPORTED;
}
