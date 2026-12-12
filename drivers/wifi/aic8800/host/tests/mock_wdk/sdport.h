#ifndef A733_TEST_SDPORT_H
#define A733_TEST_SDPORT_H
#include <ntddk.h>
#define SDPORT_EVENT_CARD_RESPONSE 0x00000001UL
#define SDPORT_EVENT_CARD_RW_END 0x00000002UL
#define SDPORT_EVENT_BUFFER_EMPTY 0x00000010UL
#define SDPORT_EVENT_BUFFER_FULL 0x00000020UL
#define SDPORT_EVENT_CARD_INTERRUPT 0x00000100UL
#define SDPORT_EVENT_ERROR 0x00008000UL
#define SDPORT_ERROR_CMD_TIMEOUT 0x00000001UL
#define SDPORT_ERROR_CMD_CRC_ERROR 0x00000002UL
#define SDPORT_ERROR_CMD_END_BIT_ERROR 0x00000004UL
#define SDPORT_ERROR_CMD_INDEX_ERROR 0x00000008UL
#define SDPORT_ERROR_DATA_TIMEOUT 0x00000010UL
#define SDPORT_ERROR_DATA_CRC_ERROR 0x00000020UL
#define SDPORT_ERROR_DATA_END_BIT_ERROR 0x00000040UL
#define SDPORT_ERROR_UNKNOWN 0x80000000UL
#define SDPORT_MAX_RESPONSE_LENGTH 16
struct _SD_MINIPORT { int unused; };
typedef struct _SD_MINIPORT SD_MINIPORT, *PSD_MINIPORT;
typedef enum { SdResponseTypeUndefined=0, SdResponseTypeNone, SdResponseTypeR1,
    SdResponseTypeR1B, SdResponseTypeR2, SdResponseTypeR3, SdResponseTypeR4,
    SdResponseTypeR5, SdResponseTypeR5B, SdResponseTypeR6 } SDPORT_RESPONSE_TYPE;
typedef enum { SdTransferTypeUndefined=0, SdTransferTypeNone, SdTransferTypeSingleBlock,
    SdTransferTypeMultiBlock, SdTransferTypeMultiBlockNoStop } SDPORT_TRANSFER_TYPE;
typedef enum { SdTransferDirectionUndefined=0, SdTransferDirectionRead,
    SdTransferDirectionWrite } SDPORT_TRANSFER_DIRECTION;
typedef enum { SdTransferMethodUndefined=0, SdTransferMethodPio,
    SdTransferMethodSgDma } SDPORT_TRANSFER_METHOD;
typedef enum { SdRequestTypeUnspecified=0, SdRequestTypeCommandNoTransfer,
    SdRequestTypeCommandWithTransfer, SdRequestTypeStartTransfer } SDPORT_REQUEST_TYPE;
typedef struct _SDPORT_COMMAND {
    UCHAR Index;
    int Type;
    int Class;
    SDPORT_RESPONSE_TYPE ResponseType;
    SDPORT_TRANSFER_TYPE TransferType;
    SDPORT_TRANSFER_DIRECTION TransferDirection;
    SDPORT_TRANSFER_METHOD TransferMethod;
    ULONG Argument;
    BOOLEAN UseAutoCmd12, UseAutoCmd23;
    USHORT BlockSize, BlockCount;
    ULONG Length;
    PUCHAR DataBuffer;
} SDPORT_COMMAND, *PSDPORT_COMMAND;
typedef struct _SDPORT_REQUEST {
    SDPORT_REQUEST_TYPE Type;
    SDPORT_COMMAND Command;
    ULONG RequiredEvents;
    NTSTATUS Status;
} SDPORT_REQUEST, *PSDPORT_REQUEST;
typedef enum { SdBusOperationUndefined=0, SdResetHw, SdResetHost, SdSetClock, SdSetVoltage, SdSetPower, SdSetBusWidth, SdSetBusSpeed, SdSetSignalingVoltage, SdSetDriveStrength, SdSetDriverType, SdSetPresetValue, SdSetBlockGapInterrupt, SdExecuteTuning } SDPORT_BUS_OPERATION_TYPE;
typedef enum { SdResetTypeUndefined=0, SdResetTypeAll, SdResetTypeCmd, SdResetTypeDat } SDPORT_RESET_TYPE;
typedef enum { SdBusWidthUndefined=0, SdBusWidth1Bit=1, SdBusWidth4Bit=4, SdBusWidth8Bit=8 } SDPORT_BUS_WIDTH;
typedef enum { SdBusSpeedUndefined=0, SdBusSpeedNormal, SdBusSpeedHigh, SdBusSpeedSDR12, SdBusSpeedSDR25, SdBusSpeedSDR50, SdBusSpeedDDR50, SdBusSpeedSDR104, SdBusSpeedHS200, SdBusSpeedHS400 } SDPORT_BUS_SPEED;
typedef struct _SDPORT_BUS_OPERATION {
    SDPORT_BUS_OPERATION_TYPE Type;
    union { SDPORT_RESET_TYPE ResetType; SDPORT_BUS_WIDTH BusWidth; ULONG FrequencyKhz; SDPORT_BUS_SPEED BusSpeed;
        ULONG Voltage, SignalingVoltage; BOOLEAN PowerEnabled; } Parameters;
} SDPORT_BUS_OPERATION, *PSDPORT_BUS_OPERATION;
typedef struct _SDPORT_CAPABILITIES {
    UCHAR SpecVersion, MaximumOutstandingRequests;
    USHORT MaximumBlockSize, MaximumBlockCount;
    ULONG BaseClockFrequencyKhz, TuningTimerCountInSeconds, DmaDescriptorSize;
    ULONG AlignmentRequirement, PioTransferMaxThreshold;
    struct { ULONG BusWidth8Bit:1; ULONG Reserved:31; } Supported;
    struct { ULONG UsePioForRead:1; ULONG UsePioForWrite:1; ULONG Reserved:30; } Flags;
} SDPORT_CAPABILITIES, *PSDPORT_CAPABILITIES;
typedef struct _SDPORT_INITIALIZATION_DATA {
    ULONG StructureSize;
    PVOID GetSlotCount, GetSlotCapabilities, Interrupt, IssueRequest, GetResponse;
    PVOID RequestDpc, ToggleEvents, ClearEvents, SaveContext, RestoreContext;
    PVOID Initialize, IssueBusOperation, GetCardDetectState, GetWriteProtectState;
    PVOID PowerControlCallback, Cleanup;
    ULONG PrivateExtensionSize;
    BOOLEAN CrashdumpSupported;
} SDPORT_INITIALIZATION_DATA, *PSDPORT_INITIALIZATION_DATA;
typedef struct _SCATTER_GATHER_LIST SCATTER_GATHER_LIST, *PSCATTER_GATHER_LIST;
NTSTATUS SdPortInitialize(PVOID driver, PVOID registry, PSDPORT_INITIALIZATION_DATA data);
VOID SdPortCompleteRequest(PSDPORT_REQUEST request, NTSTATUS status);
#endif
