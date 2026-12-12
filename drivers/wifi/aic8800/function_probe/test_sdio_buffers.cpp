#include "aic_sdio_buffers.h"
#include <cstdio>
#include <cstdlib>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "buffer test line %d: %s\n", __LINE__, #x); std::abort(); } } while (0)

static unsigned Calls, FailAt, Live, Builds;
static unsigned long TagSeen;
static PVOID Allocate(POOL_FLAGS Flags, SIZE_T Bytes, ULONG Tag)
{
    CHECK(Flags == POOL_FLAG_NON_PAGED && Bytes && Tag);
    TagSeen = Tag;
    if (++Calls == FailAt) return nullptr;
    auto memory = std::calloc(1, Bytes);
    CHECK(memory);
    ++Live;
    return memory;
}

static void Free(PVOID Memory, ULONG Tag)
{
    CHECK(Memory && Live && Tag == TagSeen);
    --Live;
    std::free(Memory);
}

static SIZE_T Size(PVOID Base, SIZE_T Bytes)
{
    return sizeof(MDL) + sizeof(PFN_NUMBER) * ADDRESS_AND_SIZE_TO_SPAN_PAGES(Base, Bytes);
}

static void Build(PMDL Mdl)
{
    CHECK(Mdl->ByteCount != 0 && Mdl->Next == nullptr && Mdl->MdlFlags == 0);
    Mdl->MdlFlags = MDL_SOURCE_IS_NONPAGED_POOL;
    ++Builds;
}

extern "C" {
decltype(&ExAllocatePool2) __imp_ExAllocatePool2 = Allocate;
decltype(&ExFreePoolWithTag) __imp_ExFreePoolWithTag = Free;
decltype(&MmSizeOfMdl) __imp_MmSizeOfMdl = Size;
decltype(&MmBuildMdlForNonPagedPool) __imp_MmBuildMdlForNonPagedPool = Build;
}

int main()
{
    AIC_SDIO_BUFFERS buffers{};
    CHECK(AicSdioPrepareBuffers(nullptr) == STATUS_INVALID_PARAMETER);
    CHECK(!AicSdioBorrowTxMdl(&buffers, 512) && !AicSdioBorrowRxMdl(&buffers, 4));
    for (FailAt = 1; FailAt <= 4; ++FailAt) {
        Calls = 0;
        CHECK(AicSdioPrepareBuffers(&buffers) == STATUS_INSUFFICIENT_RESOURCES);
        CHECK(!Live && !buffers.Tx.Data && !buffers.Tx.Mdl && !buffers.Rx.Data && !buffers.Rx.Mdl);
    }
    FailAt = Calls = 0;
    CHECK(AicSdioPrepareBuffers(&buffers) == STATUS_SUCCESS && Live == 4);
    CHECK(AicSdioPrepareBuffers(&buffers) == STATUS_INVALID_DEVICE_STATE && Calls == 4);
    CHECK(!AicSdioBorrowTxMdl(nullptr, 512) && !AicSdioBorrowTxMdl(&buffers, 0) &&
          !AicSdioBorrowTxMdl(&buffers, 511) && !AicSdioBorrowTxMdl(&buffers, 2048));
    CHECK(!AicSdioBorrowRxMdl(nullptr, 4) && !AicSdioBorrowRxMdl(&buffers, 0) &&
          !AicSdioBorrowRxMdl(&buffers, 3) && !AicSdioBorrowRxMdl(&buffers, 516) &&
          !AicSdioBorrowRxMdl(&buffers, 0x71 * 512) && Builds == 0);

    auto tx = AicSdioBorrowTxMdl(&buffers, 512);
    auto rx = AicSdioBorrowRxMdl(&buffers, 0x70 * 512);
    CHECK(tx && rx && tx != rx && tx->ByteCount == 512 && rx->ByteCount == 0x70 * 512);
    CHECK(MmGetMdlVirtualAddress(tx) == buffers.Tx.Data && MmGetMdlVirtualAddress(rx) == buffers.Rx.Data);
    CHECK(buffers.Tx.Data != buffers.Rx.Data);
    CHECK(AicSdioBorrowTxMdl(&buffers, 1536) == tx && tx->ByteCount == 1536 && rx->ByteCount == 0x70 * 512);
    CHECK(AicSdioBorrowRxMdl(&buffers, 508) == rx && rx->ByteCount == 508 && tx->ByteCount == 1536);
    CHECK(Builds == 4 && Calls == 4);
    AicSdioReleaseBuffers(&buffers);
    AicSdioReleaseBuffers(&buffers);
    CHECK(!Live && !AicSdioBorrowRxMdl(&buffers, 512));
    CHECK(AicSdioPrepareBuffers(&buffers) == STATUS_SUCCESS && Live == 4);
    AicSdioReleaseBuffers(&buffers);
    CHECK(!Live);
    std::puts("SDIO buffer mock passed: exact MDLs, independent directions, no per-transfer allocation, and rollback.");
}
