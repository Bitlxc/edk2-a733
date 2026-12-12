#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../a733_smhc.c"

static ULONG FakeRegisters[0x1000 / sizeof(ULONG)];
static ULONG FakeRint;
static ULONG FakeImask;
static ULONG FakeFifo[256];
static ULONG FakeFifoCount;
static ULONG FakeFifoIndex;
static ULONG FakeFifoReadyAt[2];
static ULONG FakeFifoAccesses;
static ULONG FakeWriteFullAfter = (ULONG)-1;
static ULONG FakeResponseReads;
static ULONG FakeCommandWrites;
static ULONG FakeMmioWrites;
static BOOLEAN FakeHoldReset;
static ULONG FakeRejectedWrite = (ULONG)-1;
static ULONG FakeRejectAfterClockUpdate = (ULONG)-1;
static ULONG FakeDataErrorAfterRead;
static ULONG FakeDataEndAfterWrite;
static BOOLEAN FakeEndAfterFinalPoll;
static PA733_SMHC_EXTENSION FakeWriteIsrExtension;
static ULONG FakeWriteEvents, FakeWriteErrors;
static PSDPORT_REQUEST FakeInlineRequest;
static ULONG FakeInlineAt, FakeInlineIrq, FakeInlineSecondIrq;
static ULONG FakeInlineCompletions, FakeInlineBlocks;
static PA733_SMHC_EXTENSION FakeReenterSlot, FakeResetSlot;
static BOOLEAN FakeHoldClock;
static ULONG FakeClockError;
static ULONG FakeBusyReads;
static ULONG FakeBusyFlag;
static ULONG FakeWaitedUs;
static BOOLEAN LastNotifySdio;
static ULONG CompletedCount;
static NTSTATUS LastCompletedStatus;

static int PumpInterrupt(PA733_SMHC_EXTENSION extension, ULONG *events, ULONG *errors);

ULONG A733TestReadRegister(volatile ULONG *address)
{
    ULONG offset = (ULONG)((volatile ULONG *)address - FakeRegisters) * sizeof(ULONG);
    if (offset == A733_SMHC_MISTA) return FakeRint & FakeImask;
    if (offset == A733_SMHC_RINT) {
        ULONG snapshot = FakeRint;
        if (FakeEndAfterFinalPoll && FakeFifoCount == 127) {
            /* The last FIFO-ready poll read a clean snapshot, then hardware
             * raised DATA_OVER before software armed the final store. */
            FakeEndAfterFinalPoll = FALSE;
            FakeRint |= A733_SMHC_RINT_DATA_OVER;
        }
        return snapshot;
    }
    if (offset == A733_SMHC_IMASK) return FakeImask;
    if (offset == A733_SMHC_STATUS) {
        ULONG status = (FakeFifoIndex == FakeFifoCount) ? A733_SMHC_STATUS_FIFO_EMPTY : 0;
        if (FakeFifoCount >= FakeWriteFullAfter) status |= A733_SMHC_STATUS_FIFO_FULL;
        if (FakeFifoIndex < RTL_NUMBER_OF(FakeFifoReadyAt) &&
            FakeWaitedUs < FakeFifoReadyAt[FakeFifoIndex]) status |= A733_SMHC_STATUS_FIFO_EMPTY;
        if (FakeBusyReads != 0) {
            --FakeBusyReads;
            status |= FakeBusyFlag;
        }
        return status;
    }
    if (offset == A733_SMHC_FIFO) {
        ++FakeFifoAccesses;
        if (FakeFifoIndex < FakeFifoCount) {
            ULONG value = FakeFifo[FakeFifoIndex++];
            if (FakeDataErrorAfterRead == FakeFifoIndex) FakeRint |= A733_SMHC_RINT_DATA_CRC_ERROR;
            return value;
        }
        return 0;
    }
    if (offset == A733_SMHC_RESP0) ++FakeResponseReads;
    return FakeRegisters[offset / sizeof(ULONG)];
}

VOID A733TestWriteRegister(volatile ULONG *address, ULONG value)
{
    ULONG offset = (ULONG)((volatile ULONG *)address - FakeRegisters) * sizeof(ULONG);
    ++FakeMmioWrites;
    if (offset == FakeRejectedWrite) return;
    if (offset == A733_SMHC_RINT) {
        FakeRint &= ~value; /* hardware RINT is write-one-to-clear */
    } else if (offset == A733_SMHC_IMASK) {
        FakeImask = value;
    } else if (offset == A733_SMHC_GCTRL) {
        if (FakeResetSlot != NULL) {
            PA733_SMHC_EXTENSION slot = FakeResetSlot;
            SDPORT_REQUEST next = {0};
            FakeResetSlot = NULL;
            assert(slot->Resetting && !slot->RequestLock);
            next.Type = SdRequestTypeCommandNoTransfer;
            next.Command.Index = 5;
            next.Command.ResponseType = SdResponseTypeR4;
            next.Command.TransferType = SdTransferTypeNone;
            assert(A733IssueRequest(slot, &next) == STATUS_DEVICE_BUSY);
            assert(A733ResetHost(slot) == STATUS_DEVICE_BUSY);
        }
        FakeRegisters[offset / sizeof(ULONG)] = FakeHoldReset
            ? value : (value & ~A733_SMHC_GCTRL_HW_RESET); /* reset bits self-clear */
    } else if (offset == A733_SMHC_CMDR) {
        ++FakeCommandWrites;
        FakeRegisters[offset / sizeof(ULONG)] = value;
        if (FakeReenterSlot != NULL) {
            ULONG events, errors, before = CompletedCount;
            assert(!FakeReenterSlot->RequestLock && FakeReenterSlot->ActiveRequest != NULL);
            FakeRint |= A733_SMHC_RINT_COMMAND_DONE | A733_SMHC_RINT_TX_REQUEST;
            assert(PumpInterrupt(FakeReenterSlot, &events, &errors));
            A733RequestDpc(FakeReenterSlot, FakeReenterSlot->ActiveRequest, events, errors);
            assert(CompletedCount == before);
        }
        if (value & A733_SMHC_CMD_UPDATE_CLOCK) {
            assert(value == (A733_SMHC_CMD_UPDATE_CLOCK | A733_SMHC_CMD_START | A733_SMHC_CMD_WAIT_PRE_OVER));
            assert(FakeRegisters[A733_SMHC_CLKCR / 4] & A733_SMHC_CLKCR_MASK_DAT0);
            assert(!(FakeImask & A733_SMHC_REQUEST_INTERRUPTS));
            if (!FakeHoldClock) FakeRegisters[offset / sizeof(ULONG)] &= ~A733_SMHC_CMD_START;
            FakeRint |= FakeClockError;
            if (FakeRejectAfterClockUpdate != (ULONG)-1) FakeRejectedWrite = FakeRejectAfterClockUpdate;
        }
    } else if (offset == A733_SMHC_FIFO) {
        ++FakeFifoAccesses;
        if (FakeFifoCount < RTL_NUMBER_OF(FakeFifo)) FakeFifo[FakeFifoCount++] = value;
        if (FakeInlineRequest != NULL && FakeFifoCount == FakeInlineAt) {
            ULONG events, errors, before = CompletedCount;
            assert(A733ResetHost(FakeWriteIsrExtension) == STATUS_DEVICE_BUSY);
            FakeRint |= FakeInlineIrq;
            assert(PumpInterrupt(FakeWriteIsrExtension, &events, &errors));
            A733RequestDpc(FakeWriteIsrExtension, FakeInlineRequest, events, errors);
            if (FakeInlineSecondIrq != 0) {
                FakeRint |= FakeInlineSecondIrq;
                assert(PumpInterrupt(FakeWriteIsrExtension, &events, &errors));
                A733RequestDpc(FakeWriteIsrExtension, FakeInlineRequest, events, errors);
            }
            FakeInlineCompletions = CompletedCount - before;
            FakeInlineBlocks = FakeInlineRequest->Command.BlockCount;
            FakeInlineRequest = NULL;
        }
        if (FakeDataEndAfterWrite != 0 && FakeFifoCount == FakeDataEndAfterWrite) {
            FakeRint |= A733_SMHC_RINT_DATA_OVER;
            /* Interrupt the FIFO store, but queue its DPC until IssueRequest returns. */
            if (FakeWriteIsrExtension != NULL)
                assert(PumpInterrupt(FakeWriteIsrExtension, &FakeWriteEvents, &FakeWriteErrors));
        }
    } else {
        FakeRegisters[offset / sizeof(ULONG)] = value;
    }
}

VOID SdPortWait(ULONG microseconds)
{
    FakeWaitedUs += microseconds;
}

NTSTATUS SdPortInitialize(PVOID driver, PVOID registry, PSDPORT_INITIALIZATION_DATA data)
{
    UNREFERENCED_PARAMETER(driver);
    UNREFERENCED_PARAMETER(registry);
    return (data != NULL && data->StructureSize == sizeof(*data)) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

VOID SdPortCompleteRequest(PSDPORT_REQUEST request, NTSTATUS status)
{
    ++CompletedCount;
    LastCompletedStatus = status;
    request->Status = status;
    if (FakeReenterSlot != NULL) {
        PA733_SMHC_EXTENSION slot = FakeReenterSlot;
        assert(status == STATUS_SUCCESS && !slot->RequestLock && !slot->RequestOwned);
        assert(!slot->ActiveRequest && !slot->DpcQueued && !slot->QueuedErrors && !slot->QueuedEvents);
        if (request->Type == SdRequestTypeCommandWithTransfer) {
            assert(slot->PioReady && request->Command.BlockCount == 1);
            request->Type = SdRequestTypeStartTransfer;
        } else {
            assert(request->Type == SdRequestTypeStartTransfer && !slot->PioReady);
            assert(request->Command.BlockCount == 0 && request->RequiredEvents == 0);
            FakeReenterSlot = NULL;
            /* Recycle the same storage before either outer callback returns. */
            memset(request, 0, sizeof(*request));
            request->Type = SdRequestTypeCommandNoTransfer;
            request->Command.Index = 5;
            request->Command.ResponseType = SdResponseTypeR4;
            request->Command.TransferType = SdTransferTypeNone;
        }
        assert(A733IssueRequest(slot, request) == STATUS_PENDING);
    }
}

static int PumpInterrupt(PA733_SMHC_EXTENSION extension, ULONG *events, ULONG *errors)
{
    BOOLEAN card = FALSE, sdio = FALSE, tuning = FALSE;
    if (FakeRint & A733_SMHC_RINT_COMMAND_DONE)
        FakeRegisters[A733_SMHC_CMDR / 4] &= ~A733_SMHC_CMD_START;
    if ((FakeRegisters[A733_SMHC_GCTRL / 4] & A733_SMHC_GCTRL_INTERRUPT_ENABLE) == 0 ||
        !A733Interrupt(extension, events, errors, &card, &sdio, &tuning)) return 0;
    LastNotifySdio = sdio;
    return 1;
}

typedef enum _READ_TEST_CASE {
    ReadEndBeforePio,
    ReadEndAfterPio,
    ReadEndWithEmptyFifo,
    ReadEndWithCrcError
} READ_TEST_CASE;

static int TestSingleBlockRead(PA733_SMHC_EXTENSION extension, READ_TEST_CASE testCase)
{
    SDPORT_REQUEST request = {0};
    ULONG events, errors;
    ULONG completed = CompletedCount;
    BOOLEAN earlyEnd = testCase != ReadEndAfterPio;
    UCHAR data[3] = {0};

    request.Type = SdRequestTypeCommandWithTransfer;
    request.Command.Index = 53;
    request.Command.ResponseType = SdResponseTypeR5;
    request.Command.TransferType = SdTransferTypeSingleBlock;
    request.Command.TransferMethod = SdTransferMethodPio;
    request.Command.TransferDirection = SdTransferDirectionRead;
    request.Command.BlockSize = sizeof(data);
    request.Command.BlockCount = 1;
    request.Command.Length = sizeof(data);
    request.Command.DataBuffer = data;
    request.Command.Argument = 0x10000003;
    if (A733IssueRequest(extension, &request) != STATUS_PENDING) return 1;

    FakeRegisters[A733_SMHC_RESP0 / 4] = 0x1000; /* R5 current-state bits are not errors. */
    FakeRint |= A733_SMHC_RINT_COMMAND_DONE;
    if (!PumpInterrupt(extension, &events, &errors) || events != SDPORT_EVENT_CARD_RESPONSE || errors != 0) return 2;
    A733RequestDpc(extension, &request, events, errors);
    if (CompletedCount != completed || request.RequiredEvents != SDPORT_EVENT_BUFFER_FULL) return 3;

    FakeFifo[0] = 0xFFCCBBAA;
    FakeFifoCount = testCase == ReadEndWithEmptyFifo ? 0 : 1;
    FakeFifoIndex = 0;
    FakeRint |= earlyEnd ? A733_SMHC_RINT_DATA_OVER : A733_SMHC_RINT_RX_REQUEST;
    if (testCase == ReadEndWithCrcError) {
        FakeRint |= A733_SMHC_RINT_DATA_CRC_ERROR;
        if (!PumpInterrupt(extension, &events, &errors) || events != SDPORT_EVENT_ERROR ||
            errors != SDPORT_ERROR_DATA_CRC_ERROR) return 12;
        A733RequestDpc(extension, &request, events, errors);
        if (CompletedCount != completed + 1 || LastCompletedStatus != STATUS_CRC_ERROR ||
            extension->ActiveRequest != NULL || extension->SingleReadPhase != A733SingleReadInactive ||
            !extension->ControllerFaulted || (FakeImask & A733_SMHC_REQUEST_INTERRUPTS)) return 13;
        return 0;
    }
    if (!PumpInterrupt(extension, &events, &errors) || events != SDPORT_EVENT_BUFFER_FULL || errors != 0) return 4;
    A733RequestDpc(extension, &request, events, errors);
    if (CompletedCount != completed + 1 || LastCompletedStatus != STATUS_SUCCESS) return 5;

    request.Type = SdRequestTypeStartTransfer;
    if (testCase == ReadEndWithEmptyFifo) {
        if (A733IssueRequest(extension, &request) != STATUS_DEVICE_PROTOCOL_ERROR || CompletedCount != completed + 1 ||
            extension->ActiveRequest != NULL || extension->SingleReadPhase != A733SingleReadInactive ||
            !extension->ControllerFaulted || (FakeImask & A733_SMHC_REQUEST_INTERRUPTS)) return 6;
        return 0;
    }
    if (A733IssueRequest(extension, &request) != (earlyEnd ? STATUS_SUCCESS : STATUS_PENDING)) return 7;
    if (data[0] != 0xAA || data[1] != 0xBB || data[2] != 0xCC) return 8;
    if (!earlyEnd) {
        if (CompletedCount != completed + 1 || request.RequiredEvents != SDPORT_EVENT_CARD_RW_END) return 9;
        FakeRint |= A733_SMHC_RINT_DATA_OVER;
        if (!PumpInterrupt(extension, &events, &errors) || events != SDPORT_EVENT_CARD_RW_END || errors != 0) return 10;
        A733RequestDpc(extension, &request, events, errors);
    }
    A733RequestDpc(extension, &request, SDPORT_EVENT_CARD_RW_END, 0); /* Stale notification. */
    if (CompletedCount != completed + 2 || LastCompletedStatus != STATUS_SUCCESS ||
        extension->SingleReadPhase != A733SingleReadInactive || extension->ActiveRequest != NULL || FakeRint != 0) return 11;
    return 0;
}

static void ResetBringupMock(PA733_SMHC_EXTENSION extension)
{
    PHYSICAL_ADDRESS physical = { A733_SMHC1_PHYS_BASE };
    memset(FakeRegisters, 0, sizeof(FakeRegisters));
    FakeImask = FakeRint = FakeBusyReads = FakeClockError = FakeWaitedUs = 0;
    FakeHoldClock = FALSE;
    assert(A733Initialize(extension, physical, FakeRegisters, sizeof(FakeRegisters), FALSE) == STATUS_SUCCESS);
    assert(A733ResetHost(extension) == STATUS_SUCCESS);
}

typedef enum _BUFFERED_READ_CASE {
    BufferedResponseFirst,
    BufferedDataEndFirst,
    BufferedCombined,
    BufferedShortFifo,
    BufferedEndWithCrc,
    BufferedCrcAfterDrain,
    BufferedTimeoutWithoutDataEnd,
    BufferedRejectedR5
} BUFFERED_READ_CASE;

static void TestBufferedCmd53Read(BUFFERED_READ_CASE mode)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_REQUEST request = {0};
    const ULONG completed = CompletedCount;
    const ULONG fifoAccesses = FakeFifoAccesses;
    const ULONG end = A733_SMHC_RINT_DATA_OVER;
    const ULONG done = A733_SMHC_RINT_COMMAND_DONE;
    const ULONG watermark = A733_SMHC_RINT_RX_REQUEST;
    const USHORT length = mode == BufferedDataEndFirst ? 3 : 512;
    UCHAR data[513];
    ULONG events, errors, words, parkedWrites;

    ResetBringupMock(&extension);
    FakeRegisters[A733_SMHC_SMCV / 4] = 0x04050530UL;
    FakeImask = A733_SMHC_RINT_TX_REQUEST | watermark;
    FakeRint = A733_SMHC_RINT_SDIO_INTERRUPT | end; /* Stale end must not release this command. */
    FakeFifoCount = FakeFifoIndex = 0;
    memset(data, 0xA5, sizeof(data));

    request.Type = SdRequestTypeCommandWithTransfer;
    request.Command.Index = 53;
    request.Command.ResponseType = SdResponseTypeR5;
    request.Command.TransferType = SdTransferTypeSingleBlock;
    request.Command.TransferMethod = SdTransferMethodPio;
    request.Command.TransferDirection = SdTransferDirectionRead;
    request.Command.BlockSize = length;
    request.Command.BlockCount = 1;
    request.Command.Length = length;
    request.Command.DataBuffer = data;
    request.Command.Argument = length == 512 ? 0x19001E01UL : 0x10001E03UL;
    assert(A733IssueRequest(&extension, &request) == STATUS_PENDING);
    assert(FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT);
    assert((FakeImask & (end | watermark | A733_SMHC_RINT_TX_REQUEST)) == end);
    assert(extension.SingleReadPhase == A733BufferedReadWaitingForDataEnd &&
           request.RequiredEvents == (SDPORT_EVENT_CARD_RESPONSE | SDPORT_EVENT_BUFFER_FULL));

    FakeRint |= watermark;
    assert(!PumpInterrupt(&extension, &events, &errors));
    A733ToggleEvents(&extension, SDPORT_EVENT_CARD_RW_END, FALSE);
    assert(FakeImask & end); /* RW_END does not own DATA_OVER for this command. */
    A733ToggleEvents(&extension, SDPORT_EVENT_BUFFER_FULL, FALSE);
    assert(!(FakeImask & end));
    A733ToggleEvents(&extension, SDPORT_EVENT_BUFFER_FULL | SDPORT_EVENT_BUFFER_EMPTY, TRUE);
    assert((FakeImask & (end | watermark | A733_SMHC_RINT_TX_REQUEST)) == end);

    FakeRegisters[A733_SMHC_RESP0 / 4] = mode == BufferedRejectedR5 ? 0x1100 : 0x1000;
    if (mode == BufferedResponseFirst || mode == BufferedTimeoutWithoutDataEnd || mode == BufferedRejectedR5) {
        FakeRint |= done;
        assert(PumpInterrupt(&extension, &events, &errors) && events == SDPORT_EVENT_CARD_RESPONSE && errors == 0);
        A733RequestDpc(&extension, &request, events, errors);
        if (mode == BufferedRejectedR5) {
            assert(CompletedCount == completed + 1 && LastCompletedStatus == STATUS_DEVICE_PROTOCOL_ERROR);
            assert(extension.ControllerFaulted && extension.ActiveRequest == NULL && !extension.PioReady);
            assert(FakeFifoAccesses == fifoAccesses && FakeWaitedUs == 0);
            assert(FakeRint & A733_SMHC_RINT_SDIO_INTERRUPT);
            return;
        }
        A733RequestDpc(&extension, &request, SDPORT_EVENT_BUFFER_FULL, 0); /* Stale event, not an end. */
        assert(CompletedCount == completed && request.RequiredEvents == SDPORT_EVENT_BUFFER_FULL);
        parkedWrites = FakeMmioWrites;
        assert(A733ResetHost(&extension) == STATUS_DEVICE_BUSY && FakeMmioWrites == parkedWrites);
        if (mode == BufferedTimeoutWithoutDataEnd) {
            FakeRint |= A733_SMHC_RINT_DATA_TIMEOUT;
            assert(PumpInterrupt(&extension, &events, &errors) && events == SDPORT_EVENT_ERROR &&
                   errors == SDPORT_ERROR_DATA_TIMEOUT);
            A733RequestDpc(&extension, &request, events, errors);
            assert(CompletedCount == completed + 1 && LastCompletedStatus == STATUS_IO_TIMEOUT);
            assert(extension.ControllerFaulted && extension.ActiveRequest == NULL && !extension.PioReady);
            assert(FakeFifoAccesses == fifoAccesses && FakeWaitedUs == 0);
            return;
        }
    }

    words = ((ULONG)length + 3) / 4;
    FakeFifoCount = mode == BufferedShortFifo ? words - 1 : words;
    for (ULONG i = 0; i < FakeFifoCount; ++i) FakeFifo[i] = 0x44332211;
    A733ToggleEvents(&extension, SDPORT_EVENT_BUFFER_FULL, FALSE);
    FakeRint |= end;
    A733ClearEvents(&extension, SDPORT_EVENT_BUFFER_FULL | SDPORT_EVENT_CARD_RW_END);
    assert(FakeRint & end); /* A masked, unreported hardware end must survive. */
    assert(!PumpInterrupt(&extension, &events, &errors));
    A733ToggleEvents(&extension, SDPORT_EVENT_BUFFER_FULL, TRUE);
    if (mode != BufferedResponseFirst && mode != BufferedDataEndFirst) FakeRint |= done;
    if (mode == BufferedEndWithCrc) {
        const ULONG crc = A733_SMHC_RINT_DATA_CRC_ERROR;
        A733ToggleEvents(&extension, SDPORT_EVENT_ERROR, FALSE);
        FakeRint |= crc;
        A733ClearEvents(&extension, SDPORT_EVENT_CARD_RW_END | SDPORT_EVENT_ERROR);
        assert((FakeRint & (end | crc)) == (end | crc));
        assert(!(FakeImask & crc)); /* Keep it masked when DATA_OVER is delivered. */
    }
    assert(PumpInterrupt(&extension, &events, &errors));
    assert(FakeFifoAccesses == fifoAccesses && FakeWaitedUs == 0 && !LastNotifySdio);
    if (mode == BufferedEndWithCrc) {
        assert(events == (SDPORT_EVENT_CARD_RESPONSE | SDPORT_EVENT_ERROR) && errors == SDPORT_ERROR_DATA_CRC_ERROR);
        A733RequestDpc(&extension, &request, events, errors);
        assert(CompletedCount == completed + 1 && LastCompletedStatus == STATUS_CRC_ERROR);
        assert(extension.ControllerFaulted && extension.ActiveRequest == NULL && !extension.PioReady &&
               !(FakeRint & (end | A733_SMHC_RINT_DATA_CRC_ERROR)) && (FakeRint & A733_SMHC_RINT_SDIO_INTERRUPT));
        return;
    }
    assert(errors == 0 && (FakeRint & end) == 0);
    assert(events == (SDPORT_EVENT_BUFFER_FULL |
           ((mode == BufferedResponseFirst || mode == BufferedDataEndFirst) ? 0 : SDPORT_EVENT_CARD_RESPONSE)));
    A733RequestDpc(&extension, &request, events, errors);
    if (mode == BufferedDataEndFirst) {
        assert(CompletedCount == completed && request.RequiredEvents == SDPORT_EVENT_CARD_RESPONSE);
        FakeRint |= done;
        assert(PumpInterrupt(&extension, &events, &errors) && events == SDPORT_EVENT_CARD_RESPONSE && errors == 0);
        A733RequestDpc(&extension, &request, events, errors);
    }
    assert(CompletedCount == completed + 1 && LastCompletedStatus == STATUS_SUCCESS && extension.PioReady);
    assert(extension.SingleReadPhase == A733BufferedReadReady && FakeFifoAccesses == fifoAccesses);

    A733ToggleEvents(&extension, SDPORT_EVENT_CARD_INTERRUPT, TRUE);
    assert(PumpInterrupt(&extension, &events, &errors) && LastNotifySdio && events == 0 && errors == 0);
    FakeDataErrorAfterRead = mode == BufferedCrcAfterDrain ? words : 0;
    request.Type = SdRequestTypeStartTransfer;
    if (mode == BufferedShortFifo || mode == BufferedCrcAfterDrain) {
        assert(A733IssueRequest(&extension, &request) ==
               (mode == BufferedShortFifo ? STATUS_DEVICE_PROTOCOL_ERROR : STATUS_CRC_ERROR));
        assert(CompletedCount == completed + 1 && extension.ControllerFaulted &&
               FakeImask == A733_SMHC_RINT_SDIO_INTERRUPT);
    } else {
        assert(A733IssueRequest(&extension, &request) == STATUS_SUCCESS);
        assert(CompletedCount == completed + 2 && LastCompletedStatus == STATUS_SUCCESS && request.Command.BlockCount == 0);
        assert(!extension.ControllerFaulted);
    }
    FakeDataErrorAfterRead = 0;
    assert(FakeFifoAccesses == fifoAccesses + FakeFifoCount && FakeWaitedUs == 0);
    assert(data[0] == 0x11 && data[length - 1] == (mode == BufferedShortFifo ? 0xA5 : length == 3 ? 0x33 : 0x44));
    assert(data[length] == 0xA5 && extension.ActiveRequest == NULL && !extension.PioReady &&
           extension.SingleReadPhase == A733SingleReadInactive && request.RequiredEvents == 0);
}

static void TestBufferedCmd53Write(ULONG FullAfter)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_REQUEST request = {0};
    const ULONG completed = CompletedCount;
    const ULONG fifoAccesses = FakeFifoAccesses;
    UCHAR data[512];
    ULONG events, errors;

    ResetBringupMock(&extension);
    FakeRegisters[A733_SMHC_SMCV / 4] = 0x04050530UL;
    FakeFifoCount = FakeFifoIndex = 0;
    FakeWriteFullAfter = FullAfter;
    memset(data, 0xA5, sizeof(data));
    data[511] = 0x11;

    request.Type = SdRequestTypeCommandWithTransfer;
    request.Command.Index = 53;
    request.Command.ResponseType = SdResponseTypeR5;
    request.Command.TransferType = SdTransferTypeSingleBlock;
    request.Command.TransferMethod = SdTransferMethodPio;
    request.Command.TransferDirection = SdTransferDirectionWrite;
    request.Command.BlockSize = sizeof(data);
    request.Command.BlockCount = 1;
    request.Command.Length = sizeof(data);
    request.Command.DataBuffer = data;
    request.Command.Argument = 0x99002001UL;
    assert(A733IssueRequest(&extension, &request) == STATUS_PENDING && extension.BufferedCmd53);
    FakeRegisters[A733_SMHC_RESP0 / 4] = 0x1000;
    FakeRint = A733_SMHC_RINT_COMMAND_DONE;
    assert(PumpInterrupt(&extension, &events, &errors) && events == SDPORT_EVENT_CARD_RESPONSE && errors == 0);
    A733RequestDpc(&extension, &request, events, errors);
    assert(CompletedCount == completed && request.RequiredEvents == SDPORT_EVENT_BUFFER_EMPTY);
    FakeRint = A733_SMHC_RINT_TX_REQUEST;
    assert(PumpInterrupt(&extension, &events, &errors) && events == SDPORT_EVENT_BUFFER_EMPTY && errors == 0);
    A733RequestDpc(&extension, &request, events, errors);
    assert(CompletedCount == completed + 1 && extension.PioReady && FakeFifoAccesses == fifoAccesses);

    request.Type = SdRequestTypeStartTransfer;
    if (FullAfter < sizeof(data) / sizeof(ULONG)) {
        assert(A733IssueRequest(&extension, &request) == STATUS_DEVICE_PROTOCOL_ERROR);
        assert(FakeFifoCount == FullAfter && CompletedCount == completed + 1 && extension.ControllerFaulted &&
               request.Command.BlockCount == 1 && request.RequiredEvents == 0);
        assert(A733IssueRequest(&extension, &request) == STATUS_IO_DEVICE_ERROR && FakeFifoCount == FullAfter);
    } else {
        assert(A733IssueRequest(&extension, &request) == STATUS_PENDING);
        assert(FakeFifoCount == 128 && FakeFifo[0] == 0xA5A5A5A5 && FakeFifo[127] == 0x11A5A5A5);
        assert(CompletedCount == completed + 1 && request.RequiredEvents == SDPORT_EVENT_CARD_RW_END);
        FakeRint = A733_SMHC_RINT_DATA_OVER;
        assert(PumpInterrupt(&extension, &events, &errors) && events == SDPORT_EVENT_CARD_RW_END && errors == 0);
        A733RequestDpc(&extension, &request, events, errors);
        assert(CompletedCount == completed + 2 && LastCompletedStatus == STATUS_SUCCESS && !extension.ControllerFaulted);
    }
    assert(FakeWaitedUs == 0 && FakeFifoAccesses == fifoAccesses + FakeFifoCount && extension.ActiveRequest == NULL);
    FakeWriteFullAfter = (ULONG)-1;
}

typedef enum _WRITE_END_CASE {
    EndWithTxReady, EndWithoutTxReady, EndBetweenCallbacks, EndMaskedBeforePio,
    EndAfterFinalPoll, EndMaskedAfterFinalPoll,
    EndMidBlock, EndBeforeLastWord, EndBetweenBlocks, EndAtLastWord,
    EndIsrAtLastWord, EndThenLateCrc, EndWithMaskedCrc, EndWithLastBlock
} WRITE_END_CASE;

static int TestCmd53WriteEnd(WRITE_END_CASE mode)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_REQUEST req = {0};
    const ULONG completed = CompletedCount, commands = FakeCommandWrites, accesses = FakeFifoAccesses;
    const ULONG end = A733_SMHC_RINT_DATA_OVER, tx = A733_SMHC_RINT_TX_REQUEST;
    const ULONG dat1 = A733_SMHC_RINT_SDIO_INTERRUPT;
    const USHORT blocks = (mode == EndBetweenBlocks || mode == EndWithLastBlock) ? 3 : 1;
    const BOOLEAN endAfterPoll = mode == EndAfterFinalPoll || mode == EndMaskedAfterFinalPoll;
    UCHAR data[1536];
    ULONG events, errors, i;
    NTSTATUS status;

    ResetBringupMock(&extension);
    FakeRegisters[A733_SMHC_SMCV / 4] = 0x04050530UL;
    FakeFifoCount = FakeFifoIndex = FakeDataEndAfterWrite = 0;
    for (i = 0; i < sizeof(data); ++i) data[i] = (UCHAR)(1 + i / 512);
    req.Type = SdRequestTypeCommandWithTransfer;
    req.Command.Index = 53;
    req.Command.ResponseType = SdResponseTypeR5;
    req.Command.TransferType = blocks == 1 ? SdTransferTypeSingleBlock : SdTransferTypeMultiBlockNoStop;
    req.Command.TransferMethod = SdTransferMethodPio;
    req.Command.TransferDirection = SdTransferDirectionWrite;
    req.Command.BlockSize = 512;
    req.Command.BlockCount = blocks;
    req.Command.Length = 512UL * blocks;
    req.Command.DataBuffer = data;
    req.Command.Argument = 0x99002000UL | blocks;
    assert(A733IssueRequest(&extension, &req) == STATUS_PENDING);
    assert(FakeRegisters[A733_SMHC_BYTECNT / 4] == req.Command.Length);
    assert(FakeRegisters[A733_SMHC_CARG / 4] == req.Command.Argument);
    FakeRegisters[A733_SMHC_RESP0 / 4] = 0x1000;
    FakeRint = dat1 | A733_SMHC_RINT_COMMAND_DONE;
    if (mode != EndWithoutTxReady) FakeRint |= tx;
    if (mode == EndWithTxReady || mode == EndWithoutTxReady) FakeRint |= end;
    assert(PumpInterrupt(&extension, &events, &errors));
    A733RequestDpc(&extension, &req, events, errors);
    if (mode == EndWithTxReady || mode == EndWithoutTxReady) {
        if (!extension.ControllerFaulted || extension.PioReady || CompletedCount != completed + 1) {
            fprintf(stderr, "premature end case %d: PIO granted=%d, outstanding=%d\n",
                    (int)mode, extension.PioReady, extension.ActiveRequest != NULL);
            return 1;
        }
        assert(LastCompletedStatus == STATUS_IO_DEVICE_ERROR && FakeFifoAccesses == accesses);
        assert((events & SDPORT_EVENT_ERROR) && !(events & SDPORT_EVENT_CARD_RW_END));
    } else {
        assert(CompletedCount == completed + 1 && LastCompletedStatus == STATUS_SUCCESS && extension.PioReady);
        req.Type = SdRequestTypeStartTransfer;
        if (mode == EndBetweenCallbacks || mode == EndMaskedBeforePio) {
            FakeRint |= end;
            if (mode == EndBetweenCallbacks) {
                assert(PumpInterrupt(&extension, &events, &errors));
                A733RequestDpc(&extension, &req, events, errors);
                assert(CompletedCount == completed + 1 && FakeRint == dat1);
            } else {
                A733ToggleEvents(&extension, SDPORT_EVENT_CARD_RW_END, FALSE);
                A733ClearEvents(&extension, SDPORT_EVENT_CARD_RW_END);
            }
        }
        if (mode == EndMaskedAfterFinalPoll) A733ToggleEvents(&extension, SDPORT_EVENT_CARD_RW_END, FALSE);
        FakeEndAfterFinalPoll = endAfterPoll;
        if (mode == EndMidBlock) FakeDataEndAfterWrite = 64;
        if (mode == EndAtLastWord) FakeDataEndAfterWrite = 128;
        if (mode == EndBeforeLastWord || mode == EndIsrAtLastWord || mode == EndThenLateCrc) {
            FakeDataEndAfterWrite = mode == EndBeforeLastWord ? 127 : 128;
            FakeWriteEvents = FakeWriteErrors = 0;
            FakeWriteIsrExtension = &extension;
        }
        status = A733IssueRequest(&extension, &req);
        FakeWriteIsrExtension = NULL;
        FakeDataEndAfterWrite = 0;
        assert(!FakeEndAfterFinalPoll);
        if (mode == EndBetweenCallbacks || mode == EndMaskedBeforePio || mode == EndMidBlock ||
            mode == EndBeforeLastWord || endAfterPoll) {
            ULONG expectedWords = (mode == EndBeforeLastWord || endAfterPoll) ? 127UL : mode == EndMidBlock ? 64UL : 0UL;
            if (status != STATUS_IO_DEVICE_ERROR || FakeFifoCount != expectedWords) {
                fprintf(stderr, "premature end case %d: status=%08lX words=%lu\n", (int)mode, (ULONG)status, FakeFifoCount);
                return 1;
            }
            if (mode == EndBeforeLastWord) {
                assert(FakeWriteEvents == SDPORT_EVENT_ERROR && FakeWriteErrors == SDPORT_ERROR_UNKNOWN);
                A733RequestDpc(&extension, &req, FakeWriteEvents, FakeWriteErrors);
            }
            assert(extension.ControllerFaulted && CompletedCount == completed + 1 && req.Command.BlockCount == 1);
        } else {
            assert(status == STATUS_PENDING);
            for (i = 1; i <= blocks; ++i) {
                assert(FakeFifoCount == 128 && FakeFifo[0] == 0x01010101UL * i && FakeFifo[127] == FakeFifo[0]);
                assert(req.Command.BlockCount == blocks - i && CompletedCount == completed + i);
                if (i == blocks) break;
                assert(req.RequiredEvents == SDPORT_EVENT_BUFFER_EMPTY);
                FakeRint |= tx;
                if (mode == EndBetweenBlocks) FakeRint |= end;
                assert(PumpInterrupt(&extension, &events, &errors));
                A733RequestDpc(&extension, &req, events, errors);
                if (mode == EndBetweenBlocks) {
                    if (!extension.ControllerFaulted || extension.PioReady) {
                        fprintf(stderr, "premature end between blocks: status=%08lX\n", (ULONG)LastCompletedStatus);
                        return 1;
                    }
                    assert(LastCompletedStatus == STATUS_IO_DEVICE_ERROR && CompletedCount == completed + 2);
                    break;
                }
                assert(LastCompletedStatus == STATUS_MORE_PROCESSING_REQUIRED && extension.PioReady);
                FakeFifoCount = 0; /* Model the card draining a block before the next TX watermark. */
                assert(A733IssueRequest(&extension, &req) == STATUS_PENDING);
            }
            if (mode != EndBetweenBlocks) {
                const BOOLEAN crc = mode == EndWithMaskedCrc || mode == EndThenLateCrc;
                assert(req.RequiredEvents == SDPORT_EVENT_CARD_RW_END);
                if (mode == EndIsrAtLastWord || mode == EndThenLateCrc) {
                    assert(FakeWriteEvents == SDPORT_EVENT_CARD_RW_END && FakeWriteErrors == 0);
                    assert(extension.WritePhase == A733WriteEnded && FakeRint == dat1);
                    FakeRint |= end;
                    assert(PumpInterrupt(&extension, &events, &errors) && events == 0 && errors == 0);
                    if (mode == EndThenLateCrc) {
                        FakeRint |= A733_SMHC_RINT_DATA_CRC_ERROR;
                        assert(PumpInterrupt(&extension, &events, &errors) && errors == SDPORT_ERROR_DATA_CRC_ERROR);
                    }
                    events = FakeWriteEvents;
                    errors = FakeWriteErrors;
                } else {
                    /* A stale DPC is not evidence that this request has ended. */
                    A733RequestDpc(&extension, &req, SDPORT_EVENT_CARD_RW_END, 0);
                    assert(CompletedCount == completed + blocks && req.RequiredEvents == SDPORT_EVENT_CARD_RW_END);
                    if (mode == EndAtLastWord) assert(FakeRint & end);
                    else FakeRint |= end;
                    if (mode == EndWithMaskedCrc) {
                        A733ToggleEvents(&extension, SDPORT_EVENT_ERROR, FALSE);
                        FakeRint |= A733_SMHC_RINT_DATA_CRC_ERROR;
                    }
                    A733ClearEvents(&extension, SDPORT_EVENT_CARD_RW_END | SDPORT_EVENT_ERROR);
                    assert(FakeRint & end);
                    assert(PumpInterrupt(&extension, &events, &errors));
                }
                A733RequestDpc(&extension, &req, events, errors);
                assert(LastCompletedStatus == (crc ? STATUS_CRC_ERROR : STATUS_SUCCESS));
                assert(extension.ControllerFaulted == crc);
                assert(CompletedCount == completed + blocks + 1 && FakeFifoAccesses == accesses + 128UL * blocks);
                A733RequestDpc(&extension, &req, events, errors);
                assert(CompletedCount == completed + blocks + 1);
            }
        }
    }
    assert(FakeCommandWrites == commands + 1 && FakeWaitedUs == 0 && (FakeRint & dat1));
    assert(extension.WritePhase == A733WriteInactive && extension.FirstNoDataFailureState == 0);
    assert(extension.ActiveRequest == NULL && !extension.PioReady && !req.RequiredEvents);
    if (extension.ControllerFaulted) {
        assert(!(FakeImask & A733_SMHC_REQUEST_INTERRUPTS));
        assert(A733IssueRequest(&extension, &req) == STATUS_IO_DEVICE_ERROR);
        assert(A733ResetHost(&extension) == STATUS_SUCCESS && !extension.ControllerFaulted);
    }
    return 0;
}

/* Deliver actual ISR output to the DPC before the FIFO store returns. A
 * completion here would let SDPORT recycle a request still used by PIO. */
static int TestInlineWriteDpc(void)
{
    static const struct {
        ULONG Word, Irq, SecondIrq;
        USHORT Blocks;
        NTSTATUS IssueStatus, CompletionStatus;
    } cases[] = {
        {128, A733_SMHC_RINT_DATA_OVER, 0, 1, STATUS_PENDING, STATUS_SUCCESS},
        {64, A733_SMHC_RINT_DATA_OVER, 0, 1, STATUS_IO_DEVICE_ERROR, STATUS_IO_DEVICE_ERROR},
        {32, A733_SMHC_RINT_TX_REQUEST, 0, 1, STATUS_PENDING, STATUS_SUCCESS},
        {128, A733_SMHC_RINT_DATA_OVER, A733_SMHC_RINT_DATA_CRC_ERROR, 1, STATUS_CRC_ERROR, STATUS_CRC_ERROR},
        {128, A733_SMHC_RINT_TX_REQUEST, 0, 3, STATUS_PENDING, STATUS_MORE_PROCESSING_REQUIRED}
    };
    ULONG i;
    int failures = 0;
    for (i = 0; i < RTL_NUMBER_OF(cases); ++i) {
        A733_SMHC_EXTENSION extension;
        SDPORT_REQUEST req = {0};
        UCHAR data[1536] = {0};
        ULONG events, errors, before = CompletedCount;
        NTSTATUS status;
        ResetBringupMock(&extension);
        FakeRegisters[A733_SMHC_SMCV / 4] = 0x04050530UL;
        FakeFifoCount = FakeFifoIndex = FakeDataEndAfterWrite = 0;
        req.Type = SdRequestTypeCommandWithTransfer;
        req.Command.Index = 53;
        req.Command.ResponseType = SdResponseTypeR5;
        req.Command.TransferType = cases[i].Blocks == 1 ? SdTransferTypeSingleBlock : SdTransferTypeMultiBlockNoStop;
        req.Command.TransferMethod = SdTransferMethodPio;
        req.Command.TransferDirection = SdTransferDirectionWrite;
        req.Command.BlockSize = 512;
        req.Command.BlockCount = cases[i].Blocks;
        req.Command.Length = 512UL * cases[i].Blocks;
        req.Command.DataBuffer = data;
        req.Command.Argument = 0x99002000UL | cases[i].Blocks;
        assert(A733IssueRequest(&extension, &req) == STATUS_PENDING);
        FakeRegisters[A733_SMHC_RESP0 / 4] = 0x1000;
        FakeRint = A733_SMHC_RINT_COMMAND_DONE | A733_SMHC_RINT_TX_REQUEST | A733_SMHC_RINT_SDIO_INTERRUPT;
        assert(PumpInterrupt(&extension, &events, &errors));
        A733RequestDpc(&extension, &req, events, errors);
        assert(CompletedCount == before + 1 && extension.PioReady);
        req.Type = SdRequestTypeStartTransfer;
        FakeWriteIsrExtension = &extension;
        FakeInlineAt = cases[i].Word;
        FakeInlineIrq = cases[i].Irq;
        FakeInlineSecondIrq = cases[i].SecondIrq;
        FakeInlineRequest = &req;
        status = A733IssueRequest(&extension, &req);
        FakeWriteIsrExtension = NULL;
        assert(FakeInlineRequest == NULL);
        if (FakeInlineCompletions != 0) {
            fprintf(stderr, "inline DPC case %lu: completed inside FIFO store, blocks=%lu\n", i, FakeInlineBlocks);
            ++failures;
            continue;
        }
        assert(status == cases[i].IssueStatus && FakeWaitedUs == 0);
        assert(FakeFifoCount == (cases[i].Word == 64 ? 64UL : 128UL));
        if (status == STATUS_PENDING) {
            if (cases[i].Irq == A733_SMHC_RINT_TX_REQUEST && cases[i].Blocks == 1) {
                assert(CompletedCount == before + 1 && req.RequiredEvents == SDPORT_EVENT_CARD_RW_END);
                assert(A733ResetHost(&extension) == STATUS_DEVICE_BUSY);
                FakeRint |= A733_SMHC_RINT_DATA_OVER;
                assert(PumpInterrupt(&extension, &events, &errors));
                A733RequestDpc(&extension, &req, events, errors);
            }
            assert(CompletedCount == before + 2 && LastCompletedStatus == cases[i].CompletionStatus);
            assert(!extension.ControllerFaulted && req.Command.BlockCount == cases[i].Blocks - 1);
            assert(extension.PioReady == (cases[i].Blocks > 1));
            if (extension.PioReady) assert(extension.PioBuffer == data + 512 && extension.PioBlockCount == 2);
        } else {
            assert(CompletedCount == before + 1 && extension.ControllerFaulted && !extension.PioReady);
            assert(req.Command.BlockCount == cases[i].Blocks);
        }
        assert(req.Status == cases[i].CompletionStatus && req.RequiredEvents == 0 && !extension.ActiveRequest);
        assert(FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT);
        before = CompletedCount;
        A733RequestDpc(&extension, &req, SDPORT_EVENT_CARD_RW_END, 0);
        assert(CompletedCount == before && A733ResetHost(&extension) == STATUS_SUCCESS);
        assert(!extension.PioReady && A733IssueRequest(&extension, &req) == STATUS_INVALID_DEVICE_STATE);
    }
    return failures;
}

static void TestInlineRequestReuse(void)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_REQUEST req = {0};
    UCHAR data[] = {0x12, 0x34, 0x56};
    ULONG events, errors, before = CompletedCount, commands = FakeCommandWrites;

    ResetBringupMock(&extension);
    FakeResetSlot = &extension;
    assert(A733ResetHost(&extension) == STATUS_SUCCESS);
    assert(!FakeResetSlot && !extension.Resetting && FakeCommandWrites == commands);
    FakeRegisters[A733_SMHC_SMCV / 4] = 0x04050530UL;
    FakeFifoCount = FakeFifoIndex = 0;
    req.Type = SdRequestTypeCommandWithTransfer;
    req.Command.Index = 53;
    req.Command.ResponseType = SdResponseTypeR5;
    req.Command.TransferType = SdTransferTypeSingleBlock;
    req.Command.TransferMethod = SdTransferMethodPio;
    req.Command.TransferDirection = SdTransferDirectionWrite;
    req.Command.BlockSize = sizeof(data);
    req.Command.BlockCount = 1;
    req.Command.Length = sizeof(data);
    req.Command.DataBuffer = data;
    req.Command.Argument = 0x90002003UL;
    FakeReenterSlot = FakeWriteIsrExtension = &extension;
    FakeInlineRequest = &req;
    FakeInlineAt = 1;
    FakeInlineIrq = A733_SMHC_RINT_DATA_OVER;
    FakeInlineSecondIrq = 0;
    FakeRint = A733_SMHC_RINT_SDIO_INTERRUPT;
    assert(A733IssueRequest(&extension, &req) == STATUS_PENDING);
    FakeWriteIsrExtension = NULL;
    assert(!FakeReenterSlot && !FakeInlineRequest && !FakeInlineCompletions);
    assert(FakeFifoCount == 1 && FakeFifo[0] == 0x00563412UL && FakeWaitedUs == 0);
    assert(CompletedCount == before + 2 && FakeCommandWrites == commands + 2);
    assert(extension.ActiveRequest == &req && !extension.PioReady && !extension.RequestOwned);
    assert(req.Command.Index == 5 && req.Status == STATUS_PENDING && req.RequiredEvents == SDPORT_EVENT_CARD_RESPONSE);
    A733RequestDpc(&extension, &req, SDPORT_EVENT_CARD_RW_END, 0);
    assert(CompletedCount == before + 2 && req.RequiredEvents == SDPORT_EVENT_CARD_RESPONSE);
    FakeRint |= A733_SMHC_RINT_COMMAND_DONE;
    assert(PumpInterrupt(&extension, &events, &errors));
    A733RequestDpc(&extension, &req, events, errors);
    assert(CompletedCount == before + 3 && req.Status == STATUS_SUCCESS && !extension.ActiveRequest);
    assert(!extension.ControllerFaulted && FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT);
}

typedef enum _PIO_FAILURE_CASE {
    PioFifoResetTimeout,
    PioRawCrcDuringRead,
    PioCrcBetweenCallbacks,
    PioMaskedCrcBetweenCallbacks,
    PioRawCrcAfterFinalWord
} PIO_FAILURE_CASE;

static void TestFailedPio(PIO_FAILURE_CASE Mode)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_REQUEST request = {0};
    SDPORT_REQUEST next = {0};
    ULONG events, errors, writes;
    UCHAR data[8] = {0};

    ResetBringupMock(&extension);
    request.Type = SdRequestTypeCommandWithTransfer;
    request.Command.Index = 53;
    request.Command.ResponseType = SdResponseTypeR5;
    request.Command.TransferType = SdTransferTypeSingleBlock;
    request.Command.TransferMethod = SdTransferMethodPio;
    request.Command.TransferDirection = SdTransferDirectionRead;
    request.Command.BlockSize = sizeof(data);
    request.Command.BlockCount = 1;
    request.Command.Length = sizeof(data);
    request.Command.DataBuffer = data;
    request.Command.Argument = 0x10000008;
    A733ToggleEvents(&extension, SDPORT_EVENT_CARD_INTERRUPT, TRUE);
    if (Mode == PioFifoResetTimeout) {
        FakeHoldReset = TRUE;
        writes = FakeCommandWrites;
        assert(A733IssueRequest(&extension, &request) == STATUS_IO_TIMEOUT);
        assert(FakeCommandWrites == writes);
        FakeHoldReset = FALSE;
    } else {
        assert(A733IssueRequest(&extension, &request) == STATUS_PENDING);
        FakeRegisters[A733_SMHC_RESP0 / 4] = 0x1000;
        FakeRint = A733_SMHC_RINT_COMMAND_DONE | A733_SMHC_RINT_RX_REQUEST;
        assert(PumpInterrupt(&extension, &events, &errors));
        A733RequestDpc(&extension, &request, events, errors);
        assert(LastCompletedStatus == STATUS_SUCCESS);
        FakeFifo[0] = 0x44332211;
        FakeFifo[1] = 0x88776655;
        FakeFifoCount = 2;
        FakeFifoIndex = 0;
        FakeDataErrorAfterRead = Mode == PioRawCrcDuringRead ? 1 : Mode == PioRawCrcAfterFinalWord ? 2 : 0;
        if (Mode == PioCrcBetweenCallbacks) {
            ULONG completed = CompletedCount;
            FakeRint = A733_SMHC_RINT_DATA_CRC_ERROR;
            assert(PumpInterrupt(&extension, &events, &errors));
            assert(events == SDPORT_EVENT_ERROR && errors == SDPORT_ERROR_DATA_CRC_ERROR && FakeRint == 0);
            A733RequestDpc(&extension, &request, events, errors);
            assert(CompletedCount == completed); /* No active callback for the old command. */
        } else if (Mode == PioMaskedCrcBetweenCallbacks) {
            assert(extension.ActiveRequest == NULL && extension.PioReady);
            A733ToggleEvents(&extension, SDPORT_EVENT_ERROR, FALSE);
            FakeRint = A733_SMHC_RINT_DATA_CRC_ERROR;
            assert(!PumpInterrupt(&extension, &events, &errors));
            A733ClearEvents(&extension, SDPORT_EVENT_ERROR);
            assert(FakeRint == A733_SMHC_RINT_DATA_CRC_ERROR && extension.RequestErrors == 0);
        }
        FakeRint |= A733_SMHC_RINT_SDIO_INTERRUPT;
        request.Type = SdRequestTypeStartTransfer;
        assert(A733IssueRequest(&extension, &request) == STATUS_CRC_ERROR);
        if (Mode == PioCrcBetweenCallbacks || Mode == PioMaskedCrcBetweenCallbacks)
            assert(FakeFifoIndex == 0 && data[0] == 0 && FakeWaitedUs == 0);
        else if (Mode == PioRawCrcAfterFinalWord) assert(FakeFifoIndex == 2 && data[4] == 0x55);
        else assert(FakeFifoIndex == 1 && data[0] == 0x11 && data[4] == 0);
        assert(request.Status == STATUS_CRC_ERROR && request.RequiredEvents == 0);
        assert(FakeRint & A733_SMHC_RINT_SDIO_INTERRUPT);
        FakeDataErrorAfterRead = 0;
    }
    assert(extension.ControllerFaulted && extension.ActiveRequest == NULL && extension.FirstNoDataFailureState == 0);
    assert(FakeImask == A733_SMHC_RINT_SDIO_INTERRUPT);
    A733ToggleEvents(&extension, SDPORT_EVENT_CARD_RESPONSE | SDPORT_EVENT_BUFFER_FULL, TRUE);
    assert(FakeImask == A733_SMHC_RINT_SDIO_INTERRUPT);
    next.Type = SdRequestTypeCommandNoTransfer;
    next.Command.ResponseType = SdResponseTypeNone;
    next.Command.TransferType = SdTransferTypeNone;
    writes = FakeMmioWrites;
    assert(A733IssueRequest(&extension, &next) == STATUS_IO_DEVICE_ERROR && FakeMmioWrites == writes);
    assert(A733ResetHost(&extension) == STATUS_SUCCESS && !extension.ControllerFaulted && extension.RequestErrors == 0);
    assert(A733IssueRequest(&extension, &next) == STATUS_PENDING);
    FakeRint = A733_SMHC_RINT_COMMAND_DONE;
    assert(PumpInterrupt(&extension, &events, &errors));
    A733RequestDpc(&extension, &next, events, errors);
    assert(LastCompletedStatus == STATUS_SUCCESS && extension.ActiveRequest == NULL);
}

static void TestCmd53Rejection(BOOLEAN Write)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_REQUEST request = {0};
    SDPORT_BUS_OPERATION reset = {0};
    ULONG events, errors;
    ULONG completed = CompletedCount;
    ULONG fifoAccesses = FakeFifoAccesses;
    ULONG responseReads = FakeResponseReads;
    UCHAR data[4] = {0};

    ResetBringupMock(&extension);
    request.Type = SdRequestTypeCommandWithTransfer;
    request.Command.Index = 53;
    request.Command.ResponseType = SdResponseTypeR5;
    request.Command.TransferType = SdTransferTypeSingleBlock;
    request.Command.TransferMethod = SdTransferMethodPio;
    request.Command.TransferDirection = Write ? SdTransferDirectionWrite : SdTransferDirectionRead;
    request.Command.BlockSize = sizeof(data);
    request.Command.BlockCount = 1;
    request.Command.Length = sizeof(data);
    request.Command.DataBuffer = data;
    request.Command.Argument = (Write ? 0x90000000UL : 0x10000000UL) | sizeof(data);

    FakeRegisters[A733_SMHC_RESP0 / 4] = 0xA5C38001; /* Stale R4 from CMD5. */
    A733ToggleEvents(&extension, SDPORT_EVENT_CARD_INTERRUPT, TRUE);
    assert(A733IssueRequest(&extension, &request) == STATUS_PENDING);
    FakeRint = A733_SMHC_RINT_SDIO_INTERRUPT;
    assert(PumpInterrupt(&extension, &events, &errors) && LastNotifySdio && events == 0 && errors == 0);
    A733RequestDpc(&extension, &request, events, errors);
    assert(CompletedCount == completed && FakeResponseReads == responseReads &&
           !extension.ControllerFaulted && extension.ActiveRequest == &request);

    /* A rejected read never signals RX ready. A write may also report TX space. */
    FakeRegisters[A733_SMHC_RESP0 / 4] = Write ? 0x1800 : 0x1100;
    FakeRint = A733_SMHC_RINT_COMMAND_DONE | (Write ? A733_SMHC_RINT_TX_REQUEST : 0);
    assert(PumpInterrupt(&extension, &events, &errors) && errors == 0 &&
           events == (SDPORT_EVENT_CARD_RESPONSE | (Write ? SDPORT_EVENT_BUFFER_EMPTY : 0)));
    FakeRint = A733_SMHC_RINT_SDIO_INTERRUPT;
    A733RequestDpc(&extension, &request, events, errors);
    assert(CompletedCount == completed + 1 && LastCompletedStatus == STATUS_DEVICE_PROTOCOL_ERROR &&
           request.Status == STATUS_DEVICE_PROTOCOL_ERROR && request.RequiredEvents == 0 &&
           extension.ActiveRequest == NULL && extension.ControllerFaulted &&
           extension.SingleReadPhase == A733SingleReadInactive);
    assert(FakeFifoAccesses == fifoAccesses && FakeResponseReads == responseReads + 1 &&
           FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT && FakeImask == A733_SMHC_RINT_SDIO_INTERRUPT);
    assert(PumpInterrupt(&extension, &events, &errors) && LastNotifySdio && events == 0 && errors == 0);
    assert(A733IssueRequest(&extension, &request) == STATUS_IO_DEVICE_ERROR);

    reset.Type = SdResetHost;
    reset.Parameters.ResetType = SdResetTypeAll;
    assert(A733IssueBusOperation(&extension, &reset) == STATUS_SUCCESS && !extension.ControllerFaulted);
    assert(A733IssueRequest(&extension, &request) == STATUS_PENDING);
    FakeRegisters[A733_SMHC_RESP0 / 4] = 0x1000;
    FakeRint = A733_SMHC_RINT_COMMAND_DONE;
    assert(PumpInterrupt(&extension, &events, &errors) && events == SDPORT_EVENT_CARD_RESPONSE && errors == 0);
    A733RequestDpc(&extension, &request, events, errors);
    assert(CompletedCount == completed + 1 && request.Status == STATUS_PENDING &&
           request.RequiredEvents == (Write ? SDPORT_EVENT_BUFFER_EMPTY : SDPORT_EVENT_BUFFER_FULL));
    FakeRint = Write ? A733_SMHC_RINT_TX_REQUEST : A733_SMHC_RINT_RX_REQUEST;
    assert(PumpInterrupt(&extension, &events, &errors) && errors == 0);
    A733RequestDpc(&extension, &request, events, errors);
    assert(CompletedCount == completed + 2 && LastCompletedStatus == STATUS_SUCCESS &&
           extension.ActiveRequest == NULL && FakeFifoAccesses == fifoAccesses);
}

static void TestRejectMismatchedPio(PA733_SMHC_EXTENSION Extension, const SDPORT_REQUEST *Expected)
{
    ULONG i;
    ULONG writes = FakeMmioWrites, fifo = FakeFifoAccesses, completed = CompletedCount;

    for (i = 0; i < 5; ++i) {
        SDPORT_REQUEST invalid = *Expected;
        switch (i) {
        case 0: ++invalid.Command.DataBuffer; break;
        case 1: ++invalid.Command.BlockSize; break;
        case 2: ++invalid.Command.BlockCount; break;
        case 3: invalid.Command.TransferDirection = SdTransferDirectionWrite; break;
        default: invalid.Command.TransferMethod = SdTransferMethodSgDma; break;
        }
        assert(A733IssueRequest(Extension, &invalid) == STATUS_INVALID_PARAMETER);
        assert(Extension->PioReady && Extension->ActiveRequest == NULL && !Extension->ControllerFaulted &&
               FakeMmioWrites == writes && FakeFifoAccesses == fifo && CompletedCount == completed);
    }
}

static void TestCmd53ReadTail(BOOLEAN EndBetweenBlocks, ULONG AvailableWords)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_REQUEST request = {0};
    ULONG events, errors;
    ULONG completed = CompletedCount;
    UCHAR data[12] = {0};

    ResetBringupMock(&extension);
    FakeRegisters[A733_SMHC_SMCV / 4] = 0x04050530UL; /* Multiple blocks still use the old path on SDC1. */
    request.Type = SdRequestTypeCommandWithTransfer;
    request.Command.Index = 53;
    request.Command.ResponseType = SdResponseTypeR5;
    request.Command.TransferType = SdTransferTypeMultiBlockNoStop;
    request.Command.TransferMethod = SdTransferMethodPio;
    request.Command.TransferDirection = SdTransferDirectionRead;
    request.Command.BlockSize = 4;
    request.Command.BlockCount = 3;
    request.Command.Length = sizeof(data);
    request.Command.DataBuffer = data;
    request.Command.Argument = 0x19000003;
    assert(A733IssueRequest(&extension, &request) == STATUS_PENDING);
    FakeFifo[0] = 0x44332211;
    FakeFifo[1] = 0x88776655;
    FakeFifo[2] = 0xCCBBAA99;
    FakeFifoIndex = 0;
    FakeFifoCount = AvailableWords;
    FakeRegisters[A733_SMHC_RESP0 / 4] = 0x1000;
    FakeRint = A733_SMHC_RINT_COMMAND_DONE |
        (EndBetweenBlocks ? A733_SMHC_RINT_RX_REQUEST : A733_SMHC_RINT_DATA_OVER);
    {
        SDPORT_REQUEST early = request;
        ULONG writes = FakeMmioWrites, fifo = FakeFifoAccesses;
        early.Type = SdRequestTypeStartTransfer;
        assert(A733IssueRequest(&extension, &early) == STATUS_DEVICE_BUSY &&
               FakeMmioWrites == writes && FakeFifoAccesses == fifo);
    }
    assert(PumpInterrupt(&extension, &events, &errors) && errors == 0 &&
           events == (SDPORT_EVENT_CARD_RESPONSE | SDPORT_EVENT_BUFFER_FULL));
    A733RequestDpc(&extension, &request, events, errors);
    assert(CompletedCount == completed + 1 && LastCompletedStatus == STATUS_SUCCESS);
    {
        SDPORT_REQUEST next = {0};
        ULONG writes = FakeMmioWrites;
        next.Type = SdRequestTypeCommandNoTransfer;
        next.Command.ResponseType = SdResponseTypeNone;
        next.Command.TransferType = SdTransferTypeNone;
        assert(A733IssueRequest(&extension, &next) == STATUS_DEVICE_BUSY && FakeMmioWrites == writes);
    }

    request.Type = SdRequestTypeStartTransfer;
    TestRejectMismatchedPio(&extension, &request);
    if (EndBetweenBlocks) {
        assert(A733IssueRequest(&extension, &request) == STATUS_PENDING &&
               request.Command.BlockCount == 2 && FakeFifoIndex == 1);
        FakeRint = A733_SMHC_RINT_DATA_OVER; /* No new RX watermark. */
        assert(PumpInterrupt(&extension, &events, &errors) && errors == 0 &&
               events == SDPORT_EVENT_BUFFER_FULL);
        A733RequestDpc(&extension, &request, events, errors);
        assert(CompletedCount == completed + 2 && LastCompletedStatus == STATUS_MORE_PROCESSING_REQUIRED);
        TestRejectMismatchedPio(&extension, &request);
    }

    if (AvailableWords == 3) {
        assert(A733IssueRequest(&extension, &request) == STATUS_SUCCESS &&
               request.Command.BlockCount == 0 && LastCompletedStatus == STATUS_SUCCESS);
        assert(CompletedCount == completed + (EndBetweenBlocks ? 3U : 2U));
        assert(data[8] == 0x99 && data[11] == 0xCC && !extension.ControllerFaulted);
        {
            ULONG writes = FakeMmioWrites, fifo = FakeFifoAccesses;
            assert(A733IssueRequest(&extension, &request) == STATUS_INVALID_DEVICE_STATE &&
                   !extension.ControllerFaulted && FakeMmioWrites == writes && FakeFifoAccesses == fifo);
        }
    } else {
        assert(A733IssueRequest(&extension, &request) == STATUS_DEVICE_PROTOCOL_ERROR &&
               request.Command.BlockCount == 1 && extension.ControllerFaulted && data[8] == 0);
        assert(CompletedCount == completed + (EndBetweenBlocks ? 2U : 1U));
    }
    assert(FakeFifoIndex == AvailableWords && data[0] == 0x11 && data[4] == 0x55 &&
           extension.ActiveRequest == NULL && request.RequiredEvents == 0 && FakeRint == 0);
}

static void TestPioBlockWaitBudget(ULONG SecondWordAt, NTSTATUS Expected)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_REQUEST request = {0};
    ULONG events, errors;
    ULONG completed = CompletedCount;
    UCHAR data[8] = {0};

    ResetBringupMock(&extension);
    request.Type = SdRequestTypeCommandWithTransfer;
    request.Command.Index = 53;
    request.Command.ResponseType = SdResponseTypeR5;
    request.Command.TransferType = SdTransferTypeSingleBlock;
    request.Command.TransferMethod = SdTransferMethodPio;
    request.Command.TransferDirection = SdTransferDirectionRead;
    request.Command.BlockSize = sizeof(data);
    request.Command.BlockCount = 1;
    request.Command.Length = sizeof(data);
    request.Command.DataBuffer = data;
    request.Command.Argument = 0x10000008;
    assert(A733IssueRequest(&extension, &request) == STATUS_PENDING);
    FakeRegisters[A733_SMHC_RESP0 / 4] = 0x1000;
    FakeRint = A733_SMHC_RINT_COMMAND_DONE | A733_SMHC_RINT_RX_REQUEST;
    assert(PumpInterrupt(&extension, &events, &errors) && errors == 0);
    A733RequestDpc(&extension, &request, events, errors);
    assert(CompletedCount == completed + 1 && LastCompletedStatus == STATUS_SUCCESS);

    FakeFifo[0] = 0x44332211;
    FakeFifo[1] = 0x88776655;
    FakeFifoIndex = 0;
    FakeFifoCount = 2;
    FakeWaitedUs = 0;
    FakeFifoReadyAt[0] = 9000;
    FakeFifoReadyAt[1] = SecondWordAt;
    request.Type = SdRequestTypeStartTransfer;
    assert(A733IssueRequest(&extension, &request) == Expected);
    assert(FakeWaitedUs == A733_SMHC_PIO_WAIT_US && data[0] == 0x11);
    assert(CompletedCount == completed + 1);
    if (Expected == STATUS_IO_TIMEOUT) {
        assert(FakeFifoIndex == 1 && data[4] == 0 && extension.ControllerFaulted &&
               extension.ActiveRequest == NULL && request.RequiredEvents == 0);
    } else {
        assert(FakeFifoIndex == 2 && data[4] == 0x55 && !extension.ControllerFaulted &&
               request.RequiredEvents == SDPORT_EVENT_CARD_RW_END);
        FakeRint = A733_SMHC_RINT_DATA_OVER;
        assert(PumpInterrupt(&extension, &events, &errors) && errors == 0);
        A733RequestDpc(&extension, &request, events, errors);
        assert(CompletedCount == completed + 2 && LastCompletedStatus == STATUS_SUCCESS);
    }
    FakeFifoReadyAt[0] = FakeFifoReadyAt[1] = 0;
}

static void TestResetInitializationFailure(ULONG RejectedRegister)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_REQUEST request = {0};
    SDPORT_BUS_OPERATION reset = {0};
    ULONG writes;

    ResetBringupMock(&extension);
    reset.Type = SdResetHost;
    reset.Parameters.ResetType = SdResetTypeAll;
    FakeRegisters[A733_SMHC_TMOUT / 4] = 0;
    FakeRegisters[A733_SMHC_WIDTH / 4] = A733_SMHC_WIDTH_4_BIT;
    FakeRejectedWrite = RejectedRegister;
    assert(A733IssueBusOperation(&extension, &reset) == STATUS_IO_DEVICE_ERROR);
    assert(extension.ControllerFaulted && FakeImask == 0 &&
           !(FakeRegisters[A733_SMHC_GCTRL / 4] & A733_SMHC_GCTRL_INTERRUPT_ENABLE));
    request.Type = SdRequestTypeCommandNoTransfer;
    request.Command.ResponseType = SdResponseTypeNone;
    request.Command.TransferType = SdTransferTypeNone;
    writes = FakeMmioWrites;
    assert(A733IssueRequest(&extension, &request) == STATUS_IO_DEVICE_ERROR && FakeMmioWrites == writes);

    FakeRejectedWrite = (ULONG)-1;
    assert(A733IssueBusOperation(&extension, &reset) == STATUS_SUCCESS && !extension.ControllerFaulted &&
           FakeRegisters[A733_SMHC_TMOUT / 4] == A733_SMHC_BOOT_TMOUT &&
           FakeRegisters[A733_SMHC_WIDTH / 4] == A733_SMHC_WIDTH_1_BIT &&
           (FakeRegisters[A733_SMHC_GCTRL / 4] & A733_SMHC_GCTRL_INTERRUPT_ENABLE));
}

static void TestBusWidthReadback(void)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_BUS_OPERATION op = {0};
    SDPORT_REQUEST cmd = {0};
    ULONG writes;

    ResetBringupMock(&extension);
    op.Type = SdSetBusWidth;
    op.Parameters.BusWidth = SdBusWidth4Bit;
    cmd.Type = SdRequestTypeCommandNoTransfer;
    cmd.Command.Index = 52;
    cmd.Command.ResponseType = SdResponseTypeR5;
    cmd.Command.TransferType = SdTransferTypeNone;

    writes = FakeMmioWrites;
    extension.ActiveRequest = &cmd;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_DEVICE_BUSY);
    extension.ActiveRequest = NULL;
    extension.PioReady = TRUE;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_DEVICE_BUSY);
    extension.PioReady = FALSE;
    FakeRegisters[A733_SMHC_CMDR / 4] = A733_SMHC_CMD_START;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_DEVICE_BUSY);
    FakeRegisters[A733_SMHC_CMDR / 4] = 0;
    FakeBusyReads = 1;
    FakeBusyFlag = A733_SMHC_STATUS_CARD_BUSY;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_DEVICE_BUSY);
    FakeBusyReads = 1;
    FakeBusyFlag = A733_SMHC_STATUS_DATA_BUSY;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_DEVICE_BUSY);
    assert(FakeMmioWrites == writes && !extension.ControllerFaulted);

    FakeImask = A733_SMHC_RINT_SDIO_INTERRUPT | A733_SMHC_RINT_COMMAND_DONE;
    FakeRint = A733_SMHC_RINT_SDIO_INTERRUPT;
    FakeRejectedWrite = A733_SMHC_WIDTH;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_IO_DEVICE_ERROR);
    assert(extension.ControllerFaulted && FakeImask == A733_SMHC_RINT_SDIO_INTERRUPT &&
           FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT &&
           FakeRegisters[A733_SMHC_WIDTH / 4] == A733_SMHC_WIDTH_1_BIT);
    writes = FakeMmioWrites;
    assert(A733IssueRequest(&extension, &cmd) == STATUS_IO_DEVICE_ERROR);
    assert(A733IssueBusOperation(&extension, &op) == STATUS_IO_DEVICE_ERROR);
    assert(FakeMmioWrites == writes);

    FakeRejectedWrite = (ULONG)-1;
    assert(A733ResetHost(&extension) == STATUS_SUCCESS && !extension.ControllerFaulted);
    assert(A733IssueBusOperation(&extension, &op) == STATUS_SUCCESS &&
           FakeRegisters[A733_SMHC_WIDTH / 4] == A733_SMHC_WIDTH_4_BIT);
}

static void TestIdentificationClock(void)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_BUS_OPERATION op = {0};
    SDPORT_REQUEST pending = {0};
    ULONG before;

    SDPORT_CAPABILITIES caps;
    ResetBringupMock(&extension);
    memset(&caps, 0xA5, sizeof(caps));
    A733GetSlotCapabilities(&extension, &caps);
    assert(caps.BaseClockFrequencyKhz == 800 && caps.MaximumOutstandingRequests == 1);
    assert(caps.Flags.UsePioForRead && caps.Flags.UsePioForWrite);
    op.Type = SdSetClock;
    op.Parameters.FrequencyKhz = 25000;
    before = FakeMmioWrites;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_NOT_SUPPORTED && FakeMmioWrites == before);
    op.Parameters.FrequencyKhz = 400;
    extension.ActiveRequest = &pending;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_DEVICE_BUSY && FakeMmioWrites == before);
    extension.ActiveRequest = NULL;
    FakeRegisters[A733_SMHC_CMDR / 4] = A733_SMHC_CMD_START;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_DEVICE_BUSY && FakeMmioWrites == before);
    FakeRegisters[A733_SMHC_CMDR / 4] = 0;
    FakeBusyReads = 1;
    FakeBusyFlag = A733_SMHC_STATUS_CARD_BUSY;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_DEVICE_BUSY && FakeMmioWrites == before);
    FakeImask = A733_SMHC_RINT_SDIO_INTERRUPT;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_DEVICE_BUSY && FakeMmioWrites == before);
    FakeImask = A733_SMHC_RINT_COMMAND_DONE;
    FakeRint = A733_SMHC_RINT_SDIO_INTERRUPT | A733_SMHC_RINT_RESP_CRC_ERROR;
    FakeRegisters[A733_SMHC_CLKCR / 4] = 0x00100000 | A733_SMHC_CLKCR_LOW_POWER | 2;
    FakeRegisters[A733_SMHC_NTSR / 4] = 1;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_SUCCESS);
    assert(FakeRegisters[A733_SMHC_CLKCR / 4] == (0x00100000 | A733_SMHC_CLKCR_CARD_ON));
    assert(FakeRegisters[A733_SMHC_NTSR / 4] == (1 | A733_SMHC_NTSR_2X));
    assert(FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT && FakeImask == A733_SMHC_RINT_COMMAND_DONE);
    op.Parameters.FrequencyKhz = 0;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_SUCCESS);
    assert(FakeRegisters[A733_SMHC_CLKCR / 4] == 0x00100000);
    FakeClockError = A733_SMHC_RINT_RESP_CRC_ERROR;
    op.Parameters.FrequencyKhz = 400;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_CRC_ERROR && extension.ControllerFaulted);
    assert(FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT && FakeImask == 0);
    ResetBringupMock(&extension);
    FakeHoldClock = TRUE;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_IO_TIMEOUT && extension.ControllerFaulted);
    assert(FakeWaitedUs == 1000 && !(FakeRegisters[A733_SMHC_CLKCR / 4] &
           (A733_SMHC_CLKCR_MASK_DAT0 | A733_SMHC_CLKCR_CARD_ON)));
    before = FakeMmioWrites;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_IO_DEVICE_ERROR && FakeMmioWrites == before);
}

static void TestFirstBusFailure(void)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_BUS_OPERATION op = {0};
    SDPORT_REQUEST active = {0};
    ULONG writes;

    ResetBringupMock(&extension);
    op.Type = SdResetHost;
    op.Parameters.ResetType = SdResetTypeAll;
    extension.ActiveRequest = &active;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_DEVICE_BUSY && extension.FirstBusFailureState == 0);
    extension.ActiveRequest = NULL;
    writes = FakeMmioWrites;
    op.Type = SdSetPower;
    op.Parameters.PowerEnabled = TRUE;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_NOT_SUPPORTED && FakeMmioWrites == writes);
    assert(extension.FirstBusFailureState == 2 && extension.FirstBusFailureType == SdSetPower &&
           extension.FirstBusFailureParameter == 1 && extension.FirstBusFailureStatus == STATUS_NOT_SUPPORTED);
    op.Type = SdResetHost;
    op.Parameters.ResetType = SdResetTypeAll;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_SUCCESS);
    op.Type = SdSetClock;
    op.Parameters.FrequencyKhz = 25000;
    assert(A733IssueBusOperation(&extension, &op) == STATUS_NOT_SUPPORTED);
    assert(extension.FirstBusFailureType == SdSetPower && extension.FirstBusFailureParameter == 1);
    ResetBringupMock(&extension);
    assert(extension.FirstBusFailureState == 0);
    assert(A733IssueBusOperation(&extension, &op) == STATUS_NOT_SUPPORTED);
    assert(extension.FirstBusFailureState == 2 && extension.FirstBusFailureType == SdSetClock &&
           extension.FirstBusFailureParameter == 25000 && extension.FirstBusFailureStatus == STATUS_NOT_SUPPORTED);
}

static void TestIdentificationClockReadback(void)
{
    static const ULONG offsets[] = {
        A733_SMHC_IMASK, A733_SMHC_NTSR, A733_SMHC_CLKCR,
        A733_SMHC_CLKCR, A733_SMHC_IMASK
    };
    A733_SMHC_EXTENSION extension;
    SDPORT_BUS_OPERATION op = {0};
    ULONG i;

    op.Type = SdSetClock;
    op.Parameters.FrequencyKhz = 400;
    for (i = 0; i < RTL_NUMBER_OF(offsets); ++i) {
        ULONG writes, commands;
        ResetBringupMock(&extension);
        FakeImask = A733_SMHC_RINT_COMMAND_DONE;
        FakeRint = A733_SMHC_RINT_SDIO_INTERRUPT;
        commands = FakeCommandWrites;
        if (i < 3) FakeRejectedWrite = offsets[i];
        else FakeRejectAfterClockUpdate = offsets[i];
        assert(A733IssueBusOperation(&extension, &op) == STATUS_IO_DEVICE_ERROR);
        assert(extension.ControllerFaulted && FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT);
        assert(FakeCommandWrites == commands + (i >= 3 ? 1U : 0U));
        if (i != 0) assert((FakeImask & A733_SMHC_REQUEST_INTERRUPTS) == 0);
        writes = FakeMmioWrites;
        assert(A733IssueBusOperation(&extension, &op) == STATUS_IO_DEVICE_ERROR && FakeMmioWrites == writes);
        FakeRejectAfterClockUpdate = FakeRejectedWrite = (ULONG)-1;
        assert(A733ResetHost(&extension) == STATUS_SUCCESS && !extension.ControllerFaulted);
        assert(A733IssueBusOperation(&extension, &op) == STATUS_SUCCESS);
    }
}

static void TestCardSelect(ULONG BusyReads, ULONG BusyFlag, BOOLEAN LateError, NTSTATUS Expected, ULONG WaitUs)
{
    A733_SMHC_EXTENSION extension;
    SDPORT_REQUEST req = {0};
    ULONG events, errors, response = 0, completed = CompletedCount, before;

    ResetBringupMock(&extension);
    req.Type = SdRequestTypeCommandNoTransfer;
    req.Command.Index = 12;
    req.Command.Argument = 0x390B0000;
    req.Command.ResponseType = SdResponseTypeR1B;
    req.Command.TransferType = SdTransferTypeNone;
    before = FakeMmioWrites;
    assert(A733IssueRequest(&extension, &req) == STATUS_NOT_SUPPORTED && FakeMmioWrites == before);
    req.Command.Index = 7;
    assert(A733IssueRequest(&extension, &req) == STATUS_PENDING);
    assert(FakeRegisters[A733_SMHC_CMDR / 4] == (7 | A733_SMHC_CMD_START | A733_SMHC_CMD_WAIT_PRE_OVER |
                                                 A733_SMHC_CMD_RESP_EXPIRE | A733_SMHC_CMD_CHECK_CRC));
    FakeRegisters[A733_SMHC_RESP0 / 4] = 0x1E00;
    FakeBusyFlag = BusyFlag;
    FakeBusyReads = BusyReads;
    FakeRint = A733_SMHC_RINT_COMMAND_DONE | A733_SMHC_RINT_SDIO_INTERRUPT;
    assert(PumpInterrupt(&extension, &events, &errors) && events == SDPORT_EVENT_CARD_RESPONSE && errors == 0);
    assert(CompletedCount == completed && FakeWaitedUs == 0); /* No polling in ISR. */
    if (LateError) {
        ULONG lateEvents, lateErrors;
        FakeRint |= A733_SMHC_RINT_DATA_CRC_ERROR;
        assert(PumpInterrupt(&extension, &lateEvents, &lateErrors));
        assert(lateEvents == SDPORT_EVENT_ERROR && lateErrors == SDPORT_ERROR_DATA_CRC_ERROR);
    }
    A733RequestDpc(&extension, &req, events, errors);
    assert(CompletedCount == completed + 1 && LastCompletedStatus == Expected);
    assert(FakeWaitedUs == WaitUs && extension.SelectPending == 0 && extension.ActiveRequest == NULL);
    assert(extension.ControllerFaulted == (Expected != STATUS_SUCCESS));
    if (Expected == STATUS_SUCCESS) {
        assert(extension.FirstNoDataFailureState == 0);
    } else {
        assert(extension.FirstNoDataFailureState == 2 && extension.FirstNoDataFailureIndex == 7);
        assert(extension.FirstNoDataFailureStatus == Expected && extension.FirstNoDataFailureArgument == 0x390B0000);
        assert(extension.FirstNoDataFailureErrors == (LateError ? SDPORT_ERROR_DATA_CRC_ERROR : 0));
    }
    assert(FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT);
    A733GetResponse(&extension, &req.Command, &response);
    assert(response == 0x1E00);
    A733RequestDpc(&extension, &req, SDPORT_EVENT_ERROR, SDPORT_ERROR_DATA_CRC_ERROR);
    assert(CompletedCount == completed + 1);
    if (Expected != STATUS_SUCCESS) {
        // A separate request must not reach MMIO before host recovery.
        before = FakeMmioWrites;
        assert((FakeImask & A733_SMHC_REQUEST_INTERRUPTS) == 0);
        assert(A733IssueRequest(&extension, &req) == STATUS_IO_DEVICE_ERROR && FakeMmioWrites == before);
        assert(A733ResetHost(&extension) == STATUS_SUCCESS && !extension.ControllerFaulted);
        assert(A733IssueRequest(&extension, &req) == STATUS_PENDING);
    }
}

static int TestEnumerationErrors(void)
{
    enum { MaskedAtDone, SecondIrq, RawAfterDone, ClearBeforeDpc };
    static const struct {
        UCHAR Index;
        SDPORT_RESPONSE_TYPE Response;
        ULONG Argument;
        ULONG Timing;
        ULONG RawError;
        NTSTATUS Expected;
    } cases[] = {
        {5,  SdResponseTypeR4, 0x00FF8000, MaskedAtDone,   A733_SMHC_RINT_RESP_TIMEOUT,   STATUS_IO_TIMEOUT},
        {52, SdResponseTypeR5, 0x10000800, SecondIrq,      A733_SMHC_RINT_RESP_CRC_ERROR, STATUS_CRC_ERROR},
        {3,  SdResponseTypeR6, 0,          RawAfterDone,   A733_SMHC_RINT_RESP_ERROR,     STATUS_IO_DEVICE_ERROR},
        {52, SdResponseTypeR5, 0x10000800, ClearBeforeDpc, A733_SMHC_RINT_RESP_TIMEOUT,   STATUS_IO_TIMEOUT}
    };
    ULONG i;
    int failures = 0;

    for (i = 0; i < RTL_NUMBER_OF(cases); ++i) {
        A733_SMHC_EXTENSION extension;
        SDPORT_REQUEST req = {0};
        ULONG events, errors, lateEvents = 0, lateErrors = 0;
        const ULONG completed = CompletedCount, reads = FakeResponseReads;
        const ULONG commands = FakeCommandWrites, fifo = FakeFifoAccesses;

        ResetBringupMock(&extension);
        req.Type = SdRequestTypeCommandNoTransfer;
        req.Command.Index = cases[i].Index;
        req.Command.ResponseType = cases[i].Response;
        req.Command.Argument = cases[i].Argument;
        req.Command.TransferType = SdTransferTypeNone;
        assert(extension.FirstNoDataFailureState == 0);
        assert(A733IssueRequest(&extension, &req) == STATUS_PENDING);
        FakeRint = A733_SMHC_RINT_COMMAND_DONE | A733_SMHC_RINT_SDIO_INTERRUPT;
        if (cases[i].Timing == MaskedAtDone) {
            A733ToggleEvents(&extension, SDPORT_EVENT_ERROR, FALSE);
            FakeRint |= cases[i].RawError;
        }
        assert(PumpInterrupt(&extension, &events, &errors) && (events & SDPORT_EVENT_CARD_RESPONSE));
        if (cases[i].Timing == MaskedAtDone) {
            assert(events == (SDPORT_EVENT_CARD_RESPONSE | SDPORT_EVENT_ERROR));
            assert(errors == SDPORT_ERROR_CMD_TIMEOUT && FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT);
        } else {
            assert(errors == 0);
            FakeRint |= cases[i].RawError;
            if (cases[i].Timing == SecondIrq) {
                assert(PumpInterrupt(&extension, &lateEvents, &lateErrors));
                assert(lateEvents == SDPORT_EVENT_ERROR && lateErrors == SDPORT_ERROR_CMD_CRC_ERROR);
                assert(FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT);
            } else if (cases[i].Timing == ClearBeforeDpc) {
                A733ClearEvents(&extension, SDPORT_EVENT_ERROR);
                assert(FakeRint & cases[i].RawError);
            }
        }

        /* Deliver only the original completion. A later DPC may run separately. */
        A733RequestDpc(&extension, &req, events, errors);
        if (LastCompletedStatus != cases[i].Expected) {
            fprintf(stderr, "CMD%u case %lu: expected %08lX, completed %08lX\n",
                    (unsigned)cases[i].Index, i, (ULONG)cases[i].Expected, (ULONG)LastCompletedStatus);
            ++failures;
        }
        A733RequestDpc(&extension, &req, lateEvents, lateErrors);
        assert(CompletedCount == completed + 1 && !extension.ControllerFaulted && !extension.PioReady);
        assert(extension.ActiveRequest == NULL && req.RequiredEvents == 0 && FakeWaitedUs == 0);
        assert(FakeCommandWrites == commands + 1 && FakeResponseReads == reads && FakeFifoAccesses == fifo);
        assert(FakeRint & A733_SMHC_RINT_SDIO_INTERRUPT);
        assert(extension.FirstNoDataFailureState == 2 && extension.FirstBusFailureState == 0);
        assert(extension.FirstNoDataFailureIndex == cases[i].Index &&
               extension.FirstNoDataFailureArgument == cases[i].Argument &&
               extension.FirstNoDataFailureEvents == events &&
               extension.FirstNoDataFailureErrors == A733ErrorsFromInterrupt(cases[i].RawError) &&
               extension.FirstNoDataFailureStatus == cases[i].Expected);
        A733ClearEvents(&extension, SDPORT_EVENT_ERROR);
        assert(FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT);

        /* A subsequent, explicitly issued command must not inherit this error. */
        assert(A733IssueRequest(&extension, &req) == STATUS_PENDING);
        assert(FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT);
        FakeRint |= A733_SMHC_RINT_COMMAND_DONE;
        assert(PumpInterrupt(&extension, &events, &errors) && errors == 0);
        A733RequestDpc(&extension, &req, events, errors);
        assert(CompletedCount == completed + 2 && LastCompletedStatus == STATUS_SUCCESS);
        assert(A733ResetHost(&extension) == STATUS_SUCCESS);
        req.Command.Index = 7;
        req.Command.ResponseType = SdResponseTypeR1B;
        req.Command.Argument = 0x390B0000;
        assert(A733IssueRequest(&extension, &req) == STATUS_PENDING);
        FakeRint = A733_SMHC_RINT_RESP_TIMEOUT;
        assert(PumpInterrupt(&extension, &events, &errors));
        A733RequestDpc(&extension, &req, events, errors);
        assert(CompletedCount == completed + 3 && LastCompletedStatus == STATUS_IO_TIMEOUT);
        assert(extension.FirstNoDataFailureState == 2 && extension.FirstNoDataFailureIndex == cases[i].Index &&
               extension.FirstNoDataFailureStatus == cases[i].Expected);
        ResetBringupMock(&extension);
        assert(extension.FirstNoDataFailureState == 0);
    }
    return failures;
}

static void TestDirectIo(void)
{
    /* Last request is an explicit bus-owner F0 CCCR I/O reset (0x06 <- 0x08).
     * These synthetic responses do not represent card state after reset. */
    static const ULONG arguments[] = {0x8001E47FU, 0x90000E01U, 0x10000800U, 0x80000C08U};
    static const ULONG responses[] = {0x007FU, 0x0201U, 0x0005U, 0x1008U};
    A733_SMHC_EXTENSION extension;
    SDPORT_REQUEST req = {0};
    UCHAR data = 0;
    ULONG i, events, errors, response, before, completed;

    ResetBringupMock(&extension);
    req.Type = SdRequestTypeCommandNoTransfer;
    req.Command.Index = 52;
    req.Command.TransferType = SdTransferTypeNone;
    req.Command.ResponseType = SdResponseTypeR1;
    before = FakeMmioWrites;
    assert(A733IssueRequest(&extension, &req) == STATUS_INVALID_PARAMETER);
    assert(FakeMmioWrites == before && extension.ActiveRequest == NULL);

    req.Command.ResponseType = SdResponseTypeR5;
    req.Type = SdRequestTypeCommandWithTransfer;
    req.Command.TransferType = SdTransferTypeSingleBlock;
    req.Command.TransferDirection = SdTransferDirectionRead;
    req.Command.TransferMethod = SdTransferMethodPio;
    req.Command.BlockSize = req.Command.BlockCount = 1;
    req.Command.Length = sizeof(data);
    req.Command.DataBuffer = &data;
    assert(A733IssueRequest(&extension, &req) == STATUS_INVALID_PARAMETER);
    assert(FakeMmioWrites == before && extension.ActiveRequest == NULL);

    req.Type = SdRequestTypeCommandNoTransfer;
    req.Command.TransferType = SdTransferTypeNone;
    req.Command.BlockSize = req.Command.BlockCount = 0;
    req.Command.Length = 0;
    req.Command.DataBuffer = NULL;
    for (i = 0; i < sizeof(arguments) / sizeof(arguments[0]); ++i) {
        req.Command.Argument = arguments[i];
        req.Command.TransferDirection = (arguments[i] & 0x80000000U) != 0
            ? SdTransferDirectionWrite : SdTransferDirectionRead;
        completed = CompletedCount;
        assert(A733IssueRequest(&extension, &req) == STATUS_PENDING);
        assert(FakeRegisters[A733_SMHC_CARG / 4] == arguments[i]);
        assert(FakeRegisters[A733_SMHC_CMDR / 4] == (52 | A733_SMHC_CMD_START | A733_SMHC_CMD_WAIT_PRE_OVER |
                                                     A733_SMHC_CMD_RESP_EXPIRE | A733_SMHC_CMD_CHECK_CRC));
        FakeRegisters[A733_SMHC_RESP0 / 4] = responses[i];
        FakeRint = A733_SMHC_RINT_COMMAND_DONE;
        assert(PumpInterrupt(&extension, &events, &errors) && events == SDPORT_EVENT_CARD_RESPONSE && errors == 0);
        A733RequestDpc(&extension, &req, events, errors);
        assert(CompletedCount == completed + 1 && LastCompletedStatus == STATUS_SUCCESS && extension.ActiveRequest == NULL);
        A733GetResponse(&extension, &req.Command, &response);
        /* Card R5 errors are carried in the response to the bus client;
         * they are not the controller's transport IRQ error bits. */
        assert(response == responses[i]);
        assert(extension.FirstNoDataFailureState == 0);
    }
}

int main(void)
{
    A733_SMHC_EXTENSION extension;
    PHYSICAL_ADDRESS physical = { 0x04021000 };
    SDPORT_REQUEST request;
    ULONG events, errors, response;
    UCHAR data[8] = {0};
    NTSTATUS status;

    memset(&extension, 0, sizeof(extension));
    memset(&request, 0, sizeof(request));
    {
        PHYSICAL_ADDRESS wrongHost = { 0x04020000 };
        if (A733Initialize(&extension, wrongHost, FakeRegisters, sizeof(FakeRegisters), FALSE) != STATUS_INVALID_PARAMETER ||
            A733Initialize(&extension, physical, FakeRegisters, 0x0FFC, FALSE) != STATUS_INVALID_PARAMETER ||
            FakeMmioWrites != 0) return 40;
    }
    if (!NT_SUCCESS(A733Initialize(&extension, physical, FakeRegisters, sizeof(FakeRegisters), FALSE))) return 1;
    if (FakeMmioWrites != 0 || A733ResetHost(&extension) != STATUS_SUCCESS) return 41;

    /* CMD5/R4: command issue, IRQ-to-SDPORT mapping, response read, completion. */
    request.Type = SdRequestTypeCommandNoTransfer;
    request.Command.Index = 5;
    request.Command.ResponseType = SdResponseTypeR4;
    request.Command.TransferType = SdTransferTypeNone;
    request.Command.Argument = 0x12340000;
    FakeRint = A733_SMHC_RINT_SDIO_INTERRUPT; /* masked but already pending */
    status = A733IssueRequest(&extension, &request);
    if (status != STATUS_PENDING || FakeRint != A733_SMHC_RINT_SDIO_INTERRUPT ||
        FakeRegisters[A733_SMHC_CMDR / 4] !=
        (5UL | A733_SMHC_CMD_WAIT_PRE_OVER | A733_SMHC_CMD_RESP_EXPIRE | A733_SMHC_CMD_START)) return 2;
    FakeRegisters[A733_SMHC_RESP0 / 4] = 0xA5C38001;
    FakeRint |= A733_SMHC_RINT_COMMAND_DONE;
    if (!PumpInterrupt(&extension, &events, &errors) || events != SDPORT_EVENT_CARD_RESPONSE || errors != 0 ||
        LastNotifySdio || FakeRint != A733_SMHC_RINT_SDIO_INTERRUPT) return 3;
    A733GetResponse(&extension, &request.Command, &response);
    if (response != 0xA5C38001) return 4;
    A733RequestDpc(&extension, &request, events, errors);
    if (LastCompletedStatus != STATUS_SUCCESS || extension.ActiveRequest != NULL) return 5;
    A733ToggleEvents(&extension, SDPORT_EVENT_CARD_INTERRUPT, TRUE);
    if (!PumpInterrupt(&extension, &events, &errors) || !LastNotifySdio || events != 0 || FakeRint != 0) return 42;
    A733ToggleEvents(&extension, SDPORT_EVENT_CARD_INTERRUPT, FALSE);

    /* CMD53-like two-block read: buffer-ready -> StartTransfer -> MPR -> final data-over. */
    memset(&request, 0, sizeof(request));
    request.Type = SdRequestTypeCommandWithTransfer;
    request.Command.Index = 53;
    request.Command.ResponseType = SdResponseTypeR5;
    request.Command.TransferType = SdTransferTypeMultiBlockNoStop;
    request.Command.TransferMethod = SdTransferMethodPio;
    request.Command.TransferDirection = SdTransferDirectionRead;
    request.Command.BlockSize = 4;
    request.Command.BlockCount = 2;
    request.Command.Length = 8;
    request.Command.DataBuffer = data;
    request.Command.Argument = 0x19000002; /* fn1, block mode, two blocks */
    {
        static const ULONG invalidArguments[] = { 0x11000004, 0x19000000, 0x19000003, 0x99000002 };
        ULONG i;
        ULONG before = FakeMmioWrites;
        for (i = 0; i < RTL_NUMBER_OF(invalidArguments); ++i) {
            request.Command.Argument = invalidArguments[i];
            if (A733IssueRequest(&extension, &request) != STATUS_INVALID_PARAMETER ||
                FakeMmioWrites != before || extension.ActiveRequest != NULL) return 43;
        }
        request.Command.Argument = 0x19000002;
    }
    status = A733IssueRequest(&extension, &request);
    if (status != STATUS_PENDING || FakeRegisters[A733_SMHC_BLKSZ / 4] != 4 ||
        FakeRegisters[A733_SMHC_BYTECNT / 4] != 8) return 6;

    FakeFifo[0] = 0x44332211;
    FakeFifo[1] = 0x88776655;
    FakeFifoCount = 2;
    FakeFifoIndex = 0;
    FakeRegisters[A733_SMHC_RESP0 / 4] = 0x1000;
    FakeRint |= A733_SMHC_RINT_COMMAND_DONE | A733_SMHC_RINT_RX_REQUEST;
    if (!PumpInterrupt(&extension, &events, &errors)) return 7;
    A733RequestDpc(&extension, &request, events, errors);
    if (LastCompletedStatus != STATUS_SUCCESS || extension.ActiveRequest != NULL) return 8;

    request.Type = SdRequestTypeStartTransfer;
    status = A733IssueRequest(&extension, &request);
    if (status != STATUS_PENDING || request.Command.BlockCount != 1 ||
        request.Status != STATUS_MORE_PROCESSING_REQUIRED ||
        request.RequiredEvents != SDPORT_EVENT_BUFFER_FULL) return 9;
    if (data[0] != 0x11 || data[1] != 0x22 || data[2] != 0x33 || data[3] != 0x44) return 10;

    FakeRint |= A733_SMHC_RINT_RX_REQUEST;
    if (!PumpInterrupt(&extension, &events, &errors)) return 11;
    A733RequestDpc(&extension, &request, events, errors);
    if (LastCompletedStatus != STATUS_MORE_PROCESSING_REQUIRED || extension.ActiveRequest != NULL) return 12;

    status = A733IssueRequest(&extension, &request);
    if (status != STATUS_PENDING || request.Command.BlockCount != 0 ||
        request.RequiredEvents != SDPORT_EVENT_CARD_RW_END || request.Status != STATUS_SUCCESS) return 13;
    FakeRint |= A733_SMHC_RINT_DATA_OVER;
    if (!PumpInterrupt(&extension, &events, &errors)) return 14;
    A733RequestDpc(&extension, &request, events, errors);
    if (LastCompletedStatus != STATUS_SUCCESS || extension.ActiveRequest != NULL) return 15;
    if (data[4] != 0x55 || data[5] != 0x66 || data[6] != 0x77 || data[7] != 0x88) return 16;
    if (CompletedCount != 4) return 17;

    /* CMD52 response timeout propagates through the host error map. */
    memset(&request, 0, sizeof(request));
    request.Type = SdRequestTypeCommandNoTransfer;
    request.Command.Index = 52;
    request.Command.ResponseType = SdResponseTypeR5;
    request.Command.TransferType = SdTransferTypeNone;
    if (A733IssueRequest(&extension, &request) != STATUS_PENDING) return 18;
    FakeRint |= A733_SMHC_RINT_RESP_TIMEOUT;
    if (!PumpInterrupt(&extension, &events, &errors) ||
        (errors & SDPORT_ERROR_CMD_TIMEOUT) == 0) return 19;
    A733RequestDpc(&extension, &request, events, errors);
    if (LastCompletedStatus != STATUS_IO_TIMEOUT || extension.ActiveRequest != NULL) return 20;

    /* Three-byte SDIO write exercises real driver's final-word padding. */
    {
        UCHAR tx[3] = { 0xAA, 0xBB, 0xCC };
        memset(&request, 0, sizeof(request));
        FakeFifoCount = 0;
        FakeFifoIndex = 0;
        request.Type = SdRequestTypeCommandWithTransfer;
        request.Command.Index = 53;
        request.Command.ResponseType = SdResponseTypeR5;
        request.Command.TransferType = SdTransferTypeSingleBlock;
        request.Command.TransferMethod = SdTransferMethodPio;
        request.Command.TransferDirection = SdTransferDirectionWrite;
        request.Command.BlockSize = 3;
        request.Command.BlockCount = 1;
        request.Command.Length = 3;
        request.Command.DataBuffer = tx;
        request.Command.Argument = 0x90000003; /* fn1, byte mode write, three bytes */
        if (A733IssueRequest(&extension, &request) != STATUS_PENDING) return 21;
        FakeRegisters[A733_SMHC_RESP0 / 4] = 0x1000;
        FakeRint |= A733_SMHC_RINT_COMMAND_DONE | A733_SMHC_RINT_TX_REQUEST;
        if (!PumpInterrupt(&extension, &events, &errors)) return 22;
        A733RequestDpc(&extension, &request, events, errors);
        if (LastCompletedStatus != STATUS_SUCCESS || extension.ActiveRequest != NULL) return 23;
        request.Type = SdRequestTypeStartTransfer;
        if (A733IssueRequest(&extension, &request) != STATUS_PENDING || FakeFifoCount != 1 ||
            FakeFifo[0] != 0x00CCBBAAUL || request.RequiredEvents != SDPORT_EVENT_CARD_RW_END) return 24;
        FakeRint |= A733_SMHC_RINT_DATA_OVER;
        if (!PumpInterrupt(&extension, &events, &errors)) return 25;
        A733RequestDpc(&extension, &request, events, errors);
        if (LastCompletedStatus != STATUS_SUCCESS || extension.ActiveRequest != NULL) return 26;
    }

    if (CompletedCount != 7) return 27;

    /* Refuse requests requiring unimplemented automatic stop-command handling before MMIO writes. */
    memset(&request, 0, sizeof(request));
    request.Type = SdRequestTypeCommandWithTransfer;
    request.Command.Index = 53;
    request.Command.ResponseType = SdResponseTypeR5;
    request.Command.TransferType = SdTransferTypeMultiBlockNoStop;
    request.Command.TransferMethod = SdTransferMethodPio;
    request.Command.TransferDirection = SdTransferDirectionRead;
    request.Command.BlockSize = 4;
    request.Command.BlockCount = 1;
    request.Command.Length = 4;
    request.Command.DataBuffer = data;
    request.Command.UseAutoCmd12 = TRUE;
    {
        ULONG before = FakeCommandWrites;
        if (A733IssueRequest(&extension, &request) != STATUS_NOT_SUPPORTED ||
            FakeCommandWrites != before || extension.ActiveRequest != NULL) return 28;
    }
    request.Command.UseAutoCmd12 = FALSE;
    request.Command.UseAutoCmd23 = TRUE;
    {
        ULONG before = FakeCommandWrites;
        if (A733IssueRequest(&extension, &request) != STATUS_NOT_SUPPORTED ||
            FakeCommandWrites != before || extension.ActiveRequest != NULL) return 29;
    }
    /* SDIO card IRQ is surfaced through NotifySdioInterrupt, not a request event. */
    {
    const LONG commandsBefore = extension.CommandDoneIrqs;
    const LONG errorsBefore = extension.ErrorIrqs;
    const LONG sdioBefore = extension.SdioNotifyIrqs;
    FakeRint = A733_SMHC_RINT_SDIO_INTERRUPT;
    FakeImask = 0;
    assert(!PumpInterrupt(&extension, &events, &errors));
    assert(extension.SdioNotifyIrqs == sdioBefore && FakeRint == A733_SMHC_RINT_SDIO_INTERRUPT);
    A733ToggleEvents(&extension, SDPORT_EVENT_CARD_INTERRUPT, TRUE);
    if ((FakeImask & A733_SMHC_RINT_SDIO_INTERRUPT) == 0 ||
        !PumpInterrupt(&extension, &events, &errors) || !LastNotifySdio || events != 0 || FakeRint != 0) return 37;
    FakeRint = A733_SMHC_RINT_SDIO_INTERRUPT | A733_SMHC_RINT_COMMAND_DONE;
    FakeImask |= A733_SMHC_RINT_COMMAND_DONE;
    if (!PumpInterrupt(&extension, &events, &errors) || !LastNotifySdio ||
        events != SDPORT_EVENT_CARD_RESPONSE || FakeRint != 0) return 39;
    A733ToggleEvents(&extension, SDPORT_EVENT_CARD_INTERRUPT, FALSE);
    if (FakeImask & A733_SMHC_RINT_SDIO_INTERRUPT) return 38;
    assert(extension.CommandDoneIrqs == commandsBefore + 1 && extension.SdioNotifyIrqs == sdioBefore + 2);
    assert(extension.ErrorIrqs == errorsBefore);
    FakeImask |= A733_SMHC_RINT_RESP_CRC_ERROR;
    FakeRint = A733_SMHC_RINT_RESP_CRC_ERROR;
    assert(PumpInterrupt(&extension, &events, &errors) && events == SDPORT_EVENT_ERROR &&
           errors == SDPORT_ERROR_CMD_CRC_ERROR && !LastNotifySdio);
    assert(extension.CommandDoneIrqs == commandsBefore + 1 && extension.SdioNotifyIrqs == sdioBefore + 2 &&
           extension.ErrorIrqs == errorsBefore + 1);
    }

    /* Bus-width changes program only verified 1-bit/4-bit modes. */
    {
        SDPORT_BUS_OPERATION operation;
        ULONG before;
        memset(&operation, 0, sizeof(operation));
        operation.Type = SdSetBusWidth;
        operation.Parameters.BusWidth = SdBusWidth1Bit;
        if (A733IssueBusOperation(&extension, &operation) != STATUS_SUCCESS ||
            FakeRegisters[A733_SMHC_WIDTH / 4] != A733_SMHC_WIDTH_1_BIT) return 34;
        operation.Parameters.BusWidth = SdBusWidth4Bit;
        if (A733IssueBusOperation(&extension, &operation) != STATUS_SUCCESS ||
            FakeRegisters[A733_SMHC_WIDTH / 4] != A733_SMHC_WIDTH_4_BIT) return 35;
        operation.Parameters.BusWidth = SdBusWidth8Bit;
        before = FakeRegisters[A733_SMHC_WIDTH / 4];
        if (A733IssueBusOperation(&extension, &operation) != STATUS_NOT_SUPPORTED ||
            FakeRegisters[A733_SMHC_WIDTH / 4] != before) return 36;
    }

    /* Host reset clears events/masks, restores PIO access, and reports stuck reset. */
    {
        SDPORT_BUS_OPERATION operation;
        const ULONG beforeReset = FakeCommandWrites;
        memset(&operation, 0, sizeof(operation));
        operation.Type = SdResetHost;
        operation.Parameters.ResetType = SdResetTypeAll;
        FakeRint = A733_SMHC_RINT_COMMAND_DONE | A733_SMHC_RINT_DATA_OVER;
        FakeImask = A733_SMHC_RINT_COMMAND_DONE;
        FakeRegisters[A733_SMHC_GCTRL / 4] |= A733_SMHC_GCTRL_DMA_ENABLE;
        if (A733IssueBusOperation(&extension, &operation) != STATUS_SUCCESS ||
            FakeImask != 0 || FakeRint != 0 ||
            (FakeRegisters[A733_SMHC_GCTRL / 4] & (A733_SMHC_GCTRL_ACCESS_BY_AHB |
             A733_SMHC_GCTRL_INTERRUPT_ENABLE | A733_SMHC_GCTRL_DMA_ENABLE)) !=
            (A733_SMHC_GCTRL_ACCESS_BY_AHB | A733_SMHC_GCTRL_INTERRUPT_ENABLE)) return 30;
        FakeHoldReset = TRUE;
        if (A733IssueBusOperation(&extension, &operation) != STATUS_IO_TIMEOUT ||
            !extension.ControllerFaulted ||
            (FakeRegisters[A733_SMHC_GCTRL / 4] & A733_SMHC_GCTRL_INTERRUPT_ENABLE) != 0) return 31;
        memset(&request, 0, sizeof(request));
        request.Type = SdRequestTypeCommandNoTransfer;
        request.Command.Index = 52;
        request.Command.ResponseType = SdResponseTypeR5;
        request.Command.TransferType = SdTransferTypeNone;
        {
            ULONG before = FakeCommandWrites;
            if (A733IssueRequest(&extension, &request) != STATUS_IO_DEVICE_ERROR ||
                FakeCommandWrites != before) return 32;
        }
        FakeHoldReset = FALSE;
        if (A733IssueBusOperation(&extension, &operation) != STATUS_SUCCESS ||
            extension.ControllerFaulted) return 33;
        assert(FakeCommandWrites == beforeReset);
    }
    memset(&request, 0, sizeof(request));
    request.Type = SdRequestTypeCommandNoTransfer;
    request.Command.ResponseType = SdResponseTypeNone;
    request.Command.TransferType = SdTransferTypeNone;
    if (A733IssueRequest(&extension, &request) != STATUS_PENDING ||
        FakeRegisters[A733_SMHC_CMDR / 4] != (A733_SMHC_CMD_START | A733_SMHC_CMD_SEND_INIT)) return 44;
    FakeRint = A733_SMHC_RINT_COMMAND_DONE;
    if (!PumpInterrupt(&extension, &events, &errors) || events != SDPORT_EVENT_CARD_RESPONSE || errors != 0) return 45;
    A733RequestDpc(&extension, &request, events, errors);
    if (LastCompletedStatus != STATUS_SUCCESS || extension.ActiveRequest != NULL || CompletedCount != 8) return 46;
    {
        int result = TestSingleBlockRead(&extension, ReadEndBeforePio);
        if (result != 0) return 50 + result;
        result = TestSingleBlockRead(&extension, ReadEndAfterPio);
        if (result != 0) return 65 + result;
        result = TestSingleBlockRead(&extension, ReadEndWithEmptyFifo);
        if (result != 0) return 80 + result;
        if (A733ResetHost(&extension) != STATUS_SUCCESS) return 94;
        result = TestSingleBlockRead(&extension, ReadEndWithCrcError);
        if (result != 0) return 95 + result;
    }
    TestFailedPio(PioFifoResetTimeout);
    TestFailedPio(PioRawCrcDuringRead);
    TestFailedPio(PioCrcBetweenCallbacks);
    TestFailedPio(PioMaskedCrcBetweenCallbacks);
    TestFailedPio(PioRawCrcAfterFinalWord);
    TestCmd53Rejection(FALSE);
    TestCmd53Rejection(TRUE);
    TestBufferedCmd53Read(BufferedResponseFirst);
    TestBufferedCmd53Read(BufferedDataEndFirst);
    TestBufferedCmd53Read(BufferedCombined);
    TestBufferedCmd53Read(BufferedShortFifo);
    TestBufferedCmd53Read(BufferedEndWithCrc);
    TestBufferedCmd53Read(BufferedCrcAfterDrain);
    TestBufferedCmd53Read(BufferedTimeoutWithoutDataEnd);
    TestBufferedCmd53Read(BufferedRejectedR5);
    TestBufferedCmd53Write((ULONG)-1);
    TestBufferedCmd53Write(0);
    TestBufferedCmd53Write(64);
    {
        int failures = 0, mode;
        for (mode = EndWithTxReady; mode <= EndWithLastBlock; ++mode)
            failures += TestCmd53WriteEnd((WRITE_END_CASE)mode);
        if (failures) return 121;
        puts("SDPORT CMD53 TX end mock passed: early end, final word, masked CRC and three 512-byte blocks in one command.");
    }
    if (TestInlineWriteDpc()) return 122;
    puts("SDPORT inline TX DPC mock passed: last word, early end, watermark, late CRC and block handoff.");
    TestInlineRequestReuse();
    puts("SDPORT inline reuse mock passed: reset exclusion, command -> partial PIO -> CMD5 in one request object.");
    TestCmd53ReadTail(FALSE, 3);
    TestCmd53ReadTail(TRUE, 3);
    TestCmd53ReadTail(TRUE, 2);
    TestPioBlockWaitBudget(15000, STATUS_PENDING);
    TestPioBlockWaitBudget(15010, STATUS_IO_TIMEOUT);
    TestResetInitializationFailure(A733_SMHC_TMOUT);
    TestResetInitializationFailure(A733_SMHC_WIDTH);
    TestBusWidthReadback();
    TestIdentificationClock();
    TestIdentificationClockReadback();
    TestFirstBusFailure();
    puts("SDPORT bus failure mock passed: ignore transient busy, preserve first failure through reset, clear on initialize.");
    TestCardSelect(0, 0, FALSE, STATUS_SUCCESS, 0);
    TestCardSelect(2, A733_SMHC_STATUS_CARD_BUSY | A733_SMHC_STATUS_DATA_BUSY, FALSE, STATUS_SUCCESS, 10);
    TestCardSelect(20, A733_SMHC_STATUS_DATA_BUSY, FALSE, STATUS_IO_TIMEOUT, 50);
    TestCardSelect(0, 0, TRUE, STATUS_CRC_ERROR, 0);
    TestDirectIo();
    if (TestEnumerationErrors() != 0) return 120;
    puts("SDPORT enumeration mock passed: masked, separately acknowledged, raw and cleared errors; no duplicate completion or carryover.");
    puts("SDPORT PIO fault mock passed: CRC before, during and at end of PIO, stuck FIFO reset, preserved SDIO IRQ and reset before new commands.");
    puts("SDPORT CMD53 R5 mock passed: stale response ignored, rejected read without RX IRQ, rejected write with TX IRQ, preserved SDIO IRQ and host reset recovery.");
    puts("SDPORT CMD53 read tail mock passed: DATA_OVER before and between PIO blocks without RX watermark; truncated tail fails.");
    puts("SDPORT buffered CMD53 read mock passed: interrupt ordering, 3/512 bytes with no FIFO stall, truncation, CRC, timeout and separate DAT1.");
    puts("SDPORT buffered CMD53 write mock passed: 512 bytes with no FIFO stall, DATA_OVER completion, unexpected full FIFO before/within the block.");
    puts("SDPORT reset initialization mock passed: TMOUT and 1-bit width read back before interrupts, mismatches stop I/O until a successful full reset.");
    puts("SDPORT width readback mock passed: busy boundary, rejected width write, preserved card IRQ, and full-reset recovery.");
    puts("SDPORT PIO block wait mock passed: readiness at the shared limit succeeds, later readiness times out after one word.");
    puts("SDPORT reset boundary mock passed: host reset sends no card commands; explicit CCCR reset CMD52 retains wire argument and R5.");
    puts("SDPORT CMD52 mock passed: F0/F1 writes, F1 read, exact CARG, no data phase, R5 status and invalid descriptor rejection.");
    puts("SDPORT identification mock passed: clock on/off, rejection, timeout, IRQ preservation; CMD7 ready, busy, timeout, and latched error.");
    puts("SDPORT mock passed: CMD0 init clocks, R4 response, timeout, multiblock PIO/MPR, data-over, partial-word write, unsupported auto-CMD rejection, host-reset success/timeout, 1/4-bit bus-width programming, CMD53 wire/host consistency, global IRQ gate, masked and combined in-band SDIO IRQ, short CMD53 receive without RX watermark, late end IRQ, truncated FIFO, simultaneous end and CRC error.");
    return 0;
}
