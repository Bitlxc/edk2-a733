#include <stdio.h>
#include <string.h>
#include "aic_netcx_rings.h"

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "line %d: %s\n", __LINE__, #condition); return 1; } } while (0)

struct RingFixture {
    NET_RING Ring;
    UCHAR Extra[8 * sizeof(NET_PACKET)];
    explicit RingFixture(UINT16 stride) : Ring{}, Extra{} {
        Ring.ElementStride = stride;
        Ring.NumberOfElements = 8;
        Ring.ElementIndexMask = 7;
    }
};

struct SubmitFixture {
    AIC_NETCX_TX_HANDOFF *Tx;
    NET_RING *Packets, *Fragments;
    NTSTATUS Result;
    UINT32 Calls;
    bool StopDuringSubmit, DrainedDuringSubmit, FrameOk;
};

static NTSTATUS MockSubmit(void *context, const UCHAR *frame, UINT32 bytes)
{
    auto mock = static_cast<SubmitFixture *>(context);
    ++mock->Calls;
    mock->FrameOk = bytes == 16 && memcmp(frame, "12345678abcdefgh", 16) == 0;
    if (mock->StopDuringSubmit) {
        AicNetCxStopTx(mock->Tx);
        mock->DrainedDuringSubmit = AicNetCxDrainTx(mock->Tx, mock->Packets, mock->Fragments);
    }
    return mock->Result;
}

int main()
{
    RingFixture packets(sizeof(NET_PACKET)), fragments(sizeof(NET_FRAGMENT));
    auto p = &packets.Ring;
    auto f = &fragments.Ring;
    UCHAR data[8][32] = {};
    NET_FRAGMENT_VIRTUAL_ADDRESS addresses[8] = {};
    NET_EXTENSION va = {};
    AIC_NETCX_TX_SLOT slot = {};
    va.Enabled = TRUE;
    va.Reserved[0] = addresses;
    va.Reserved[1] = reinterpret_cast<void *>(sizeof(addresses[0]));
    for (UINT32 i = 0; i < 8; ++i) {
        addresses[i].VirtualAddress = data[i];
        NetRingGetFragmentAtIndex(f, i)->Capacity = sizeof(data[i]);
    }
    p->BeginIndex = 7; p->EndIndex = 2;
    f->BeginIndex = 7; f->EndIndex = 2;
    auto packet = NetRingGetPacketAtIndex(p, 7);
    packet->FragmentIndex = 7; packet->FragmentCount = 2;
    auto first = NetRingGetFragmentAtIndex(f, 7);
    first->Offset = 3; first->ValidLength = 8;
    auto second = NetRingGetFragmentAtIndex(f, 0);
    second->Offset = 5; second->ValidLength = 8;
    RtlCopyMemory(data[7] + 3, "12345678", 8);
    RtlCopyMemory(data[0] + 5, "abcdefgh", 8);
    second->ValidLength = 28;
    CHECK(AicNetCxStageTx(p, f, &va, &slot) == STATUS_INVALID_BUFFER_SIZE);
    CHECK(!slot.Active && p->BeginIndex == 7 && f->BeginIndex == 7);
    second->ValidLength = 8;
    CHECK(AicNetCxStageTx(p, f, &va, &slot) == STATUS_SUCCESS);
    CHECK(slot.Active && slot.Bytes == 16 && memcmp(slot.Frame, "12345678abcdefgh", 16) == 0);
    CHECK(p->BeginIndex == 7 && f->BeginIndex == 7);
    CHECK(p->NextIndex == 0 && f->NextIndex == 1);
    CHECK(AicNetCxStageTx(p, f, &va, &slot) == STATUS_INVALID_DEVICE_STATE);
    CHECK(AicNetCxRetireTx(p, f, &slot));
    CHECK(!AicNetCxRetireTx(p, f, &slot) && p->BeginIndex == 0 && f->BeginIndex == 1);

    auto ignored = NetRingGetPacketAtIndex(p, 0);
    ignored->Ignore = 1;
    ignored->FragmentIndex = 0xFFFFFFFFU;
    CHECK(AicNetCxStageTx(p, f, nullptr, &slot) == STATUS_MORE_ENTRIES);
    CHECK(!slot.Active && p->BeginIndex == 1 && f->BeginIndex == 1);
    auto pending = NetRingGetPacketAtIndex(p, 1);
    pending->FragmentIndex = 1; pending->FragmentCount = 1;
    NetRingGetFragmentAtIndex(f, 1)->ValidLength = 16;
    CHECK(AicNetCxStageTx(p, f, &va, &slot) == STATUS_SUCCESS);
    AicNetCxCancelTx(p, f, &slot);
    CHECK(!slot.Active && !AicNetCxRetireTx(p, f, &slot));
    CHECK(p->BeginIndex == p->EndIndex && f->BeginIndex == f->EndIndex);
    CHECK(p->NextIndex == p->EndIndex && f->NextIndex == f->EndIndex);

    p->BeginIndex = f->BeginIndex = 7;
    p->EndIndex = 1; f->EndIndex = 7;
    const UCHAR rx[16] = {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 8, 6, 0xAB, 0xCD};
    CHECK(!AicNetCxPublishRx(p, f, &va, rx, sizeof(rx)));
    f->EndIndex = 2;
    first->Capacity = sizeof(rx) - 1;
    CHECK(!AicNetCxPublishRx(p, f, &va, rx, sizeof(rx)));
    CHECK(p->BeginIndex == 7 && f->BeginIndex == 7);
    first->Capacity = sizeof(data[7]);
    CHECK(AicNetCxPublishRx(p, f, &va, rx, sizeof(rx)));
    CHECK(p->BeginIndex == 0 && f->BeginIndex == 0);
    CHECK(first->Offset == 0 && first->ValidLength == sizeof(rx));
    CHECK(packet->FragmentIndex == 7 && packet->FragmentCount == 1 && packet->Ignore == 0);
    CHECK(packet->Layout.Layer2HeaderLength == 14 && packet->Layout.Layer2Type == NetPacketLayer2TypeEthernet);
    CHECK(memcmp(data[7], rx, sizeof(rx)) == 0);
    ignored->Ignore = 0;
    AicNetCxCancelRx(p, f);
    CHECK(p->BeginIndex == p->EndIndex && f->BeginIndex == f->EndIndex && ignored->Ignore);

    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        AIC_NETCX_TX_HANDOFF tx = {};
        SubmitFixture mock = {&tx, p, f, STATUS_PENDING, 0, false, false, false};
        bool reclaimed = false;
        NTSTATUS completion = STATUS_CANCELLED;
        p->BeginIndex = f->BeginIndex = 7;
        p->EndIndex = 0; f->EndIndex = 1;
        packet->FragmentCount = 2;
        first->Offset = 3; first->ValidLength = 8;
        RtlCopyMemory(data[7] + 3, "12345678", 8);

        CHECK(AicNetCxAdvanceTx(&tx, p, f, &va, &reclaimed, &completion) == STATUS_SUCCESS && !reclaimed);
        CHECK(!AicNetCxDrainTx(&tx, p, f));
        if (scenario == 0) {
            AicNetCxStopTx(&tx);
            CHECK(AicNetCxRunTx(&tx, MockSubmit, &mock) == STATUS_NO_MORE_ENTRIES && mock.Calls == 0);
        } else if (scenario == 1) {
            mock.StopDuringSubmit = true;
            CHECK(AicNetCxRunTx(&tx, MockSubmit, &mock) == STATUS_CANCELLED);
            CHECK(mock.Calls == 1 && mock.FrameOk && !mock.DrainedDuringSubmit);
            CHECK(AicNetCxRunTx(&tx, MockSubmit, &mock) == STATUS_NO_MORE_ENTRIES && mock.Calls == 1);
            CHECK(p->BeginIndex == 7 && f->BeginIndex == 7);
        } else {
            CHECK(AicNetCxRunTx(&tx, MockSubmit, &mock) == STATUS_PENDING && mock.FrameOk);
            CHECK(AicNetCxAdvanceTx(&tx, p, f, &va, &reclaimed, &completion) == STATUS_PENDING && !reclaimed);
            CHECK(p->BeginIndex == 7 && f->BeginIndex == 7);
            mock.Result = scenario == 2 ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
            CHECK(AicNetCxRunTx(&tx, MockSubmit, &mock) == mock.Result && mock.FrameOk);
            CHECK(AicNetCxRunTx(&tx, MockSubmit, &mock) == STATUS_NO_MORE_ENTRIES && mock.Calls == 2);
            CHECK(AicNetCxAdvanceTx(&tx, p, f, &va, &reclaimed, &completion) == STATUS_SUCCESS && reclaimed);
            CHECK(completion == mock.Result && p->BeginIndex == 0 && f->BeginIndex == 1);
            CHECK(AicNetCxAdvanceTx(&tx, p, f, &va, &reclaimed, &completion) == STATUS_NO_MORE_ENTRIES && !reclaimed);
            AicNetCxStopTx(&tx);
        }
        CHECK(AicNetCxDrainTx(&tx, p, f) && p->BeginIndex == p->EndIndex && f->BeginIndex == f->EndIndex);
    }
    {
        UCHAR frame[1515] = {}, largeRx[1515] = {};
        frame[1513] = 0x5A;
        p->BeginIndex = p->NextIndex = f->BeginIndex = f->NextIndex = 0;
        p->EndIndex = f->EndIndex = 1;
        *ignored = {};
        ignored->FragmentCount = 1;
        second->Offset = 0;
        second->Capacity = sizeof(frame);
        second->ValidLength = sizeof(frame);
        addresses[0].VirtualAddress = frame;
        CHECK(AicNetCxStageTx(p, f, &va, &slot) == STATUS_INVALID_BUFFER_SIZE);
        CHECK(!slot.Active && p->NextIndex == 0 && f->NextIndex == 0);
        second->ValidLength = 1514;
        CHECK(AicNetCxStageTx(p, f, &va, &slot) == STATUS_SUCCESS);
        CHECK(slot.Bytes == 1514 && memcmp(slot.Frame, frame, 1514) == 0);
        CHECK(AicNetCxRetireTx(p, f, &slot));

        p->BeginIndex = f->BeginIndex = 0;
        addresses[0].VirtualAddress = largeRx;
        CHECK(!AicNetCxPublishRx(p, f, &va, frame, sizeof(frame)));
        second->Capacity = 1513;
        CHECK(!AicNetCxPublishRx(p, f, &va, frame, 1514));
        CHECK(p->BeginIndex == 0 && f->BeginIndex == 0 && largeRx[1513] == 0);
        second->Capacity = 1514;
        largeRx[1514] = 0xA5;
        CHECK(AicNetCxPublishRx(p, f, &va, frame, 1514));
        CHECK(p->BeginIndex == 1 && f->BeginIndex == 1 && second->ValidLength == 1514);
        CHECK(ignored->Layout.Layer2HeaderLength == 14 && memcmp(largeRx, frame, 1514) == 0 && largeRx[1514] == 0xA5);
    }
    puts("NetAdapterCx ring mock passed: wrapped TX, credit retry, stop interleavings, RX publish and 1514-byte TX/RX limits.");
    return 0;
}
