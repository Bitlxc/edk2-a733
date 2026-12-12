#include "aic_sdio_probe.h"
#include "aic_wificx_scan.h"
#include "aic_wificx_connect.h"
#include "aic_u02_assets.h"
#include "../boot_protocol/aic_d80_firmware.h"
#include "../aic_sdio_cis.h"
#include <stdio.h>

#define CHECK(Condition) do { if (!(Condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #Condition); return 1; \
} } while (0)
#define BUS_CONTEXT ((PVOID)(ULONG_PTR)0x1000)
#define PDO ((PDEVICE_OBJECT)(ULONG_PTR)0x2000)
#define LOWER ((PDEVICE_OBJECT)(ULONG_PTR)0x3000)

static NTSTATUS OpenStatus;
static NTSTATUS InitStatus;
static ULONG OpenCount, InitCount, CloseCount, RequestCount;
static ULONG FaultAt, PendingAt, R5Error, CisPointer;
static ULONG ExpectedSdioFlags = SDIO_FLAG_DO_NOT_MANAGE_IO_ENABLE;
static BOOLEAN BadLength, NoInit, PacketWrong;
static BOOLEAN NoFunctionManfid, NoCommonManfid, ShortManfid, WrongManfid, EndlessCis;
static const ULONG CommonCis = 0x12300;
static UCHAR FunctionNumber;
static SDBUS_FUNCTION_TYPE FunctionType;

static const WCHAR Fn1Id[] = L"SD\\VID_C8A1&PID_0082\0";
static const WCHAR Fn2Id[] = L"SD\\VID_C8A1&PID_0182\0";
static const WCHAR *HardwareIds;
static ULONG HardwareIdsBytes, HardwareIdQueries;
static NTSTATUS HardwareIdsStatus;

static NTSTATUS
MockGetDeviceProperty(PDEVICE_OBJECT Device, DEVICE_REGISTRY_PROPERTY Property, ULONG Capacity,
                    PVOID Buffer, PULONG Bytes)
{
    ++HardwareIdQueries;
    if (Device != PDO || Property != DevicePropertyHardwareID) PacketWrong = TRUE;
    if (!NT_SUCCESS(HardwareIdsStatus)) return HardwareIdsStatus;
    *Bytes = HardwareIdsBytes;
    if (Capacity < *Bytes) return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(Buffer, HardwareIds, *Bytes);
    return STATUS_SUCCESS;
}

static BOOLEAN
MockEqualUnicodeString(PCUNICODE_STRING First, PCUNICODE_STRING Second, BOOLEAN Insensitive)
{
    if (!Insensitive) PacketWrong = TRUE;
    return First->Length == Second->Length &&
        _wcsnicmp(First->Buffer, Second->Buffer, First->Length / sizeof(WCHAR)) == 0;
}

/* Resolve the WDK dllimport calls to local mocks in the x64 test executable. */
NTSTATUS (*__imp_IoGetDeviceProperty)(PDEVICE_OBJECT, DEVICE_REGISTRY_PROPERTY, ULONG, PVOID, PULONG) =
    MockGetDeviceProperty;
BOOLEAN (*__imp_RtlEqualUnicodeString)(PCUNICODE_STRING, PCUNICODE_STRING, BOOLEAN) = MockEqualUnicodeString;

static VOID
MockClose(PVOID Context)
{
    if (Context != BUS_CONTEXT) PacketWrong = TRUE;
    ++CloseCount;
}

static NTSTATUS
MockInit(PVOID Context, PSDBUS_INTERFACE_PARAMETERS Parameters)
{
    ++InitCount;
    if (Context != BUS_CONTEXT || Parameters->Size != sizeof(*Parameters) ||
        Parameters->SdioFlags != ExpectedSdioFlags ||
        Parameters->TargetObject != LOWER || Parameters->DeviceGeneratesInterrupts ||
        Parameters->CallbackAtDpcLevel || Parameters->CallbackRoutine != NULL ||
        Parameters->CallbackRoutineContext != NULL) PacketWrong = TRUE;
    return InitStatus;
}

NTSTATUS
SdBusOpenInterface(PDEVICE_OBJECT Pdo, PSDBUS_INTERFACE_STANDARD Bus, USHORT Size, USHORT Version)
{
    ++OpenCount;
    if (Pdo != PDO || Size != sizeof(*Bus) || Version != SDBUS_INTERFACE_VERSION) PacketWrong = TRUE;
    Bus->Context = BUS_CONTEXT;
    Bus->InterfaceDereference = MockClose;
    if (!NoInit) Bus->InitializeInterface = MockInit;
    return OpenStatus;
}

typedef struct _IO_STEP {
    UCHAR Command; /* Zero denotes GET block length; 0xFF denotes SET. */
    ULONG Argument;
    ULONG Response;
} IO_STEP;

static const IO_STEP *IoSteps;
static ULONG IoStepCount;
static PMDL ExpectedMdl;
static ULONG ExpectedLength;
static SD_TRANSFER_DIRECTION ExpectedDirection;
static SD_TRANSFER_TYPE ExpectedTransferType;
static BOOLEAN ShortTransfer;
static const UCHAR *RxFixture;
static size_t RxFixtureBytes;
static USHORT MockBlockSize = 512;
static BOOLEAN IgnoreBlockSizeSet;
static const UCHAR ReadReply[] = {
    20, 0, 0x11, 0, 1, 4, 0, 0, 0, 0, 8, 0, 0xAD, 0xDE, 0xAD, 0xDE,
    0x00, 0x00, 0x50, 0x40, 0x00, 0x00, 0x07, 0x00
};

static NTSTATUS
MockIoRequest(PSDBUS_REQUEST_PACKET Packet)
{
    const IO_STEP *step;
    const SDCMD_DESCRIPTOR *descriptor = &Packet->Parameters.DeviceCommand.CmdDesc;

    if (RequestCount > IoStepCount) return STATUS_INVALID_PARAMETER;
    step = &IoSteps[RequestCount - 1];
    if (step->Command == 0 || step->Command == 0xFF) {
        const BOOLEAN set = step->Command == 0xFF;
        if (Packet->RequestFunction != (set ? SDRF_SET_PROPERTY : SDRF_GET_PROPERTY) ||
            Packet->Parameters.GetSetProperty.Property != SDP_FUNCTION_BLOCK_LENGTH ||
            Packet->Parameters.GetSetProperty.Length != sizeof(MockBlockSize) ||
            Packet->Parameters.GetSetProperty.Buffer == NULL) return STATUS_INVALID_PARAMETER;
        if (RequestCount == FaultAt) return STATUS_IO_TIMEOUT;
        if (set) {
            if (*(USHORT *)Packet->Parameters.GetSetProperty.Buffer != 512) return STATUS_INVALID_PARAMETER;
            if (!IgnoreBlockSizeSet) MockBlockSize = 512;
        } else {
            *(USHORT *)Packet->Parameters.GetSetProperty.Buffer = MockBlockSize;
        }
        return STATUS_SUCCESS;
    }
    if (Packet->RequestFunction != SDRF_DEVICE_COMMAND ||
        Packet->Parameters.DeviceCommand.Argument != step->Argument ||
        descriptor->Cmd != step->Command || descriptor->CmdClass != SDCC_STANDARD ||
        descriptor->ResponseType != SDRT_5) return STATUS_INVALID_PARAMETER;
    if (step->Command == SDCMD_IO_RW_DIRECT) {
        const SD_TRANSFER_DIRECTION direction = (step->Argument & 0x80000000U) ? SDTD_WRITE : SDTD_READ;
        if (descriptor->TransferDirection != direction || descriptor->TransferType != SDTT_CMD_ONLY ||
            Packet->Parameters.DeviceCommand.Mdl != NULL || Packet->Parameters.DeviceCommand.Length != 0) {
            return STATUS_INVALID_PARAMETER;
        }
    } else {
        if (descriptor->TransferDirection != ExpectedDirection || descriptor->TransferType != ExpectedTransferType ||
            Packet->Parameters.DeviceCommand.Mdl != ExpectedMdl ||
            Packet->Parameters.DeviceCommand.Length != ExpectedLength) return STATUS_INVALID_PARAMETER;
        if (RequestCount == FaultAt) return STATUS_IO_TIMEOUT;
        if (ExpectedDirection == SDTD_READ) {
            void *buffer = MmGetMdlVirtualAddress(ExpectedMdl);
            RtlZeroMemory(buffer, ExpectedLength);
            if (RxFixture != NULL) {
                if (RxFixtureBytes > ExpectedLength) return STATUS_INVALID_PARAMETER;
                RtlCopyMemory(buffer, RxFixture, RxFixtureBytes);
            } else if (ExpectedLength >= sizeof(ReadReply)) {
                RtlCopyMemory(buffer, ReadReply, sizeof(ReadReply));
            }
        }
        Packet->Information = ShortTransfer ? ExpectedLength - 1 : ExpectedLength;
    }
    if (RequestCount == FaultAt) return STATUS_IO_TIMEOUT;
    Packet->ResponseLength = BadLength ? 2 : sizeof(ULONG);
    Packet->ResponseData.AsULONG[0] = R5Error | step->Response;
    return STATUS_SUCCESS;
}

NTSTATUS
SdBusSubmitRequest(PVOID Context, PSDBUS_REQUEST_PACKET Packet)
{
    const ULONG offsets[4] = { 0, 9, 10, 11 };
    const UCHAR tuple[] = { 0x00, 0x99, 1, 0xEE, 0x20, 4, 0xA1, 0xC8, 0x82, 0x00 };
    const ULONG tupleOffsets[] = { 0, 1, 2, 4, 5, 6, 7, 8, 9 };
    ULONG index, expected, argument, offset;
    UCHAR value;
    ++RequestCount;
    if (Context != BUS_CONTEXT || Packet->Flags != 0 || Packet->Information != 0 ||
        Packet->ResponseLength != 0 || Packet->ResponseData.AsULONG[0] != 0) PacketWrong = TRUE;
    if (RequestCount == PendingAt) return STATUS_PENDING;
    if (IoSteps != NULL) {
        NTSTATUS status = MockIoRequest(Packet);
        if (status == STATUS_INVALID_PARAMETER) PacketWrong = TRUE;
        return status;
    }
    if (RequestCount == FaultAt) return STATUS_IO_TIMEOUT;
    if (RequestCount <= 2) {
        expected = (RequestCount == 1) ? SDP_FUNCTION_TYPE : SDP_FUNCTION_NUMBER;
        if (Packet->RequestFunction != SDRF_GET_PROPERTY ||
            Packet->Parameters.GetSetProperty.Property != (SDBUS_PROPERTY)expected ||
            Packet->Parameters.GetSetProperty.Buffer == NULL) {
            PacketWrong = TRUE;
            return STATUS_INVALID_PARAMETER;
        }
        if (RequestCount == 1 && Packet->Parameters.GetSetProperty.Length == sizeof(FunctionType)) {
            *(SDBUS_FUNCTION_TYPE *)Packet->Parameters.GetSetProperty.Buffer = FunctionType;
        } else if (RequestCount == 2 && Packet->Parameters.GetSetProperty.Length == sizeof(FunctionNumber)) {
            *(UCHAR *)Packet->Parameters.GetSetProperty.Buffer = FunctionNumber;
        } else {
            PacketWrong = TRUE;
            return STATUS_INVALID_PARAMETER;
        }
        return STATUS_SUCCESS;
    }
    index = RequestCount - 3;
    if (index < RTL_NUMBER_OF(offsets)) {
        argument = ((ULONG)FunctionNumber * 0x100UL + offsets[index]) << 9;
        value = (index == 0) ? 0x07 : (UCHAR)(CisPointer >> ((index - 1) * 8));
    } else if (EndlessCis) {
        argument = (CisPointer + index - 4) << 9;
        value = 0;
    } else if (NoFunctionManfid && index <= 7) {
        if (index == 4) {
            argument = CisPointer << 9;
            value = 0xFF;
        } else {
            argument = (index + 4) << 9;
            value = (UCHAR)(CommonCis >> ((index - 5) * 8));
        }
    } else {
        index -= NoFunctionManfid ? 8 : 4;
        if (index >= RTL_NUMBER_OF(tupleOffsets)) {
            PacketWrong = TRUE;
            return STATUS_INVALID_PARAMETER;
        }
        offset = tupleOffsets[index];
        argument = ((NoFunctionManfid ? CommonCis : CisPointer) + offset) << 9;
        value = tuple[offset];
        if (NoFunctionManfid && NoCommonManfid && offset == 0) value = 0xFF;
        if (ShortManfid && offset == 5) value = 3;
        if (WrongManfid && offset == 8) value = 0x83;
        if (offset == 9) value = NoFunctionManfid ? 0 : FunctionNumber - 1;
    }
    if (Packet->RequestFunction != SDRF_DEVICE_COMMAND ||
        Packet->Parameters.DeviceCommand.Argument != argument ||
        Packet->Parameters.DeviceCommand.CmdDesc.Cmd != SDCMD_IO_RW_DIRECT ||
        Packet->Parameters.DeviceCommand.CmdDesc.CmdClass != SDCC_STANDARD ||
        Packet->Parameters.DeviceCommand.CmdDesc.TransferDirection != SDTD_READ ||
        Packet->Parameters.DeviceCommand.CmdDesc.TransferType != SDTT_CMD_ONLY ||
        Packet->Parameters.DeviceCommand.CmdDesc.ResponseType != SDRT_5 ||
        Packet->Parameters.DeviceCommand.Mdl != NULL || Packet->Parameters.DeviceCommand.Length != 0) {
        PacketWrong = TRUE;
        return STATUS_INVALID_PARAMETER;
    }
    Packet->ResponseLength = BadLength ? 2 : sizeof(ULONG);
    Packet->ResponseData.AsULONG[0] = R5Error | value;
    return STATUS_SUCCESS;
}

static VOID
ExpectIo(const IO_STEP *Steps, ULONG Count, PMDL Mdl, ULONG Length,
         SD_TRANSFER_DIRECTION Direction, SD_TRANSFER_TYPE TransferType)
{
    IoSteps = Steps;
    IoStepCount = Count;
    ExpectedMdl = Mdl;
    ExpectedLength = Length;
    ExpectedDirection = Direction;
    ExpectedTransferType = TransferType;
    RequestCount = 0;
}

static int
TestPdoIdentity(AIC_SDIO_PROBE_CONTEXT *Probe)
{
    static const WCHAR compatibleOnly[] = L"SD\\CLASS_07\0";
    static const WCHAR suffix[] = L"SD\\VID_C8A1&PID_00820\0";
    static const WCHAR multiple[] = L"SD\\VID_0000&PID_0000\0SD\\VID_c8a1&PID_0082\0";
    static const WCHAR malformed[] = L"SD\\VID_c8a1&PID_0082\0\0EXTRA\0";
    static const struct {
        const WCHAR *Ids;
        ULONG Bytes;
        NTSTATUS Status;
    } cases[] = {
        { Fn1Id, sizeof(Fn1Id), STATUS_SUCCESS },
        { multiple, sizeof(multiple), STATUS_SUCCESS },
        { Fn2Id, sizeof(Fn2Id), STATUS_NO_SUCH_DEVICE },
        { compatibleOnly, sizeof(compatibleOnly), STATUS_NO_SUCH_DEVICE },
        { suffix, sizeof(suffix), STATUS_NO_SUCH_DEVICE },
        { Fn1Id, sizeof(Fn1Id) - sizeof(WCHAR), STATUS_DEVICE_PROTOCOL_ERROR },
        { Fn1Id, sizeof(Fn1Id) - 1, STATUS_DEVICE_PROTOCOL_ERROR },
        { malformed, sizeof(malformed), STATUS_DEVICE_PROTOCOL_ERROR },
    };
    AIC_SDIO_PROBE_RESULT result;
    ULONG i;

    FunctionNumber = 1;
    for (i = 0; i < RTL_NUMBER_OF(cases); ++i) {
        HardwareIds = cases[i].Ids;
        HardwareIdsBytes = cases[i].Bytes;
        HardwareIdQueries = RequestCount = 0;
        CHECK(AicSdioProbeVerifyPdo(Probe, 1, &result) == cases[i].Status);
        CHECK(RequestCount == 2 && HardwareIdQueries == 1);
        CHECK(result.Manfid == (NT_SUCCESS(cases[i].Status) ? AIC8800D80_FN1_ID : 0));
        CHECK(Probe->VerifiedManfid == result.Manfid);
    }
    FunctionNumber = 2;
    HardwareIds = Fn2Id;
    HardwareIdsBytes = sizeof(Fn2Id);
    HardwareIdQueries = RequestCount = 0;
    CHECK(AicSdioProbeVerifyPdo(Probe, 2, &result) == STATUS_SUCCESS && result.Manfid == AIC8800D80_FN2_ID);
    CHECK(RequestCount == 2 && HardwareIdQueries == 1 && result.Stage == AicSdioProbeComplete);
    HardwareIdQueries = RequestCount = 0;
    CHECK(AicSdioProbeVerifyPdo(Probe, 1, &result) == STATUS_NO_SUCH_DEVICE && Probe->VerifiedManfid == 0);
    CHECK(RequestCount == 2 && HardwareIdQueries == 0 && result.Stage == AicSdioGetFunctionNumber);
    RequestCount = 0;
    HardwareIdsStatus = STATUS_ACCESS_DENIED;
    CHECK(AicSdioProbeVerifyPdo(Probe, 2, &result) == STATUS_ACCESS_DENIED && Probe->VerifiedManfid == 0);
    CHECK(RequestCount == 2 && HardwareIdQueries == 1 && result.Stage == AicSdioGetHardwareIds);
    HardwareIdsStatus = STATUS_SUCCESS;
    CHECK(!PacketWrong);
    return 0;
}

static int
TestFifo(AIC_SDIO_PROBE_CONTEXT *Probe)
{
    static const IO_STEP txRead[] = { {0, 0, 0}, {52, 0x10000600, 1}, {53, 0x98002001, 0} };
    static const IO_STEP txBlock[] = { {0, 0, 0}, {52, 0x10000600, 2}, {53, 0x98002003, 0} };
    static const IO_STEP noCredit[] = { {0, 0, 0}, {52, 0x10000600, 0} };
    static const IO_STEP rxBlock[] = { {0, 0, 0}, {53, 0x18001E02, 0} };
    static const IO_STEP rxByte[] = { {53, 0x10001E00, 0} };
    static const IO_STEP rxShort[] = { {52, 0x10000800, 0x78}, {52, 0x10000A00, 6}, {53, 0x10001E18, 0} };
    static const UCHAR readHeader[] = {0x10, 0x00, 0x11, 0xD5, 0, 0, 0, 0, 0, 4, 1, 0, 100, 0, 4, 0};
    UCHAR storage[AIC_D80_BOOT_MAX_TX + 1], chunk[AIC_D80_BOOT_CHUNK_SIZE];
    AIC_D80_BOOT_REQUEST read = { AicD80ReadWord, 0x40500000, 0, 0, NULL, 0 };
    AIC_D80_BOOT_REQUEST block = { AicD80WriteBlock, 0x00120000, 0, 0, chunk, sizeof(chunk) };
    AIC_D80_IO_RESULT io;
    AIC_D80_RX_INDICATION indication;
    AIC_D80_BOOT_REPLY reply;
    AIC_SDIO_PROBE_RESULT identity;
    MDL mdl = {0};

    mdl.StartVa = storage;
    mdl.ByteOffset = 1;
    mdl.MdlFlags = MDL_SOURCE_IS_NONPAGED_POOL;
    mdl.ByteCount = 512;
    RequestCount = 0;
    CHECK(AicSdioD80SendBootCommand(Probe, &read, &mdl, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(AicSdioD80ReceiveBootFrames(Probe, &mdl, FALSE, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(AicSdioD80ReadRxIndication(Probe, &indication) == STATUS_INVALID_DEVICE_STATE && RequestCount == 0);
    FunctionNumber = 2;
    HardwareIds = Fn2Id;
    HardwareIdsBytes = sizeof(Fn2Id);
    CHECK(AicSdioProbeVerifyPdo(Probe, 2, &identity) == STATUS_SUCCESS);
    RequestCount = 0;
    CHECK(AicSdioD80SendBootCommand(Probe, &read, &mdl, &io) == STATUS_INVALID_DEVICE_STATE && RequestCount == 0);
    FunctionNumber = 1;
    HardwareIds = Fn1Id;
    HardwareIdsBytes = sizeof(Fn1Id);
    CHECK(AicSdioProbeVerifyPdo(Probe, 1, &identity) == STATUS_SUCCESS);
    RequestCount = 0;
    HardwareIds = Fn2Id;
    CHECK(AicSdioProbeVerifyPdo(Probe, 1, &identity) == STATUS_NO_SUCH_DEVICE);
    RequestCount = 0;
    CHECK(AicSdioD80SendBootCommand(Probe, &read, &mdl, &io) == STATUS_INVALID_DEVICE_STATE && RequestCount == 0);
    HardwareIds = Fn1Id;
    CHECK(AicSdioProbeVerifyPdo(Probe, 1, &identity) == STATUS_SUCCESS);

    ExpectIo(txRead, RTL_NUMBER_OF(txRead), &mdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
    mdl.Next = &mdl;
    CHECK(AicSdioD80SendBootCommand(Probe, &read, &mdl, &io) == STATUS_INVALID_PARAMETER);
    mdl.Next = NULL;
    mdl.MdlFlags = 0;
    CHECK(AicSdioD80ReceiveBootFrames(Probe, &mdl, FALSE, &io) == STATUS_INVALID_PARAMETER);
    mdl.MdlFlags = MDL_SOURCE_IS_NONPAGED_POOL;
    mdl.ByteCount = 513;
    CHECK(AicSdioD80SendBootCommand(Probe, &read, &mdl, &io) == STATUS_INVALID_PARAMETER);
    CHECK(AicSdioD80ReceiveBootFrames(Probe, &mdl, FALSE, &io) == STATUS_INVALID_PARAMETER);
    CHECK(AicSdioD80ReceiveBootFrames(Probe, &mdl, TRUE, &io) == STATUS_INVALID_PARAMETER && RequestCount == 0);
    mdl.ByteCount = 512;
    MockBlockSize = 256;
    CHECK(AicSdioD80SendBootCommand(Probe, &read, &mdl, &io) == STATUS_DEVICE_NOT_READY);
    CHECK(RequestCount == 1 && io.Stage == AicD80IoBlockSize && io.BlockSize == 256);
    MockBlockSize = 512;
    ExpectIo(noCredit, RTL_NUMBER_OF(noCredit), &mdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80SendBootCommand(Probe, &read, &mdl, &io) == STATUS_DEVICE_NOT_READY);
    CHECK(RequestCount == 2 && io.Stage == AicD80IoTxCredits && io.TxCredits == 0);
    mdl.ByteCount = sizeof(storage) - 1;
    ExpectIo(txRead, 2, &mdl, mdl.ByteCount, SDTD_WRITE, SDTT_MULTI_BLOCK_NO_CMD12);
    CHECK(AicSdioD80SendBootCommand(Probe, &block, &mdl, &io) == STATUS_DEVICE_NOT_READY);
    CHECK(RequestCount == 2 && io.TxCredits == 1);
    memset(chunk, 0xAC, sizeof(chunk));
    ExpectIo(txBlock, RTL_NUMBER_OF(txBlock), &mdl, mdl.ByteCount, SDTD_WRITE, SDTT_MULTI_BLOCK_NO_CMD12);
    CHECK(AicSdioD80SendBootCommand(Probe, &block, &mdl, &io) == STATUS_SUCCESS);
    CHECK(RequestCount == 3 && io.TxCredits == 2 && io.BytesTransferred == 1536 && io.Argument == 0x98002003);
    CHECK(memcmp(storage + 1 + 24, chunk, sizeof(chunk)) == 0 && storage[sizeof(storage) - 1] == 0);

    memset(storage, 0xAA, sizeof(storage));
    mdl.ByteCount = 512;
    ExpectIo(txRead, RTL_NUMBER_OF(txRead), &mdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80SendBootCommand(Probe, &read, &mdl, &io) == STATUS_SUCCESS && RequestCount == 3);
    CHECK(io.Stage == AicD80IoComplete && io.Argument == 0x98002001 && io.BytesTransferred == 512);
    CHECK(storage[0] == 0xAA && memcmp(storage + 1, readHeader, sizeof(readHeader)) == 0 && storage[512] == 0);
    RequestCount = 0;
    FaultAt = 3;
    CHECK(AicSdioD80SendBootCommand(Probe, &read, &mdl, &io) == STATUS_IO_TIMEOUT && RequestCount == 3);
    CHECK(io.Stage == AicD80IoFifo && io.Argument == 0x98002001 && io.BytesTransferred == 0);
    FaultAt = 0;

    ExpectIo(rxByte, RTL_NUMBER_OF(rxByte), &mdl, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ReceiveBootFrames(Probe, &mdl, FALSE, &io) == STATUS_SUCCESS && RequestCount == 1);
    CHECK(io.Argument == 0x10001E00 && io.BytesTransferred == 512);
    RequestCount = 0;
    R5Error = 0x200;
    CHECK(AicSdioD80ReceiveBootFrames(Probe, &mdl, FALSE, &io) == STATUS_DEVICE_PROTOCOL_ERROR);
    CHECK(RequestCount == 1 && io.LastR5 == 0x200 && io.Stage == AicD80IoFifo);
    R5Error = 0;
    RequestCount = 0;
    ShortTransfer = TRUE;
    CHECK(AicSdioD80ReceiveBootFrames(Probe, &mdl, FALSE, &io) == STATUS_IO_DEVICE_ERROR);
    CHECK(RequestCount == 1 && io.BytesTransferred == 511 && io.Stage == AicD80IoFifo);
    ShortTransfer = FALSE;
    mdl.ByteCount = 1024;
    ExpectIo(rxBlock, RTL_NUMBER_OF(rxBlock), &mdl, 1024, SDTD_READ, SDTT_MULTI_BLOCK_NO_CMD12);
    CHECK(AicSdioD80ReceiveBootFrames(Probe, &mdl, TRUE, &io) == STATUS_SUCCESS && RequestCount == 2);

    ExpectIo(rxShort, RTL_NUMBER_OF(rxShort), &mdl, 24, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ReadRxIndication(Probe, &indication) == STATUS_SUCCESS && RequestCount == 2);
    CHECK(indication.Bytes == sizeof(ReadReply) && !indication.BlockMode && indication.ByteLengthWords == 6);
    mdl.ByteCount = indication.Bytes;
    CHECK(AicSdioD80ReceiveBootFrames(Probe, &mdl, indication.BlockMode, &io) == STATUS_SUCCESS && RequestCount == 3);
    CHECK(AicD80ParseBootReply(&read, storage + 1, io.BytesTransferred, &reply) == AicD80Ok && reply.Word == 0x70000);
    IoSteps = NULL;
    CHECK(!PacketWrong);
    return 0;
}

static int
TestRuntimeRxFifo(AIC_SDIO_PROBE_CONTEXT *Probe)
{
    static const IO_STEP rxBlock[] = { {52, 0x10000800, 1}, {0, 0, 0}, {53, 0x18001E01, 0} };
    static const IO_STEP txBlock[] = { {0, 0, 0}, {52, 0x10000600, 1}, {53, 0x98002001, 0} };
    static const IO_STEP noCredit[] = { {0, 0, 0}, {52, 0x10000600, 0} };
    static const UCHAR ids[] = {0x7C, 0x81, 0x6A, 0x74, 0x01, 0x05};
    static const UCHAR lengths[] = {2, 64, 16, 6, 0, 28};
    static const UCHAR payloads[][64] = {
        {1, 0x20}, {3, 'U', '0', '2'}, {1, 2, 3, 4}, {0x02, 0x23, 0x45, 0x67, 0x89, 0xAB}, {0},
        {1, 2, 3, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0x12, 0x34, 0, 0, 0x56, 0x78, 0, 0, 0, 0, 0, 0, 8, 0, 2}
    };
    const size_t confirmation = 64 + 8 + sizeof(ReadReply); /* data, print, unrelated config */
    UCHAR fixture[512], storage[512], tx[512];
    AIC_D80_RUNTIME_HANDSHAKE handshake;
    AIC_D80_FMAC_BOOT boot = {0};
    AIC_D80_RX_INDICATION indication;
    AIC_D80_IO_RESULT io;
    MDL mdl = {0};
    MDL txMdl = {0};
    size_t i, ignored, span, offset;
    ULONG scenario;

    mdl.StartVa = storage;
    mdl.MdlFlags = MDL_SOURCE_IS_NONPAGED_POOL;
    txMdl.StartVa = tx;
    txMdl.ByteCount = sizeof(tx);
    txMdl.MdlFlags = MDL_SOURCE_IS_NONPAGED_POOL;
    boot.Phase = AicD80FmacAwaitingRuntime;
    CHECK(AicD80RuntimeBegin(&handshake, &boot) == AicD80Ok);
    ExpectIo(noCredit, RTL_NUMBER_OF(noCredit), &txMdl, sizeof(tx), SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80SendRuntimeCommand(Probe, &handshake, &txMdl, &io) == STATUS_DEVICE_NOT_READY);
    CHECK(RequestCount == 2 && io.Stage == AicD80IoTxCredits && !handshake.Pending);
    for (i = 0; i < RTL_NUMBER_OF(ids); ++i) {
        ExpectIo(txBlock, RTL_NUMBER_OF(txBlock), &txMdl, sizeof(tx), SDTD_WRITE, SDTT_SINGLE_BLOCK);
        CHECK(AicSdioD80SendRuntimeCommand(Probe, &handshake, &txMdl, &io) == STATUS_SUCCESS);
        CHECK(RequestCount == 3 && io.BytesTransferred == sizeof(tx) && tx[8] == ids[i] - 1 && tx[9] == 0);
        CHECK(AicSdioD80SendRuntimeCommand(Probe, &handshake, &txMdl, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == 3);
        RtlZeroMemory(fixture, sizeof(fixture));
        fixture[0] = 3; /* ALIGN(3 + 60, 4) == 64. */
        fixture[64] = 3;
        fixture[66] = 0x13; /* Print: four-byte header + ALIGN(3, 4). */
        RtlCopyMemory(fixture + 72, ReadReply, sizeof(ReadReply));
        if (i == 0) {
            RxFixture = fixture;
            RxFixtureBytes = sizeof(fixture);
            ExpectIo(rxBlock, RTL_NUMBER_OF(rxBlock), &mdl, sizeof(storage), SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicSdioD80ReadRxIndication(Probe, &indication) == STATUS_SUCCESS);
            mdl.ByteCount = indication.Bytes;
            CHECK(AicSdioD80ReceiveRuntimeConfirmation(Probe, &handshake, &indication, &mdl, &io) == STATUS_NO_MORE_ENTRIES);
            CHECK(RequestCount == 3 && io.BytesTransferred == sizeof(storage));
            CHECK(handshake.Pending && handshake.Phase == AicD80RuntimeNeedStackStart);
        }
        fixture[confirmation] = (UCHAR)(12 + lengths[i]);
        fixture[confirmation + 2] = 0x91;
        fixture[confirmation + 4] = ids[i];
        fixture[confirmation + 10] = lengths[i];
        RtlCopyMemory(fixture + confirmation + 16, payloads[i], lengths[i]);
        span = 16 + ((lengths[i] + 3U) & ~(size_t)3U);
        if (i == 0) {
            CHECK(AicD80FindRuntimeReply(AicD80RuntimeStackStart, fixture, confirmation + span - 1,
                                         &offset, &ignored) == AicD80Truncated && ignored == 0);
            RtlCopyMemory(fixture + confirmation + span, fixture + confirmation, span);
            CHECK(AicD80FindRuntimeReply(AicD80RuntimeStackStart, fixture, sizeof(fixture),
                                         &offset, &ignored) == AicD80Malformed && ignored == 0);
            RtlZeroMemory(fixture + confirmation + span, span);
            fixture[confirmation + span] = 0xFF;
            fixture[confirmation + span + 1] = 0xFF;
            CHECK(AicD80FindRuntimeReply(AicD80RuntimeStackStart, fixture, sizeof(fixture),
                                         &offset, &ignored) == AicD80Truncated && ignored == 0);
            RtlZeroMemory(fixture + confirmation + span, span);
        }
        RxFixture = fixture;
        RxFixtureBytes = sizeof(fixture);
        ExpectIo(rxBlock, RTL_NUMBER_OF(rxBlock), &mdl, sizeof(storage), SDTD_READ, SDTT_SINGLE_BLOCK);
        CHECK(AicSdioD80ReadRxIndication(Probe, &indication) == STATUS_SUCCESS && RequestCount == 1);
        CHECK(indication.Bytes == sizeof(storage) && indication.BlockMode);
        mdl.ByteCount = indication.Bytes;
        CHECK(AicSdioD80ReceiveRuntimeConfirmation(Probe, &handshake, &indication, &mdl, &io) == STATUS_SUCCESS);
        CHECK(RequestCount == 3 && io.BytesTransferred == sizeof(storage));
    }
    RxFixture = NULL;
    RxFixtureBytes = 0;
    IoSteps = NULL;
    CHECK(handshake.Phase == AicD80RuntimeControlConfirmed && !handshake.Pending);
    CHECK(handshake.Version.LmacVersion == 0x04030201U && handshake.Version.MaxInterfaces == 2);
    CHECK(handshake.Firmware.FirmwareVersionLength == 3 && handshake.Identity.MacAddress[5] == 0xAB);
    for (scenario = 0; scenario < 6; ++scenario) {
        boot.Phase = AicD80FmacAwaitingRuntime;
        CHECK(AicD80RuntimeBegin(&handshake, &boot) == AicD80Ok);
        ExpectIo(txBlock, RTL_NUMBER_OF(txBlock), &txMdl, sizeof(tx), SDTD_WRITE, SDTT_SINGLE_BLOCK);
        FaultAt = scenario == 0 ? 3 : 0;
        ShortTransfer = scenario == 1;
        CHECK(AicSdioD80SendRuntimeCommand(Probe, &handshake, &txMdl, &io) ==
              (scenario == 0 ? STATUS_IO_TIMEOUT : scenario == 1 ? STATUS_IO_DEVICE_ERROR : STATUS_SUCCESS));
        CHECK(RequestCount == 3);
        FaultAt = 0;
        ShortTransfer = FALSE;
        if (scenario == 2 || scenario == 3 || scenario == 5) {
            ExpectIo(rxBlock, RTL_NUMBER_OF(rxBlock), &mdl, sizeof(storage), SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicSdioD80ReadRxIndication(Probe, &indication) == STATUS_SUCCESS);
            mdl.ByteCount = indication.Bytes - 1;
            CHECK(AicSdioD80ReceiveRuntimeConfirmation(Probe, &handshake, &indication, &mdl, &io) == STATUS_INVALID_PARAMETER);
            CHECK(RequestCount == 1 && handshake.Pending);
            mdl.ByteCount = indication.Bytes;
            ShortTransfer = scenario == 2;
            if (scenario == 3) {
                fixture[0] = 0xFF;
                fixture[1] = 0xFF;
                RxFixture = fixture;
                RxFixtureBytes = sizeof(fixture);
            } else if (scenario == 5) {
                /* A stack-start CFM and a delayed DBG_BINDING_IND in one FIFO read. */
                RtlZeroMemory(fixture, sizeof(fixture));
                fixture[0] = 14;
                fixture[2] = 0x11;
                fixture[4] = 0x7C;
                fixture[10] = 2;
                fixture[16] = 1;
                fixture[20] = 12;
                fixture[22] = 0x11;
                fixture[24] = 0x17;
                fixture[25] = 4;
                RxFixture = fixture;
                RxFixtureBytes = sizeof(fixture);
            }
            CHECK(AicSdioD80ReceiveRuntimeConfirmation(Probe, &handshake, &indication, &mdl, &io) ==
                  (scenario == 2 ? STATUS_IO_DEVICE_ERROR : STATUS_DEVICE_PROTOCOL_ERROR));
            CHECK(RequestCount == 3);
            ShortTransfer = FALSE;
            RxFixture = NULL;
            RxFixtureBytes = 0;
        } else if (scenario == 4) {
            static const IO_STEP idle[] = { {52, 0x10000800, 0} };
            ExpectIo(idle, RTL_NUMBER_OF(idle), NULL, 0, SDTD_READ, SDTT_CMD_ONLY);
            CHECK(AicSdioD80ReadRxIndication(Probe, &indication) == STATUS_NO_MORE_ENTRIES);
            CHECK(RequestCount == 1 && handshake.Pending);
            AicD80RuntimeAbort(&handshake); /* Caller deadline expires. */
        }
        CHECK(handshake.Phase == AicD80RuntimeFailed && !handshake.Pending);
        RequestCount = 0;
        CHECK(AicSdioD80SendRuntimeCommand(Probe, &handshake, &txMdl, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == 0);
    }
    IoSteps = NULL;
    puts("D80 runtime TX/RX FIFO mock passed: six exchanges, credit wait, unrelated traffic, delayed binding rejection and no replay after failure.");
    return 0;
}

typedef struct _D0_TEST_ENV {
    ULONGLONG Now;
    ULONG ClockReads;
    ULONG ExpireOnRead;
    ULONG RxLoans;
    PMDL RxMdl;
} D0_TEST_ENV;

static ULONGLONG D0TestClock(PVOID Context)
{
    D0_TEST_ENV *env = Context;
    ++env->ClockReads;
    return env->ClockReads == env->ExpireOnRead ? 100 : env->Now;
}

static PMDL D0TestGetRxMdl(PVOID Context, ULONG Bytes)
{
    D0_TEST_ENV *env = Context;
    ++env->RxLoans;
    return Bytes == MmGetMdlByteCount(env->RxMdl) ? env->RxMdl : NULL;
}

typedef struct _ROM_TEST_ENV {
    ULONGLONG Now;
    ULONGLONG ExpireAt;
    ULONG ClockReads, ExpireOnRead;
    MDL Tx, Rx;
    UCHAR TxBuffer[AIC_D80_BOOT_MAX_TX];
    UCHAR RxBuffer[1024];
    ULONG ConnectReports;
    USHORT ConnectStatus;
    UCHAR ConnectIe;
    UCHAR RawReports, RawMarker[2];
    size_t RawBytes[2];
    ULONG ScanReports;
    BOOLEAN ScanReportWrong;
    UCHAR ScanFrame[39];
    size_t ScanFrameBytes;
    AIC_D80_OPEN_TARGET ScanTarget;
    BOOLEAN ScanHasOpenTarget;
} ROM_TEST_ENV;

typedef struct _ROM_F0_MOCK {
    ULONG Calls;
    ULONG RequestsAtCall;
    ULONG R5;
    UCHAR ResponseBytes;
    NTSTATUS Status;
} ROM_F0_MOCK;

static NTSTATUS MockConfigureF0(PVOID Context, ULONG *R5, UCHAR *ResponseBytes)
{
    ROM_F0_MOCK *mock = Context;
    ++mock->Calls;
    mock->RequestsAtCall = RequestCount;
    *R5 = mock->R5;
    *ResponseBytes = mock->ResponseBytes;
    return mock->Status;
}

static ULONGLONG RomTestClock(PVOID Context)
{
    ROM_TEST_ENV *env = Context;
    ++env->ClockReads;
    if (env->ClockReads == env->ExpireOnRead) env->Now = env->ExpireAt;
    return env->Now;
}

static PMDL RomTestTx(PVOID Context, ULONG Bytes)
{
    ROM_TEST_ENV *env = Context;
    if (Bytes > sizeof(env->TxBuffer)) return NULL;
    env->Tx.ByteCount = Bytes;
    return &env->Tx;
}

static PMDL RomTestRx(PVOID Context, ULONG Bytes)
{
    ROM_TEST_ENV *env = Context;
    if (Bytes > sizeof(env->RxBuffer)) return NULL;
    env->Rx.ByteCount = Bytes;
    return &env->Rx;
}

static VOID RomTestReportScan(PVOID Context, const AIC_D80_SCAN_RESULT *Result)
{
    ROM_TEST_ENV *env = Context;
    ++env->ScanReports;
    env->ScanFrameBytes = AicD80CopyScanFrame(Result, env->ScanFrame, sizeof(env->ScanFrame));
    env->ScanHasOpenTarget = (BOOLEAN)AicD80OpenTargetFromScan(Result, 1, &env->ScanTarget);
    if (Result->FrequencyMhz != 2412 || Result->Bssid[0] != 2 || Result->VifIndex != 1 ||
        Result->SsidBytes != 1 || Result->Ssid[0] != 'A' || Result->IeBytes != 3 ||
        Result->Ies[2] != 'A' || Result->RssiDbm != -51) env->ScanReportWrong = TRUE;
}

static uint32_t RomTestLinkQuality(PVOID Context, int16_t RssiDbm)
{
    UNREFERENCED_PARAMETER(Context);
    return RssiDbm == -51 ? 70U : 101U;
}

static VOID RomTestReportConnect(PVOID Context, const AIC_D80_OPEN_LINK *Link)
{
    ROM_TEST_ENV *env = Context;
    ++env->ConnectReports;
    env->ConnectStatus = Link->StatusCode;
    env->ConnectIe = Link->ResponseIeBytes ? Link->ResponseIes[0] : 0;
}

static VOID RomTestReportRawData(PVOID Context, const uint8_t *Frame, size_t Bytes)
{
    ROM_TEST_ENV *env = Context;
    if (env->RawReports < RTL_NUMBER_OF(env->RawBytes)) {
        env->RawMarker[env->RawReports] = Frame[Bytes - 1];
        env->RawBytes[env->RawReports] = Bytes;
    }
    ++env->RawReports;
}

int TestNetCxSdioTx(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline,
                    AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetTxMdl,
                    void *Context, void (*Expect)(void *, BOOLEAN));
int TestNetCxSdioRx(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline,
                    AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                    void *Context, void (*Expect)(void *, UCHAR, BOOLEAN));
int TestNetCxDataRound(AIC_D80_RUNTIME_D0 *Run);

typedef struct _NETCX_RX_TEST {
    ROM_TEST_ENV *Env;
    UCHAR *Packets;
} NETCX_RX_TEST;

static ULONGLONG NetCxRxClock(void *Context)
{
    return RomTestClock(((NETCX_RX_TEST *)Context)->Env);
}

static PMDL NetCxRxMdl(void *Context, ULONG Bytes)
{
    return RomTestRx(((NETCX_RX_TEST *)Context)->Env, Bytes);
}

static VOID ExpectNetCxRx(void *Context, UCHAR Marker, BOOLEAN Disconnect)
{
    static const IO_STEP steps[] = {{52, 0x10000800, 1}, {0, 0, 0}, {53, 0x18001E01, 0}};
    NETCX_RX_TEST *test = Context;
    test->Packets[60 + 24 + 8] = Marker;
    RxFixture = test->Packets;
    RxFixtureBytes = Disconnect ? 216 : 192;
    ExpectIo(steps, RTL_NUMBER_OF(steps), &test->Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
}

static VOID ExpectNetCxTx(void *Context, BOOLEAN Ready)
{
    static const IO_STEP waiting[] = {{0, 0, 0}, {52, 0x10000600, 2}};
    static const IO_STEP ready[] = {{0, 0, 0}, {52, 0x10000600, 3}, {53, 0x98002001, 0}};
    ROM_TEST_ENV *env = Context;
    ExpectIo(Ready ? ready : waiting, Ready ? RTL_NUMBER_OF(ready) : RTL_NUMBER_OF(waiting),
             &env->Tx, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
}

static int TestOpenEthernetSend(AIC_D80_RUNTIME_D0 *Run, ROM_TEST_ENV *Env, ULONGLONG Deadline)
{
    static const IO_STEP waiting[] = {{0, 0, 0}, {52, 0x10000600, 2}};
    static const IO_STEP ready[] = {{0, 0, 0}, {52, 0x10000600, 3}, {53, 0x98002003, 0}};
    AIC_D80_RUNTIME_D0 connected = *Run;
    AIC_D80_IO_RESULT io;
    UCHAR frame[1514] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    MDL tx = Env->Tx;
    PMDL mdl = &tx;

    tx.ByteCount = 1536;
    RtlCopyMemory(frame + 6, Run->Lmac.Mac, 6);
    frame[12] = 8; frame[13] = 6; frame[14] = 0xAB;
    CHECK(Run->ConnectApIndex == 7 && Run->ConnectQos == 1);
    RequestCount = 0;
    CHECK(AicSdioD80OpenEthernetSend(Run, Env->Now, RomTestClock, Env, frame, sizeof(frame), mdl, &io) == STATUS_IO_TIMEOUT);
    CHECK(RequestCount == 0);
    ExpectIo(waiting, RTL_NUMBER_OF(waiting), mdl, 1536, SDTD_WRITE, SDTT_MULTI_BLOCK_NO_CMD12);
    CHECK(AicSdioD80OpenEthernetSend(Run, Deadline, RomTestClock, Env, frame, sizeof(frame), mdl, &io) == STATUS_PENDING);
    CHECK(RequestCount == 2 && io.TxCredits == 2 && io.BytesTransferred == 0);
    {
        const ULONGLONG now = Env->Now;
        const ULONGLONG expireAt = Env->ExpireAt;
        const ULONG expireOnRead = Env->ExpireOnRead;
        Env->ExpireOnRead = Env->ClockReads + 3;
        Env->ExpireAt = Deadline;
        ExpectIo(ready, RTL_NUMBER_OF(ready), mdl, 1536, SDTD_WRITE, SDTT_MULTI_BLOCK_NO_CMD12);
        CHECK(AicSdioD80OpenEthernetSend(Run, Deadline, RomTestClock, Env, frame, sizeof(frame), mdl, &io) == STATUS_IO_TIMEOUT);
        CHECK(RequestCount == 2 && io.TxCredits == 3 && io.BytesTransferred == 0 && Run->ConnectPhase == AicD80ConnectComplete);
        Env->Now = now;
        Env->ExpireAt = expireAt;
        Env->ExpireOnRead = expireOnRead;
    }
    ExpectIo(ready, RTL_NUMBER_OF(ready), mdl, 1536, SDTD_WRITE, SDTT_MULTI_BLOCK_NO_CMD12);
    CHECK(AicSdioD80OpenEthernetSend(Run, Deadline, RomTestClock, Env, frame, sizeof(frame), mdl, &io) == STATUS_SUCCESS);
    CHECK(RequestCount == 3 && io.TxCredits == 3 && io.BytesTransferred == 1536);
    CHECK(Env->TxBuffer[2] == 1 && Env->TxBuffer[27] == 0 && Env->TxBuffer[28] == 1 &&
          Env->TxBuffer[29] == 7 && Env->TxBuffer[32] == 0xAB);
    ExpectIo(ready, RTL_NUMBER_OF(ready), mdl, 1536, SDTD_WRITE, SDTT_MULTI_BLOCK_NO_CMD12);
    ShortTransfer = TRUE;
    CHECK(AicSdioD80OpenEthernetSend(Run, Deadline, RomTestClock, Env, frame, sizeof(frame), mdl, &io) == STATUS_IO_DEVICE_ERROR);
    ShortTransfer = FALSE;
    CHECK(Run->ConnectPhase == AicD80ConnectFailed && RequestCount == 3);
    CHECK(AicSdioD80OpenEthernetSend(Run, Deadline, RomTestClock, Env, frame, sizeof(frame), mdl, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 3);
    *Run = connected;
    CHECK(TestNetCxSdioTx(Run, Deadline, RomTestClock, RomTestTx, Env, ExpectNetCxTx) == 0);
    CHECK(RequestCount == 3 && Env->TxBuffer[29] == 7 && Env->TxBuffer[32] == 0xAB);
    return 0;
}

static const UCHAR OpenConnectRequest[] = {
    7,0,0,0, 0,0,0,0, 9,0,0,0, 0,0,0,0,
    0x33,0,47,0,
    0x3F,0,14,0, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0x3B,0,1,0,'A',
    0x3C,0,4,0,1,0,0,0,
    0x3D,0,4,0,0,0,0,0,
    0x3E,0,4,0,0,0,0,0,
    0x34,0,34,0,
    2,0,6,0, 0,0,0,0,0,0,
    11,0,8,0, 0,0,0,0,0,0,0,0,
    0x3A,0,8,0, 1,0,0,0,1,0,0,0
};

typedef struct _CONNECT_POLICY_TEST { ULONG Calls; BOOLEAN Allow; } CONNECT_POLICY_TEST;

static BOOLEAN ApproveTestConnect(PVOID Context, const AIC_D80_OPEN_TARGET *Target)
{
    CONNECT_POLICY_TEST *policy = Context;
    ++policy->Calls;
    return policy->Allow && Target->SsidBytes == 1 && Target->Ssid[0] == 'A' &&
           Target->Channel.FrequencyMhz == 2412;
}

static int TestConnectD0(AIC_D80_RUNTIME_D0 *Run, ROM_TEST_ENV *Env)
{
    static const IO_STEP tx[] = {{0, 0, 0}, {52, 0x10000600, 1}, {53, 0x98002001, 0}};
    static const IO_STEP rx1[] = {{52, 0x10000800, 1}, {0, 0, 0}, {53, 0x18001E01, 0}};
    static const IO_STEP rx2[] = {{52, 0x10000800, 2}, {0, 0, 0}, {53, 0x18001E02, 0}};
    UCHAR fixture[908] = {13, 0, 0x11, 0, 1, 0x18, 0, 0, 0, 0, 1};
    UCHAR *ind = fixture + 20, *p = ind + 16, *tail = ind + 868;
    AIC_D80_OPEN_TARGET target = Env->ScanTarget;
    AIC_D80_RUNTIME_D0 before = *Run, awaiting;
    AIC_D80_IO_RESULT io;
    const ULONGLONG deadline = 500, now = Env->Now;
    PMDL txMdl = RomTestTx(Env, 512);

    RequestCount = 0;
    CHECK(Run->ScanPhase == AicD80ScanComplete && Env->ScanHasOpenTarget);
    {
        UCHAR request[sizeof(OpenConnectRequest)];
        size_t i;
        RtlCopyMemory(request, OpenConnectRequest, sizeof(request));
        CHECK(target.SsidBytes == 1 && target.Ssid[0] == 'A' && target.Channel.FrequencyMhz == 2412);
        RtlCopyMemory(request + 75, target.Bssid, 6);
        for (i = 0; i < sizeof(request); ++i)
            CHECK(AicWifiCxEnterOpenConnect(Run, request, i, 7, &target, TRUE, 100, 110) != STATUS_SUCCESS);
        CHECK(AicWifiCxEnterOpenConnect(Run, request, sizeof(request), 8, &target, TRUE, 100, 110) == STATUS_INVALID_PARAMETER);
        CHECK(AicWifiCxEnterOpenConnect(Run, request, sizeof(request), 7, &target, FALSE, 100, 110) == STATUS_NOT_SUPPORTED);
        CHECK(AicWifiCxEnterOpenConnect(Run, request, sizeof(request), 7, &target, TRUE, 100, 10100) == STATUS_IO_TIMEOUT);
        request[47] = 6; /* Non-open authentication. */
        CHECK(AicWifiCxEnterOpenConnect(Run, request, sizeof(request), 7, &target, TRUE, 100, 110) == STATUS_NOT_SUPPORTED);
        request[47] = 1;
        request[24] = 1; /* Roam. */
        CHECK(AicWifiCxEnterOpenConnect(Run, request, sizeof(request), 7, &target, TRUE, 100, 110) == STATUS_NOT_SUPPORTED);
        request[24] = 0;
        request[75] ^= 2; /* BSSID outside this lab target. */
        CHECK(AicWifiCxEnterOpenConnect(Run, request, sizeof(request), 7, &target, TRUE, 100, 110) == STATUS_NOT_SUPPORTED);
        request[75] ^= 2;
        CHECK(Run->ConnectPhase == AicD80ConnectIdle && RequestCount == 0);
        CHECK(AicWifiCxEnterOpenConnect(Run, request, sizeof(request), 7, &target, TRUE, 100, 110) == STATUS_SUCCESS);
        CHECK(Run->ConnectPhase == AicD80ConnectNeedTx && Run->Deadline == 10100 && RequestCount == 0);
        *Run = before;
        puts("WiFiCx open-connect admission mock passed: complete TLVs, truncation, authorization, target matching and deadline.");
    }
    CHECK(AicSdioD80OpenConnectEnter(Run, &target, FALSE, deadline) == STATUS_NOT_SUPPORTED);
    CHECK(AicSdioD80OpenConnectEnter(Run, &target, TRUE, deadline) == STATUS_SUCCESS);
    CHECK(AicSdioD80OpenConnectCancel(Run) == STATUS_CANCELLED);
    CHECK(Run->ScanPhase == AicD80ScanComplete && Run->ConnectPhase == AicD80ConnectIdle &&
          Run->Deadline == 0 && Run->ConnectTarget.SsidBytes == 0 && RequestCount == 0);
    CHECK(AicSdioD80OpenConnectCancel(Run) == STATUS_INVALID_DEVICE_STATE);
    CHECK(AicSdioD80OpenConnectEnter(Run, &target, TRUE, deadline) == STATUS_SUCCESS);
    Env->Now = deadline;
    CHECK(AicSdioD80OpenConnectStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportConnect, Env, &io) == STATUS_IO_TIMEOUT);
    CHECK(RequestCount == 0 && Run->ScanPhase == AicD80ScanComplete && Run->ConnectPhase == AicD80ConnectIdle &&
          Run->Deadline == 0 && Run->ConnectTarget.SsidBytes == 0);
    CHECK(AicSdioD80OpenConnectEnter(Run, &target, FALSE, deadline) == STATUS_NOT_SUPPORTED);
    CHECK(AicSdioD80OpenConnectEnter(Run, &target, TRUE, deadline) == STATUS_SUCCESS);
    Env->Now = 100;
    Env->ConnectReports = 0;
    {
        static const IO_STEP noCredits[] = {{0, 0, 0}, {52, 0x10000600, 0}};
        const ULONG expireOnRead = Env->ExpireOnRead;
        const ULONGLONG expireAt = Env->ExpireAt;
        ExpectIo(noCredits, RTL_NUMBER_OF(noCredits), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
        Env->ExpireOnRead = Env->ClockReads + 2;
        Env->ExpireAt = deadline;
        CHECK(AicSdioD80OpenConnectStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportConnect, Env, &io) == STATUS_IO_TIMEOUT);
        CHECK(RequestCount == 2 && Run->ConnectPhase == AicD80ConnectIdle && !Env->ConnectReports);
        Env->ExpireOnRead = expireOnRead;
        Env->ExpireAt = expireAt;
        Env->Now = 100;
        CHECK(AicSdioD80OpenConnectEnter(Run, &target, TRUE, deadline) == STATUS_SUCCESS);
    }
    target.Ssid[0] = 'B'; /* Admission must have taken a snapshot. */
    ExpectIo(tx, RTL_NUMBER_OF(tx), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
    FaultAt = 3;
    awaiting = *Run;
    CHECK(AicSdioD80OpenConnectStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportConnect, Env, &io) == STATUS_IO_TIMEOUT);
    CHECK(Run->ConnectPhase == AicD80ConnectFailed && RequestCount == 3);
    CHECK(AicSdioD80OpenConnectStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportConnect, Env, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 3);
    *Run = awaiting;
    FaultAt = 0;
    ExpectIo(tx, RTL_NUMBER_OF(tx), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80OpenConnectStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportConnect, Env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 3 && Env->TxBuffer[9] == 0x18 && Env->TxBuffer[17] == 'A');
    awaiting = *Run;
    Env->Now = deadline;
    CHECK(AicSdioD80OpenConnectStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportConnect, Env, &io) == STATUS_IO_TIMEOUT);
    CHECK(RequestCount == 3 && Run->ConnectPhase == AicD80ConnectFailed);
    CHECK(AicSdioD80OpenConnectEnter(Run, &target, TRUE, deadline + 1) == STATUS_INVALID_DEVICE_STATE);
    Env->Now = 100;
    *Run = awaiting;
    CHECK(AicSdioD80OpenConnectCancel(Run) == STATUS_CANCELLED);
    CHECK(AicSdioD80OpenConnectCancel(Run) == STATUS_INVALID_DEVICE_STATE);
    CHECK(Run->ConnectPhase == AicD80ConnectFailed && RequestCount == 3);
    CHECK(AicSdioD80OpenConnectEnter(Run, &target, TRUE, deadline) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 3);
    puts("SDIO open-connect cancellation and deadlines mock passed: pre-submit retry and post-submit no replay.");

    ind[0] = 0x60; ind[1] = 3; ind[2] = 0x11; ind[4] = 2; ind[5] = 0x18; ind[10] = 0x54; ind[11] = 3;
    RtlCopyMemory(p + 2, target.Bssid, sizeof(target.Bssid));
    p[9] = 1; p[10] = 7; p[11] = 2; p[12] = 1; p[16] = 3; p[20] = 0x01; p[21] = 1; p[22] = 0x82;
    p[824] = 0x6C; p[825] = 9;

    for (unsigned scenario = 0; scenario < 7; ++scenario) {
        NTSTATUS expected = STATUS_DEVICE_PROTOCOL_ERROR;
        *Run = awaiting;
        Env->ConnectReports = 0;
        Env->Now = 100;
        p[0] = 0; p[9] = 1; fixture[16] = 0;
        RtlZeroMemory(tail, 20);
        switch (scenario) {
        case 0: /* Acceptance alone and a result for another VIF are not success. */
        case 1: /* Acceptance alone, then deadline with no further I/O. */
            RxFixture = fixture; RxFixtureBytes = 20;
            ExpectIo(rx1, RTL_NUMBER_OF(rx1), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicSdioD80OpenConnectStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportConnect, Env, &io) == STATUS_PENDING);
            CHECK(Run->ConnectPhase == AicD80ConnectAwaitInd && Env->ConnectReports == 0);
            if (scenario == 1) {
                Env->Now = deadline;
                RequestCount = 0;
                CHECK(AicSdioD80OpenConnectStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportConnect, Env, &io) == STATUS_IO_TIMEOUT);
                CHECK(RequestCount == 0 && Env->ConnectReports == 0);
                CHECK(AicSdioD80OpenConnectEnter(Run, &target, TRUE, deadline + 1) == STATUS_INVALID_DEVICE_STATE);
                continue;
            }
            RxFixture = ind; RxFixtureBytes = 868;
            p[9] = 2;
            ExpectIo(rx2, RTL_NUMBER_OF(rx2), &Env->Rx, 1024, SDTD_READ, SDTT_MULTI_BLOCK_NO_CMD12);
            CHECK(AicSdioD80OpenConnectStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportConnect, Env, &io) == STATUS_PENDING);
            CHECK(Env->ConnectReports == 0);
            p[9] = 1;
            expected = STATUS_SUCCESS;
            break;
        case 2: /* Both messages in one aggregate. */
            expected = STATUS_SUCCESS;
            RxFixture = fixture; RxFixtureBytes = sizeof(fixture);
            break;
        case 3:
            p[0] = 17;
            expected = STATUS_CONNECTION_REFUSED;
            RxFixture = fixture; RxFixtureBytes = sizeof(fixture);
            break;
        case 4: /* A late binding indication invalidates an otherwise successful aggregate. */
            tail[0] = 12; tail[2] = 0x11;
            tail[4] = (UCHAR)(AIC_D80_DBG_BINDING_IND & 0xFFU);
            tail[5] = (UCHAR)(AIC_D80_DBG_BINDING_IND >> 8);
            RxFixture = fixture; RxFixtureBytes = sizeof(fixture);
            break;
        case 5: /* A matching indication before its confirmation is stale/out of order. */
            RxFixture = ind; RxFixtureBytes = 868;
            break;
        case 6: /* Do not publish a link already lost within the same aggregate. */
            tail[0] = 18; tail[2] = 0x11; tail[4] = 5; tail[5] = 0x18;
            tail[10] = 6; tail[18] = 1;
            RxFixture = fixture; RxFixtureBytes = sizeof(fixture);
            break;
        }
        ExpectIo(rx2, RTL_NUMBER_OF(rx2), &Env->Rx, 1024, SDTD_READ, SDTT_MULTI_BLOCK_NO_CMD12);
        CHECK(AicSdioD80OpenConnectStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportConnect, Env, &io) == expected);
        CHECK(RequestCount == 3 && Env->ConnectReports == (scenario < 4 ? 1U : 0U));
        if (expected == STATUS_SUCCESS) CHECK(Env->ConnectStatus == 0 && Env->ConnectIe == 0x01);
        if (expected == STATUS_CONNECTION_REFUSED) CHECK(Env->ConnectStatus == 17 && Env->ConnectIe == 0);
        CHECK(AicSdioD80OpenConnectEnter(Run, &target, TRUE, deadline) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == 3);
        if (expected == STATUS_SUCCESS) {
            CHECK(TestOpenEthernetSend(Run, Env, deadline) == 0);
            CHECK(TestNetCxDataRound(Run) == 0);
            UCHAR mixed[168] = {1};
            UCHAR *lost = mixed + 64;
            static const UCHAR disconnect[] = {18, 0, 0x11, 0, 5, 0x18, 0, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0x34, 0x12, 2};
            AIC_D80_RUNTIME_D0 connected = *Run;
            uint16_t reason = 0xA55A;
            RtlCopyMemory(lost, disconnect, sizeof(disconnect));
            mixed[60] = 0xAB; mixed[61] = 0xEE; /* Alignment byte must not be reported. */
            mixed[88] = 2; mixed[149] = 0xCD;
            Env->RawReports = 0;
            RequestCount = 0;
            CHECK(AicSdioD80OpenLinkPoll(Run, Env->Now, RomTestClock, RomTestRx, RomTestReportRawData, Env, &io, &reason) == STATUS_IO_TIMEOUT);
            CHECK(RequestCount == 0 && Run->ConnectPhase == AicD80ConnectComplete && reason == 0xA55A);
            RxFixture = mixed; RxFixtureBytes = sizeof(mixed);
            ExpectIo(rx1, RTL_NUMBER_OF(rx1), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicSdioD80OpenLinkPoll(Run, deadline, RomTestClock, RomTestRx, RomTestReportRawData, Env, &io, &reason) == STATUS_PENDING);
            CHECK(RequestCount == 3 && Run->ConnectPhase == AicD80ConnectComplete && reason == 0xA55A);
            CHECK(Env->RawReports == 2 && Env->RawBytes[0] == 61 && Env->RawBytes[1] == 62);
            CHECK(Env->RawMarker[0] == 0xAB && Env->RawMarker[1] == 0xCD);
            {
                UCHAR scratch[AIC_D80_OPEN_ETHERNET_MAX_BYTES];
                UCHAR packets[216] = {34};
                UCHAR *mpdu = packets + 60;
                static const UCHAR llc[] = {0xAA, 0xAA, 3, 0, 0, 0, 8, 6, 0x11, 0xAB};
                packets[37] = 0x60; packets[48] = 0x40; packets[49] = target.Vif;
                mpdu[0] = 8; mpdu[1] = 2;
                RtlCopyMemory(mpdu + 4, Run->Lmac.Mac, 6);
                RtlCopyMemory(mpdu + 10, target.Bssid, 6);
                mpdu[16] = 2;
                RtlCopyMemory(mpdu + 24, llc, sizeof(llc));
                RtlCopyMemory(packets + 96, packets, 96);
                packets[96 + 49] ^= 1; /* Wrong VIF, otherwise a valid candidate. */
                RxFixture = packets; RxFixtureBytes = sizeof(packets);
                Env->RawReports = 0;
                RequestCount = 0;
                CHECK(AicSdioD80OpenEthernetPoll(Run, deadline, RomTestClock, RomTestRx, scratch,
                      sizeof(scratch) - 1, RomTestReportRawData, Env, &io, &reason) == STATUS_INVALID_PARAMETER);
                CHECK(RequestCount == 0);
                ExpectIo(rx1, RTL_NUMBER_OF(rx1), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
                CHECK(AicSdioD80OpenEthernetPoll(Run, deadline, RomTestClock, RomTestRx, scratch,
                      sizeof(scratch), RomTestReportRawData, Env, &io, &reason) == STATUS_PENDING);
                CHECK(RequestCount == 3 && Env->RawReports == 1 && Env->RawBytes[0] == 16 && Env->RawMarker[0] == 0xAB);
                CHECK(memcmp(scratch, Run->Lmac.Mac, 6) == 0 && memcmp(scratch + 6, mpdu + 16, 6) == 0);
                CHECK(memcmp(scratch + 12, llc + 6, 4) == 0);
                RtlCopyMemory(packets + 192, disconnect, sizeof(disconnect));
                packets[192 + 18] = target.Vif;
                Env->RawReports = 0;
                ExpectIo(rx1, RTL_NUMBER_OF(rx1), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
                CHECK(AicSdioD80OpenEthernetPoll(Run, deadline, RomTestClock, RomTestRx, scratch,
                      sizeof(scratch), RomTestReportRawData, Env, &io, &reason) == STATUS_SUCCESS);
                CHECK(RequestCount == 3 && Env->RawReports == 0 && reason == 0x1234);
                *Run = connected;
                {
                    NETCX_RX_TEST handoff = {Env, packets};
                    CHECK(TestNetCxSdioRx(Run, deadline, NetCxRxClock, NetCxRxMdl, &handoff, ExpectNetCxRx) == 0);
                    CHECK(Run->ConnectPhase == AicD80ConnectDisconnected && RequestCount == 3);
                    *Run = connected;
                }
                reason = 0xA55A;
                RxFixture = mixed; RxFixtureBytes = sizeof(mixed);
            }
            Env->RawReports = 0;
            lost[18] = 1;
            mixed[152] = 0xFF; mixed[153] = 0xFF; mixed[154] = 0x11; /* Truncated trailing config. */
            ExpectIo(rx1, RTL_NUMBER_OF(rx1), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicSdioD80OpenLinkPoll(Run, deadline, RomTestClock, RomTestRx, RomTestReportRawData, Env, &io, &reason) == STATUS_DEVICE_PROTOCOL_ERROR);
            CHECK(RequestCount == 3 && Run->ConnectPhase == AicD80ConnectFailed && reason == 0xA55A && !Env->RawReports);
            *Run = connected;
            RxFixtureBytes = 152;
            ExpectIo(rx1, RTL_NUMBER_OF(rx1), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicSdioD80OpenLinkPoll(Run, deadline, RomTestClock, RomTestRx, RomTestReportRawData, Env, &io, &reason) == STATUS_SUCCESS);
            CHECK(RequestCount == 3 && Run->ConnectPhase == AicD80ConnectDisconnected && reason == 0x1234 && !Env->RawReports);
            CHECK(AicSdioD80OpenLinkPoll(Run, deadline, RomTestClock, RomTestRx, RomTestReportRawData, Env, &io, &reason) == STATUS_INVALID_DEVICE_STATE);
            CHECK(RequestCount == 3);
        }
    }
    *Run = before;
    Env->Now = now;
    RxFixture = NULL;
    RxFixtureBytes = 0;
    puts("D80 open link SD bus mock passed: association, Ethernet RX/TX, data credits, no replay and one-shot disconnect.");
    return 0;
}

static int TestScanD0(AIC_D80_RUNTIME_D0 *Run, ROM_TEST_ENV *Env, ULONGLONG Deadline)
{
    static const UCHAR abortPayload[] = {0x2B, 0, 10, 0, 4, 0, 0x40, 0xE4, 0x98, 0xBA, 0xDC, 0xFE, 0x34, 0x12};
    static const UCHAR scanPayload[] = {
        6, 0, 10, 0, 1, 2, 0, 0, 0, 1, 1, 0, 0, 0, /* Passive once, live, manual. */
        7, 0, 12, 0, 20, 0, 0, 0, 100, 0, 0, 0, 0xA0, 0x0F, 0, 0,
        0x2C, 0, 16, 0, 0x39, 0, 4, 0, 1, 0, 0, 0, 0x41, 0, 4, 0, 1, 0, 0, 0
    };
    static const UCHAR vendorIe[] = {5, 0, 6, 0, 0xDD, 4, 0x02, 0x12, 0x34, 0xA7};
    static const IO_STEP tx[] = {{0, 0, 0}, {52, 0x10000600, 1}, {53, 0x98002001, 0}};
    static const IO_STEP wait[] = {{0, 0, 0}, {52, 0x10000600, 0}};
    static const IO_STEP rx[] = {{52, 0x10000800, 1}, {0, 0, 0}, {53, 0x18001E01, 0}};
    UCHAR frames[108] = {63, 0, 0x11, 0, 4, 0x10, 0, 0, 0, 0, 51};
    UCHAR cancelCfm[20] = {13, 0, 0x11, 0, 0x0B, 0x10, 0, 0, 0, 0, 1};
    static const UCHAR cancelReq[] = {12, 0, 0x11, 0x8D, 0, 0, 0, 0, 0x0A, 0x10, 4, 0, 100, 0, 0, 0};
    UCHAR *p = frames + 16;
    UCHAR *foreign = frames + 68, *completion = frames + 88;
    AIC_D80_SCAN_CHANNEL requested[] = {{2412, 0}, {2412, 0}};
    AIC_D80_SCAN_CHANNEL outside = {2462, 0};
    AIC_D80_RUNTIME_D0 idle, beforeTx, waiting, cancelWaiting;
    AIC_D80_IO_RESULT io;
    AIC_WIFICX_ABORT abort = {0};
    AIC_WIFICX_PASSIVE_REQUEST request = {0};
    const AIC_D80_SCAN_CHANNEL *profile = Run->Lmac.Profile.Channels;
    const size_t profileCount = Run->Lmac.Profile.ChannelCount;
    PMDL txMdl = RomTestTx(Env, 512);

    {
        UCHAR changed[sizeof(scanPayload)];
        size_t i;
        for (i = 0; i < sizeof(scanPayload); ++i) {
            const NTSTATUS status = AicWifiCxDecodePassiveRequest(scanPayload, i, profile, profileCount, &request);
            /* A message without the optional band hint selects the whole approved profile. */
            CHECK(status == (i == 30 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER));
            if (i == 30) CHECK(request.ChannelCount == profileCount);
        }
        RtlCopyMemory(changed, scanPayload, sizeof(changed));
        changed[5] = 1; /* Active. */
        CHECK(AicWifiCxDecodePassiveRequest(changed, sizeof(changed), profile, profileCount, &request) == STATUS_NOT_SUPPORTED);
        changed[5] = 3; /* AUTO allows one passive pass. */
        CHECK(AicWifiCxDecodePassiveRequest(changed, sizeof(changed), profile, profileCount, &request) == STATUS_SUCCESS);
        CHECK(request.ChannelCount == 1 && request.Channels[0].FrequencyMhz == 2412);
        changed[5] = 4; /* Undefined type. */
        CHECK(AicWifiCxDecodePassiveRequest(changed, sizeof(changed), profile, profileCount, &request) == STATUS_NOT_SUPPORTED);
        CHECK(AicWifiCxDecodePassiveRequest(scanPayload, 30, profile, profileCount, &request) == STATUS_SUCCESS);
        changed[5] = 2;
        changed[4] = 0; /* Repeat until aborted. */
        CHECK(AicWifiCxDecodePassiveRequest(changed, sizeof(changed), profile, profileCount, &request) == STATUS_NOT_SUPPORTED);
        changed[4] = 1;
        changed[46] = 11; /* Outside the approved test profile. */
        CHECK(AicWifiCxDecodePassiveRequest(changed, sizeof(changed), profile, profileCount, &request) == STATUS_NOT_SUPPORTED);
        changed[46] = 1;
        changed[44] = 5; /* Nested list exceeds its parent. */
        CHECK(AicWifiCxDecodePassiveRequest(changed, sizeof(changed), profile, profileCount, &request) == STATUS_INVALID_PARAMETER);
        CHECK(request.ChannelCount == profileCount);
        CHECK(AicWifiCxDecodePassiveRequest(scanPayload, sizeof(scanPayload), profile, profileCount, &request) == STATUS_SUCCESS);
        CHECK(request.LiveUpdates && request.PassiveDwellMs == 100 && request.MaxScanMs == 4000);
        CHECK(request.ChannelCount == 1 && request.Channels[0].Band == 0 && request.Channels[0].FrequencyMhz == 2412);
    }

    {
        static const AIC_D80_SCAN_CHANNEL bothBands[] = {{2412, 0}, {2437, 0}, {5180, 1}, {5200, 1}};
        static const UCHAR band2[] = {0x2C, 0, 16, 0, 0x39, 0, 4, 0, 2, 0, 0, 0, 0x41, 0, 4, 0, 36, 0, 0, 0};
        UCHAR payload[sizeof(scanPayload) - 4 + sizeof(band2)];
        const size_t wildcardBytes = sizeof(scanPayload) - 4;
        RtlCopyMemory(payload, scanPayload, wildcardBytes);
        payload[32] = 12; /* Band ID plus an explicitly empty list. */
        payload[44] = 0;
        CHECK(AicWifiCxDecodePassiveRequest(payload, wildcardBytes, bothBands, RTL_NUMBER_OF(bothBands), &request) == STATUS_SUCCESS);
        CHECK(request.ChannelCount == 2 && request.Channels[0].FrequencyMhz == 2412 && request.Channels[1].FrequencyMhz == 2437);
        RtlCopyMemory(payload + wildcardBytes, band2, sizeof(band2));
        CHECK(AicWifiCxDecodePassiveRequest(payload, sizeof(payload), bothBands, RTL_NUMBER_OF(bothBands), &request) == STATUS_SUCCESS);
        CHECK(request.ChannelCount == 3 && request.Channels[2].FrequencyMhz == 5180);
        payload[38] = 2;
        CHECK(AicWifiCxDecodePassiveRequest(payload, wildcardBytes, bothBands, 2, &request) == STATUS_NOT_SUPPORTED);
        CHECK(request.ChannelCount == 3); /* No partial output on rejection. */
        payload[32] = 8; /* A missing list is malformed, not a wildcard. */
        CHECK(AicWifiCxDecodePassiveRequest(payload, 42, bothBands, RTL_NUMBER_OF(bothBands), &request) == STATUS_INVALID_PARAMETER);
    }

    {
        UCHAR malformed[2 * sizeof(abortPayload)];
        RtlCopyMemory(malformed, abortPayload, sizeof(abortPayload));
        RtlCopyMemory(malformed + sizeof(abortPayload), abortPayload, sizeof(abortPayload));
        const uint32_t oids[] = {AIC_WIFICX_OID_SCAN, AIC_WIFICX_OID_CONNECT};
        for (size_t task = 0; task < RTL_NUMBER_OF(oids); ++task) {
            abort.PortId = 7;
            abort.TransactionId = 1;
            RtlCopyMemory(malformed, abortPayload, sizeof(abortPayload));
            malformed[4] = task == 0 ? 4 : 6;
            for (size_t i = 0; i < sizeof(abortPayload); ++i)
                CHECK(AicWifiCxDecodeAbort(malformed, i, oids[task], &abort) == STATUS_INVALID_PARAMETER);
            CHECK(AicWifiCxDecodeAbort(malformed, sizeof(malformed), oids[task], &abort) == STATUS_INVALID_PARAMETER);
            malformed[2] = 9;
            CHECK(AicWifiCxDecodeAbort(malformed, sizeof(abortPayload), oids[task], &abort) == STATUS_INVALID_PARAMETER);
            malformed[2] = 10;
            CHECK(AicWifiCxDecodeAbort(malformed, sizeof(abortPayload), oids[1 - task], &abort) == STATUS_NOT_SUPPORTED);
            malformed[7] = 0;
            CHECK(AicWifiCxDecodeAbort(malformed, sizeof(abortPayload), oids[task], &abort) == STATUS_NOT_SUPPORTED);
            malformed[7] = 0xE4;
            RtlZeroMemory(malformed + 8, 4);
            CHECK(AicWifiCxDecodeAbort(malformed, sizeof(abortPayload), oids[task], &abort) == STATUS_INVALID_PARAMETER);
            CHECK(abort.PortId == 7 && abort.TransactionId == 1);
            RtlCopyMemory(malformed + 8, abortPayload + 8, 4);
            CHECK(AicWifiCxDecodeAbort(malformed, sizeof(abortPayload), oids[task], &abort) == STATUS_SUCCESS);
            CHECK(abort.PortId == 0x1234 && abort.TransactionId == 0xFEDCBA98U);
        }
        puts("WiFiCx scan/connect abort TLV mock passed: exact OID, transaction and length checks.");
    }

    {
        UCHAR payload[sizeof(scanPayload) + 2 * sizeof(vendorIe)];
        RtlCopyMemory(payload, scanPayload, sizeof(scanPayload));
        RtlCopyMemory(payload + sizeof(scanPayload), vendorIe, sizeof(vendorIe));
        RtlCopyMemory(payload + sizeof(scanPayload) + sizeof(vendorIe), vendorIe, sizeof(vendorIe));
        CHECK(AicWifiCxDecodePassiveRequest(payload, sizeof(scanPayload) + sizeof(vendorIe), profile, profileCount, &request) == STATUS_SUCCESS);
        CHECK(AicWifiCxDecodePassiveRequest(payload, sizeof(scanPayload) + sizeof(vendorIe) - 1, profile, profileCount, &request) == STATUS_INVALID_PARAMETER);
        CHECK(AicWifiCxDecodePassiveRequest(payload, sizeof(payload), profile, profileCount, &request) == STATUS_INVALID_PARAMETER);
        payload[sizeof(scanPayload) + 2] = 0;
        CHECK(AicWifiCxDecodePassiveRequest(payload, sizeof(scanPayload) + 4, profile, profileCount, &request) == STATUS_INVALID_PARAMETER);
    }

    p[0] = 39; p[2] = 0x80; p[4] = 0x6C; p[5] = 0x09;
    p[8] = 1; p[9] = 205; p[12] = 0x80; p[28] = 2;
    p[46] = 1; /* Infrastructure ESS, no Privacy bit. */
    p[49] = 1; p[50] = 'A';
    foreign[0] = completion[0] = 15;
    foreign[2] = completion[2] = 0x11;
    foreign[4] = completion[4] = 1;
    foreign[5] = completion[5] = 0x10;
    foreign[10] = completion[10] = 3;
    foreign[16] = 0;
    completion[16] = 1; completion[18] = 7;

    RequestCount = 0;
    CHECK(AicSdioD80ScanEnter(Run, NULL, 1, Deadline) == STATUS_INVALID_PARAMETER);
    CHECK(AicSdioD80ScanEnter(Run, requested, 0, Deadline) == STATUS_INVALID_PARAMETER);
    CHECK(AicSdioD80ScanEnter(Run, requested, 2, Deadline) == STATUS_INVALID_PARAMETER);
    CHECK(AicSdioD80ScanEnter(Run, &outside, 1, Deadline) == STATUS_INVALID_PARAMETER);
    CHECK(RequestCount == 0 && Run->ScanPhase == AicD80ScanIdle && Run->ScanChannelCount == 0);
    idle = *Run;
    CHECK(AicSdioD80ScanEnter(Run, NULL, 0, Deadline) == STATUS_SUCCESS && Run->ScanChannelCount == 2);
    *Run = idle;
    CHECK(AicSdioD80ScanEnter(Run, requested, 1, Deadline) == STATUS_SUCCESS);
    requested[0].FrequencyMhz = 2437; /* TX must use the copied 2412 MHz request. */
    CHECK(AicSdioD80ScanEnter(Run, NULL, 0, Deadline) == STATUS_INVALID_DEVICE_STATE);
    beforeTx = *Run;
    RequestCount = 0;
    CHECK(AicSdioD80ScanCancel(Run) == STATUS_CANCELLED);
    CHECK(AicSdioD80ScanStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_CANCELLED);
    CHECK(Run->ScanPhase == AicD80ScanCancelledBeforeTx && RequestCount == 0);
    CHECK(AicSdioD80ScanEnter(Run, NULL, 0, Deadline) == STATUS_SUCCESS && RequestCount == 0);
    *Run = beforeTx;
    ExpectIo(wait, RTL_NUMBER_OF(wait), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 2 && Run->ScanPhase == AicD80ScanNeedTx);
    ExpectIo(tx, RTL_NUMBER_OF(tx), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 3 && Run->ScanPhase == AicD80ScanAwaitRx && Env->TxBuffer[8] == 0 &&
          Env->TxBuffer[9] == 0x10 && Env->TxBuffer[16] == 0x6C && Env->TxBuffer[17] == 0x09 &&
          Env->TxBuffer[382] == 1 && Env->TxBuffer[383] == 1);
    waiting = *Run;

    RxFixture = foreign;
    RxFixtureBytes = 20;
    ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 3 && Env->ScanReports == 0 && Run->ScanPhase == AicD80ScanAwaitRx);

    /* Configured but not requested: do not report the 2437 MHz result. */
    RxFixture = frames;
    RxFixtureBytes = 68;
    p[4] = 0x85;
    ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 3 && Env->ScanReports == 0 && Run->ScanPhase == AicD80ScanAwaitRx);
    p[4] = 0x6C;

    RxFixture = frames;
    RxFixtureBytes = sizeof(frames);
    completion[10] = 4; /* Payload length exceeds the enclosing frame. */
    ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_DEVICE_PROTOCOL_ERROR);
    CHECK(RequestCount == 3 && Env->ScanReports == 0 && Run->ScanPhase == AicD80ScanFailed);
    CHECK(AicSdioD80ScanStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 3 && AicSdioD80ScanEnter(Run, NULL, 0, Deadline) == STATUS_INVALID_DEVICE_STATE);

    *Run = waiting; /* Independent fixture with an already outstanding scan. */
    completion[10] = 3;
    ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_SUCCESS);
    CHECK(RequestCount == 3 && Env->ScanReports == 1 && !Env->ScanReportWrong &&
          Run->ScanPhase == AicD80ScanComplete && Run->FirmwareScanResultCount == 7);
    memset(Env->RxBuffer, 0, sizeof(Env->RxBuffer));
    CHECK(Env->ScanFrameBytes == 39 && memcmp(Env->ScanFrame, p + 12, 39) == 0);
    CHECK(Run->ScanScratch.Frame == NULL && Run->ScanScratch.FrameBytes == 0 &&
          Run->ScanScratch.Ies == NULL && Run->ScanScratch.IeBytes == 0);
    CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_SUCCESS);
    CHECK(RequestCount == 3 && Env->ScanReports == 1);
    CHECK(TestConnectD0(Run, Env) == 0);

    /* Exercise the WiFiCx adapter with separate result and terminal reads. */
    for (unsigned scenario = 0; scenario < 8; ++scenario) {
        static const UCHAR header[] = {0x34, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x78, 0x56, 0x34, 0x12};
        static const NTSTATUS outcomes[] = {STATUS_SUCCESS, STATUS_CANCELLED, STATUS_IO_TIMEOUT,
                                            STATUS_UNSUCCESSFUL, STATUS_SUCCESS, STATUS_CANCELLED,
                                            STATUS_SUCCESS, STATUS_SUCCESS};
        AIC_WIFICX_SCAN scan = {0};
        UCHAR storage[sizeof(header) + 2 * 57];
        UCHAR completeHeader[sizeof(header) + 1];
        AIC_D80_OPEN_TARGET target = {0};
        size_t bytes = 99;
        const NTSTATUS expected = outcomes[scenario];
        *Run = idle;
        RequestCount = 0;
        memset(storage, 0xA5, sizeof(storage));
        CHECK(AicWifiCxScanEnter(&scan, Run, NULL, 0, Deadline, 0, 1, 0, 0, storage, sizeof(header)) == STATUS_INVALID_PARAMETER);
        CHECK(AicWifiCxScanEnter(&scan, Run, NULL, 0, Deadline, 0, 0, 0, 0, storage, sizeof(storage)) == STATUS_INVALID_PARAMETER);
        CHECK(AicWifiCxScanEnter(&scan, Run, NULL, 0, Deadline, 0x1234, 0xFEDCBA98, 0x12345678, 0,
                                 storage, scenario == 3 ? sizeof(header) + 56 : sizeof(storage)) == STATUS_SUCCESS);
        CHECK(RequestCount == 0);
        CHECK(AicWifiCxScanTakeCompletion(&scan, completeHeader, sizeof(completeHeader)) == 0);
        CHECK(AicWifiCxScanCancel(&scan, 0x1234, 0) == STATUS_INVALID_PARAMETER);
        CHECK(AicWifiCxScanCancel(&scan, 0x1235, 0xFEDCBA98) == STATUS_NOT_FOUND);
        CHECK(AicWifiCxScanCancel(&scan, 0x1234, 0xFEDCBA99) == STATUS_NOT_FOUND);
        CHECK(RequestCount == 0 && Run->ScanPhase == AicD80ScanNeedTx && !scan.CompletionReady);
        if (scenario == 5) {
            CHECK(AicWifiCxScanCancel(&scan, abort.PortId, abort.TransactionId) == STATUS_CANCELLED);
            CHECK(RequestCount == 0 && scan.Run == NULL);
        } else {
        CHECK(AicWifiCxScanStep(&scan, NULL, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_INVALID_PARAMETER);
        CHECK(RequestCount == 0 && bytes == 0 && scan.Run == Run);
        ExpectIo(tx, RTL_NUMBER_OF(tx), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
        CHECK(AicWifiCxScanStep(&scan, txMdl, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_PENDING);
        CHECK(RequestCount == 3 && bytes == 0);
        if (scenario != 4) {
            RxFixture = frames;
            RxFixtureBytes = 68;
            ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicWifiCxScanStep(&scan, NULL, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_PENDING);
            CHECK(RequestCount == 3 && bytes == 0 && storage[0] == 0xA5);
            CHECK(!AicWifiCxScanCopyOpenTarget(&scan, Run, Env->ScanTarget.Bssid, &target));
            if (scenario >= 6) {
                p[46] = scenario == 6 ? 0x11 : 0x01;
                p[50] = scenario == 7 ? 'B' : 'A';
                ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
                CHECK(AicWifiCxScanStep(&scan, NULL, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_PENDING);
                p[46] = 1;
                p[50] = 'A';
            }
            memset(Env->RxBuffer, 0, sizeof(Env->RxBuffer));
        }

        RxFixture = completion;
        RxFixtureBytes = 20;
        ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
        if (scenario == 1) {
            CHECK(AicWifiCxScanCancel(&scan, 0x1234, 0xFEDCBA99) == STATUS_NOT_FOUND);
            CHECK(Run->ScanPhase == AicD80ScanAwaitRx && RequestCount == 0);
            CHECK(AicWifiCxScanCancel(&scan, abort.PortId, abort.TransactionId) == STATUS_PENDING);
            ExpectIo(tx, RTL_NUMBER_OF(tx), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
            CHECK(AicWifiCxScanStep(&scan, txMdl, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_PENDING);
            CHECK(RequestCount == 3 && bytes == 0);
            RxFixture = cancelCfm;
            RxFixtureBytes = sizeof(cancelCfm);
            ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
        }
        {
            ULONGLONG now = Env->Now;
            if (scenario == 2) Env->Now = Deadline;
            CHECK(AicWifiCxScanStep(&scan, NULL, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == expected);
            Env->Now = now;
        }
        CHECK(scan.Run == NULL && RequestCount == (scenario == 2 ? 0U : 3U));
        if (scenario == 0 || scenario >= 6) {
            const UCHAR *entry = storage + sizeof(header);
            CHECK(bytes == sizeof(header) + (scenario == 0 ? 57 : 114) && memcmp(storage, header, sizeof(header)) == 0);
            CHECK(entry[0] == 0x08 && entry[14] == 0x0A);
            CHECK(entry[16] == 15 && memcmp(entry + 18, p + 36, 15) == 0);
        } else {
            CHECK(bytes == 0);
            for (size_t i = 0; i < sizeof(header); ++i) CHECK(storage[i] == 0xA5);
        }
        CHECK(AicWifiCxScanStep(&scan, NULL, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_INVALID_DEVICE_STATE);
        CHECK(bytes == 0);
        }

        CHECK(AicWifiCxScanCancel(&scan, 0x1234, 0xFEDCBA98) == STATUS_NOT_FOUND);
        CHECK(AicWifiCxScanEnter(&scan, Run, NULL, 0, Deadline, 0, 1, 0, 0, storage, sizeof(storage)) == STATUS_INVALID_DEVICE_STATE);
        memset(completeHeader, 0xA5, sizeof(completeHeader));
        CHECK(AicWifiCxScanTakeCompletion(&scan, completeHeader, sizeof(header) - 1) == 0);
        CHECK(!AicWifiCxScanCopyOpenTarget(&scan, Run, Env->ScanTarget.Bssid, &target));
        for (size_t i = 0; i < sizeof(completeHeader); ++i) CHECK(completeHeader[i] == 0xA5);
        CHECK(AicWifiCxScanTakeCompletion(&scan, completeHeader, sizeof(header)) == sizeof(header));
        CHECK(memcmp(completeHeader, header, 4) == 0 && memcmp(completeHeader + 12, header + 12, 4) == 0);
        CHECK(memcmp(completeHeader + 8, "\x98\xBA\xDC\xFE", 4) == 0);
        for (unsigned i = 0; i < 4; ++i) CHECK(completeHeader[4 + i] == (UCHAR)((uint32_t)expected >> (8U * i)));
        CHECK(completeHeader[sizeof(header)] == 0xA5);
        CHECK(AicWifiCxScanTakeCompletion(&scan, completeHeader, sizeof(completeHeader)) == 0);
        CHECK(AicWifiCxScanCopyOpenTarget(&scan, Run, Env->ScanTarget.Bssid, &target) == (scenario == 0));
        {
            UCHAR connectMessage[sizeof(OpenConnectRequest)];
            CONNECT_POLICY_TEST policy = {0};
            const AIC_D80_RUNTIME_D0 scanned = *Run;
            const ULONG requests = RequestCount;
            RtlCopyMemory(connectMessage, OpenConnectRequest, sizeof(connectMessage));
            RtlCopyMemory(connectMessage + 75, Env->ScanTarget.Bssid, 6);
            if (scenario == 0) {
                connectMessage[47] = 6;
                CHECK(AicWifiCxEnterScannedOpenConnect(Run, &scan, connectMessage, sizeof(connectMessage), 7,
                            ApproveTestConnect, &policy, 100, 110) == STATUS_NOT_SUPPORTED && policy.Calls == 0);
                connectMessage[47] = 1;
                CHECK(AicWifiCxEnterScannedOpenConnect(Run, &scan, connectMessage, sizeof(connectMessage), 7,
                            ApproveTestConnect, &policy, 100, 110) == STATUS_NOT_SUPPORTED && policy.Calls == 1);
                policy.Allow = TRUE;
                CHECK(AicWifiCxEnterScannedOpenConnect(Run, &scan, connectMessage, sizeof(connectMessage), 7,
                            ApproveTestConnect, &policy, 100, 110) == STATUS_SUCCESS && policy.Calls == 2);
                CHECK(Run->ConnectPhase == AicD80ConnectNeedTx && Run->Deadline == 10100);
                *Run = scanned;
            } else {
                CHECK(AicWifiCxEnterScannedOpenConnect(Run, &scan, connectMessage, sizeof(connectMessage), 7,
                            ApproveTestConnect, &policy, 100, 110) == STATUS_NOT_FOUND && policy.Calls == 0);
            }
            CHECK(RequestCount == requests);
        }
        if (scenario == 0) {
            AIC_D80_RUNTIME_D0 other = *Run;
            CHECK(target.SsidBytes == 1 && target.Ssid[0] == 'A' && target.Channel.FrequencyMhz == 2412);
            CHECK(!AicWifiCxScanCopyOpenTarget(&scan, &other, Env->ScanTarget.Bssid, &target));
            AicWifiCxScanClearOpenTargets(&scan);
            CHECK(!AicWifiCxScanCopyOpenTarget(&scan, Run, Env->ScanTarget.Bssid, &target));
        }
        if (scenario == 0 || scenario == 5) {
            const AIC_D80_SCAN_CHANNEL second = {2437, 0};
            const ULONG requests = RequestCount;
            CHECK(AicWifiCxScanEnter(&scan, Run, &second, 1, Deadline, 0x1234, 2, 0, 0,
                                     storage, sizeof(storage)) == STATUS_SUCCESS);
            CHECK(RequestCount == requests && Run->FirmwareScanResultCount == 0 && Run->ScanChannelCount == 1 &&
                  Run->ScanChannels[0].FrequencyMhz == 2437);
            CHECK(!AicWifiCxScanCopyOpenTarget(&scan, Run, Env->ScanTarget.Bssid, &target));
            ExpectIo(tx, RTL_NUMBER_OF(tx), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
            CHECK(AicWifiCxScanStep(&scan, txMdl, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_PENDING);
            CHECK(RequestCount == 3 && Env->TxBuffer[16] == 0x85 && Env->TxBuffer[17] == 0x09);
            RxFixture = completion;
            RxFixtureBytes = 20;
            ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicWifiCxScanStep(&scan, NULL, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_SUCCESS);
            CHECK(bytes == 0 && AicWifiCxScanTakeCompletion(&scan, completeHeader, sizeof(completeHeader)) == sizeof(header));
            CHECK(completeHeader[8] == 2 && !AicWifiCxScanCopyOpenTarget(&scan, Run, Env->ScanTarget.Bssid, &target));
        }
    }
    UCHAR passiveTx[512];
    for (unsigned countFlush = 0; countFlush <= 1; ++countFlush) {
        AIC_WIFICX_SCAN scan = {0};
        UCHAR storage[AIC_WIFICX_SCAN_HEADER_BYTES + 3 * 57];
        UCHAR completeHeader[AIC_WIFICX_SCAN_HEADER_BYTES];
        UCHAR message[AIC_WIFICX_SCAN_HEADER_BYTES + sizeof(scanPayload) + sizeof(vendorIe)] = {0x34, 0x12, 0, 0, 0, 0, 0, 0, 7};
        const size_t messageBytes = countFlush ? sizeof(message) : sizeof(message) - sizeof(vendorIe);
        const ULONGLONG now = Env->Now;
        const ULONGLONG requestStart = 1000;
        const ULONGLONG requestDeadline = 5000;
        size_t bytes;
        *Run = idle;
        Env->Now = requestDeadline - 1000;
        RtlCopyMemory(message + AIC_WIFICX_SCAN_HEADER_BYTES, scanPayload, sizeof(scanPayload));
        if (countFlush) {
            message[AIC_WIFICX_SCAN_HEADER_BYTES + 5] = 3;
            RtlCopyMemory(message + AIC_WIFICX_SCAN_HEADER_BYTES + sizeof(scanPayload), vendorIe, sizeof(vendorIe));
        }
        RequestCount = 0;
        CHECK(AicWifiCxScanEnterRequest(&scan, Run, message, AIC_WIFICX_SCAN_HEADER_BYTES - 1,
                                        requestStart, storage, sizeof(storage)) == STATUS_INVALID_PARAMETER);
        CHECK(AicWifiCxScanEnterRequest(&scan, Run, message, messageBytes, UINT64_MAX - 3999,
                                        storage, sizeof(storage)) == STATUS_INTEGER_OVERFLOW);
        CHECK(AicWifiCxScanEnterRequest(&scan, Run, message, messageBytes, requestStart,
                                        storage, sizeof(storage)) == STATUS_SUCCESS);
        CHECK(RequestCount == 0 && Run->Deadline == requestDeadline && scan.LiveFlushInterval == 500);
        if (countFlush == 0) {
            AIC_WIFICX_SCAN expired = scan;
            const AIC_D80_RUNTIME_D0 active = *Run;
            Env->Now = requestDeadline;
            CHECK(AicWifiCxScanStep(&expired, txMdl, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_IO_TIMEOUT);
            CHECK(RequestCount == 0 && bytes == 0 && Run->ScanPhase == AicD80ScanExpiredBeforeTx);
            CHECK(AicSdioD80ScanStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_IO_TIMEOUT);
            CHECK(AicSdioD80ScanEnter(Run, NULL, 0, requestDeadline + 1) == STATUS_SUCCESS);
            CHECK(RequestCount == 0 && Run->ScanPhase == AicD80ScanNeedTx);
            CHECK(AicWifiCxScanTakeCompletion(&expired, completeHeader, sizeof(completeHeader)) == sizeof(completeHeader));
            CHECK(completeHeader[8] == 7);
            *Run = active;
            Env->Now = requestDeadline - 1000;
        }
        ExpectIo(tx, RTL_NUMBER_OF(tx), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
        CHECK(AicWifiCxScanStep(&scan, txMdl, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_PENDING);
        CHECK(bytes == 0);
        CHECK(Env->TxBuffer[16] == 0x6C && Env->TxBuffer[17] == 0x09 && Env->TxBuffer[383] == 1);
        if (!countFlush) RtlCopyMemory(passiveTx, Env->TxBuffer, sizeof(passiveTx));
        else CHECK(memcmp(passiveTx, Env->TxBuffer, sizeof(passiveTx)) == 0);
        RxFixture = frames;
        RxFixtureBytes = 68;
        for (unsigned i = 1; i <= (countFlush ? 3U : 1U); ++i) {
            p[33] = (UCHAR)i; /* Separate BSSIDs. */
            ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicWifiCxScanStep(&scan, NULL, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_PENDING);
            CHECK(bytes == (i == 3 ? sizeof(storage) : 0));
        }
        p[33] = 0;
        if (!countFlush) {
            RxFixture = foreign;
            RxFixtureBytes = 20;
            Env->Now += 499;
            ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicWifiCxScanStep(&scan, NULL, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_PENDING);
            CHECK(bytes == 0);
            ++Env->Now;
            ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicWifiCxScanStep(&scan, NULL, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_PENDING);
            CHECK(bytes == AIC_WIFICX_SCAN_HEADER_BYTES + 57);
        }
        CHECK(storage[0] == 0x34 && storage[1] == 0x12 && storage[8] == 0 && storage[16] == 0x08);
        CHECK(AicWifiCxScanTakeCompletion(&scan, completeHeader, sizeof(completeHeader)) == 0);
        RxFixture = completion;
        RxFixtureBytes = 20;
        ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
        CHECK(AicWifiCxScanStep(&scan, NULL, RomTestClock, RomTestRx, RomTestLinkQuality, Env, &io, &bytes) == STATUS_SUCCESS);
        CHECK(bytes == 0 && AicWifiCxScanTakeCompletion(&scan, completeHeader, sizeof(completeHeader)) == sizeof(completeHeader));
        CHECK(completeHeader[8] == 7);
        Env->Now = now;
    }
    RxFixture = frames;
    RxFixtureBytes = sizeof(frames);
    puts("D80 WiFiCx scan worker mock passed: WDI deadline admission/expiry, live count/time flush, completion and cancel.");

    *Run = waiting;
    CHECK(AicSdioD80ScanCancel(Run) == STATUS_PENDING);
    ExpectIo(tx, RTL_NUMBER_OF(tx), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
    FaultAt = 3;
    CHECK(AicSdioD80ScanStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_IO_TIMEOUT);
    FaultAt = 0;
    CHECK(RequestCount == 3 && Run->ScanPhase == AicD80ScanFailed);
    CHECK(AicSdioD80ScanStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 3);
    *Run = waiting;
    CHECK(AicSdioD80ScanCancel(Run) == STATUS_PENDING && AicSdioD80ScanCancel(Run) == STATUS_PENDING);
    ExpectIo(wait, RTL_NUMBER_OF(wait), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 2 && Run->ScanPhase == AicD80ScanNeedCancelTx);
    ExpectIo(tx, RTL_NUMBER_OF(tx), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, txMdl, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 3 && Run->ScanPhase == AicD80ScanAwaitCancel);
    CHECK(memcmp(Env->TxBuffer, cancelReq, sizeof(cancelReq)) == 0);
    CHECK(AicSdioD80ScanCancel(Run) == STATUS_PENDING);
    cancelWaiting = *Run;

    /* The original scan can finish while firmware is processing cancellation. */
    ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 3 && Env->ScanReports == 1 && Run->ScanPhase == AicD80ScanAwaitCancel);
    RxFixture = cancelCfm;
    RxFixtureBytes = sizeof(cancelCfm);
    cancelCfm[16] = 1;
    ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_DEVICE_PROTOCOL_ERROR);
    CHECK(Run->ScanPhase == AicD80ScanFailed && AicSdioD80ScanCancel(Run) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 3 && Env->ScanReports == 1);
    *Run = cancelWaiting;
    cancelCfm[16] = 0;
    RtlCopyMemory(frames, cancelCfm, sizeof(cancelCfm));
    RtlCopyMemory(frames + sizeof(cancelCfm), cancelCfm, sizeof(cancelCfm));
    RxFixture = frames;
    RxFixtureBytes = 2 * sizeof(cancelCfm);
    ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_DEVICE_PROTOCOL_ERROR);
    CHECK(RequestCount == 3 && Run->ScanPhase == AicD80ScanFailed && Env->ScanReports == 1);
    *Run = cancelWaiting;
    RxFixture = cancelCfm;
    RxFixtureBytes = sizeof(cancelCfm);
    ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_CANCELLED);
    CHECK(Run->ScanPhase == AicD80ScanCancelled && Run->FirmwareScanResultCount == 0);
    CHECK(AicSdioD80ScanEnter(Run, NULL, 0, Deadline) == STATUS_INVALID_DEVICE_STATE);
    CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_CANCELLED);
    CHECK(RequestCount == 3 && Env->ScanReports == 1);

    *Run = cancelWaiting;
    {
        ULONGLONG now = Env->Now;
        Env->Now = Deadline;
        RequestCount = 0;
        CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_IO_TIMEOUT);
        CHECK(RequestCount == 0 && Run->ScanPhase == AicD80ScanFailed);
        Env->Now = now;
    }
    *Run = waiting;
    RequestCount = 0;
    Env->Now = Deadline;
    CHECK(AicSdioD80ScanStep(Run, NULL, RomTestClock, RomTestRx, RomTestReportScan, Env, &io) == STATUS_IO_TIMEOUT);
    CHECK(RequestCount == 0 && Run->ScanPhase == AicD80ScanFailed && Run->FirmwareScanResultCount == 0);
    CHECK(AicSdioD80ScanEnter(Run, NULL, 0, Deadline + 1) == STATUS_INVALID_DEVICE_STATE && RequestCount == 0);
    RxFixture = NULL;
    RxFixtureBytes = 0;
    puts("D80 passive scan SD bus mock passed: copied channel subset, filtered reports, cancellation and deadlines.");
    return 0;
}

static int ReadRomFixture(const char *Path, UCHAR *Buffer, size_t Bytes)
{
    FILE *file = NULL;
    int ok;
    if (fopen_s(&file, Path, "rb") != 0 || file == NULL) return 0;
    ok = fread(Buffer, 1, Bytes, file) == Bytes && fgetc(file) == EOF && !ferror(file);
    return fclose(file) == 0 && ok;
}

static VOID PutRomWord(UCHAR *Buffer, ULONG Word)
{
    ULONG i;
    for (i = 0; i < 4; ++i) Buffer[i] = (UCHAR)(Word >> (8 * i));
}

static NTSTATUS RomTestPoll(AIC_D80_ROM_D0 *Run, ROM_TEST_ENV *Env, ULONG *Wait, AIC_D80_IO_RESULT *Io)
{
    if (Run->Phase == AicD80RomIdentitySession)
        return AicSdioD80RomIdentityStep(Run, RomTestClock, RomTestTx, RomTestRx, Env, Wait, Io);
    return AicSdioD80RomStep(Run, RomTestClock, RomTestTx, RomTestRx, Env, Wait, Io);
}

static int TestRomSetup(AIC_D80_ROM_D0 *Run, ROM_TEST_ENV *Env, ULONG Scenario)
{
    static const IO_STEP getBlock[] = {{0, 0, 0}};
    static const IO_STEP setBlock[] = {{0, 0, 0}, {0xFF, 0, 0}, {0, 0, 0}};
    static const IO_STEP f1[] = {{52, 0x90000E01U, 0}};
    AIC_D80_IO_RESULT io;
    ULONG wait;
    NTSTATUS status;
    ROM_F0_MOCK *f0 = Run->F0Context;

    Env->Now = 0;
    const BOOLEAN changeSize = Scenario == 0 || Scenario == 1 || Scenario == 5;
    const ULONG childRequests = changeSize ? RTL_NUMBER_OF(setBlock) : RTL_NUMBER_OF(getBlock);

    ExpectIo(changeSize ? setBlock : getBlock, childRequests, NULL, 0, SDTD_WRITE, SDTT_CMD_ONLY);
    MockBlockSize = changeSize ? 256 : 512;
    IgnoreBlockSizeSet = Scenario == 1;
    FaultAt = Scenario == 5 ? 2 : 0;
    RtlZeroMemory(f0, sizeof(*f0));
    f0->R5 = Scenario == 2 ? 0x127F : Scenario == 9 ? 0x107E : Scenario == 10 ? 0 : 0x107F;
    f0->ResponseBytes = Scenario == 6 ? 2 : sizeof(ULONG);
    f0->Status = Scenario == 7 ? STATUS_PENDING : Scenario == 8 ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
    status = RomTestPoll(Run, Env, &wait, &io);
    MockBlockSize = 512;
    IgnoreBlockSizeSet = FALSE;
    FaultAt = 0;
    if (Scenario == 1 || Scenario == 2 || Scenario >= 5) {
        CHECK(status == (Scenario == 1 ? STATUS_DEVICE_NOT_READY : Scenario == 5 ? STATUS_IO_TIMEOUT :
                         Scenario == 8 ? STATUS_ACCESS_DENIED : STATUS_DEVICE_PROTOCOL_ERROR));
        CHECK(RequestCount == (Scenario == 5 ? 2U : childRequests) && !Run->FunctionModeSet && wait == 0);
        CHECK(io.Stage == (Scenario == 1 ? AicD80IoBlockSize : Scenario == 5 ? AicD80IoSetBlockSize : AicD80IoVendorF0));
        CHECK(f0->Calls == (Scenario == 1 || Scenario == 5 ? 0U : 1U));
        if (io.Stage == AicD80IoVendorF0)
            CHECK(io.Argument == 0x8001E47F && io.LastR5 == f0->R5 && io.ResponseLength == f0->ResponseBytes);
        return 0;
    }
    CHECK(status == STATUS_PENDING && RequestCount == childRequests && io.Stage == AicD80IoVendorF0 && wait == 1000);
    CHECK(io.Argument == 0x8001E47F && io.LastR5 == 0x107F && io.ResponseLength == sizeof(ULONG));
    CHECK(f0->Calls == 1 && f0->RequestsAtCall == childRequests);
    CHECK(!Run->FunctionModeSet && !Run->AwaitingReply);
    Env->Now = 999;
    CHECK(RomTestPoll(Run, Env, &wait, &io) == STATUS_PENDING);
    CHECK(RequestCount == childRequests && f0->Calls == 1 && wait == 1);
    Env->Now = Scenario == 4 ? Run->DeadlineUs : 1000;
    ExpectIo(f1, RTL_NUMBER_OF(f1), NULL, 0, SDTD_WRITE, SDTT_CMD_ONLY);
    FaultAt = Scenario == 3 ? 1 : 0;
    status = RomTestPoll(Run, Env, &wait, &io);
    FaultAt = 0;
    CHECK(status == (Scenario == 0 ? STATUS_PENDING : STATUS_IO_TIMEOUT));
    CHECK(wait == 0 && RequestCount == (Scenario == 4 ? 0U : 1U));
    if (Scenario != 4) CHECK(io.Stage == AicD80IoFunctionMode);
    CHECK(Run->FunctionModeSet == (Scenario == 0) && !Run->AwaitingReply && f0->Calls == 1);
    return 0;
}

static int TestRomPreId(AIC_D80_ROM_D0 *Run, ROM_TEST_ENV *Env, ULONG Scenario)
{
    static const IO_STEP tx[] = {{0, 0, 0}, {52, 0x10000600, 1}, {53, 0x98002001, 0}};
    static const IO_STEP rx[] = {{52, 0x10000800, 1}, {0, 0, 0}, {53, 0x18001E01, 0}};
    static const UCHAR payload[] = {0x58, 0x00, 0x50, 0x40, 0x40, 0, 0, 0};
    UCHAR cfm[24] = {20, 0, 0x91, 0, (AicD80WriteWord + 1) & 0xFF, (AicD80WriteWord + 1) >> 8,
                     0, 0, 0, 0, 8};
    AIC_D80_IO_RESULT io;
    ULONG wait;

    ExpectIo(tx, RTL_NUMBER_OF(tx), &Env->Tx, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(RomTestPoll(Run, Env, &wait, &io) == STATUS_PENDING);
    CHECK(RequestCount == 3 && Run->AwaitingReply && !Run->PreIdWriteConfirmed && Run->IdentityReads == 0);
    CHECK(Env->TxBuffer[8] == (AicD80WriteWord & 0xFF) && Env->TxBuffer[9] == (AicD80WriteWord >> 8));
    CHECK(RtlCompareMemory(Env->TxBuffer + 16, payload, sizeof(payload)) == sizeof(payload));
    if (Scenario == 3) {
        Env->Now = Run->DeadlineUs;
        CHECK(RomTestPoll(Run, Env, &wait, &io) == STATUS_IO_TIMEOUT);
        CHECK(RequestCount == 3 && !Run->AwaitingReply && !Run->PreIdWriteConfirmed && Run->IdentityReads == 0);
        return 0;
    }
    PutRomWord(cfm + 16, Scenario == 1 ? 0x40500000U : 0x40500058U);
    PutRomWord(cfm + 20, Scenario == 2 ? 0 : 0x40U);
    RxFixture = cfm;
    RxFixtureBytes = sizeof(cfm);
    ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(RomTestPoll(Run, Env, &wait, &io) ==
          (Scenario == 0 ? STATUS_PENDING : STATUS_DEVICE_PROTOCOL_ERROR));
    CHECK(RequestCount == 3 && !Run->AwaitingReply && Run->PreIdWriteConfirmed == (Scenario == 0) &&
          Run->IdentityReads == 0);
    RxFixture = NULL;
    RxFixtureBytes = 0;
    return 0;
}

static int TestRomIdentity(AIC_D80_ROM_D0 *Run, ROM_TEST_ENV *Env, ULONG ChipWord, BOOLEAN BadAddress,
                           NTSTATUS Expected)
{
    static const IO_STEP tx[] = {{0, 0, 0}, {52, 0x10000600, 1}, {53, 0x98002001, 0}};
    static const IO_STEP rx[] = {{52, 0x10000800, 1}, {0, 0, 0}, {53, 0x18001E01, 0}};
    static const ULONG addresses[] = {0x40500000U, 0x00000004U};
    UCHAR cfm[24] = {20, 0, 0x91, 0, 0, 0, 0, 0, 0, 0, 8};
    UCHAR offsetBytes[4];
    AIC_D80_IO_RESULT io;
    ULONG i, wait;

    cfm[4] = (AicD80ReadWord + 1) & 0xFF;
    cfm[5] = (UCHAR)((AicD80ReadWord + 1) >> 8);
    for (i = 0; i < RTL_NUMBER_OF(addresses); ++i) {
        ExpectIo(tx, RTL_NUMBER_OF(tx), &Env->Tx, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
        CHECK(RomTestPoll(Run, Env, &wait, &io) == STATUS_PENDING);
        CHECK(RequestCount == 3 && Run->AwaitingReply && Run->IdentityReads == i);
        CHECK(Run->Request.Command == AicD80ReadWord && Run->Request.Address == addresses[i]);
        PutRomWord(offsetBytes, addresses[i]);
        CHECK(Env->TxBuffer[8] == (AicD80ReadWord & 0xFF) && Env->TxBuffer[9] == (AicD80ReadWord >> 8));
        CHECK(RtlCompareMemory(Env->TxBuffer + 16, offsetBytes, sizeof(offsetBytes)) == sizeof(offsetBytes));
        if (i == 1 && Expected == STATUS_IO_TIMEOUT) {
            Env->Now = Run->DeadlineUs;
            CHECK(RomTestPoll(Run, Env, &wait, &io) == STATUS_IO_TIMEOUT);
            CHECK(wait == 0 && RequestCount == 3 && !Run->AwaitingReply);
            return 0;
        }
        PutRomWord(cfm + 16, addresses[i] + (i == 1 && BadAddress ? 4U : 0U));
        PutRomWord(cfm + 20, i == 0 ? ChipWord : 0x00000820U);
        RxFixture = cfm;
        RxFixtureBytes = sizeof(cfm);
        ExpectIo(rx, RTL_NUMBER_OF(rx), &Env->Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
        CHECK(RomTestPoll(Run, Env, &wait, &io) ==
              (i == 0 ? STATUS_PENDING : Expected));
        CHECK(RequestCount == 3 && !Run->AwaitingReply);
    }
    RxFixture = NULL;
    RxFixtureBytes = 0;
    return 0;
}

/* Models an independent hardware session. Closing alone is not a reset
 * outside this mock; no simulated requests carry over between scenarios. */
static int ReopenRomMock(AIC_SDIO_PROBE_CONTEXT *Probe)
{
    AIC_SDIO_PROBE_RESULT identity;
    CHECK(AicSdioProbeClose(Probe) == STATUS_SUCCESS);
    IoSteps = NULL;
    RequestCount = 0;
    CHECK(AicSdioD80OpenManaged(Probe, PDO, LOWER, &identity) == STATUS_SUCCESS);
    CHECK(!Probe->StartupUsed && Probe->StartupOwner == NULL);
    return 0;
}

static int TestRomIdentityD0(AIC_SDIO_PROBE_CONTEXT *Probe)
{
    static const struct {
        ULONG ChipWord;
        ULONG PreIdScenario;
        BOOLEAN BadAddress;
        NTSTATUS Expected;
    } cases[] = {
        {0x0007ABCDU, 0, FALSE, STATUS_SUCCESS},
        {0x00FF1234U, 0, FALSE, STATUS_SUCCESS}, /* Unknown H revision: collect, never boot. */
        {0x00070000U, 0, TRUE, STATUS_DEVICE_PROTOCOL_ERROR},
        {0x00070000U, 0, FALSE, STATUS_IO_TIMEOUT},
        {0, 2, FALSE, STATUS_DEVICE_PROTOCOL_ERROR}
    };
    static const AIC_D80_U02_ASSETS noAssets = {0};
    static const AIC_D80_PATCH_SETTINGS noSettings = {0};
    AIC_D80_ROM_D0 run = {0};
    AIC_D80_RUNTIME_D0 runtime = {0};
    const AIC_D80_PASSIVE_PROFILE profile = {0};
    ROM_TEST_ENV env = {0};
    ROM_F0_MOCK f0 = {0};
    AIC_D80_IO_RESULT io;
    const ULONGLONG deadline = 10000;
    ULONG wait;

    env.Tx.StartVa = env.TxBuffer;
    env.Rx.StartVa = env.RxBuffer;
    env.Tx.MdlFlags = env.Rx.MdlFlags = MDL_SOURCE_IS_NONPAGED_POOL;
    RequestCount = 0;
    CHECK(AicSdioD80RomIdentityEnter(&run, Probe, NULL, NULL, AicD80RomF0PadNotRequired,
                                     deadline) == STATUS_NOT_SUPPORTED);
    CHECK(AicSdioD80RomIdentityEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadUnknown,
                                     deadline) == STATUS_NOT_SUPPORTED);
    CHECK(AicSdioD80RomIdentityEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadRequired,
                                     deadline) == STATUS_NOT_SUPPORTED);
    CHECK(RequestCount == 0 && f0.Calls == 0 && run.Probe == NULL && !Probe->StartupUsed);

    for (ULONG i = 0; i < RTL_NUMBER_OF(cases); ++i) {
        ULONG requests, ticks;
        const BOOLEAN success = cases[i].Expected == STATUS_SUCCESS;

        if (i != 0) CHECK(ReopenRomMock(Probe) == 0);
        RequestCount = 0;
        CHECK(AicSdioD80RomIdentityEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                                         deadline) == STATUS_SUCCESS);
        CHECK(run.Phase == AicD80RomIdentitySession && Probe->StartupOwner == &run && Probe->StartupUsed);
        CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == 0);
        CHECK(TestRomSetup(&run, &env, 0) == 0);
        CHECK(TestRomPreId(&run, &env, cases[i].PreIdScenario) == 0);
        if (cases[i].PreIdScenario == 0) {
            CHECK(TestRomIdentity(&run, &env, cases[i].ChipWord, cases[i].BadAddress, cases[i].Expected) == 0);
            CHECK(run.IdentityReads == (success ? 2 : 1) && run.ChipIdWord == cases[i].ChipWord);
        }
        CHECK(run.Phase == (success ? AicD80RomIdentityConfirmed : AicD80RomIdentityFailed));
        CHECK(!run.AwaitingReply && !run.PostStartComplete && run.Boot.Phase == AicD80U02Invalid);
        if (success) {
            CHECK(run.SubrevisionWord == 0x00000820U && run.Silicon.Subrevision == 0x82U);
            CHECK(run.Silicon.Revision == (i == 0 ? 7 : 0x3F) && run.Silicon.IsChipIdH == (i != 0));
        } else {
            CHECK(run.SubrevisionWord == 0);
        }

        requests = RequestCount;
        ticks = env.ClockReads;
        env.Now = deadline;
        for (ULONG repeat = 0; repeat < 2; ++repeat) {
            wait = 123;
            CHECK(AicSdioD80RomIdentityStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) ==
                  (success ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_STATE));
            CHECK(wait == 0);
        }
        CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(AicSdioD80PollStartup(&run, &runtime, NULL, deadline, &profile, deadline, RomTestClock,
                                    RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(AicSdioD80RomPostStart(&run, RomTestClock, &env, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(AicSdioD80RuntimeTakeRom(&runtime, &run, deadline) == STATUS_INVALID_DEVICE_STATE);
        CHECK(AicSdioD80StartupTakeRom(&runtime, &run, NULL, deadline) == STATUS_INVALID_DEVICE_STATE);
        CHECK(AicSdioProbeClose(Probe) == STATUS_DEVICE_BUSY);
        CHECK(RequestCount == requests && env.ClockReads == ticks && f0.Calls == 1);
        CHECK(Probe->StartupOwner == &run && runtime.Probe == NULL && AicSdioD80RomLeave(&run));
        CHECK(Probe->StartupOwner == NULL && Probe->StartupUsed && run.Phase == AicD80RomInactive);
        CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                                 &noAssets, &noSettings, deadline) == STATUS_INVALID_DEVICE_STATE);
        CHECK(AicSdioD80RomIdentityEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                                         deadline) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == requests);
    }
    puts("D80 ROM identity-only mock passed: raw words, wrong reply, timeout, no upload or runtime handoff.");
    return 0;
}

static int TestRomD0(AIC_SDIO_PROBE_CONTEXT *Probe, char **Paths)
{
    static UCHAR adid[1708], patch[28468], table[23272], fmac[332536];
    const AIC_D80_U02_ASSETS assets = AicD80EmbeddedU02;
    const AIC_D80_PATCH_SETTINGS settings = {-1, 5, 2, 1500000, 1, 1, 0x6F2F};
    static const IO_STEP tx[] = {{0, 0, 0}, {52, 0x10000600, 2}, {53, 0x98002003, 0}};
    static const IO_STEP rx[] = {{52, 0x10000800, 1}, {0, 0, 0}, {53, 0x18001E01, 0}};
    static const IO_STEP noCredit[] = {{0, 0, 0}, {52, 0x10000600, 1}};
    static const IO_STEP txRuntime[] = {{0, 0, 0}, {52, 0x10000600, 1}, {53, 0x98002001, 0}};
    static const UCHAR runtimeIds[] = {0x7C, 0x81, 0x78, 0x6A, 0x74, 0x01, 0x05};
    static const UCHAR runtimeLengths[] = {2, 64, 0, 16, 6, 0, 28};
    static const UCHAR runtimePayloads[][64] = {
        {1, 0x20}, {3, 'U', '0', '2'}, {0}, {1, 2, 3, 4}, {2, 0x23, 0x45, 0x67, 0x89, 0xAB}, {0},
        {1, 2, 3, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 8, 0, 2}
    };
    const ULONGLONG deadline = 2000;
    ROM_TEST_ENV env = {0};
    ROM_F0_MOCK f0 = {0};
    AIC_D80_ROM_D0 run = {0};
    AIC_D80_ROM_D0 other = {0};
    AIC_D80_RUNTIME_D0 runtime = {0};
    AIC_D80_PASSIVE_PROFILE profile = {0};
    AIC_D80_RUNTIME_POWER_PROFILE power = {0};
    AIC_D80_IO_RESULT io;
    IO_STEP writeSteps[RTL_NUMBER_OF(tx)];
    UCHAR fixture[80];
    ULONG wait, step, bytes, scenario;

    CHECK(ReadRomFixture(Paths[0], table, sizeof(table)));
    CHECK(ReadRomFixture(Paths[1], fmac, sizeof(fmac)));
    CHECK(ReadRomFixture(Paths[2], adid, sizeof(adid)));
    CHECK(ReadRomFixture(Paths[3], patch, sizeof(patch)));
    CHECK(assets.Adid.Bytes == sizeof(adid) && RtlCompareMemory(assets.Adid.Data, adid, sizeof(adid)) == sizeof(adid));
    CHECK(assets.BtPatch.Bytes == sizeof(patch) && RtlCompareMemory(assets.BtPatch.Data, patch, sizeof(patch)) == sizeof(patch));
    CHECK(assets.PatchTable.Bytes == sizeof(table) && RtlCompareMemory(assets.PatchTable.Data, table, sizeof(table)) == sizeof(table));
    CHECK(assets.Fmac.Bytes == sizeof(fmac) && RtlCompareMemory(assets.Fmac.Data, fmac, sizeof(fmac)) == sizeof(fmac));
    puts("Embedded WLAN U02 asset mock passed: all four linked blobs are byte-identical to their input files.");
    env.Tx.StartVa = env.TxBuffer;
    env.Rx.StartVa = env.RxBuffer;
    env.Tx.MdlFlags = env.Rx.MdlFlags = MDL_SOURCE_IS_NONPAGED_POOL;

    RequestCount = 0;
    CHECK(AicSdioD80RomEnter(&run, Probe, NULL, NULL, AicD80RomF0PadNotRequired,
                             &assets, &settings, deadline) == STATUS_NOT_SUPPORTED);
    CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadUnknown,
                             &assets, &settings, deadline) == STATUS_NOT_SUPPORTED);
    CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadRequired,
                             &assets, &settings, deadline) == STATUS_NOT_SUPPORTED);
    CHECK(RequestCount == 0 && run.Probe == NULL && f0.Calls == 0);

    CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                             &assets, &settings, deadline) == STATUS_SUCCESS);
    CHECK(AicSdioD80RomEnter(&other, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                             &assets, &settings, deadline) == STATUS_INVALID_DEVICE_STATE);
    CHECK(Probe->StartupOwner == &run && RequestCount == 0);
    CHECK(AicSdioD80RomIdentityStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
    {
        const ULONG closed = CloseCount;
        CHECK(AicSdioProbeClose(Probe) == STATUS_DEVICE_BUSY);
        CHECK(CloseCount == closed && Probe->IsOpen && Probe->StartupOwner == &run);
    }
    CHECK(AicSdioD80RuntimeTakeRom(&runtime, &run, deadline) == STATUS_INVALID_DEVICE_STATE);
    CHECK(AicSdioD80RomPostStart(&run, RomTestClock, &env, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(TestRomSetup(&run, &env, 0) == 0);
    CHECK(TestRomPreId(&run, &env, 0) == 0);
    CHECK(TestRomIdentity(&run, &env, 0x00070000U, FALSE, STATUS_PENDING) == 0);
    CHECK(run.IdentityReads == 2 && run.Silicon.Revision == 7 &&
          run.Silicon.Subrevision == 0x82 && !run.Silicon.IsChipIdH);
    RtlCopyMemory(power.FirmwareVersion, "U02", 3);
    power.FirmwareVersionLength = 3;
    power.VendorInfo = 0x20;
    power.Table.Legacy24G[0] = -7;
#define POLL_STARTUP() AicSdioD80PollStartup(&run, &runtime, &power, deadline, &profile, deadline, \
                                           RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io)
    ExpectIo(noCredit, RTL_NUMBER_OF(noCredit), &env.Tx, 1536, SDTD_WRITE, SDTT_MULTI_BLOCK_NO_CMD12);
    CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_PENDING);
    CHECK(RequestCount == 2 && !run.AwaitingReply && run.Request.Address == 0x00201940U);
    for (step = 0; step < 3244; ++step) {
        const int upload = step < 30 || (step >= 2904 && step < 3229);
        UCHAR *cfm = fixture + 8;
        bytes = upload ? 1536U : 512U;
        RtlCopyMemory(writeSteps, tx, sizeof(tx));
        writeSteps[2].Argument = upload ? 0x98002003 : 0x98002001;
        ExpectIo(writeSteps, RTL_NUMBER_OF(writeSteps), &env.Tx, bytes, SDTD_WRITE,
                 upload ? SDTT_MULTI_BLOCK_NO_CMD12 : SDTT_SINGLE_BLOCK);
        CHECK(POLL_STARTUP() == STATUS_PENDING);
        CHECK(RequestCount == 3 && io.BytesTransferred == bytes && run.AwaitingReply);
        CHECK(env.TxBuffer[8] == (UCHAR)run.Request.Command);
        if (step == 2904) CHECK(run.Request.Address == 0x00120000U);
        RtlZeroMemory(fixture, sizeof(fixture));
        fixture[0] = 3;
        fixture[2] = 0x13; /* A log record before the confirmation. */
        cfm[2] = 0x91;
        cfm[4] = (UCHAR)(run.Request.Command + 1);
        cfm[5] = 4;
        if (upload || step == 3243) {
            cfm[0] = 16;
            cfm[10] = 4;
            cfm[16] = step == 3243 ? 0xA5 : 0;
        } else {
            cfm[0] = 20;
            cfm[10] = 8;
            PutRomWord(cfm + 16, run.Request.Address);
            if (step >= 3229 && step < 3233) {
                CHECK(run.Request.Address >= 0x00120000U && run.Request.Address <= 0x001201A4U);
                RtlCopyMemory(cfm + 20, fmac + (run.Request.Address - 0x00120000U), 4);
            } else {
                PutRomWord(cfm + 20, run.Request.Word);
            }
        }
        RxFixture = fixture;
        RxFixtureBytes = sizeof(fixture);
        ExpectIo(rx, RTL_NUMBER_OF(rx), &env.Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
        CHECK(POLL_STARTUP() == STATUS_PENDING);
        CHECK(RequestCount == 3 && !run.AwaitingReply);
        if (step == 2880) {
            /* The settle interval cannot consume the entire remaining budget. */
            other = run;
            other.DeadlineUs = env.Now + 500;
            Probe->StartupOwner = &other;
            CHECK(AicSdioD80RomStep(&other, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_IO_TIMEOUT);
            CHECK(wait == 0 && RequestCount == 3 && other.Boot.Phase == AicD80U02Failed);
            CHECK(AicSdioD80RomLeave(&other));
            Probe->StartupOwner = &run;
            CHECK(POLL_STARTUP() == STATUS_PENDING);
            CHECK(wait == 500 && RequestCount == 3);
            env.Now += 499;
            CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_PENDING);
            CHECK(wait == 1 && RequestCount == 3);
            ++env.Now;
        }
    }
    CHECK(run.Boot.Phase == AicD80U02RomConfirmed && run.Boot.Fmac.RomBootStatus == 0xA5);
    {
        static const IO_STEP wake[] = {{52, 0x90000404, 0}};
        const AIC_D80_RUNTIME_POWER_PROFILE invalidPower = {0};
        CHECK(AicSdioD80StartupTakeRom(&runtime, &run, &invalidPower, deadline) == STATUS_INVALID_PARAMETER);
        CHECK(run.Probe == Probe && Probe->StartupOwner == &run && runtime.Probe == NULL);
        CHECK(AicSdioD80StartupTakeRom(&runtime, &run, &power, deadline) == STATUS_INVALID_DEVICE_STATE);
        CHECK(run.Probe == Probe && Probe->StartupOwner == &run && runtime.Probe == NULL);
        for (scenario = 0; scenario < 5; ++scenario) {
            const ULONGLONG before = env.Now;
            other = run;
            Probe->StartupOwner = &other;
            ExpectIo(wake, RTL_NUMBER_OF(wake), NULL, 0, SDTD_WRITE, SDTT_CMD_ONLY);
            if (scenario == 0) FaultAt = 1;
            if (scenario == 1) R5Error = 0x200;
            if (scenario == 2) env.Now = deadline;
            if (scenario == 3) PendingAt = 1;
            if (scenario == 4) { env.ExpireAt = deadline; env.ExpireOnRead = env.ClockReads + 2; }
            CHECK(AicSdioD80RomPostStart(&other, RomTestClock, &env, &io) ==
                  (scenario == 1 || scenario == 3 ? STATUS_DEVICE_PROTOCOL_ERROR : STATUS_IO_TIMEOUT));
            FaultAt = PendingAt = R5Error = 0;
            env.ExpireOnRead = 0;
            env.Now = before;
            CHECK(other.Boot.Phase == AicD80U02Failed && !other.PostStartComplete);
            CHECK(AicSdioD80RomPostStart(&other, RomTestClock, &env, &io) == STATUS_INVALID_DEVICE_STATE);
            CHECK(AicSdioD80RuntimeTakeRom(&runtime, &other, deadline) == STATUS_INVALID_DEVICE_STATE);
            CHECK(RequestCount == (scenario == 2 ? 0U : 1U) && Probe->StartupOwner == &other);
            CHECK(AicSdioD80RomLeave(&other));
            Probe->StartupOwner = &run;
        }
        ExpectIo(wake, RTL_NUMBER_OF(wake), NULL, 0, SDTD_WRITE, SDTT_CMD_ONLY);
        CHECK(POLL_STARTUP() == STATUS_PENDING);
        CHECK(wait == 0 && io.Stage == AicD80IoPostStartWake && io.Argument == 0x90000404U);
        CHECK(run.Probe == NULL && Probe->StartupOwner == &runtime);
        CHECK(AicD80RuntimeSetTxPower(&runtime.Handshake, &power) == AicD80BadArgument);
    }
    CHECK(runtime.Probe == Probe && !AicSdioD80RomLeave(&run));
    CHECK(AicSdioD80RuntimeTakeRom(&runtime, &run, deadline) == STATUS_INVALID_DEVICE_STATE);
    CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 1);

    profile.PhyVersion1 = 0x3412;
    profile.PhyVersion2 = 0x7856;
    profile.Start.LowPowerClockPpm = 20;
    profile.ChannelCount = 2;
    profile.Channels[0].FrequencyMhz = 2412;
    profile.Channels[1].FrequencyMhz = 2437;
    for (step = 0; step < RTL_NUMBER_OF(runtimeIds); ++step) {
        PMDL txMdl = RomTestTx(&env, 512);
        ExpectIo(txRuntime, RTL_NUMBER_OF(txRuntime), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
        CHECK(POLL_STARTUP() == STATUS_PENDING);
        CHECK(RequestCount == 3 && runtime.Handshake.Pending && env.TxBuffer[8] == runtimeIds[step] - 1);
        if (runtimeIds[step] == 0x78) CHECK(env.TxBuffer[16] == 1 && env.TxBuffer[17] == 249);
        RtlZeroMemory(fixture, sizeof(fixture));
        fixture[0] = (UCHAR)(12 + runtimeLengths[step]);
        fixture[2] = 0x11;
        fixture[4] = runtimeIds[step];
        fixture[10] = runtimeLengths[step];
        RtlCopyMemory(fixture + 16, runtimePayloads[step], runtimeLengths[step]);
        if (runtimeIds[step] == 0x05) {
            PutRomWord(fixture + 28, 0x3412);
            PutRomWord(fixture + 32, 0x7856);
        }
        if (runtimeIds[step] == 0x81 || runtimeIds[step] == 0x78) {
            AIC_D80_RUNTIME_HANDSHAKE waiting = runtime.Handshake;
            if (runtimeIds[step] == 0x81) runtime.Handshake.Power.VendorInfo ^= 1;
            else { fixture[0] = 13; fixture[10] = 1; }
            ExpectIo(rx, RTL_NUMBER_OF(rx), &env.Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicSdioD80RuntimeStep(&runtime, NULL, RomTestClock, RomTestRx, &env, &io) == STATUS_DEVICE_PROTOCOL_ERROR);
            CHECK(RequestCount == 3 && runtime.Handshake.Phase == AicD80RuntimeFailed);
            CHECK(AicSdioD80RuntimeStep(&runtime, txMdl, RomTestClock, RomTestRx, &env, &io) == STATUS_INVALID_DEVICE_STATE);
            runtime.Handshake = waiting;
            if (runtimeIds[step] == 0x81) {
                fixture[17] = 'X'; /* Correct length and vendor, different firmware bytes. */
                ExpectIo(rx, RTL_NUMBER_OF(rx), &env.Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
                CHECK(AicSdioD80RuntimeStep(&runtime, NULL, RomTestClock, RomTestRx, &env, &io) == STATUS_DEVICE_PROTOCOL_ERROR);
                CHECK(runtime.Handshake.Phase == AicD80RuntimeFailed && RequestCount == 3);
                CHECK(AicSdioD80RuntimeStep(&runtime, txMdl, RomTestClock, RomTestRx, &env, &io) == STATUS_INVALID_DEVICE_STATE);
                CHECK(RequestCount == 3);
                fixture[17] = 'U';
                runtime.Handshake = waiting;
            }
            fixture[0] = (UCHAR)(12 + runtimeLengths[step]);
            fixture[10] = runtimeLengths[step];
        }
        if (step == RTL_NUMBER_OF(runtimeIds) - 1) {
            AIC_D80_RUNTIME_D0 waiting = runtime;
            ULONG branch;
            CHECK(env.Now != 0 && env.Now < deadline);
            for (branch = 0; branch < 2; ++branch) {
                AIC_D80_PASSIVE_PROFILE candidate = profile;
                if (branch == 1) candidate.PhyVersion1 ^= 1;
                ExpectIo(rx, RTL_NUMBER_OF(rx), &env.Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
                CHECK(AicSdioD80StartupStep(&runtime, &candidate, branch == 0 ? env.Now : deadline,
                                            NULL, RomTestClock, RomTestRx, &env, &io) ==
                      (branch == 0 ? STATUS_IO_TIMEOUT : STATUS_NOT_SUPPORTED));
                CHECK(RequestCount == 3 && !runtime.Handshake.Pending && !runtime.Lmac.Pending);
                CHECK(runtime.Handshake.Phase == AicD80RuntimeFailed && runtime.Lmac.Phase == AicD80LmacFailed);
                CHECK(runtime.Lmac.Vif == 0xFF && runtime.Probe == Probe && Probe->StartupOwner == &runtime);
                CHECK(AicSdioD80StartupStep(&runtime, &profile, deadline, txMdl,
                                            RomTestClock, RomTestRx, &env, &io) == STATUS_INVALID_DEVICE_STATE);
                CHECK(RequestCount == 3);
                CHECK(AicSdioD80RuntimeLeave(&runtime) && !AicSdioD80RuntimeLeave(&runtime));
                CHECK(Probe->StartupOwner == NULL && Probe->StartupUsed && RequestCount == 3);
                runtime = waiting; /* Restore the independent pending-RX mock fixture. */
                Probe->StartupOwner = &runtime;
            }
        }
        ExpectIo(rx, RTL_NUMBER_OF(rx), &env.Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
        CHECK(POLL_STARTUP() == STATUS_PENDING);
        CHECK(RequestCount == 3 && !runtime.Handshake.Pending);
    }
    CHECK(runtime.Handshake.Phase == AicD80RuntimeControlConfirmed);
    CHECK(runtime.Handshake.Rf.RfCalib.RxGain24G == 0x04030201U);
    CHECK(runtime.Handshake.Identity.MacAddress[5] == 0xAB && runtime.Handshake.Version.LmacVersion == 0x04030201U);
    {
        static const USHORT ids[] = {0x1401, 0x1403, 0x0003, 0x0007};
        static const IO_STEP creditWait[] = {{0, 0, 0}, {52, 0x10000600, 0}};
        AIC_D80_RUNTIME_D0 initial;
        PMDL txMdl = RomTestTx(&env, 512);
        CHECK(runtime.Handshake.LmacTaken && runtime.Lmac.Phase == AicD80LmacNeedMe && !runtime.Lmac.Pending);
        Probe->StartupOwner = &run;
        CHECK(AicSdioD80StartupStep(&runtime, &profile, deadline, txMdl, RomTestClock, RomTestRx, &env, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == 3);
        Probe->StartupOwner = &runtime;
        CHECK(AicSdioD80RuntimeStep(&runtime, NULL, RomTestClock, RomTestRx, &env, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(AicSdioD80LmacEnter(&runtime, &profile, deadline) == STATUS_INVALID_DEVICE_STATE);
        initial = runtime;
        ExpectIo(txRuntime, RTL_NUMBER_OF(txRuntime), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
        FaultAt = 3;
        CHECK(AicSdioD80StartupStep(&runtime, &profile, deadline, txMdl, RomTestClock, RomTestRx, &env, &io) == STATUS_IO_TIMEOUT);
        FaultAt = 0;
        CHECK(runtime.Lmac.Phase == AicD80LmacFailed && runtime.Handshake.Phase == AicD80RuntimeFailed && RequestCount == 3);
        CHECK(AicSdioD80StartupStep(&runtime, &profile, deadline, txMdl, RomTestClock, RomTestRx, &env, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == 3);

        runtime = initial; /* Restore the independent pre-TX mock fixture. */
        env.ExpireAt = deadline;
        env.ExpireOnRead = env.ClockReads + 3;
        ExpectIo(txRuntime, RTL_NUMBER_OF(txRuntime), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
        CHECK(AicSdioD80LmacStep(&runtime, txMdl, RomTestClock, RomTestRx, &env, &io) == STATUS_IO_TIMEOUT);
        CHECK(runtime.Lmac.Phase == AicD80LmacFailed && RequestCount == 2);
        env.Now = deadline - 1;
        env.ExpireOnRead = 0;
        runtime = initial;
        ExpectIo(creditWait, RTL_NUMBER_OF(creditWait), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
        CHECK(AicSdioD80LmacStep(&runtime, txMdl, RomTestClock, RomTestRx, &env, &io) == STATUS_PENDING);
        CHECK(!runtime.Lmac.Pending && RequestCount == 2);
        for (step = 0; step < RTL_NUMBER_OF(ids); ++step) {
            UCHAR params = (UCHAR)(step == 3 ? 2 : 0);
            ExpectIo(txRuntime, RTL_NUMBER_OF(txRuntime), txMdl, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
            CHECK(POLL_STARTUP() == STATUS_PENDING);
            CHECK(runtime.Lmac.Pending && RequestCount == 3);
            CHECK(env.TxBuffer[8] == (UCHAR)(ids[step] - 1) && env.TxBuffer[9] == (UCHAR)(ids[step] >> 8));
            RtlZeroMemory(fixture, sizeof(fixture));
            fixture[0] = (UCHAR)(12 + params);
            fixture[2] = 0x11;
            fixture[4] = (UCHAR)ids[step];
            fixture[5] = (UCHAR)(ids[step] >> 8);
            fixture[10] = params;
            fixture[17] = 1;
            ExpectIo(rx, RTL_NUMBER_OF(rx), &env.Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(POLL_STARTUP() == (step == 3 ? STATUS_SUCCESS : STATUS_PENDING));
            CHECK(!runtime.Lmac.Pending && RequestCount == 3);
        }
        CHECK(runtime.Lmac.Phase == AicD80LmacStaConfirmed && runtime.Lmac.Vif == 1);
        CHECK(Probe->StartupOwner == &runtime);
        CHECK(POLL_STARTUP() == STATUS_SUCCESS && RequestCount == 3);
#undef POLL_STARTUP
        puts("D80 managed D0 startup poll mock passed: ROM, wake, runtime, confirmed STA VIF and fail-stop.");
        {
            const AIC_D80_OPEN_TARGET target = {{2412, 0}, {2, 3, 4, 5, 6, 7}, {'A'}, 1, 1};
            RequestCount = 0;
            CHECK(AicSdioD80OpenConnectEnter(&runtime, &target, TRUE, deadline) == STATUS_INVALID_DEVICE_STATE);
            CHECK(RequestCount == 0);
        }
        CHECK(TestScanD0(&runtime, &env, deadline) == 0);
    }
    {
        const ULONG closed = CloseCount;
        CHECK(AicSdioProbeClose(Probe) == STATUS_DEVICE_BUSY);
        CHECK(CloseCount == closed && Probe->IsOpen && Probe->StartupOwner == &runtime);
    }
    CHECK(AicSdioD80RuntimeLeave(&runtime) && !AicSdioD80RuntimeLeave(&runtime));
    CHECK(AicSdioD80RuntimeStep(&runtime, NULL, RomTestClock, RomTestRx, &env, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 0);
    CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                             &assets, &settings, deadline) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 0 && Probe->StartupUsed && Probe->StartupOwner == NULL);

    for (scenario = 0; scenario < 4; ++scenario) {
        CHECK(ReopenRomMock(Probe) == 0);
        env.Now = 0;
        CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                                 &assets, &settings, deadline) == STATUS_SUCCESS);
        CHECK(TestRomSetup(&run, &env, 0) == 0);
        CHECK(TestRomPreId(&run, &env, 0) == 0);
        CHECK(TestRomIdentity(&run, &env, 0x00070000U, FALSE, STATUS_PENDING) == 0);
        ExpectIo(tx, RTL_NUMBER_OF(tx), &env.Tx, 1536, SDTD_WRITE, SDTT_MULTI_BLOCK_NO_CMD12);
        FaultAt = scenario == 0 ? 3 : 0;
        ShortTransfer = scenario == 1;
        CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) ==
              (scenario == 0 ? STATUS_IO_TIMEOUT : scenario == 1 ? STATUS_IO_DEVICE_ERROR : STATUS_PENDING));
        CHECK(RequestCount == 3);
        FaultAt = 0;
        ShortTransfer = FALSE;
        if (scenario == 2) {
            env.Now = deadline;
            CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_IO_TIMEOUT);
        } else if (scenario == 3) {
            RtlZeroMemory(fixture, sizeof(fixture));
            fixture[0] = 28;
            fixture[2] = 0x11;
            fixture[4] = 0x17;
            fixture[5] = 4;
            fixture[10] = 16;
            RxFixture = fixture;
            RxFixtureBytes = sizeof(fixture);
            ExpectIo(rx, RTL_NUMBER_OF(rx), &env.Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
            CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_DEVICE_PROTOCOL_ERROR);
        }
        CHECK(RequestCount == 3 && run.Boot.Phase == AicD80U02Failed && !run.AwaitingReply);
        CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == 3 && AicSdioD80RomLeave(&run));
        CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                                 &assets, &settings, deadline) == STATUS_INVALID_DEVICE_STATE);
    }
    for (scenario = 0; scenario < 5; ++scenario) {
        static const ULONG chips[] = {0x00C70000U, 0x00010000U, 0x000F0000U, 0x00020000U, 0x00070000U};
        const BOOLEAN badAddress = scenario == 4;
        CHECK(ReopenRomMock(Probe) == 0);
        CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                                 &assets, &settings, deadline) == STATUS_SUCCESS);
        CHECK(TestRomSetup(&run, &env, 0) == 0);
        CHECK(TestRomPreId(&run, &env, 0) == 0);
        CHECK(TestRomIdentity(&run, &env, chips[scenario], badAddress,
                              badAddress ? STATUS_DEVICE_PROTOCOL_ERROR : STATUS_NOT_SUPPORTED) == 0);
        CHECK(run.IdentityReads == 1 && run.Boot.Phase == AicD80U02Failed);
        CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(AicSdioD80RuntimeTakeRom(&runtime, &run, deadline) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == 3 && AicSdioD80RomLeave(&run));
    }
    for (scenario = 1; scenario <= 3; ++scenario) {
        CHECK(ReopenRomMock(Probe) == 0);
        CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                                 &assets, &settings, deadline) == STATUS_SUCCESS);
        CHECK(TestRomSetup(&run, &env, 0) == 0);
        CHECK(TestRomPreId(&run, &env, scenario) == 0);
        CHECK(run.Boot.Phase == AicD80U02Failed);
        CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == 3 && AicSdioD80RomLeave(&run));
    }
    for (scenario = 1; scenario <= 10; ++scenario) {
        const ULONG requests[] = {0, 3, 1, 1, 0, 2, 1, 1, 1, 1, 1};
        ULONG calls;
        CHECK(ReopenRomMock(Probe) == 0);
        CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                                 &assets, &settings, deadline) == STATUS_SUCCESS);
        CHECK(TestRomSetup(&run, &env, scenario) == 0);
        calls = f0.Calls;
        CHECK(run.Boot.Phase == AicD80U02Failed);
        CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == requests[scenario] && f0.Calls == calls && AicSdioD80RomLeave(&run));
    }
    /* Timeout after frame preparation must not submit the firmware write. */
    CHECK(ReopenRomMock(Probe) == 0);
    CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                             &assets, &settings, deadline) == STATUS_SUCCESS);
    CHECK(TestRomSetup(&run, &env, 0) == 0);
    CHECK(TestRomPreId(&run, &env, 0) == 0);
    CHECK(TestRomIdentity(&run, &env, 0x00070000U, FALSE, STATUS_PENDING) == 0);
    env.ExpireAt = deadline;
    env.ExpireOnRead = env.ClockReads + 3;
    ExpectIo(tx, RTL_NUMBER_OF(tx), &env.Tx, 1536, SDTD_WRITE, SDTT_MULTI_BLOCK_NO_CMD12);
    CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_IO_TIMEOUT);
    CHECK(RequestCount == 2 && wait == 0 && run.Boot.Phase == AicD80U02Failed && !run.AwaitingReply);
    CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 2 && AicSdioD80RomLeave(&run));
    /* A block-size query can finish at the deadline with an RX frame waiting. */
    CHECK(ReopenRomMock(Probe) == 0);
    CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                             &assets, &settings, deadline) == STATUS_SUCCESS);
    CHECK(TestRomSetup(&run, &env, 0) == 0);
    {
        static const IO_STEP preIdTx[] = {{0, 0, 0}, {52, 0x10000600, 1}, {53, 0x98002001, 0}};
        ExpectIo(preIdTx, RTL_NUMBER_OF(preIdTx), &env.Tx, 512, SDTD_WRITE, SDTT_SINGLE_BLOCK);
        CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_PENDING);
        CHECK(RequestCount == 3 && run.AwaitingReply);
    }
    env.ExpireOnRead = env.ClockReads + 4;
    ExpectIo(rx, RTL_NUMBER_OF(rx), &env.Rx, 512, SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_IO_TIMEOUT);
    CHECK(RequestCount == 2 && io.Stage == AicD80IoBlockSize && wait == 0 && run.Boot.Phase == AicD80U02Failed);
    CHECK(AicSdioD80RomStep(&run, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 2 && AicSdioD80RomLeave(&run));
    /* No I/O from an old ROM session after reopening the same bus context. */
    CHECK(ReopenRomMock(Probe) == 0);
    CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                             &assets, &settings, deadline) == STATUS_SUCCESS);
    other = run; /* Preserve a stale reference across a legitimate leave/reopen. */
    CHECK(AicSdioD80RomLeave(&run));
    CHECK(ReopenRomMock(Probe) == 0);
    CHECK(AicSdioD80RomEnter(&run, Probe, MockConfigureF0, &f0, AicD80RomF0PadNotRequired,
                             &assets, &settings, deadline) == STATUS_SUCCESS);
    RequestCount = 0;
    CHECK(AicSdioD80RomStep(&other, RomTestClock, RomTestTx, RomTestRx, &env, &wait, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(AicSdioD80RomLeave(&other) && Probe->StartupOwner == &run && RequestCount == 0);
    CHECK(AicSdioD80RomLeave(&run));
    IoSteps = NULL;
    RxFixture = NULL;
    RxFixtureBytes = 0;
    puts("D80 startup SD bus mock passed: F0/F1 setup, 3244 U02 ROM exchanges, seven runtime exchanges with explicit TX-power profile, and fail-stop paths.");
    return 0;
}

static int
TestRuntimeD0(AIC_SDIO_PROBE_CONTEXT *Probe)
{
    static const IO_STEP tx[] = {{0, 0, 0}, {52, 0x10000600, 1}, {53, 0x98002001, 0}};
    static const IO_STEP noCredit[] = {{0, 0, 0}, {52, 0x10000600, 0}};
    static const IO_STEP idle[] = {{52, 0x10000800, 0}};
    static const IO_STEP rx[] = {{52, 0x10000800, 1}, {0, 0, 0}, {53, 0x18001E01, 0}};
    static const UCHAR stack[] = {14, 0, 0x11, 0, 0x7C, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 1, 0x20, 0, 0};
    const ULONGLONG deadline = 100;
    UCHAR txBuffer[512], rxBuffer[512];
    MDL txMdl = {0}, rxMdl = {0};
    AIC_D80_RUNTIME_D0 run = {0};
    AIC_D80_FMAC_BOOT boot = {0};
    AIC_D80_IO_RESULT io;
    D0_TEST_ENV env = {0};

    txMdl.StartVa = txBuffer;
    txMdl.ByteCount = sizeof(txBuffer);
    txMdl.MdlFlags = MDL_SOURCE_IS_NONPAGED_POOL;
    rxMdl.StartVa = rxBuffer;
    rxMdl.ByteCount = sizeof(rxBuffer);
    rxMdl.MdlFlags = MDL_SOURCE_IS_NONPAGED_POOL;
    env.RxMdl = &rxMdl;

    RequestCount = 0;
    CHECK(AicSdioD80RuntimeStep(&run, &txMdl, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 0 && !AicSdioD80RuntimeLeave(&run));
    CHECK(AicSdioD80RuntimeEnter(&run, Probe, &boot, deadline) == STATUS_INVALID_DEVICE_STATE);
    boot.Phase = AicD80FmacAwaitingRuntime;
    CHECK(AicSdioD80RuntimeEnter(&run, Probe, &boot, deadline) == STATUS_SUCCESS);
    CHECK(boot.Phase == AicD80FmacRuntimeTaken);
    CHECK(AicSdioD80RuntimeEnter(&run, Probe, &boot, deadline) == STATUS_INVALID_DEVICE_STATE);

    ExpectIo(noCredit, RTL_NUMBER_OF(noCredit), &txMdl, sizeof(txBuffer), SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80RuntimeStep(&run, &txMdl, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 2 && !run.Handshake.Pending && env.RxLoans == 0);
    ExpectIo(tx, RTL_NUMBER_OF(tx), &txMdl, sizeof(txBuffer), SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80RuntimeStep(&run, &txMdl, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 3 && run.Handshake.Pending && env.RxLoans == 0);
    ExpectIo(idle, RTL_NUMBER_OF(idle), NULL, 0, SDTD_READ, SDTT_CMD_ONLY);
    CHECK(AicSdioD80RuntimeStep(&run, NULL, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 1 && run.Handshake.Pending && env.RxLoans == 0);
    RxFixture = stack;
    RxFixtureBytes = sizeof(stack);
    ExpectIo(rx, RTL_NUMBER_OF(rx), &rxMdl, sizeof(rxBuffer), SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80RuntimeStep(&run, NULL, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 3 && env.RxLoans == 1 && !run.Handshake.Pending);
    CHECK(run.Handshake.Phase == AicD80RuntimeNeedFirmwareVersion);

    /* The clock crosses the deadline during TX preflight, before CMD53. */
    env.ExpireOnRead = env.ClockReads + 2;
    ExpectIo(tx, RTL_NUMBER_OF(tx), &txMdl, sizeof(txBuffer), SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80RuntimeStep(&run, &txMdl, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_IO_TIMEOUT);
    CHECK(RequestCount == 2 && run.Handshake.Phase == AicD80RuntimeFailed);
    CHECK(AicSdioD80RuntimeStep(&run, &txMdl, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 2 && AicSdioD80RuntimeLeave(&run));
    CHECK(!AicSdioD80RuntimeLeave(&run));
    CHECK(AicSdioD80RuntimeEnter(&run, Probe, &boot, deadline) == STATUS_INVALID_DEVICE_STATE);
    CHECK(AicSdioD80RuntimeStep(&run, NULL, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 2);

    boot.Phase = AicD80FmacAwaitingRuntime;
    CHECK(AicSdioD80RuntimeEnter(&run, Probe, &boot, deadline) == STATUS_SUCCESS);
    env.ExpireOnRead = env.ClockReads + 3;
    ExpectIo(tx, RTL_NUMBER_OF(tx), &txMdl, sizeof(txBuffer), SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80RuntimeStep(&run, &txMdl, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_IO_TIMEOUT);
    CHECK(RequestCount == 2 && run.Handshake.Phase == AicD80RuntimeFailed && !run.Handshake.Pending);
    CHECK(AicSdioD80RuntimeLeave(&run));

    boot.Phase = AicD80FmacAwaitingRuntime; /* New ROM handoff fixture after reset. */
    CHECK(AicSdioD80RuntimeEnter(&run, Probe, &boot, deadline) == STATUS_SUCCESS);
    ExpectIo(tx, RTL_NUMBER_OF(tx), &txMdl, sizeof(txBuffer), SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80RuntimeStep(&run, &txMdl, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_PENDING);
    env.Now = deadline;
    CHECK(AicSdioD80RuntimeStep(&run, NULL, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_IO_TIMEOUT);
    CHECK(RequestCount == 3 && run.Handshake.Phase == AicD80RuntimeFailed && env.RxLoans == 1);
    CHECK(AicSdioD80RuntimeLeave(&run));

    env.Now = 0;
    boot.Phase = AicD80FmacAwaitingRuntime;
    CHECK(AicSdioD80RuntimeEnter(&run, Probe, &boot, deadline) == STATUS_SUCCESS);
    ExpectIo(tx, RTL_NUMBER_OF(tx), &txMdl, sizeof(txBuffer), SDTD_WRITE, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80RuntimeStep(&run, &txMdl, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_PENDING);
    CHECK(RequestCount == 3 && run.Handshake.Pending);
    env.ExpireOnRead = env.ClockReads + 4;
    ExpectIo(rx, RTL_NUMBER_OF(rx), &rxMdl, sizeof(rxBuffer), SDTD_READ, SDTT_SINGLE_BLOCK);
    CHECK(AicSdioD80RuntimeStep(&run, NULL, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_IO_TIMEOUT);
    CHECK(RequestCount == 2 && io.Stage == AicD80IoBlockSize && env.RxLoans == 2);
    CHECK(run.Handshake.Phase == AicD80RuntimeFailed && !run.Handshake.Pending);
    CHECK(AicSdioD80RuntimeStep(&run, NULL, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 2 && AicSdioD80RuntimeLeave(&run));

    env.Now = 0;
    boot.Phase = AicD80FmacAwaitingRuntime;
    CHECK(AicSdioD80RuntimeEnter(&run, Probe, &boot, deadline) == STATUS_SUCCESS);
    ExpectIo(tx, RTL_NUMBER_OF(tx), &txMdl, sizeof(txBuffer), SDTD_WRITE, SDTT_SINGLE_BLOCK);
    PendingAt = 3;
    CHECK(AicSdioD80RuntimeStep(&run, &txMdl, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_DEVICE_PROTOCOL_ERROR);
    PendingAt = 0;
    CHECK(RequestCount == 3 && run.Handshake.Phase == AicD80RuntimeFailed && !run.Handshake.Pending);
    CHECK(AicSdioD80RuntimeStep(&run, &txMdl, D0TestClock, D0TestGetRxMdl, &env, &io) == STATUS_INVALID_DEVICE_STATE);
    CHECK(RequestCount == 3 && AicSdioD80RuntimeLeave(&run));
    IoSteps = NULL;
    RxFixture = NULL;
    RxFixtureBytes = 0;
    puts("D80 D0 runtime mock passed: credit wait, RX ownership, deadlines and reset handoff.");
    return 0;
}

static int
TestRxIndication(AIC_SDIO_PROBE_CONTEXT *Probe)
{
    static const struct {
        UCHAR RawStatus;
        UCHAR Words;
        ULONG Bytes;
        BOOLEAN BlockMode;
        NTSTATUS Status;
    } cases[] = {
        { 0x00, 0, 0, FALSE, STATUS_NO_MORE_ENTRIES },
        { 0x02, 0, 1024, TRUE, STATUS_SUCCESS },
        { 0x70, 0, 112 * 512, TRUE, STATUS_SUCCESS },
        { 0x71, 0, 512, TRUE, STATUS_SUCCESS },
        { 0x7E, 0, 6 * 512, TRUE, STATUS_SUCCESS },
        { 0x77, 1, 4, FALSE, STATUS_SUCCESS },
        { 0x7F, 128, 512, FALSE, STATUS_SUCCESS },
        { 0x78, 0, 0, FALSE, STATUS_DEVICE_PROTOCOL_ERROR },
        { 0x78, 129, 0, FALSE, STATUS_DEVICE_PROTOCOL_ERROR },
        { 0x80, 0, 0, FALSE, STATUS_NOT_SUPPORTED },
        { 0xFF, 0, 0, FALSE, STATUS_NOT_SUPPORTED },
    };
    IO_STEP steps[] = { {52, 0x10000800, 0}, {52, 0x10000A00, 0} };
    AIC_D80_RX_INDICATION indication;
    ULONG i;

    for (i = 0; i < RTL_NUMBER_OF(cases); ++i) {
        ULONG count = cases[i].RawStatus == 0x78 || cases[i].RawStatus == 0x77 || cases[i].RawStatus == 0x7F ? 2 : 1;
        steps[0].Response = cases[i].RawStatus;
        steps[1].Response = cases[i].Words;
        ExpectIo(steps, count, NULL, 0, SDTD_READ, SDTT_CMD_ONLY);
        CHECK(AicSdioD80ReadRxIndication(Probe, &indication) == cases[i].Status);
        CHECK(RequestCount == count && indication.RawStatus == cases[i].RawStatus &&
              indication.ByteLengthWords == cases[i].Words && indication.Bytes == cases[i].Bytes &&
              indication.BlockMode == cases[i].BlockMode);
    }
    steps[0].Response = 0x78;
    ExpectIo(steps, RTL_NUMBER_OF(steps), NULL, 0, SDTD_READ, SDTT_CMD_ONLY);
    FaultAt = 2;
    CHECK(AicSdioD80ReadRxIndication(Probe, &indication) == STATUS_IO_TIMEOUT && RequestCount == 2);
    CHECK(indication.Stage == AicD80IoRxByteLength && indication.RawStatus == 0x78 && indication.Bytes == 0);
    FaultAt = 0;
    RequestCount = 0;
    BadLength = TRUE;
    CHECK(AicSdioD80ReadRxIndication(Probe, &indication) == STATUS_DEVICE_PROTOCOL_ERROR && RequestCount == 1);
    CHECK(indication.Stage == AicD80IoRxStatus && indication.ResponseLength == 2 && indication.Bytes == 0);
    BadLength = FALSE;
    IoSteps = NULL;
    CHECK(!PacketWrong);
    return 0;
}

int main(int argc, char **argv)
{
    AIC_SDIO_PROBE_CONTEXT probe = {0};
    AIC_SDIO_PROBE_RESULT result;
    ULONG i;
    const ULONG errors[] = {0x8000, 0x4000, 0x0800, 0x0200, 0x0100};

    CHECK(AicSdioProbeRead(&probe, 1, &result) == STATUS_INVALID_DEVICE_STATE && RequestCount == 0);
    CHECK(AicSdioProbeOpen(&probe, NULL, LOWER) == STATUS_INVALID_PARAMETER && OpenCount == 0);
    OpenStatus = STATUS_NO_SUCH_DEVICE;
    CHECK(AicSdioProbeOpen(&probe, PDO, LOWER) == OpenStatus && OpenCount == 1 && InitCount == 0 && CloseCount == 0);
    OpenStatus = STATUS_SUCCESS;
    InitStatus = STATUS_ACCESS_DENIED;
    CHECK(AicSdioProbeOpen(&probe, PDO, LOWER) == InitStatus && InitCount == 1 && CloseCount == 1 && !probe.IsOpen);
    InitStatus = STATUS_SUCCESS;
    NoInit = TRUE;
    CHECK(AicSdioProbeOpen(&probe, PDO, LOWER) == STATUS_NOT_SUPPORTED && InitCount == 1 && CloseCount == 2);
    NoInit = FALSE;
    CHECK(AicSdioProbeOpen(&probe, PDO, LOWER) == STATUS_SUCCESS && OpenCount == 4 && InitCount == 2);
    CHECK(AicSdioProbeOpen(&probe, PDO, LOWER) == STATUS_DEVICE_BUSY && OpenCount == 4);

    CHECK(AicSdioProbeRead(&probe, 0, &result) == STATUS_INVALID_PARAMETER && RequestCount == 0);
    PendingAt = 1;
    CHECK(AicSdioProbeRead(&probe, 1, &result) == STATUS_DEVICE_PROTOCOL_ERROR && RequestCount == 1);
    PendingAt = 0;
    RequestCount = 0;
    FunctionType = SDBUS_FUNCTION_TYPE_SD_MEMORY;
    CHECK(AicSdioProbeRead(&probe, 1, &result) == STATUS_NOT_SUPPORTED && RequestCount == 1 && result.Stage == AicSdioGetFunctionType);
    FunctionType = SDBUS_FUNCTION_TYPE_SDIO;
    FunctionNumber = 2;
    RequestCount = 0;
    CHECK(AicSdioProbeRead(&probe, 1, &result) == STATUS_NO_SUCH_DEVICE && RequestCount == 2 && result.FunctionNumber == 2);
    for (i = 1; i <= 2; ++i) {
        RequestCount = 0;
        FunctionNumber = (UCHAR)i;
        CisPointer = 0x12345;
        CHECK(AicSdioProbeRead(&probe, (UCHAR)i, &result) == STATUS_SUCCESS && RequestCount == 15);
        CHECK(result.Stage == AicSdioProbeComplete && result.FunctionType == SDBUS_FUNCTION_TYPE_SDIO &&
              result.FunctionNumber == i && result.StandardInterface == 7 && result.CisPointer == CisPointer &&
              result.Manfid == (i == 1 ? AIC8800D80_FN1_ID : AIC8800D80_FN2_ID) && !result.ManfidFromCommonCis);
    }
    for (i = 1; i <= 6; ++i) {
        RequestCount = 0;
        FaultAt = i;
        CHECK(AicSdioProbeRead(&probe, 2, &result) == STATUS_IO_TIMEOUT && RequestCount == i && (ULONG)result.Stage == i);
    }
    FaultAt = 0;
    for (i = 0; i < RTL_NUMBER_OF(errors); ++i) {
        RequestCount = 0;
        R5Error = errors[i];
        CHECK(AicSdioProbeRead(&probe, 2, &result) == STATUS_DEVICE_PROTOCOL_ERROR && RequestCount == 3);
        CHECK(result.LastR5 == (R5Error | 7) && result.Stage == AicSdioReadFbrInterface);
    }
    R5Error = 0;
    BadLength = TRUE;
    RequestCount = 0;
    CHECK(AicSdioProbeRead(&probe, 2, &result) == STATUS_DEVICE_PROTOCOL_ERROR && RequestCount == 3 && result.ResponseLength == 2);
    BadLength = FALSE;
    for (i = 0; i < 2; ++i) {
        RequestCount = 0;
        CisPointer = i ? 0x18000 : 0x0FFF;
        CHECK(AicSdioProbeRead(&probe, 2, &result) == STATUS_DEVICE_PROTOCOL_ERROR && RequestCount == 6);
        CHECK(result.CisPointer == CisPointer && result.Stage == AicSdioCheckCisPointer);
    }
    CisPointer = 0x12345;
    RequestCount = 0;
    FaultAt = 15;
    CHECK(AicSdioProbeRead(&probe, 2, &result) == STATUS_IO_TIMEOUT && RequestCount == 15 &&
          result.Stage == AicSdioReadFunctionManfid && result.LastCmd52Address == CisPointer + 9 && result.Manfid == 0);
    FaultAt = 0;
    RequestCount = 0;
    ShortManfid = TRUE;
    CHECK(AicSdioProbeRead(&probe, 2, &result) == STATUS_DEVICE_PROTOCOL_ERROR && RequestCount == 11 &&
          result.Stage == AicSdioReadFunctionManfid && !result.ManfidFromCommonCis);
    ShortManfid = FALSE;
    RequestCount = 0;
    WrongManfid = TRUE;
    CHECK(AicSdioProbeRead(&probe, 2, &result) == STATUS_NO_SUCH_DEVICE && RequestCount == 15 &&
          result.Stage == AicSdioCheckManfid && result.Manfid == 0xC8A10183U);
    WrongManfid = FALSE;
    RequestCount = 0;
    EndlessCis = TRUE;
    CHECK(AicSdioProbeRead(&probe, 2, &result) == STATUS_DEVICE_PROTOCOL_ERROR &&
          RequestCount == 6 + AIC_SDIO_CIS_ITEMS && result.LastCmd52Address == CisPointer + AIC_SDIO_CIS_ITEMS - 1);
    EndlessCis = FALSE;
    RequestCount = 0;
    NoFunctionManfid = TRUE;
    FunctionNumber = 1;
    CHECK(AicSdioProbeRead(&probe, 1, &result) == STATUS_SUCCESS && RequestCount == 19 &&
          result.Manfid == AIC8800D80_FN1_ID && result.ManfidFromCommonCis && result.CommonCisPointer == CommonCis);
    RequestCount = 0;
    FunctionNumber = 2;
    CHECK(AicSdioProbeRead(&probe, 2, &result) == STATUS_NO_SUCH_DEVICE && RequestCount == 19 &&
          result.Manfid == AIC8800D80_FN1_ID && result.ManfidFromCommonCis);
    RequestCount = 0;
    NoCommonManfid = TRUE;
    CHECK(AicSdioProbeRead(&probe, 2, &result) == STATUS_NO_SUCH_DEVICE && RequestCount == 11 &&
          result.Manfid == 0 && !result.ManfidFromCommonCis);
    NoCommonManfid = FALSE;
    NoFunctionManfid = FALSE;
    CHECK(TestPdoIdentity(&probe) == 0);
    CHECK(TestFifo(&probe) == 0);
    CHECK(TestRuntimeRxFifo(&probe) == 0);
    CHECK(TestRuntimeD0(&probe) == 0);
    CHECK(argc == 1 || argc == 5);
    CHECK(TestRxIndication(&probe) == 0);
    {
        AIC_D80_ROM_D0 run = {0};
        const AIC_D80_U02_ASSETS assets = {0};
        const AIC_D80_PATCH_SETTINGS settings = {0};
        RequestCount = 0;
        CHECK(probe.VerifiedManfid == AIC8800D80_FN1_ID && !probe.BusManagesIoEnable);
        CHECK(AicSdioD80RomEnter(&run, &probe, MockConfigureF0, NULL, AicD80RomF0PadNotRequired,
                                 &assets, &settings, 2000) == STATUS_INVALID_DEVICE_STATE);
        CHECK(AicSdioD80RomIdentityEnter(&run, &probe, MockConfigureF0, NULL, AicD80RomF0PadNotRequired,
                                         2000) == STATUS_INVALID_DEVICE_STATE);
        CHECK(RequestCount == 0 && run.Probe == NULL);
    }
    CHECK(AicSdioProbeClose(&probe) == STATUS_SUCCESS);
    CHECK(AicSdioProbeClose(&probe) == STATUS_SUCCESS);
    CHECK(CloseCount == 3 && !probe.IsOpen && probe.Bus.Context == NULL && probe.Pdo == NULL && !PacketWrong);
    ExpectedSdioFlags = 0;
    IoSteps = NULL;
    RequestCount = 0;
    FunctionType = SDBUS_FUNCTION_TYPE_SDIO;
    FunctionNumber = 1;
    HardwareIds = Fn2Id;
    HardwareIdsBytes = sizeof(Fn2Id);
    {
        const ULONG queries = HardwareIdQueries;
        CHECK(AicSdioD80OpenManaged(&probe, PDO, LOWER, &result) == STATUS_NO_SUCH_DEVICE);
        CHECK(result.Stage == AicSdioCheckHardwareId && RequestCount == 0 && HardwareIdQueries == queries + 1);
        CHECK(OpenCount == 4 && InitCount == 2 && CloseCount == 3 && !probe.IsOpen && !probe.BusManagesIoEnable);
        HardwareIdsBytes -= sizeof(WCHAR);
        CHECK(AicSdioD80OpenManaged(&probe, PDO, LOWER, &result) == STATUS_DEVICE_PROTOCOL_ERROR);
        CHECK(OpenCount == 4 && InitCount == 2 && CloseCount == 3 && RequestCount == 0 && HardwareIdQueries == queries + 2);
    }
    HardwareIds = Fn1Id;
    HardwareIdsBytes = sizeof(Fn1Id);
    FunctionNumber = 2; /* Matching hardware ID is not sufficient. */
    CHECK(AicSdioD80OpenManaged(&probe, PDO, LOWER, &result) == STATUS_NO_SUCH_DEVICE);
    CHECK(result.Stage == AicSdioGetFunctionNumber && RequestCount == 2);
    CHECK(OpenCount == 5 && InitCount == 3 && CloseCount == 4 && !probe.IsOpen && !probe.BusManagesIoEnable);
    RequestCount = 0;
    FunctionNumber = 1;
    {
        const ULONG queries = HardwareIdQueries;
        CHECK(AicSdioD80OpenManaged(&probe, PDO, LOWER, &result) == STATUS_SUCCESS);
        CHECK(HardwareIdQueries == queries + 2);
        CHECK(RequestCount == 2 && probe.BusManagesIoEnable && probe.VerifiedManfid == AIC8800D80_FN1_ID);
        CHECK(AicSdioD80OpenManaged(&probe, PDO, LOWER, &result) == STATUS_DEVICE_BUSY && probe.IsOpen);
        CHECK(HardwareIdQueries == queries + 2);
    }
    CHECK(TestRomIdentityD0(&probe) == 0);
    if (argc == 5) {
        CHECK(ReopenRomMock(&probe) == 0);
        CHECK(TestRomD0(&probe, argv + 1) == 0);
    }
    CHECK(AicSdioProbeClose(&probe) == STATUS_SUCCESS);
    CHECK(CloseCount == OpenCount - 1 && !probe.IsOpen && !probe.BusManagesIoEnable && !PacketWrong);
    puts("D80 FIFO mocks passed: request sequence, MDLs, credits, RX status, transport failures and ROM read confirmation.");
    puts("SD bus probe mock passed: lifecycle, no automatic enable/IRQ, exact PDO IDs, both FBRs, type/function rejection, fail-fast transport and R5 errors, bounded CIS walks and exact/inherited chip identity checks.");
    return 0;
}
