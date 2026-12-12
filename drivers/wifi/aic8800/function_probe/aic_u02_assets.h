#ifndef AIC_U02_ASSETS_H
#define AIC_U02_ASSETS_H

#include "../boot_protocol/aic_d80_firmware.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Only the WLAN build owns this read-only, hash-verified asset set. */
extern const AIC_D80_U02_ASSETS AicD80EmbeddedU02;

#ifdef __cplusplus
}
#endif

#endif
