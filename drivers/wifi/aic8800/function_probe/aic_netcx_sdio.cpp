#include "aic_netcx_sdio.h"

struct SDIO_TX_ATTEMPT {
    AIC_D80_RUNTIME_D0 *Run;
    ULONGLONG Deadline;
    AIC_D80_READ_CLOCK Clock;
    AIC_D80_GET_RX_MDL GetTxMdl;
    void *Context;
    AIC_D80_IO_RESULT *Io;
};

static NTSTATUS SubmitSdio(void *Context, const UCHAR *Frame, UINT32 Bytes)
{
    const auto attempt = static_cast<const SDIO_TX_ATTEMPT *>(Context);
    if (attempt->Run->ConnectPhase != AicD80ConnectComplete) return STATUS_INVALID_DEVICE_STATE;
    if (attempt->Clock(attempt->Context) >= attempt->Deadline) return STATUS_IO_TIMEOUT;
    const auto transfer = AicD80OpenEthernetTxSize(Bytes);
    if (transfer == 0) return STATUS_INVALID_BUFFER_SIZE;
    const auto mdl = attempt->GetTxMdl(attempt->Context, static_cast<ULONG>(transfer));
    if (!mdl) return STATUS_INSUFFICIENT_RESOURCES;
    return AicSdioD80OpenEthernetSend(attempt->Run, attempt->Deadline, attempt->Clock,
                                     attempt->Context, Frame, Bytes, mdl, attempt->Io);
}

NTSTATUS AicNetCxRunSdioTx(AIC_NETCX_TX_HANDOFF *Tx, AIC_D80_RUNTIME_D0 *Run,
                          ULONGLONG Deadline, AIC_D80_READ_CLOCK Clock,
                          AIC_D80_GET_RX_MDL GetTxMdl, void *Context, AIC_D80_IO_RESULT *Io)
{
    if (!Tx || !Run || !Clock || !GetTxMdl || !Io || Deadline == 0) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Io, sizeof(*Io));
    SDIO_TX_ATTEMPT attempt = {Run, Deadline, Clock, GetTxMdl, Context, Io};
    return AicNetCxRunTx(Tx, SubmitSdio, &attempt);
}

NTSTATUS AicNetCxStepSdioTx(AIC_NETCX_TX_HANDOFF *Tx, AIC_D80_RUNTIME_D0 *Run,
                           ULONGLONG Timeout, ULONGLONG *DeadlineStorage, AIC_D80_READ_CLOCK Clock,
                           AIC_D80_GET_RX_MDL GetTxMdl, void *Context, AIC_D80_IO_RESULT *Io)
{
    if (!Tx || !Run || Timeout == 0 || !DeadlineStorage || !Clock || !GetTxMdl || !Io)
        return STATUS_INVALID_PARAMETER;
    *Io = {};
    if (!AicNetCxTxReady(Tx)) return STATUS_NO_MORE_ENTRIES;
    if (*DeadlineStorage == 0) {
        const auto now = Clock(Context);
        constexpr ULONGLONG maxDeadline = ~static_cast<ULONGLONG>(0);
        *DeadlineStorage = Timeout > maxDeadline - now ? maxDeadline : now + Timeout;
    }
    const NTSTATUS status = AicNetCxRunSdioTx(Tx, Run, *DeadlineStorage, Clock, GetTxMdl, Context, Io);
    if (status != STATUS_PENDING) *DeadlineStorage = 0;
    return status;
}

static LONG ReadIndex(volatile LONG *Value)
{
    return InterlockedCompareExchange(Value, 0, 0);
}

static LONG NextRx(LONG Index)
{
    return (Index + 1) % AIC_NETCX_RX_HANDOFF::Slots;
}

struct SDIO_RX_ATTEMPT {
    AIC_NETCX_RX_HANDOFF *Rx;
    AIC_D80_READ_CLOCK Clock;
    AIC_D80_GET_RX_MDL GetRxMdl;
    void *Context;
    AIC_NETCX_RX_POLL_RESULT *Poll;
};

static ULONGLONG ReadRxClock(void *Context)
{
    const auto attempt = static_cast<const SDIO_RX_ATTEMPT *>(Context);
    return attempt->Clock(attempt->Context);
}

static PMDL GetRxBuffer(void *Context, ULONG Bytes)
{
    const auto attempt = static_cast<const SDIO_RX_ATTEMPT *>(Context);
    return attempt->GetRxMdl(attempt->Context, Bytes);
}

static void StageRx(void *Context, const uint8_t *Frame, size_t Bytes)
{
    const auto attempt = static_cast<const SDIO_RX_ATTEMPT *>(Context);
    const auto rx = attempt->Rx;
    const LONG write = ReadIndex(&rx->Write);
    const LONG next = NextRx(write);
    if (ReadIndex(&rx->Closed) || next == ReadIndex(&rx->Read) ||
        Bytes < 14 || Bytes > sizeof(rx->Pending[write].Frame)) {
        ++attempt->Poll->Dropped;
        return;
    }
    auto &slot = rx->Pending[write];
    RtlCopyMemory(slot.Frame, Frame, Bytes);
    slot.Bytes = static_cast<UINT32>(Bytes);
    InterlockedExchange(&rx->Write, next);
    ++attempt->Poll->Staged;
}

NTSTATUS AicNetCxPollSdioRx(AIC_NETCX_RX_HANDOFF *Rx, AIC_D80_RUNTIME_D0 *Run,
                           ULONGLONG Deadline, AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                           void *Context, AIC_D80_IO_RESULT *Io, uint16_t *Reason,
                           AIC_NETCX_RX_POLL_RESULT *Poll)
{
    if (!Rx || !Run || !Clock || !GetRxMdl || !Io || !Reason || !Poll || Deadline == 0)
        return STATUS_INVALID_PARAMETER;
    *Poll = {};
    if (Run->ConnectPhase != AicD80ConnectComplete) AicNetCxStopSdioRx(Rx);
    SDIO_RX_ATTEMPT attempt = {Rx, Clock, GetRxMdl, Context, Poll};
    const NTSTATUS status = AicSdioD80OpenEthernetPoll(Run, Deadline, ReadRxClock, GetRxBuffer,
                                                     Rx->Scratch, sizeof(Rx->Scratch), StageRx,
                                                     &attempt, Io, Reason);
    if (Run->ConnectPhase != AicD80ConnectComplete) AicNetCxStopSdioRx(Rx);
    return status;
}

UINT32 AicNetCxAdvanceSdioRx(AIC_NETCX_RX_HANDOFF *Rx, NET_RING *Packets, NET_RING *Fragments,
                             const NET_EXTENSION *Va)
{
    UINT32 published = 0;
    LONG read = ReadIndex(&Rx->Read);
    // Snapshot the write cursor to bound each framework Advance callback.
    const LONG end = ReadIndex(&Rx->Write);
    while (read != end && !ReadIndex(&Rx->Closed)) {
        const auto &slot = Rx->Pending[read];
        if (!AicNetCxPublishRx(Packets, Fragments, Va, slot.Frame, slot.Bytes)) break;
        read = NextRx(read);
        InterlockedExchange(&Rx->Read, read);
        ++published;
    }
    return published;
}

void AicNetCxStopSdioRx(AIC_NETCX_RX_HANDOFF *Rx)
{
    InterlockedExchange(&Rx->Closed, 1);
}

bool AicNetCxHasSdioRx(AIC_NETCX_RX_HANDOFF *Rx)
{
    return !ReadIndex(&Rx->Closed) && ReadIndex(&Rx->Read) != ReadIndex(&Rx->Write);
}
