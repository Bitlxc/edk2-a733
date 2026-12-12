#pragma once

#include <ntddk.h>
#include <wdf.h>
#include <netadaptercx.h>
#include <net/virtualaddress.h>
#include "../boot_protocol/aic_d80_ethernet_limits.h"

// Use only while owning the framework queue rings. The passive SDIO worker
// sees an owned copy, never a ring pointer or fragment address.
struct AIC_NETCX_TX_SLOT {
    UINT32 Packet, FirstFragment, EndFragment;
    UINT32 Bytes;
    bool Active;
    UCHAR Frame[AIC_D80_OPEN_ETHERNET_MAX_BYTES];
};

// An ignored packet is retired without accessing its fragment descriptors.
// A staged packet remains owned until Retire; credit wait is not terminal.
NTSTATUS AicNetCxStageTx(NET_RING *Packets, NET_RING *Fragments, const NET_EXTENSION *Va,
                         AIC_NETCX_TX_SLOT *Slot);
bool AicNetCxRetireTx(NET_RING *Packets, NET_RING *Fragments, AIC_NETCX_TX_SLOT *Slot);
// Call only after the worker has stopped using Slot and cannot resubmit it.
void AicNetCxCancelTx(NET_RING *Packets, NET_RING *Fragments, AIC_NETCX_TX_SLOT *Slot);

// Framework-owned buffers with the virtual address extension and no offloads.
bool AicNetCxPublishRx(NET_RING *Packets, NET_RING *Fragments, const NET_EXTENSION *Va,
                       const UCHAR *Frame, UINT32 Bytes);
void AicNetCxCancelRx(NET_RING *Packets, NET_RING *Fragments);

// Zero initialize in nonpaged storage before starting a queue. Advance,
// Stop, and Drain run only on the serialized framework queue side. RunTx
// runs on the passive SDIO owner, concurrently with those queue operations.
struct AIC_NETCX_TX_HANDOFF {
    volatile LONG Phase;
    NTSTATUS Completion;
    AIC_NETCX_TX_SLOT Slot;
};

using AIC_NETCX_SUBMIT_TX = NTSTATUS (*)(void *Context, const UCHAR *Frame, UINT32 Bytes);

// Stages one packet, or consumes one terminal completion and returns its
// result in Completion. Reclaimed is false when no completion was consumed.
NTSTATUS AicNetCxAdvanceTx(AIC_NETCX_TX_HANDOFF *Tx, NET_RING *Packets, NET_RING *Fragments,
                           const NET_EXTENSION *Va, bool *Reclaimed, NTSTATUS *Completion);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxRunTx(AIC_NETCX_TX_HANDOFF *Tx, AIC_NETCX_SUBMIT_TX Submit, void *Context);
void AicNetCxStopTx(AIC_NETCX_TX_HANDOFF *Tx);
bool AicNetCxTxReady(AIC_NETCX_TX_HANDOFF *Tx);
bool AicNetCxTxComplete(AIC_NETCX_TX_HANDOFF *Tx);
// Still requires scheduler quiescence before freeing the handoff object.
bool AicNetCxDrainTx(AIC_NETCX_TX_HANDOFF *Tx, NET_RING *Packets, NET_RING *Fragments);
