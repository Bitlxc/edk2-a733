#pragma once

extern "C" {
#include "aic_sdio_probe.h"
}

// Owns independent nonpaged transfer buffers. Zero-initialize before prepare.
// Use only on the serialized bus owner; join all borrowers before release.
struct AIC_SDIO_BUFFERS {
    struct SLOT { void *Data; PMDL Mdl; } Tx, Rx;
};

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioPrepareBuffers(AIC_SDIO_BUFFERS *Buffers);

_IRQL_requires_(PASSIVE_LEVEL)
void AicSdioReleaseBuffers(AIC_SDIO_BUFFERS *Buffers);

// Context points to the prepared AIC_SDIO_BUFFERS. A returned MDL is borrowed
// through synchronous completion and until the next request in that direction.
_IRQL_requires_(PASSIVE_LEVEL)
PMDL AicSdioBorrowTxMdl(void *Context, ULONG Bytes);

_IRQL_requires_(PASSIVE_LEVEL)
PMDL AicSdioBorrowRxMdl(void *Context, ULONG Bytes);
