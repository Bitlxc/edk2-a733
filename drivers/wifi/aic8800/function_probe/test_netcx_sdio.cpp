#include <stdio.h>
#include "aic_netcx_sdio.h"
#include "aic_netcx_data_path.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "netcx SDIO line %d: %s\n", __LINE__, #x); return 1; } } while (0)

extern "C" int TestNetCxSdioTx(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline,
                              AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetTxMdl,
                              void *Context, void (*Expect)(void *, BOOLEAN))
{
    NET_RING packets = {}, fragments = {};
    packets.NumberOfElements = fragments.NumberOfElements = 2;
    packets.ElementIndexMask = fragments.ElementIndexMask = 1;
    packets.ElementStride = sizeof(NET_PACKET);
    fragments.ElementStride = sizeof(NET_FRAGMENT);
    packets.EndIndex = fragments.EndIndex = 1;
    auto packet = NetRingGetPacketAtIndex(&packets, 0);
    auto fragment = NetRingGetFragmentAtIndex(&fragments, 0);
    packet->FragmentCount = 1;
    UCHAR frame[16] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    RtlCopyMemory(frame + 6, Run->Lmac.Mac, 6);
    frame[12] = 8; frame[13] = 6; frame[14] = 0xab;
    fragment->Capacity = fragment->ValidLength = sizeof(frame);
    NET_FRAGMENT_VIRTUAL_ADDRESS fragmentVa = {frame};
    NET_EXTENSION va = {};
    va.Enabled = TRUE;
    va.Reserved[0] = &fragmentVa;
    AIC_NETCX_TX_HANDOFF tx = {};
    AIC_D80_IO_RESULT io;
    bool reclaimed = false;
    NTSTATUS completion = STATUS_UNSUCCESSFUL;
    ULONGLONG workerDeadline = 0;
    const ULONGLONG now = Clock(Context);
    CHECK(now < Deadline);

    CHECK(AicNetCxAdvanceTx(&tx, &packets, &fragments, &va, &reclaimed, &completion) == STATUS_SUCCESS && !reclaimed);
    CHECK(packets.NextIndex == 1 && fragments.NextIndex == 1 && AicNetCxTxReady(&tx));
    frame[14] = 0xcd; // The SDIO worker must use the staged copy.
    Expect(Context, FALSE);
    CHECK(AicNetCxStepSdioTx(&tx, Run, Deadline - now, &workerDeadline, Clock, GetTxMdl, Context, &io) == STATUS_PENDING);
    CHECK(workerDeadline == Deadline && !AicNetCxTxComplete(&tx));
    CHECK(io.TxCredits == 2 && io.BytesTransferred == 0);
    CHECK(packets.BeginIndex == 0 && fragments.BeginIndex == 0);
    Expect(Context, FALSE);
    CHECK(AicNetCxStepSdioTx(&tx, Run, 1, &workerDeadline, Clock, GetTxMdl, Context, &io) == STATUS_PENDING);
    CHECK(workerDeadline == Deadline);
    Expect(Context, TRUE);
    CHECK(AicNetCxStepSdioTx(&tx, Run, 1, &workerDeadline, Clock, GetTxMdl, Context, &io) == STATUS_SUCCESS);
    CHECK(workerDeadline == 0 && AicNetCxTxComplete(&tx));
    CHECK(io.BytesTransferred == 512);
    CHECK(AicNetCxRunSdioTx(&tx, Run, Deadline, Clock, GetTxMdl, Context, &io) == STATUS_NO_MORE_ENTRIES);
    CHECK(packets.BeginIndex == 0 && fragments.BeginIndex == 0);
    CHECK(AicNetCxAdvanceTx(&tx, &packets, &fragments, &va, &reclaimed, &completion) == STATUS_SUCCESS && reclaimed);
    CHECK(completion == STATUS_SUCCESS && packets.BeginIndex == 1 && fragments.BeginIndex == 1);
    CHECK(!AicNetCxTxReady(&tx) && !AicNetCxTxComplete(&tx));
    return 0;
}

extern "C" int TestNetCxSdioRx(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline,
                              AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                              void *Context, void (*Expect)(void *, UCHAR, BOOLEAN))
{
    NET_RING packets = {}, fragments = {};
    packets.NumberOfElements = fragments.NumberOfElements = 2;
    packets.ElementIndexMask = fragments.ElementIndexMask = 1;
    packets.ElementStride = sizeof(NET_PACKET);
    fragments.ElementStride = sizeof(NET_FRAGMENT);
    auto packet = NetRingGetPacketAtIndex(&packets, 0);
    auto fragment = NetRingGetFragmentAtIndex(&fragments, 0);
    UCHAR output[16] = {};
    NET_FRAGMENT_VIRTUAL_ADDRESS fragmentVa = {output};
    NET_EXTENSION va = {};
    va.Enabled = TRUE;
    va.Reserved[0] = &fragmentVa;
    AIC_NETCX_RX_HANDOFF rx = {};
    AIC_NETCX_RX_POLL_RESULT poll;
    AIC_D80_IO_RESULT io;
    uint16_t reason = 0xA55A;
    const auto step = [&] {
        return AicNetCxPollSdioRx(&rx, Run, Deadline, Clock, GetRxMdl, Context, &io, &reason, &poll);
    };
    const auto advance = [&] { return AicNetCxAdvanceSdioRx(&rx, &packets, &fragments, &va); };
    const auto makeSpace = [&] {
        packets.BeginIndex = fragments.BeginIndex = 0;
        packets.EndIndex = fragments.EndIndex = 1;
    };

    for (UCHAR marker = 1; marker <= 8; ++marker) {
        Expect(Context, marker, FALSE);
        CHECK(step() == STATUS_PENDING && reason == 0xA55A);
        CHECK(poll.Staged == (marker <= 7 ? 1U : 0U) && poll.Dropped == (marker <= 7 ? 0U : 1U));
    }
    CHECK(advance() == 0);
    makeSpace();
    fragment->Capacity = 15;
    CHECK(advance() == 0 && packets.BeginIndex == 0 && fragments.BeginIndex == 0);
    fragment->Capacity = sizeof(output);
    for (UCHAR marker = 1; marker <= 8; ++marker) {
        const UCHAR expected = marker == 8 ? 9 : marker;
        makeSpace();
        CHECK(advance() == 1 && packets.BeginIndex == 1 && fragments.BeginIndex == 1);
        CHECK(fragment->ValidLength == sizeof(output) && packet->FragmentCount == 1 && !packet->Ignore);
        CHECK(memcmp(output, Run->Lmac.Mac, 6) == 0 && output[12] == 8 && output[13] == 6 && output[14] == expected);
        if (marker == 1) {
            Expect(Context, 9, FALSE);
            CHECK(step() == STATUS_PENDING && poll.Staged == 1 && poll.Dropped == 0);
        }
    }
    makeSpace();
    CHECK(advance() == 0);
    Expect(Context, 10, FALSE);
    CHECK(step() == STATUS_PENDING && poll.Staged == 1 && poll.Dropped == 0);
    Expect(Context, 11, TRUE);
    CHECK(step() == STATUS_SUCCESS && reason == 0x1234 && poll.Staged == 0 && poll.Dropped == 0);
    CHECK(advance() == 0 && packets.BeginIndex == 0 && fragments.BeginIndex == 0);
    puts("NetAdapterCx RX handoff mock passed: frame ownership, queue pressure and disconnect suppression.");
    return 0;
}

struct DATA_ROUND_TEST {
    AIC_NETCX_TX_HANDOFF Tx;
    ULONG Order;
    bool InjectDisconnect;
    bool TxFailure;
    bool StopInRx, Stopped;
    ULONG MdlCalls;
};

static NTSTATUS TestRoundRx(void *Context, AIC_D80_RUNTIME_D0 *Run, ULONGLONG,
                            AIC_D80_IO_RESULT *, uint16_t *Reason, AIC_NETCX_RX_POLL_RESULT *)
{
    const auto test = static_cast<DATA_ROUND_TEST *>(Context);
    test->Order = test->Order * 10 + 1;
    if (test->StopInRx) test->Stopped = true;
    if (!test->InjectDisconnect) return STATUS_PENDING;
    Run->ConnectPhase = AicD80ConnectDisconnected;
    *Reason = 0x1234;
    return STATUS_SUCCESS;
}

static ULONGLONG RoundClock(void *) { return 1; }

static PMDL RoundMdl(void *Context, ULONG)
{
    ++static_cast<DATA_ROUND_TEST *>(Context)->MdlCalls;
    return nullptr;
}

static NTSTATUS TestRoundTx(void *Context, AIC_D80_RUNTIME_D0 *Run, ULONGLONG Timeout,
                            AIC_D80_IO_RESULT *Io)
{
    const auto test = static_cast<DATA_ROUND_TEST *>(Context);
    test->Order = test->Order * 10 + 2;
    if (test->TxFailure) {
        Run->ConnectPhase = AicD80ConnectFailed;
        return STATUS_IO_DEVICE_ERROR;
    }
    ULONGLONG deadline = 0;
    return AicNetCxStepSdioTx(&test->Tx, Run, Timeout, &deadline, RoundClock, RoundMdl, Context, Io);
}

static void CloseRoundRx(void *Context)
{
    const auto test = static_cast<DATA_ROUND_TEST *>(Context);
    test->Order = test->Order * 10 + 3;
}

static bool RoundStopRequested(void *Context)
{
    return static_cast<const DATA_ROUND_TEST *>(Context)->Stopped;
}

extern "C" int TestNetCxDataRound(AIC_D80_RUNTIME_D0 *Run)
{
    AIC_D80_RUNTIME_D0 link = *Run;
    CHECK(link.ConnectPhase == AicD80ConnectComplete);
    DATA_ROUND_TEST test = {};
    AIC_NETCX_DATA_RESULT result;
    const auto tick = [&] { AicNetCxStepDataPath(&link, 50, 10, TestRoundRx, TestRoundTx,
                                                CloseRoundRx, RoundStopRequested, &test, &result); };
    tick();
    CHECK(test.Order == 12 && result.RxStatus == STATUS_PENDING && result.TxStatus == STATUS_NO_MORE_ENTRIES);

    NET_RING packets = {}, fragments = {};
    packets.NumberOfElements = fragments.NumberOfElements = 2;
    packets.ElementIndexMask = fragments.ElementIndexMask = 1;
    packets.ElementStride = sizeof(NET_PACKET);
    fragments.ElementStride = sizeof(NET_FRAGMENT);
    packets.EndIndex = fragments.EndIndex = 1;
    NetRingGetPacketAtIndex(&packets, 0)->FragmentCount = 1;
    auto fragment = NetRingGetFragmentAtIndex(&fragments, 0);
    UCHAR frame[16] = {};
    fragment->Capacity = fragment->ValidLength = sizeof(frame);
    NET_FRAGMENT_VIRTUAL_ADDRESS fragmentVa = {frame};
    NET_EXTENSION va = {};
    va.Enabled = TRUE;
    va.Reserved[0] = &fragmentVa;
    NTSTATUS status;
    bool retired;
    CHECK(AicNetCxAdvanceTx(&test.Tx, &packets, &fragments, &va, &retired, &status) == STATUS_SUCCESS && !retired);

    test.Order = 0;
    test.InjectDisconnect = true;
    tick();
    CHECK(test.Order == 132 && result.HasDisconnectReason && result.DisconnectReason == 0x1234);
    CHECK(result.Phase == AicD80ConnectDisconnected && result.TxStatus == STATUS_INVALID_DEVICE_STATE && !test.MdlCalls);
    CHECK(AicNetCxAdvanceTx(&test.Tx, &packets, &fragments, &va, &retired, &status) == STATUS_SUCCESS && retired);
    CHECK(status == STATUS_INVALID_DEVICE_STATE && packets.BeginIndex == 1 && fragments.BeginIndex == 1);
    test.Order = 0;
    tick();
    CHECK(test.Order == 32 && !result.HasDisconnectReason && result.TxStatus == STATUS_NO_MORE_ENTRIES);

    link = *Run;
    test.Order = 0;
    test.InjectDisconnect = false;
    test.TxFailure = true;
    tick();
    CHECK(test.Order == 123 && !result.HasDisconnectReason);
    CHECK(result.Phase == AicD80ConnectFailed && result.TxStatus == STATUS_IO_DEVICE_ERROR);
    link = *Run;
    test.Order = 0;
    test.TxFailure = false;
    test.StopInRx = true;
    tick();
    CHECK(test.Order == 13 && result.RxStatus == STATUS_PENDING && result.TxStatus == STATUS_CANCELLED);
    CHECK(result.Phase == AicD80ConnectComplete && !result.HasDisconnectReason && !test.MdlCalls);
    test.Order = 0;
    tick();
    CHECK(test.Order == 3 && result.RxStatus == STATUS_CANCELLED && result.TxStatus == STATUS_CANCELLED);
    puts("NetAdapterCx data round mock passed: RX-first dispatch, disconnect, TX failure, and stop before/after RX.");
    return 0;
}
