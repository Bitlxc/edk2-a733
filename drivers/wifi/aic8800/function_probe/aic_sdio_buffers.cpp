#include "aic_sdio_buffers.h"

static constexpr ULONG Tag = 'bDiA';
static constexpr ULONG Block = AIC_D80_SDIO_BLOCK_SIZE;
static constexpr ULONG TxCapacity = AIC_D80_BOOT_MAX_TX;
// Largest whole-block count decoded by the D80 RX status register parser.
static constexpr ULONG RxCapacity = 0x70 * Block;

static void ReleaseSlot(AIC_SDIO_BUFFERS::SLOT &Slot)
{
    if (Slot.Mdl) ExFreePoolWithTag(Slot.Mdl, Tag);
    if (Slot.Data) ExFreePoolWithTag(Slot.Data, Tag);
    Slot = {};
}

static bool PrepareSlot(AIC_SDIO_BUFFERS::SLOT &Slot, ULONG Capacity)
{
    Slot.Data = ExAllocatePool2(POOL_FLAG_NON_PAGED, Capacity, Tag);
    if (!Slot.Data) return false;
    Slot.Mdl = static_cast<PMDL>(ExAllocatePool2(POOL_FLAG_NON_PAGED, MmSizeOfMdl(Slot.Data, Capacity), Tag));
    return Slot.Mdl != nullptr;
}

NTSTATUS AicSdioPrepareBuffers(AIC_SDIO_BUFFERS *Buffers)
{
    if (!Buffers) return STATUS_INVALID_PARAMETER;
    if (Buffers->Tx.Data || Buffers->Tx.Mdl || Buffers->Rx.Data || Buffers->Rx.Mdl)
        return STATUS_INVALID_DEVICE_STATE;
    if (PrepareSlot(Buffers->Tx, TxCapacity) && PrepareSlot(Buffers->Rx, RxCapacity)) return STATUS_SUCCESS;
    AicSdioReleaseBuffers(Buffers);
    return STATUS_INSUFFICIENT_RESOURCES;
}

void AicSdioReleaseBuffers(AIC_SDIO_BUFFERS *Buffers)
{
    if (!Buffers) return;
    ReleaseSlot(Buffers->Rx);
    ReleaseSlot(Buffers->Tx);
}

static PMDL Borrow(const AIC_SDIO_BUFFERS::SLOT &Slot, ULONG Bytes)
{
    if (!Slot.Data || !Slot.Mdl) return nullptr;
    // The pool allocation covers the PFN array for the largest prefix.
    MmInitializeMdl(Slot.Mdl, Slot.Data, Bytes);
    MmBuildMdlForNonPagedPool(Slot.Mdl);
    return Slot.Mdl;
}

PMDL AicSdioBorrowTxMdl(void *Context, ULONG Bytes)
{
    if (!Context || !Bytes || Bytes > TxCapacity || Bytes % Block) return nullptr;
    return Borrow(static_cast<AIC_SDIO_BUFFERS *>(Context)->Tx, Bytes);
}

PMDL AicSdioBorrowRxMdl(void *Context, ULONG Bytes)
{
    if (!Context || !Bytes || Bytes > RxCapacity || (Bytes <= Block ? Bytes % 4 : Bytes % Block))
        return nullptr;
    return Borrow(static_cast<AIC_SDIO_BUFFERS *>(Context)->Rx, Bytes);
}
