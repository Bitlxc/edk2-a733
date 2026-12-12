#include <ntddk.h>
#include <intrin.h>
#include <sdport.h>
#include "a733_smhc_regs.h"
#include "a733_smhc_protocol.h"

#if defined(_ARM64_)
#pragma intrinsic(_InterlockedCompareExchange, _InterlockedExchange, _InterlockedIncrement, _InterlockedOr)
#endif

#define A733_SMHC_SIGNATURE '1HSA'
#define A733_SMHC_COMMAND_EVENTS (A733_SMHC_RINT_COMMAND_DONE | A733_SMHC_RINT_RESP_ERROR | A733_SMHC_RINT_RESP_CRC_ERROR | A733_SMHC_RINT_RESP_TIMEOUT)
#define A733_SMHC_REQUEST_INTERRUPTS (A733_SMHC_COMMAND_EVENTS | A733_SMHC_RINT_DATA_OVER | A733_SMHC_RINT_TX_REQUEST | A733_SMHC_RINT_RX_REQUEST | A733_SMHC_RINT_ERROR_MASK)
#define A733_SMHC_ALL_KNOWN_EVENTS (A733_SMHC_REQUEST_INTERRUPTS | A733_SMHC_RINT_SDIO_INTERRUPT)
#define A733_SMHC_UPDATE_MAX_US 1000UL
#define A733_SDIO_R5_ERROR_MASK 0xCB00UL
/* Exact SMCV seen on SDC1 in the H/T logs. The vendor v5.3x profile
 * describes a 1 KiB FIFO. Use it for single-block transfers up to 512 bytes. */
#define A733_SMHC_BUFFERED_CMD53_SMCV 0x04050530UL
#define A733_SMHC_BUFFERED_CMD53_MAX 512UL
/* DPC prototype: bound stalling tightly. Longer busy intervals need an
 * asynchronous completion path, not a spin until the card's full timeout. */
#define A733_SMHC_CMD7_POLL_US 5UL
#define A733_SMHC_CMD7_STALL_MAX_US 50UL

typedef enum _A733_SINGLE_READ_PHASE {
    A733SingleReadInactive = 0,
    A733SingleReadWaitingForPio,
    A733SingleReadEndedBeforePio,
    A733SingleReadWaitingForDataEnd,
    A733BufferedReadWaitingForDataEnd,
    A733BufferedReadReady
} A733_SINGLE_READ_PHASE;

typedef enum _A733_WRITE_PHASE {
    A733WriteInactive = 0,
    A733WriteFeeding,
    A733WriteWaitingForDataEnd,
    A733WriteEnded
} A733_WRITE_PHASE;

typedef struct _A733_SMHC_EXTENSION {
    ULONG Signature;
    PHYSICAL_ADDRESS PhysicalBase;
    PVOID RegisterBase;
    ULONG RegisterLength;
    BOOLEAN CrashdumpMode;
    BOOLEAN ControllerFaulted;
    volatile LONG SingleReadPhase;
    volatile LONG WritePhase;
    volatile LONG SelectPending;
    volatile LONG RequestErrors; /* SDPORT error bits, retained through the last PIO callback. */
    BOOLEAN BufferedCmd53;
    BOOLEAN PioReady;
    PUCHAR PioBuffer;
    USHORT PioBlockSize;
    USHORT PioBlockCount;
    SDPORT_TRANSFER_DIRECTION PioDirection;
    /* IssueRequest and RequestDpc share one slot. The ISR never takes this lock. */
    KSPIN_LOCK RequestLock;
    BOOLEAN Resetting;
    BOOLEAN RequestOwned;
    BOOLEAN DpcQueued;
    ULONG QueuedEvents;
    ULONG QueuedErrors;
    PSDPORT_REQUEST volatile ActiveRequest;
    /* KD evidence, reset only on Initialize; not used by the driver. */
    volatile LONG CommandDoneIrqs;
    volatile LONG ErrorIrqs;
    volatile LONG SdioNotifyIrqs;
    volatile LONG FirstBusFailureState; /* 0 empty, 1 writing, 2 ready. */
    SDPORT_BUS_OPERATION_TYPE FirstBusFailureType;
    ULONG FirstBusFailureParameter;
    NTSTATUS FirstBusFailureStatus;
    volatile LONG FirstNoDataFailureState; /* Same publication protocol as FirstBusFailureState. */
    ULONG FirstNoDataFailureIndex;
    ULONG FirstNoDataFailureArgument;
    ULONG FirstNoDataFailureEvents;
    ULONG FirstNoDataFailureErrors;
    NTSTATUS FirstNoDataFailureStatus;
} A733_SMHC_EXTENSION, *PA733_SMHC_EXTENSION;

static __forceinline ULONG
A733ReadRegister(_In_ PA733_SMHC_EXTENSION Extension, _In_ ULONG Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Extension->RegisterBase + Offset));
}

static __forceinline VOID
A733WriteRegister(_In_ PA733_SMHC_EXTENSION Extension, _In_ ULONG Offset, _In_ ULONG Value)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((PUCHAR)Extension->RegisterBase + Offset), Value);
}

/* Stop request I/O without acknowledging a pending card interrupt. */
static VOID
A733FaultDataPath(_In_ PA733_SMHC_EXTENSION Extension)
{
    Extension->ControllerFaulted = TRUE;
    A733WriteRegister(Extension, A733_SMHC_IMASK,
                      A733ReadRegister(Extension, A733_SMHC_IMASK) & ~A733_SMHC_REQUEST_INTERRUPTS);
    InterlockedExchange(&Extension->WritePhase, A733WriteInactive);
}

static ULONG
A733EventsToInterruptMask(_In_ ULONG EventMask)
{
    ULONG mask = 0;

    if (EventMask & SDPORT_EVENT_CARD_RESPONSE) mask |= A733_SMHC_RINT_COMMAND_DONE;
    if (EventMask & SDPORT_EVENT_CARD_RW_END) mask |= A733_SMHC_RINT_DATA_OVER;
    if (EventMask & SDPORT_EVENT_BUFFER_EMPTY) mask |= A733_SMHC_RINT_TX_REQUEST;
    if (EventMask & SDPORT_EVENT_BUFFER_FULL) mask |= A733_SMHC_RINT_RX_REQUEST;
    if (EventMask & SDPORT_EVENT_CARD_INTERRUPT) mask |= A733_SMHC_RINT_SDIO_INTERRUPT;
    if (EventMask & SDPORT_EVENT_ERROR) mask |= A733_SMHC_RINT_ERROR_MASK;
    return mask;
}

static ULONG
A733ErrorsFromInterrupt(_In_ ULONG InterruptStatus)
{
    ULONG errors = 0;

    if (InterruptStatus & A733_SMHC_RINT_RESP_TIMEOUT) errors |= SDPORT_ERROR_CMD_TIMEOUT;
    if (InterruptStatus & A733_SMHC_RINT_RESP_CRC_ERROR) errors |= SDPORT_ERROR_CMD_CRC_ERROR;
    if (InterruptStatus & A733_SMHC_RINT_DATA_TIMEOUT) errors |= SDPORT_ERROR_DATA_TIMEOUT;
    if (InterruptStatus & A733_SMHC_RINT_DATA_CRC_ERROR) errors |= SDPORT_ERROR_DATA_CRC_ERROR;
    /* RESP_ERROR and the v5.3x aggregate bits lack a verified finer mapping. */
    if ((InterruptStatus & A733_SMHC_RINT_ERROR_MASK) != 0 &&
        (errors == 0 || (InterruptStatus & A733_SMHC_RINT_RESP_ERROR) != 0)) {
        errors |= SDPORT_ERROR_UNKNOWN;
    }
    return errors;
}

static BOOLEAN
A733IsBufferedRead(_In_ LONG Phase)
{
    return Phase == A733BufferedReadWaitingForDataEnd || Phase == A733BufferedReadReady;
}

/* Unlike a read tail, a write cannot finish with bytes still owed to the FIFO.
 * Check both the ISR snapshot and raw status before each FIFO access. */
static ULONG
A733RequestErrorsFromInterrupt(_In_ ULONG Raw, _In_ LONG WritePhase)
{
    ULONG errors = A733ErrorsFromInterrupt(Raw);
    if ((Raw & A733_SMHC_RINT_DATA_OVER) && WritePhase == A733WriteFeeding)
        errors |= SDPORT_ERROR_UNKNOWN;
    return errors;
}

static NTSTATUS
A733StatusFromErrors(_In_ ULONG Errors)
{
    if (Errors & (SDPORT_ERROR_CMD_TIMEOUT | SDPORT_ERROR_DATA_TIMEOUT)) return STATUS_IO_TIMEOUT;
    if (Errors & (SDPORT_ERROR_CMD_CRC_ERROR | SDPORT_ERROR_DATA_CRC_ERROR)) return STATUS_CRC_ERROR;
    if (Errors & (SDPORT_ERROR_CMD_INDEX_ERROR | SDPORT_ERROR_CMD_END_BIT_ERROR | SDPORT_ERROR_DATA_END_BIT_ERROR)) return STATUS_DEVICE_PROTOCOL_ERROR;
    return STATUS_IO_DEVICE_ERROR;
}

static NTSTATUS
A733GetSlotCount(_In_ PSD_MINIPORT Miniport, _Out_ PUCHAR SlotCount)
{
    UNREFERENCED_PARAMETER(Miniport);
    *SlotCount = 1;
    return STATUS_SUCCESS;
}

static VOID
A733GetSlotCapabilities(_In_ PVOID PrivateExtension, _Out_ PSDPORT_CAPABILITIES Capabilities)
{
    UNREFERENCED_PARAMETER(PrivateExtension);
    RtlZeroMemory(Capabilities, sizeof(*Capabilities));

    /* Initial profile only claims the single-request PIO path. */
    /* Initial mode: CCU supplies 800 kHz and NTSR 2x mode yields 400 kHz. */
    Capabilities->BaseClockFrequencyKhz = A733_SMHC_BOOT_HZ * 2UL / 1000UL;
    Capabilities->MaximumOutstandingRequests = 1;
    Capabilities->MaximumBlockSize = 512;
    Capabilities->MaximumBlockCount = 512;
    Capabilities->PioTransferMaxThreshold = 512;
    Capabilities->Flags.UsePioForRead = 1;
    Capabilities->Flags.UsePioForWrite = 1;
}

static NTSTATUS
A733Initialize(
    _In_ PVOID PrivateExtension,
    _In_ PHYSICAL_ADDRESS PhysicalBase,
    _In_ PVOID VirtualBase,
    _In_ ULONG Length,
    _In_ BOOLEAN CrashdumpMode
    )
{
    PA733_SMHC_EXTENSION extension = (PA733_SMHC_EXTENSION)PrivateExtension;

    if (extension == NULL || VirtualBase == NULL ||
        PhysicalBase.QuadPart != A733_SMHC1_PHYS_BASE ||
        Length < A733_SMHC1_REG_LENGTH) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(extension, sizeof(*extension));
    KeInitializeSpinLock(&extension->RequestLock);
    extension->Signature = A733_SMHC_SIGNATURE;
    extension->PhysicalBase = PhysicalBase;
    extension->RegisterBase = VirtualBase;
    extension->RegisterLength = Length;
    extension->CrashdumpMode = CrashdumpMode;

    /* Do not alter CCU, reset, or SMHC registers until platform sequencing is verified. */
    return STATUS_SUCCESS;
}

static NTSTATUS
A733ResetController(_In_ PA733_SMHC_EXTENSION Extension)
{
    ULONG spin;
    ULONG control;

    Extension->BufferedCmd53 = FALSE;
    Extension->PioReady = FALSE;
    InterlockedExchange(&Extension->SingleReadPhase, A733SingleReadInactive);
    InterlockedExchange(&Extension->WritePhase, A733WriteInactive);
    InterlockedExchange(&Extension->SelectPending, 0);
    InterlockedExchange(&Extension->RequestErrors, 0);

    /* Controller-only reset. Card reset, if requested by the SD bus owner,
     * is a separate command; do not inject CMD0 or CCCR writes here. */
    A733WriteRegister(Extension, A733_SMHC_IMASK, 0);
    A733WriteRegister(Extension, A733_SMHC_RINT, A733_SMHC_ALL_KNOWN_EVENTS);

    control = A733ReadRegister(Extension, A733_SMHC_GCTRL);
    A733WriteRegister(Extension, A733_SMHC_GCTRL,
                      (control & ~A733_SMHC_GCTRL_INTERRUPT_ENABLE) | A733_SMHC_GCTRL_HW_RESET);
    for (spin = 0; spin < 1000; ++spin) {
        control = A733ReadRegister(Extension, A733_SMHC_GCTRL);
        if ((control & A733_SMHC_GCTRL_HW_RESET) == 0) {
            /* Rebuild the identification state instead of inheriting firmware
             * or relying on the old transfer's settings after a host reset. */
            A733WriteRegister(Extension, A733_SMHC_TMOUT, A733_SMHC_BOOT_TMOUT);
            A733WriteRegister(Extension, A733_SMHC_WIDTH, A733_SMHC_WIDTH_1_BIT);
            if (A733ReadRegister(Extension, A733_SMHC_TMOUT) != A733_SMHC_BOOT_TMOUT ||
                A733ReadRegister(Extension, A733_SMHC_WIDTH) != A733_SMHC_WIDTH_1_BIT) {
                Extension->ControllerFaulted = TRUE;
                return STATUS_IO_DEVICE_ERROR;
            }
            /* PIO only, with the controller-wide interrupt output enabled. */
            A733WriteRegister(Extension, A733_SMHC_RINT, A733_SMHC_ALL_KNOWN_EVENTS);
            A733WriteRegister(Extension, A733_SMHC_GCTRL,
                              (control & ~A733_SMHC_GCTRL_DMA_ENABLE) |
                              A733_SMHC_GCTRL_ACCESS_BY_AHB | A733_SMHC_GCTRL_INTERRUPT_ENABLE);
            Extension->ControllerFaulted = FALSE;
            KeMemoryBarrier();
            return STATUS_SUCCESS;
        }
        SdPortWait(1);
    }

    Extension->ControllerFaulted = TRUE;
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS
A733ResetHost(_In_ PA733_SMHC_EXTENSION Extension)
{
    KIRQL irql;
    NTSTATUS status;

    KeAcquireSpinLock(&Extension->RequestLock, &irql);
    if (Extension->ActiveRequest != NULL || Extension->Resetting) {
        KeReleaseSpinLock(&Extension->RequestLock, irql);
        return STATUS_DEVICE_BUSY;
    }
    Extension->Resetting = TRUE;
    KeReleaseSpinLock(&Extension->RequestLock, irql);

    status = A733ResetController(Extension);

    KeAcquireSpinLock(&Extension->RequestLock, &irql);
    Extension->Resetting = FALSE;
    KeReleaseSpinLock(&Extension->RequestLock, irql);
    return status;
}

static NTSTATUS
A733SetIdentificationClock(_In_ PA733_SMHC_EXTENSION Extension, _In_ ULONG FrequencyKhz)
{
    const ULONG clockFields = A733_SMHC_CLKCR_DIV_MASK | A733_SMHC_CLKCR_LOW_POWER |
                              A733_SMHC_CLKCR_MASK_DAT0 | A733_SMHC_CLKCR_CARD_ON;
    ULONG clk, raw, mask, elapsed;
    NTSTATUS status = STATUS_IO_TIMEOUT;

    /* Platform must provide and own the 800 kHz SMHC module clock and fixed
     * rails. SdPort has not provided a CCU resource; this callback cannot
     * change or verify the parent/dividers, gate/reset, GPIO or PMIC rails. */
    if (FrequencyKhz != 0 && FrequencyKhz != A733_SMHC_BOOT_HZ / 1000UL)
        return STATUS_NOT_SUPPORTED;
    if (Extension->ControllerFaulted) return STATUS_IO_DEVICE_ERROR;
    if (Extension->ActiveRequest != NULL || Extension->PioReady ||
        (A733ReadRegister(Extension, A733_SMHC_CMDR) & A733_SMHC_CMD_START) ||
        (A733ReadRegister(Extension, A733_SMHC_STATUS) &
            (A733_SMHC_STATUS_CARD_BUSY | A733_SMHC_STATUS_DATA_BUSY))) return STATUS_DEVICE_BUSY;

    mask = A733ReadRegister(Extension, A733_SMHC_IMASK);
    /* Identification only: do not run a synchronous update with DAT1 IRQs armed. */
    if (mask & A733_SMHC_RINT_SDIO_INTERRUPT) return STATUS_DEVICE_BUSY;
    A733WriteRegister(Extension, A733_SMHC_IMASK, mask & ~A733_SMHC_REQUEST_INTERRUPTS);
    clk = A733ReadRegister(Extension, A733_SMHC_CLKCR);
    clk &= ~clockFields;
    if (A733ReadRegister(Extension, A733_SMHC_IMASK) & A733_SMHC_REQUEST_INTERRUPTS) goto readback_failed;
    A733WriteRegister(Extension, A733_SMHC_RINT, A733_SMHC_REQUEST_INTERRUPTS);
    if (FrequencyKhz != 0) {
        clk |= A733_SMHC_CLKCR_CARD_ON;
        A733WriteRegister(Extension, A733_SMHC_NTSR,
                          A733ReadRegister(Extension, A733_SMHC_NTSR) | A733_SMHC_NTSR_2X);
        if (!(A733ReadRegister(Extension, A733_SMHC_NTSR) & A733_SMHC_NTSR_2X)) goto readback_failed;
    }
    A733WriteRegister(Extension, A733_SMHC_CLKCR, clk | A733_SMHC_CLKCR_MASK_DAT0);
    if ((A733ReadRegister(Extension, A733_SMHC_CLKCR) & clockFields) !=
        ((clk & clockFields) | A733_SMHC_CLKCR_MASK_DAT0)) goto readback_failed;
    A733WriteRegister(Extension, A733_SMHC_CMDR, A733_SMHC_CMD_START |
                       A733_SMHC_CMD_UPDATE_CLOCK | A733_SMHC_CMD_WAIT_PRE_OVER);
    for (elapsed = 0; elapsed <= A733_SMHC_UPDATE_MAX_US; ++elapsed) {
        if (!(A733ReadRegister(Extension, A733_SMHC_CMDR) & A733_SMHC_CMD_START)) {
            raw = A733ReadRegister(Extension, A733_SMHC_RINT) & A733_SMHC_REQUEST_INTERRUPTS;
            A733WriteRegister(Extension, A733_SMHC_RINT, raw);
            status = (raw & A733_SMHC_RINT_ERROR_MASK)
                ? A733StatusFromErrors(A733ErrorsFromInterrupt(raw)) : STATUS_SUCCESS;
            break;
        }
        if (elapsed != A733_SMHC_UPDATE_MAX_US) SdPortWait(1);
    }
    if (NT_SUCCESS(status)) {
        A733WriteRegister(Extension, A733_SMHC_CLKCR, clk);
        if ((A733ReadRegister(Extension, A733_SMHC_CLKCR) & clockFields) != (clk & clockFields))
            goto readback_failed;
        A733WriteRegister(Extension, A733_SMHC_IMASK, mask);
        if ((A733ReadRegister(Extension, A733_SMHC_IMASK) & A733_SMHC_REQUEST_INTERRUPTS) !=
            (mask & A733_SMHC_REQUEST_INTERRUPTS)) goto readback_failed;
        return STATUS_SUCCESS;
    }
    goto isolate;

readback_failed:
    status = STATUS_IO_DEVICE_ERROR;
isolate:
    /* Best effort: the controller remains faulted until reset. Neither a
     * rejected write nor a failed update proves that the pad clock stopped. */
    A733WriteRegister(Extension, A733_SMHC_IMASK, mask & ~A733_SMHC_REQUEST_INTERRUPTS);
    A733WriteRegister(Extension, A733_SMHC_CLKCR, clk & ~A733_SMHC_CLKCR_CARD_ON);
    Extension->ControllerFaulted = TRUE;
    return status;
}

static NTSTATUS
A733ApplyBusOperation(_In_ PA733_SMHC_EXTENSION extension, _In_ PSDPORT_BUS_OPERATION BusOperation)
{
    if (BusOperation->Type == SdResetHost &&
        BusOperation->Parameters.ResetType == SdResetTypeAll) {
        return A733ResetHost(extension);
    }

    if (BusOperation->Type == SdSetClock) {
        return A733SetIdentificationClock(extension, BusOperation->Parameters.FrequencyKhz);
    }

    if (BusOperation->Type == SdSetBusWidth) {
        ULONG width;
        if (extension->ControllerFaulted) return STATUS_IO_DEVICE_ERROR;
        switch (BusOperation->Parameters.BusWidth) {
        case SdBusWidth1Bit:
            width = A733_SMHC_WIDTH_1_BIT;
            break;
        case SdBusWidth4Bit:
            width = A733_SMHC_WIDTH_4_BIT;
            break;
        default:
            return STATUS_NOT_SUPPORTED;
        }
        if (extension->ActiveRequest != NULL || extension->PioReady ||
            (A733ReadRegister(extension, A733_SMHC_CMDR) & A733_SMHC_CMD_START) ||
            (A733ReadRegister(extension, A733_SMHC_STATUS) &
                (A733_SMHC_STATUS_CARD_BUSY | A733_SMHC_STATUS_DATA_BUSY))) return STATUS_DEVICE_BUSY;
        A733WriteRegister(extension, A733_SMHC_WIDTH, width);
        if (A733ReadRegister(extension, A733_SMHC_WIDTH) != width) {
            /* The bus may have already negotiated the new width with the card. */
            A733FaultDataPath(extension);
            return STATUS_IO_DEVICE_ERROR;
        }
        return STATUS_SUCCESS;
    }

    /* CCU source, rails, signal voltage and partial reset types are not owned yet. */
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS
A733IssueBusOperation(_In_ PVOID PrivateExtension, _In_ PSDPORT_BUS_OPERATION BusOperation)
{
    PA733_SMHC_EXTENSION extension = (PA733_SMHC_EXTENSION)PrivateExtension;
    NTSTATUS status;
    ULONG parameter = 0;

    if (extension == NULL || extension->Signature != A733_SMHC_SIGNATURE ||
        extension->RegisterBase == NULL || BusOperation == NULL) return STATUS_INVALID_PARAMETER;

    status = A733ApplyBusOperation(extension, BusOperation);
    if (!NT_SUCCESS(status) && status != STATUS_DEVICE_BUSY &&
        InterlockedCompareExchange(&extension->FirstBusFailureState, 1, 0) == 0) {
        switch (BusOperation->Type) {
        case SdResetHost: parameter = (ULONG)BusOperation->Parameters.ResetType; break;
        case SdSetClock: parameter = BusOperation->Parameters.FrequencyKhz; break;
        case SdSetVoltage: parameter = (ULONG)BusOperation->Parameters.Voltage; break;
        case SdSetPower: parameter = BusOperation->Parameters.PowerEnabled; break;
        case SdSetBusWidth: parameter = (ULONG)BusOperation->Parameters.BusWidth; break;
        case SdSetBusSpeed: parameter = (ULONG)BusOperation->Parameters.BusSpeed; break;
        case SdSetSignalingVoltage: parameter = (ULONG)BusOperation->Parameters.SignalingVoltage; break;
        default: break;
        }
        extension->FirstBusFailureType = BusOperation->Type;
        extension->FirstBusFailureParameter = parameter;
        extension->FirstBusFailureStatus = status;
        InterlockedExchange(&extension->FirstBusFailureState, 2);
    }
    return status;
}

static BOOLEAN
A733GetCardDetectState(_In_ PVOID PrivateExtension)
{
    UNREFERENCED_PARAMETER(PrivateExtension);
    return TRUE; /* Embedded SDIO device; no mechanical card-detect switch. */
}

static BOOLEAN
A733GetWriteProtectState(_In_ PVOID PrivateExtension)
{
    UNREFERENCED_PARAMETER(PrivateExtension);
    return FALSE;
}

static BOOLEAN
A733Interrupt(
    _In_ PVOID PrivateExtension,
    _Out_ PULONG Events,
    _Out_ PULONG Errors,
    _Out_ PBOOLEAN NotifyCardChange,
    _Out_ PBOOLEAN NotifySdioInterrupt,
    _Out_ PBOOLEAN NotifyTuning
    )
{
    PA733_SMHC_EXTENSION extension = (PA733_SMHC_EXTENSION)PrivateExtension;
    ULONG status;
    ULONG handled;
    LONG phase;
    LONG writePhase;

    *Events = 0;
    *Errors = 0;
    *NotifyCardChange = FALSE;
    *NotifySdioInterrupt = FALSE;
    *NotifyTuning = FALSE;
    if (extension == NULL || extension->Signature != A733_SMHC_SIGNATURE || extension->RegisterBase == NULL) {
        return FALSE;
    }

    status = A733ReadRegister(extension, A733_SMHC_MISTA);
    if (status == 0) return FALSE;
    handled = status & A733_SMHC_ALL_KNOWN_EVENTS;
    if (handled == 0) return FALSE;
    phase = ReadAcquire(&extension->SingleReadPhase);
    writePhase = ReadAcquire(&extension->WritePhase);
    if (((handled & A733_SMHC_RINT_COMMAND_DONE) != 0 && extension->ActiveRequest != NULL) ||
        ((A733IsBufferedRead(phase) || writePhase != A733WriteInactive) &&
         (handled & A733_SMHC_RINT_DATA_OVER) != 0)) {
        /* A completion must not hide a CRC/timeout whose IRQ is masked. */
        handled |= A733ReadRegister(extension, A733_SMHC_RINT) & A733_SMHC_RINT_ERROR_MASK;
    }

    if (status & A733_SMHC_RINT_COMMAND_DONE) {
        *Events |= SDPORT_EVENT_CARD_RESPONSE;
        InterlockedIncrement(&extension->CommandDoneIrqs);
    }
    if (!A733IsBufferedRead(phase)) {
        if (status & A733_SMHC_RINT_TX_REQUEST) *Events |= SDPORT_EVENT_BUFFER_EMPTY;
        if (status & A733_SMHC_RINT_RX_REQUEST) *Events |= SDPORT_EVENT_BUFFER_FULL;
    }
    if (status & A733_SMHC_RINT_SDIO_INTERRUPT) {
        *NotifySdioInterrupt = TRUE;
        InterlockedIncrement(&extension->SdioNotifyIrqs);
    }
    *Errors = A733RequestErrorsFromInterrupt(handled, writePhase);
    if (*Errors != 0) {
        *Events |= SDPORT_EVENT_ERROR;
        InterlockedIncrement(&extension->ErrorIrqs);
        /* Publish before W1C: an earlier completion DPC can run before the
         * error DPC, or StartTransfer can follow a separate command DPC. */
        InterlockedOr(&extension->RequestErrors, (LONG)*Errors);
    }

    /* RINT is W1C. Never clear a pending masked SDIO IRQ while servicing CMD.
     * Acknowledge the old data phase before allowing PIO to complete it. */
    A733WriteRegister(extension, A733_SMHC_RINT, handled);
    if ((handled & A733_SMHC_RINT_DATA_OVER) != 0 && *Errors == 0) {
        if (writePhase != A733WriteInactive) {
            if (InterlockedCompareExchange(&extension->WritePhase, A733WriteEnded,
                                           A733WriteWaitingForDataEnd) == A733WriteWaitingForDataEnd)
                *Events |= SDPORT_EVENT_CARD_RW_END;
            return TRUE;
        }
        phase = InterlockedCompareExchange(&extension->SingleReadPhase,
                                           A733BufferedReadReady, A733BufferedReadWaitingForDataEnd);
        if (phase == A733BufferedReadWaitingForDataEnd) {
            /* The whole block fits the FIFO. SDPORT still sees read-ready. */
            *Events |= SDPORT_EVENT_BUFFER_FULL;
        } else if (phase != A733BufferedReadReady) {
            phase = InterlockedCompareExchange(&extension->SingleReadPhase,
                                               A733SingleReadEndedBeforePio, A733SingleReadWaitingForPio);
            if (phase == A733SingleReadWaitingForPio || phase == A733SingleReadEndedBeforePio) {
                /* The last FIFO contents may not reach the RX watermark. */
                *Events |= SDPORT_EVENT_BUFFER_FULL;
            } else {
                *Events |= SDPORT_EVENT_CARD_RW_END;
            }
        }
    }
    return TRUE; /* Even a suppressed watermark was acknowledged. */
}

#define A733_SMHC_FIFO_POLL_US 10UL
/* Prototype block-wide stall budget. At 400 kHz x 1-bit, a 512-byte
 * payload alone takes 10.24 ms on the wire. This is not a wall-clock
 * deadline or a substitute for asynchronous/DMA transfer. */
#define A733_SMHC_PIO_WAIT_US 15000UL

static ULONG
A733ReadRequestErrors(_In_ PA733_SMHC_EXTENSION Extension)
{
    /* Read hardware first. An intervening ISR publishes before acknowledging. */
    ULONG raw = A733ReadRegister(Extension, A733_SMHC_RINT);
    ULONG errors = A733RequestErrorsFromInterrupt(raw, ReadAcquire(&Extension->WritePhase));
    return errors | (ULONG)ReadAcquire(&Extension->RequestErrors);
}

static NTSTATUS
A733WaitForFifo(_In_ PA733_SMHC_EXTENSION Extension, _In_ BOOLEAN ForRead,
               _Inout_ PULONG RemainingWaitUs)
{
    ULONG status;
    ULONG errors;

    for (;;) {
        status = A733ReadRegister(Extension, A733_SMHC_STATUS);
        errors = A733ReadRequestErrors(Extension);
        if (errors != 0) {
            return A733StatusFromErrors(errors);
        }
        if (ForRead ? ((status & A733_SMHC_STATUS_FIFO_EMPTY) == 0) : ((status & A733_SMHC_STATUS_FIFO_FULL) == 0)) {
            return STATUS_SUCCESS;
        }
        /* For the buffered path the finished read or freshly reset write
         * FIFO can hold the entire block without waiting for the card. */
        if (Extension->BufferedCmd53 ||
            (ForRead && ReadAcquire(&Extension->SingleReadPhase) == A733SingleReadEndedBeforePio &&
             (A733ReadRegister(Extension, A733_SMHC_STATUS) & A733_SMHC_STATUS_FIFO_EMPTY) != 0)) {
            return STATUS_DEVICE_PROTOCOL_ERROR;
        }
        if (*RemainingWaitUs < A733_SMHC_FIFO_POLL_US) return STATUS_IO_TIMEOUT;
        *RemainingWaitUs -= A733_SMHC_FIFO_POLL_US;
        SdPortWait(A733_SMHC_FIFO_POLL_US);
    }
}

static NTSTATUS
A733StartPioTransfer(_In_ PA733_SMHC_EXTENSION Extension, _Inout_ PSDPORT_REQUEST Request,
                     _Inout_ PULONG RemainingWaitUs)
{
    PSDPORT_COMMAND command = &Request->Command;
    PUCHAR buffer;
    ULONG offset;
    ULONG bytes;
    ULONG word;
    ULONG errors;
    NTSTATUS result;
    BOOLEAN read;

    if (command->TransferMethod != SdTransferMethodPio ||
        command->BlockCount == 0 || command->BlockSize == 0 ||
        command->BlockSize > 512 || command->DataBuffer == NULL ||
        (command->TransferDirection != SdTransferDirectionRead &&
         command->TransferDirection != SdTransferDirectionWrite)) {
        return STATUS_NOT_SUPPORTED;
    }

    read = (command->TransferDirection == SdTransferDirectionRead);
    buffer = command->DataBuffer;
    for (offset = 0; offset < command->BlockSize; offset += sizeof(ULONG)) {
        result = A733WaitForFifo(Extension, read, RemainingWaitUs);
        if (!NT_SUCCESS(result)) return result;

        bytes = command->BlockSize - offset;
        if (bytes > sizeof(ULONG)) bytes = sizeof(ULONG);
        if (read) {
            word = A733ReadRegister(Extension, A733_SMHC_FIFO);
            A733SmhcUnpackFifoWord(word, buffer + offset, bytes);
        } else {
            word = A733SmhcPackFifoWord(buffer + offset, bytes);
            /* The final store itself may trigger DATA_OVER. Arm only for
             * the last block, then check for an end since the FIFO poll.
             * Until the store, even a masked DATA_OVER is premature. */
            if (command->BlockCount == 1 && offset + bytes == command->BlockSize &&
                ReadAcquire(&Extension->WritePhase) != A733WriteInactive) {
                ULONG raw;
                if (InterlockedCompareExchange(&Extension->WritePhase, A733WriteWaitingForDataEnd,
                                               A733WriteFeeding) != A733WriteFeeding)
                    return STATUS_IO_DEVICE_ERROR;
                raw = A733ReadRegister(Extension, A733_SMHC_RINT);
                errors = A733RequestErrorsFromInterrupt(raw, A733WriteFeeding) |
                         (ULONG)ReadAcquire(&Extension->RequestErrors);
                if (errors != 0) return A733StatusFromErrors(errors);
                if (ReadAcquire(&Extension->WritePhase) != A733WriteWaitingForDataEnd)
                    return STATUS_IO_DEVICE_ERROR;
            }
            A733WriteRegister(Extension, A733_SMHC_FIFO, word);
        }
    }

    errors = A733ReadRequestErrors(Extension);
    if (errors != 0) return A733StatusFromErrors(errors);

    /* Match the SDPORT multi-block PIO handshake used by the Microsoft host sample. */
    command->BlockCount -= 1;
    if (command->BlockCount != 0) {
        command->DataBuffer += command->BlockSize;
        Request->RequiredEvents |= (read ? SDPORT_EVENT_BUFFER_FULL : SDPORT_EVENT_BUFFER_EMPTY);
        Request->Status = STATUS_MORE_PROCESSING_REQUIRED;
    } else {
        Request->RequiredEvents |= SDPORT_EVENT_CARD_RW_END;
        Request->Status = STATUS_SUCCESS;
    }
    return STATUS_PENDING;
}

static NTSTATUS
A733ClaimRequest(_In_ PA733_SMHC_EXTENSION Extension, _In_ PSDPORT_REQUEST Request)
{
    PSDPORT_COMMAND command = &Request->Command;
    NTSTATUS status = STATUS_SUCCESS;

    KeAcquireSpinLockAtDpcLevel(&Extension->RequestLock);
    if (Extension->Resetting || Extension->ActiveRequest != NULL) {
        status = STATUS_DEVICE_BUSY;
    } else if (Extension->ControllerFaulted) {
        status = STATUS_IO_DEVICE_ERROR;
    } else if (Request->Type == SdRequestTypeStartTransfer) {
        if (!Extension->PioReady || ReadAcquire(&Extension->SingleReadPhase) == A733BufferedReadWaitingForDataEnd)
            status = STATUS_INVALID_DEVICE_STATE;
        else if (command->DataBuffer != Extension->PioBuffer ||
                 command->BlockSize != Extension->PioBlockSize ||
                 command->BlockCount != Extension->PioBlockCount ||
                 command->TransferDirection != Extension->PioDirection ||
                 command->TransferMethod != SdTransferMethodPio)
            status = STATUS_INVALID_PARAMETER;
    } else if (Extension->PioReady) {
        status = STATUS_DEVICE_BUSY;
    }
    if (status == STATUS_SUCCESS) {
        Extension->RequestOwned = TRUE;
        Extension->DpcQueued = FALSE;
        Extension->QueuedEvents = Extension->QueuedErrors = 0;
        Extension->ActiveRequest = Request;
        Extension->PioReady = FALSE;
    }
    KeReleaseSpinLockFromDpcLevel(&Extension->RequestLock);
    return status;
}

static NTSTATUS
A733ResolveRequest(_In_ PA733_SMHC_EXTENSION Extension, _Inout_ PSDPORT_REQUEST Request,
                   _In_ NTSTATUS IssueStatus);

static NTSTATUS
A733IssueRequest(_In_ PVOID PrivateExtension, _In_ PSDPORT_REQUEST Request)
{
    PA733_SMHC_EXTENSION extension = (PA733_SMHC_EXTENSION)PrivateExtension;
    PSDPORT_COMMAND command;
    BOOLEAN responsePresent = FALSE;
    BOOLEAN longResponse = FALSE;
    BOOLEAN responseCrc = FALSE;
    BOOLEAN dataPresent;
    BOOLEAN bufferedRead = FALSE;
    ULONG commandWord;
    ULONG interruptMask;
    ULONG reset;
    ULONG spin;
    ULONG blockBytes;
    NTSTATUS result;

    if (extension == NULL || extension->Signature != A733_SMHC_SIGNATURE ||
        extension->RegisterBase == NULL || Request == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (extension->ControllerFaulted) return STATUS_IO_DEVICE_ERROR;

    if (Request->Type == SdRequestTypeStartTransfer) {
        ULONG remainingWaitUs = A733_SMHC_PIO_WAIT_US;
        result = A733ClaimRequest(extension, Request);
        if (result != STATUS_SUCCESS) return result;
        for (;;) {
            result = A733StartPioTransfer(extension, Request, &remainingWaitUs);
            if (!NT_SUCCESS(result) || Request->Command.BlockCount == 0 ||
                ReadAcquire(&extension->SingleReadPhase) != A733SingleReadEndedBeforePio) break;
            /* No new watermark is guaranteed after DATA_OVER. Drain the
             * buffered tail now; the FIFO helper rejects truncation. */
            Request->RequiredEvents &= ~SDPORT_EVENT_BUFFER_FULL;
        }
        if (NT_SUCCESS(result) && Request->Command.BlockCount == 0 &&
                   (ReadAcquire(&extension->SingleReadPhase) == A733BufferedReadReady ||
                    InterlockedCompareExchange(&extension->SingleReadPhase,
                                               A733SingleReadWaitingForDataEnd,
                                               A733SingleReadWaitingForPio) == A733SingleReadEndedBeforePio)) {
            /* The FIFO is drained and the end IRQ has already been consumed. */
            InterlockedExchange(&extension->SingleReadPhase, A733SingleReadInactive);
            result = STATUS_SUCCESS;
        }
        return A733ResolveRequest(extension, Request, result);
    }

    if (Request->Type != SdRequestTypeCommandNoTransfer &&
        Request->Type != SdRequestTypeCommandWithTransfer) {
        return STATUS_NOT_SUPPORTED;
    }

    command = &Request->Command;
    dataPresent = (Request->Type == SdRequestTypeCommandWithTransfer);
    /* This host does not program the A733 auto-CMD12/CMD23 engine yet. */
    if (command->UseAutoCmd12 || command->UseAutoCmd23) {
        return STATUS_NOT_SUPPORTED;
    }
    if (dataPresent) {
        if ((command->TransferType != SdTransferTypeSingleBlock &&
             command->TransferType != SdTransferTypeMultiBlock &&
             command->TransferType != SdTransferTypeMultiBlockNoStop) ||
            command->TransferMethod != SdTransferMethodPio ||
            command->BlockCount == 0 || command->BlockCount > 512 ||
            command->BlockSize == 0 || command->BlockSize > 512 ||
            command->DataBuffer == NULL ||
            (command->TransferDirection != SdTransferDirectionRead &&
             command->TransferDirection != SdTransferDirectionWrite)) {
            return STATUS_NOT_SUPPORTED;
        }
        blockBytes = (ULONG)command->BlockSize * (ULONG)command->BlockCount;
        if (blockBytes != command->Length) return STATUS_INVALID_PARAMETER;
    } else if (command->TransferType != SdTransferTypeNone &&
               command->TransferType != SdTransferTypeUndefined) {
        return STATUS_INVALID_PARAMETER;
    }

    /* CMD52 carries its byte and write direction in the argument, not
     * through the controller data path. Preserve all argument bits. */
    if (command->Index == 52 && (dataPresent || command->ResponseType != SdResponseTypeR5)) {
        return STATUS_INVALID_PARAMETER;
    }
    if (command->Index == 53 &&
        (!dataPresent || command->ResponseType != SdResponseTypeR5 ||
         !A733SmhcCmd53MatchesTransfer(command->Argument,
                                      command->TransferDirection == SdTransferDirectionWrite,
                                      command->BlockSize, command->BlockCount))) {
        return STATUS_INVALID_PARAMETER;
    }

    switch (command->ResponseType) {
    case SdResponseTypeNone:
        break;
    case SdResponseTypeR1:
    case SdResponseTypeR5:
    case SdResponseTypeR6:
        responsePresent = TRUE;
        responseCrc = TRUE;
        break;
    case SdResponseTypeR3:
    case SdResponseTypeR4:
        responsePresent = TRUE;
        break;
    case SdResponseTypeR1B:
        if (command->Index != 7 || dataPresent || command->Argument == 0)
            return STATUS_NOT_SUPPORTED;
        responsePresent = TRUE;
        responseCrc = TRUE;
        break;
    case SdResponseTypeR2:
        return STATUS_NOT_SUPPORTED; /* Long-response byte ordering is not verified. */
    default:
        return STATUS_NOT_SUPPORTED; /* No general R1b/R5b support yet. */
    }

    if (!A733SmhcBuildCommandWord(command->Index, responsePresent, longResponse,
                                  responseCrc, dataPresent,
                                  dataPresent && command->TransferDirection == SdTransferDirectionWrite,
                                  FALSE, &commandWord)) {
        return STATUS_INVALID_PARAMETER;
    }

    result = A733ClaimRequest(extension, Request);
    if (result != STATUS_SUCCESS) return result;
    extension->BufferedCmd53 = FALSE;

    if (dataPresent) {
        A733WriteRegister(extension, A733_SMHC_GCTRL,
                          A733ReadRegister(extension, A733_SMHC_GCTRL) | A733_SMHC_GCTRL_FIFO_RESET);
        for (spin = 0; spin < 1000; ++spin) {
            reset = A733ReadRegister(extension, A733_SMHC_GCTRL);
            if ((reset & A733_SMHC_GCTRL_FIFO_RESET) == 0) break;
            SdPortWait(1);
        }
        if (spin == 1000) {
            return A733ResolveRequest(extension, Request, STATUS_IO_TIMEOUT);
        }
        A733WriteRegister(extension, A733_SMHC_GCTRL,
                          A733ReadRegister(extension, A733_SMHC_GCTRL) | A733_SMHC_GCTRL_ACCESS_BY_AHB);
        A733WriteRegister(extension, A733_SMHC_BLKSZ, command->BlockSize);
        A733WriteRegister(extension, A733_SMHC_BYTECNT, command->Length);
        extension->BufferedCmd53 = command->Index == 53 &&
            command->BlockCount == 1 && command->Length <= A733_SMHC_BUFFERED_CMD53_MAX &&
            A733ReadRegister(extension, A733_SMHC_SMCV) == A733_SMHC_BUFFERED_CMD53_SMCV;
        bufferedRead = extension->BufferedCmd53 && command->TransferDirection == SdTransferDirectionRead;
    }

    Request->RequiredEvents = SDPORT_EVENT_CARD_RESPONSE;
    if (dataPresent) {
        Request->RequiredEvents |= (command->TransferDirection == SdTransferDirectionRead)
            ? SDPORT_EVENT_BUFFER_FULL : SDPORT_EVENT_BUFFER_EMPTY;
    }
    Request->Status = STATUS_PENDING;

    A733WriteRegister(extension, A733_SMHC_RINT, A733_SMHC_REQUEST_INTERRUPTS);
    InterlockedExchange(&extension->RequestErrors, 0);
    InterlockedExchange(&extension->SelectPending, command->ResponseType == SdResponseTypeR1B);
    InterlockedExchange(&extension->WritePhase,
                        command->Index == 53 && dataPresent && command->TransferDirection == SdTransferDirectionWrite
                            ? A733WriteFeeding : A733WriteInactive);
    InterlockedExchange(&extension->SingleReadPhase, bufferedRead ? A733BufferedReadWaitingForDataEnd :
                        command->Index == 53 && dataPresent && command->TransferDirection == SdTransferDirectionRead
                            ? A733SingleReadWaitingForPio : A733SingleReadInactive);
    A733WriteRegister(extension, A733_SMHC_CARG, command->Argument);
    interruptMask = A733ReadRegister(extension, A733_SMHC_IMASK) | A733_SMHC_COMMAND_EVENTS | A733_SMHC_RINT_ERROR_MASK;
    if (dataPresent) {
        interruptMask |= A733_SMHC_RINT_DATA_OVER;
        if (bufferedRead) {
            interruptMask &= ~(A733_SMHC_RINT_RX_REQUEST | A733_SMHC_RINT_TX_REQUEST);
        } else {
            interruptMask |= command->TransferDirection == SdTransferDirectionRead
                ? A733_SMHC_RINT_RX_REQUEST : A733_SMHC_RINT_TX_REQUEST;
        }
    }
    A733WriteRegister(extension, A733_SMHC_IMASK, interruptMask);
    KeMemoryBarrier();
    A733WriteRegister(extension, A733_SMHC_CMDR, commandWord);
    return A733ResolveRequest(extension, Request, STATUS_PENDING);
}

static VOID
A733GetResponse(_In_ PVOID PrivateExtension, _In_ PSDPORT_COMMAND Command, _Out_ PVOID ResponseBuffer)
{
    PA733_SMHC_EXTENSION extension = (PA733_SMHC_EXTENSION)PrivateExtension;
    ULONG response;

    if (extension == NULL || extension->Signature != A733_SMHC_SIGNATURE ||
        extension->RegisterBase == NULL || Command == NULL || ResponseBuffer == NULL ||
        Command->ResponseType == SdResponseTypeNone ||
        Command->ResponseType == SdResponseTypeUndefined ||
        Command->ResponseType == SdResponseTypeR2) {
        return;
    }

    /* Only short-response types are accepted by IssueRequest; the port provides 4 bytes. */
    response = A733ReadRegister(extension, A733_SMHC_RESP0);
    RtlCopyMemory(ResponseBuffer, &response, sizeof(response));
}

static NTSTATUS
A733FinishCardSelect(_In_ PA733_SMHC_EXTENSION Extension, _Inout_ PULONG Errors)
{
    ULONG elapsed, busy;

    for (elapsed = 0; elapsed <= A733_SMHC_CMD7_STALL_MAX_US; elapsed += A733_SMHC_CMD7_POLL_US) {
        busy = A733ReadRegister(Extension, A733_SMHC_STATUS) &
               (A733_SMHC_STATUS_CARD_BUSY | A733_SMHC_STATUS_DATA_BUSY);
        *Errors |= A733ReadRequestErrors(Extension);
        if (*Errors != 0) return A733StatusFromErrors(*Errors);
        if (busy == 0) return STATUS_SUCCESS;
        if (elapsed != A733_SMHC_CMD7_STALL_MAX_US) SdPortWait(A733_SMHC_CMD7_POLL_US);
    }
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS
A733EvaluateEvents(_In_ PA733_SMHC_EXTENSION extension, _Inout_ PSDPORT_REQUEST Request,
                   _In_ ULONG Events, _Inout_ PULONG Errors)
{
    BOOLEAN cardRejected;

    *Errors |= A733ReadRequestErrors(extension);
    if (*Errors != 0) return A733StatusFromErrors(*Errors);

    /* A rejecting R5 can arrive without a host error or any FIFO-ready IRQ.
     * Only inspect RESP0 on the first response event for this CMD53. */
    cardRejected = Request->Type == SdRequestTypeCommandWithTransfer &&
        Request->Command.Index == 53 && Request->Command.ResponseType == SdResponseTypeR5 &&
        (Events & Request->RequiredEvents & SDPORT_EVENT_CARD_RESPONSE) != 0 &&
        (A733ReadRegister(extension, A733_SMHC_RESP0) & A733_SDIO_R5_ERROR_MASK) != 0;
    if (ReadAcquire(&extension->SingleReadPhase) == A733BufferedReadWaitingForDataEnd)
        Events &= ~SDPORT_EVENT_BUFFER_FULL; /* Only the ISR's DATA_OVER transition grants PIO. */
    if (ReadAcquire(&extension->WritePhase) == A733WriteWaitingForDataEnd)
        Events &= ~SDPORT_EVENT_CARD_RW_END; /* No end observed by the ISR for this write yet. */
    Request->RequiredEvents &= ~Events;
    if (cardRejected) return STATUS_DEVICE_PROTOCOL_ERROR;
    if (Request->RequiredEvents != 0) return STATUS_PENDING;
    if (ReadAcquire(&extension->SelectPending)) return A733FinishCardSelect(extension, Errors);
    return Request->Status == STATUS_MORE_PROCESSING_REQUIRED ? STATUS_MORE_PROCESSING_REQUIRED : STATUS_SUCCESS;
}

/* Only the owner may inspect or change the request. Queue concurrent DPCs
 * until the FIFO, block count, buffer pointer and event mask agree. */
static NTSTATUS
A733ResolveRequest(_In_ PA733_SMHC_EXTENSION Extension, _Inout_ PSDPORT_REQUEST Request,
                   _In_ NTSTATUS IssueStatus)
{
    NTSTATUS status = IssueStatus;
    ULONG events = 0, errors = 0;

    while (status == STATUS_PENDING) {
        KeAcquireSpinLockAtDpcLevel(&Extension->RequestLock);
        if (!Extension->DpcQueued) {
            Extension->RequestOwned = FALSE;
            KeReleaseSpinLockFromDpcLevel(&Extension->RequestLock);
            return STATUS_PENDING;
        }
        events = Extension->QueuedEvents;
        errors = Extension->QueuedErrors;
        Extension->QueuedEvents = Extension->QueuedErrors = 0;
        Extension->DpcQueued = FALSE;
        KeReleaseSpinLockFromDpcLevel(&Extension->RequestLock);
        status = A733EvaluateEvents(Extension, Request, events, &errors);
    }

    KeAcquireSpinLockAtDpcLevel(&Extension->RequestLock);
    errors |= Extension->QueuedErrors | (ULONG)ReadAcquire(&Extension->RequestErrors);
    if (errors && (status == STATUS_SUCCESS || status == STATUS_MORE_PROCESSING_REQUIRED))
        status = A733StatusFromErrors(errors);
    if (status != STATUS_SUCCESS && status != STATUS_MORE_PROCESSING_REQUIRED) {
        if (Request->Type != SdRequestTypeCommandNoTransfer || ReadAcquire(&Extension->SelectPending))
            A733FaultDataPath(Extension);
        InterlockedExchange(&Extension->SingleReadPhase, A733SingleReadInactive);
        if (Request->Type == SdRequestTypeCommandNoTransfer &&
            InterlockedCompareExchange(&Extension->FirstNoDataFailureState, 1, 0) == 0) {
            Extension->FirstNoDataFailureIndex = Request->Command.Index;
            Extension->FirstNoDataFailureArgument = Request->Command.Argument;
            Extension->FirstNoDataFailureEvents = events;
            Extension->FirstNoDataFailureErrors = errors;
            Extension->FirstNoDataFailureStatus = status;
            InterlockedExchange(&Extension->FirstNoDataFailureState, 2);
        }
    }
    InterlockedCompareExchange(&Extension->SingleReadPhase, A733SingleReadInactive,
                               A733SingleReadWaitingForDataEnd);
    InterlockedExchange(&Extension->SelectPending, 0);
    Extension->PioReady =
        (Request->Type == SdRequestTypeCommandWithTransfer && status == STATUS_SUCCESS) ||
        (Request->Type == SdRequestTypeStartTransfer && status == STATUS_MORE_PROCESSING_REQUIRED);
    if (Extension->PioReady) {
        Extension->PioBuffer = Request->Command.DataBuffer;
        Extension->PioBlockSize = Request->Command.BlockSize;
        Extension->PioBlockCount = Request->Command.BlockCount;
        Extension->PioDirection = Request->Command.TransferDirection;
    } else {
        InterlockedExchange(&Extension->WritePhase, A733WriteInactive);
    }
    Request->RequiredEvents = 0;
    Request->Status = status;
    Extension->ActiveRequest = NULL;
    Extension->RequestOwned = FALSE;
    Extension->DpcQueued = FALSE;
    Extension->QueuedEvents = Extension->QueuedErrors = 0;
    KeReleaseSpinLockFromDpcLevel(&Extension->RequestLock);

    /* A synchronous issue failure is returned, never completed twice.
     * SDPORT may reuse Request inline; no access after completion. */
    if (IssueStatus == STATUS_PENDING || status == STATUS_SUCCESS) SdPortCompleteRequest(Request, status);
    return IssueStatus == STATUS_PENDING ? STATUS_PENDING : status;
}

static VOID
A733RequestDpc(_In_ PVOID PrivateExtension, _Inout_ PSDPORT_REQUEST Request,
               _In_ ULONG Events, _In_ ULONG Errors)
{
    PA733_SMHC_EXTENSION extension = (PA733_SMHC_EXTENSION)PrivateExtension;
    BOOLEAN own = FALSE;

    if (extension == NULL || Request == NULL || extension->Signature != A733_SMHC_SIGNATURE) return;
    KeAcquireSpinLockAtDpcLevel(&extension->RequestLock);
    if (extension->ActiveRequest == Request) {
        extension->QueuedEvents |= Events;
        extension->QueuedErrors |= Errors;
        extension->DpcQueued = TRUE;
        if (!extension->RequestOwned) {
            extension->RequestOwned = TRUE;
            own = TRUE;
        }
    }
    KeReleaseSpinLockFromDpcLevel(&extension->RequestLock);
    if (own) (void)A733ResolveRequest(extension, Request, STATUS_PENDING);
}

static VOID
A733ToggleEvents(_In_ PVOID PrivateExtension, _In_ ULONG EventMask, _In_ BOOLEAN Enable)
{
    PA733_SMHC_EXTENSION extension = (PA733_SMHC_EXTENSION)PrivateExtension;
    ULONG mask;
    ULONG value;

    if (extension == NULL || extension->Signature != A733_SMHC_SIGNATURE || extension->RegisterBase == NULL) return;
    mask = A733EventsToInterruptMask(EventMask);
    if (A733IsBufferedRead(ReadAcquire(&extension->SingleReadPhase))) {
        /* For this command DATA_OVER implements BUFFER_FULL, not RW_END. */
        mask &= ~(A733_SMHC_RINT_RX_REQUEST | A733_SMHC_RINT_TX_REQUEST | A733_SMHC_RINT_DATA_OVER);
        if (EventMask & SDPORT_EVENT_BUFFER_FULL) mask |= A733_SMHC_RINT_DATA_OVER;
    }
    if (Enable && extension->ControllerFaulted) mask &= ~A733_SMHC_REQUEST_INTERRUPTS;
    if (mask == 0) return;
    value = A733ReadRegister(extension, A733_SMHC_IMASK);
    value = Enable ? (value | mask) : (value & ~mask);
    A733WriteRegister(extension, A733_SMHC_IMASK, value);
}

static VOID
A733ClearEvents(_In_ PVOID PrivateExtension, _In_ ULONG EventMask)
{
    PA733_SMHC_EXTENSION extension = (PA733_SMHC_EXTENSION)PrivateExtension;
    ULONG mask;

    if (extension == NULL || extension->Signature != A733_SMHC_SIGNATURE || extension->RegisterBase == NULL) return;
    mask = A733EventsToInterruptMask(EventMask);
    /* Only the ISR may acknowledge in-flight errors, after latching them.
     * This includes the gap between command completion and StartTransfer. */
    if (extension->ActiveRequest != NULL || extension->PioReady)
        mask &= ~A733_SMHC_RINT_ERROR_MASK;
    if (A733IsBufferedRead(ReadAcquire(&extension->SingleReadPhase)) ||
        ReadAcquire(&extension->WritePhase) != A733WriteInactive)
        mask &= ~A733_SMHC_RINT_DATA_OVER;
    if (mask != 0) A733WriteRegister(extension, A733_SMHC_RINT, mask);
}

static VOID A733SaveContext(_In_ PVOID PrivateExtension)
{
    UNREFERENCED_PARAMETER(PrivateExtension);
}

static VOID A733RestoreContext(_In_ PVOID PrivateExtension)
{
    UNREFERENCED_PARAMETER(PrivateExtension);
}

static VOID A733Cleanup(_In_ PSD_MINIPORT Miniport)
{
    UNREFERENCED_PARAMETER(Miniport);
}

NTSTATUS
DriverEntry(_In_ PVOID DriverObject, _In_ PVOID RegistryPath)
{
    SDPORT_INITIALIZATION_DATA initializationData;

    RtlZeroMemory(&initializationData, sizeof(initializationData));
    initializationData.StructureSize = sizeof(initializationData);
    initializationData.GetSlotCount = A733GetSlotCount;
    initializationData.GetSlotCapabilities = A733GetSlotCapabilities;
    initializationData.Initialize = A733Initialize;
    initializationData.IssueBusOperation = A733IssueBusOperation;
    initializationData.GetCardDetectState = A733GetCardDetectState;
    initializationData.GetWriteProtectState = A733GetWriteProtectState;
    initializationData.Interrupt = A733Interrupt;
    initializationData.IssueRequest = A733IssueRequest;
    initializationData.GetResponse = A733GetResponse;
    initializationData.RequestDpc = A733RequestDpc;
    initializationData.ToggleEvents = A733ToggleEvents;
    initializationData.ClearEvents = A733ClearEvents;
    initializationData.SaveContext = A733SaveContext;
    initializationData.RestoreContext = A733RestoreContext;
    initializationData.Cleanup = A733Cleanup;
    initializationData.PrivateExtensionSize = sizeof(A733_SMHC_EXTENSION);
    initializationData.CrashdumpSupported = FALSE;

    return SdPortInitialize(DriverObject, RegistryPath, &initializationData);
}
