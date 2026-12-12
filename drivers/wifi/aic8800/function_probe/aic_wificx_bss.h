#ifndef AIC_WIFICX_BSS_H
#define AIC_WIFICX_BSS_H

#include "../boot_protocol/aic_d80_boot.h"

/* Encode one BSS_ENTRY TLV, not a WDI message. Result must be a validated
 * scan result with a live frame. Buffer must not overlap either input.
 * The frame TLV starts at the Timestamp (no MAC header). The caller
 * supplies link quality (0-100). Failure returns zero without writing. */
size_t AicWifiCxEncodeBss(const AIC_D80_SCAN_RESULT *Result,
                         uint32_t LinkQuality, uint8_t *Buffer, size_t Capacity);

typedef struct _AIC_WIFICX_BSS_BATCH {
    uint8_t *Buffer;
    size_t Capacity, StagedBytes, StagedCount;
    uint8_t Staging, Failed;
} AIC_WIFICX_BSS_BATCH;

/* One serialized scan. Begin replaces any previous state. Caller owns
 * Storage through delivery, and must not read staged bytes before a
 * successful Finish. Batch, Storage, Stage inputs and Finish's output
 * must not overlap. No allocation or bus I/O. */
int AicWifiCxBssBatchBegin(AIC_WIFICX_BSS_BATCH *Batch,
                          uint8_t *Storage, size_t Capacity);
/* Call within the report callback while Result's frame loan is valid. */
int AicWifiCxBssBatchStage(AIC_WIFICX_BSS_BATCH *Batch, const AIC_D80_SCAN_RESULT *Result,
                          uint32_t LinkQuality);
/* Call once with the terminal scan outcome, not on STATUS_PENDING. False
 * discards all prior entries logically; true with zero bytes is a valid empty scan.
 * On success Bytes gives the length to deliver from Storage. */
int AicWifiCxBssBatchFinish(AIC_WIFICX_BSS_BATCH *Batch, int ScanSucceeded, size_t *Bytes);

#endif
