#include "aic_netcx_rings.h"

NTSTATUS AicNetCxStageTx(NET_RING *Packets, NET_RING *Fragments, const NET_EXTENSION *Va,
                         AIC_NETCX_TX_SLOT *Slot)
{
    if (Slot->Active) return STATUS_INVALID_DEVICE_STATE;
    if (Packets->BeginIndex == Packets->EndIndex) return STATUS_NO_MORE_ENTRIES;
    const auto packet = NetRingGetPacketAtIndex(Packets, Packets->BeginIndex);
    if (packet->Ignore) {
        Packets->NextIndex = Packets->BeginIndex = NetRingIncrementIndex(Packets, Packets->BeginIndex);
        return STATUS_MORE_ENTRIES;
    }
    if (!Va || !Va->Enabled) return STATUS_INVALID_DEVICE_STATE;
    const UINT32 first = Fragments->BeginIndex;
    if (packet->FragmentIndex != first || packet->FragmentCount == 0 ||
        packet->FragmentCount > NetRingGetRangeCount(Fragments, first, Fragments->EndIndex))
        return STATUS_INVALID_PARAMETER;

    UINT32 bytes = 0, index = first;
    for (UINT16 i = 0; i < packet->FragmentCount; ++i) {
        const auto f = NetRingGetFragmentAtIndex(Fragments, index);
        const auto va = NetExtensionGetFragmentVirtualAddress(Va, index)->VirtualAddress;
        if (!va || f->Offset > f->Capacity || f->ValidLength > f->Capacity - f->Offset ||
            f->ValidLength > sizeof(Slot->Frame) - bytes) return STATUS_INVALID_BUFFER_SIZE;
        const UINT32 length = static_cast<UINT32>(f->ValidLength);
        RtlCopyMemory(Slot->Frame + bytes, static_cast<const UCHAR *>(va) + f->Offset, length);
        bytes += length;
        index = NetRingIncrementIndex(Fragments, index);
    }
    if (bytes <= AIC_D80_OPEN_ETHERNET_HEADER_BYTES) return STATUS_INVALID_BUFFER_SIZE;
    Slot->Packet = Packets->BeginIndex;
    Slot->FirstFragment = first;
    Slot->EndFragment = index;
    Slot->Bytes = bytes;
    Slot->Active = true;
    Packets->NextIndex = NetRingIncrementIndex(Packets, Slot->Packet);
    Fragments->NextIndex = index;
    return STATUS_SUCCESS;
}

bool AicNetCxRetireTx(NET_RING *Packets, NET_RING *Fragments, AIC_NETCX_TX_SLOT *Slot)
{
    if (!Slot->Active || Packets->BeginIndex != Slot->Packet || Fragments->BeginIndex != Slot->FirstFragment)
        return false;
    Fragments->BeginIndex = Slot->EndFragment;
    Packets->BeginIndex = NetRingIncrementIndex(Packets, Slot->Packet);
    Slot->Active = false;
    Slot->Bytes = 0;
    return true;
}

void AicNetCxCancelTx(NET_RING *Packets, NET_RING *Fragments, AIC_NETCX_TX_SLOT *Slot)
{
    Slot->Active = false;
    Slot->Bytes = 0;
    Fragments->NextIndex = Fragments->BeginIndex = Fragments->EndIndex;
    Packets->NextIndex = Packets->BeginIndex = Packets->EndIndex;
}

bool AicNetCxPublishRx(NET_RING *Packets, NET_RING *Fragments, const NET_EXTENSION *Va,
                       const UCHAR *Frame, UINT32 Bytes)
{
    if (!Va || !Va->Enabled || !Frame || Bytes < AIC_D80_OPEN_ETHERNET_HEADER_BYTES ||
        Bytes > AIC_D80_OPEN_ETHERNET_MAX_BYTES || Packets->BeginIndex == Packets->EndIndex ||
        Fragments->BeginIndex == Fragments->EndIndex) return false;
    const UINT32 index = Fragments->BeginIndex;
    const auto f = NetRingGetFragmentAtIndex(Fragments, index);
    const auto va = NetExtensionGetFragmentVirtualAddress(Va, index)->VirtualAddress;
    if (!va || Bytes > f->Capacity) return false;

    const auto packet = NetRingGetPacketAtIndex(Packets, Packets->BeginIndex);
    RtlCopyMemory(va, Frame, Bytes);
    f->Offset = 0;
    f->ValidLength = Bytes;
    packet->Ignore = 0;
    packet->FragmentIndex = index;
    packet->FragmentCount = 1;
    packet->Layout = {};
    packet->Layout.Layer2Type = NetPacketLayer2TypeEthernet;
    packet->Layout.Layer2HeaderLength = AIC_D80_OPEN_ETHERNET_HEADER_BYTES;
    Fragments->BeginIndex = NetRingIncrementIndex(Fragments, index);
    Packets->BeginIndex = NetRingIncrementIndex(Packets, Packets->BeginIndex);
    return true;
}

void AicNetCxCancelRx(NET_RING *Packets, NET_RING *Fragments)
{
    for (UINT32 i = Packets->BeginIndex; i != Packets->EndIndex; i = NetRingIncrementIndex(Packets, i))
        NetRingGetPacketAtIndex(Packets, i)->Ignore = 1;
    Fragments->BeginIndex = Fragments->EndIndex;
    Packets->BeginIndex = Packets->EndIndex;
}

enum : LONG { TxIdle, TxReady, TxBusy, TxComplete, TxStopping, TxStopped };

static LONG ReadPhase(AIC_NETCX_TX_HANDOFF *Tx)
{
    return InterlockedCompareExchange(&Tx->Phase, TxIdle, TxIdle);
}

bool AicNetCxTxReady(AIC_NETCX_TX_HANDOFF *Tx) { return ReadPhase(Tx) == TxReady; }
bool AicNetCxTxComplete(AIC_NETCX_TX_HANDOFF *Tx) { return ReadPhase(Tx) == TxComplete; }

// StageTx checked ownership and fragment span before reporting a bad size.
static void RetireBadFrame(NET_RING *Packets, NET_RING *Fragments)
{
    const auto packet = NetRingGetPacketAtIndex(Packets, Packets->BeginIndex);
    Fragments->NextIndex = Fragments->BeginIndex =
        (Fragments->BeginIndex + packet->FragmentCount) & Fragments->ElementIndexMask;
    Packets->NextIndex = Packets->BeginIndex = NetRingIncrementIndex(Packets, Packets->BeginIndex);
}

NTSTATUS AicNetCxAdvanceTx(AIC_NETCX_TX_HANDOFF *Tx, NET_RING *Packets, NET_RING *Fragments,
                           const NET_EXTENSION *Va, bool *Reclaimed, NTSTATUS *Completion)
{
    *Reclaimed = false;
    switch (ReadPhase(Tx)) {
    case TxIdle: {
        const NTSTATUS status = AicNetCxStageTx(Packets, Fragments, Va, &Tx->Slot);
        if (status == STATUS_SUCCESS) InterlockedExchange(&Tx->Phase, TxReady);
        if (status == STATUS_INVALID_BUFFER_SIZE) {
            RetireBadFrame(Packets, Fragments);
            *Completion = status;
            *Reclaimed = true;
            return STATUS_SUCCESS;
        }
        return status;
    }
    case TxComplete:
        if (!AicNetCxRetireTx(Packets, Fragments, &Tx->Slot)) return STATUS_INVALID_DEVICE_STATE;
        *Completion = Tx->Completion;
        *Reclaimed = true;
        InterlockedExchange(&Tx->Phase, TxIdle);
        return STATUS_SUCCESS;
    case TxReady:
    case TxBusy:
        return STATUS_PENDING;
    default:
        return STATUS_INVALID_DEVICE_STATE;
    }
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxRunTx(AIC_NETCX_TX_HANDOFF *Tx, AIC_NETCX_SUBMIT_TX Submit, void *Context)
{
    if (InterlockedCompareExchange(&Tx->Phase, TxBusy, TxReady) != TxReady)
        return STATUS_NO_MORE_ENTRIES;
    const NTSTATUS result = Submit(Context, Tx->Slot.Frame, Tx->Slot.Bytes);
    Tx->Completion = result;
    // Only credit wait is retryable. FIFO success and ambiguous failure are terminal.
    const LONG next = result == STATUS_PENDING ? TxReady : TxComplete;
    if (InterlockedCompareExchange(&Tx->Phase, next, TxBusy) == TxStopping) {
        InterlockedExchange(&Tx->Phase, TxStopped);
        return STATUS_CANCELLED;
    }
    return result;
}

void AicNetCxStopTx(AIC_NETCX_TX_HANDOFF *Tx)
{
    LONG phase = ReadPhase(Tx);
    while (phase != TxStopped && phase != TxStopping) {
        const LONG previous = InterlockedCompareExchange(&Tx->Phase,
                                                        phase == TxBusy ? TxStopping : TxStopped, phase);
        if (previous == phase) return;
        phase = previous;
    }
}

bool AicNetCxDrainTx(AIC_NETCX_TX_HANDOFF *Tx, NET_RING *Packets, NET_RING *Fragments)
{
    if (ReadPhase(Tx) != TxStopped) return false;
    AicNetCxCancelTx(Packets, Fragments, &Tx->Slot);
    return true;
}
