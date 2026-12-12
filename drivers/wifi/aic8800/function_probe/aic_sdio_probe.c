#include "aic_sdio_probe.h"
#include "../aic_sdio_cis.h"

#define AIC_FBR_STRIDE   0x100UL
#define AIC_FBR_CIS      0x009UL
#define AIC_R5_ERROR     0xCB00UL
#define D80_WLAN_FUNCTION 1U
#define D80_WAKEUP_REG 0x02U
#define D80_TX_CREDIT_REG 0x03U
#define D80_RX_STATUS_REG 0x04U
#define D80_RX_LENGTH_REG 0x05U
#define D80_FUNCTION_MODE_REG 0x07U
#define D80_F0_SETUP_US   1000U
#define D80_F0_SETUP_DATA 0x7FU
#define D80_RX_SOFT_IRQ   0x80U
#define D80_RX_QUEUE_BIT  0x08U
#define D80_RX_BYTE_MODE  0x78U
#define D80_RX_COUNT_MASK 0x07U
#define D80_RX_WORD_BYTES 4U
#define D80_RX_FIFO       0x0FU
#define D80_TX_FIFO       0x10U
#define D80_CREDIT_BYTES  1536U
#define D80_DATA_CONTROL_RESERVE 2U
#define SDIO_MAX_BLOCKS   511U

static const UNICODE_STRING D80FunctionIds[] = {
    RTL_CONSTANT_STRING(L"SD\\VID_c8a1&PID_0082"),
    RTL_CONSTANT_STRING(L"SD\\VID_c8a1&PID_0182")
};

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS AicSdioCheckPdoHardwareId(AIC_SDIO_PROBE_CONTEXT *Probe, PDEVICE_OBJECT Pdo,
                                         UCHAR ExpectedFunction, AIC_SDIO_PROBE_RESULT *Result);

/* A synchronous bus operation must not masquerade as a startup step's
 * STATUS_PENDING (which means the caller may poll the step again). */
static NTSTATUS
AicSdioSyncStatus(NTSTATUS Status)
{
    return NT_SUCCESS(Status) && Status != STATUS_SUCCESS ? STATUS_DEVICE_PROTOCOL_ERROR : Status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioProbeClose(AIC_SDIO_PROBE_CONTEXT *Probe)
{
    if (Probe == NULL) return STATUS_INVALID_PARAMETER;
    if (Probe->StartupOwner != NULL) return STATUS_DEVICE_BUSY;
    if (Probe->IsOpen) {
        Probe->IsOpen = FALSE;
        if (Probe->Bus.InterfaceDereference != NULL) {
            Probe->Bus.InterfaceDereference(Probe->Bus.Context);
        }
    }
    RtlZeroMemory(Probe, sizeof(*Probe));
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioOpenInterface(AIC_SDIO_PROBE_CONTEXT *Probe, PDEVICE_OBJECT Pdo, PDEVICE_OBJECT LowerDevice,
                      BOOLEAN BusManagesIoEnable)
{
    SDBUS_INTERFACE_PARAMETERS parameters = {0};
    NTSTATUS status;

    if (Pdo == NULL || LowerDevice == NULL) return STATUS_INVALID_PARAMETER;
    if (Probe->IsOpen) return STATUS_DEVICE_BUSY;
    RtlZeroMemory(Probe, sizeof(*Probe));
    status = AicSdioSyncStatus(SdBusOpenInterface(Pdo, &Probe->Bus, sizeof(Probe->Bus), SDBUS_INTERFACE_VERSION));
    if (!NT_SUCCESS(status)) {
        RtlZeroMemory(Probe, sizeof(*Probe));
        return status;
    }

    Probe->IsOpen = TRUE;
    if (Probe->Bus.InitializeInterface == NULL || Probe->Bus.InterfaceDereference == NULL) {
        AicSdioProbeClose(Probe);
        return STATUS_NOT_SUPPORTED;
    }
    parameters.Size = sizeof(parameters);
    parameters.SdioFlags = BusManagesIoEnable ? 0 : SDIO_FLAG_DO_NOT_MANAGE_IO_ENABLE;
    parameters.TargetObject = LowerDevice;
    status = AicSdioSyncStatus(Probe->Bus.InitializeInterface(Probe->Bus.Context, &parameters));
    if (status == STATUS_SUCCESS) {
        Probe->Pdo = Pdo;
        Probe->BusManagesIoEnable = BusManagesIoEnable;
    } else AicSdioProbeClose(Probe);
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioProbeOpen(AIC_SDIO_PROBE_CONTEXT *Probe, PDEVICE_OBJECT Pdo, PDEVICE_OBJECT LowerDevice)
{
    return AicSdioOpenInterface(Probe, Pdo, LowerDevice, FALSE);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80OpenManaged(AIC_SDIO_PROBE_CONTEXT *Probe, PDEVICE_OBJECT Pdo, PDEVICE_OBJECT LowerDevice,
                      AIC_SDIO_PROBE_RESULT *Result)
{
    NTSTATUS status;

    if (Probe == NULL || Result == NULL || Pdo == NULL || LowerDevice == NULL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Result, sizeof(*Result));
    if (Probe->IsOpen || Probe->StartupOwner != NULL) return STATUS_DEVICE_BUSY;
    /* InitializeInterface can enable I/O, so reject the wrong PDO first. */
    status = AicSdioCheckPdoHardwareId(Probe, Pdo, D80_WLAN_FUNCTION, Result);
    if (status != STATUS_SUCCESS) return status;
    status = AicSdioOpenInterface(Probe, Pdo, LowerDevice, TRUE);
    if (status != STATUS_SUCCESS) return status;
    status = AicSdioProbeVerifyPdo(Probe, D80_WLAN_FUNCTION, Result);
    if (status != STATUS_SUCCESS) AicSdioProbeClose(Probe);
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioGetProperty(AIC_SDIO_PROBE_CONTEXT *Probe, SDBUS_PROPERTY Property, PVOID Buffer, ULONG Length)
{
    PSDBUS_REQUEST_PACKET packet = &Probe->Scratch;
    RtlZeroMemory(Buffer, Length);
    RtlZeroMemory(packet, sizeof(*packet));
    packet->RequestFunction = SDRF_GET_PROPERTY;
    packet->Parameters.GetSetProperty.Property = Property;
    packet->Parameters.GetSetProperty.Buffer = Buffer;
    packet->Parameters.GetSetProperty.Length = Length;
    return AicSdioSyncStatus(SdBusSubmitRequest(Probe->Bus.Context, packet));
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioSubmitR5(AIC_SDIO_PROBE_CONTEXT *Probe, ULONG *R5, UCHAR *ResponseLength)
{
    PSDBUS_REQUEST_PACKET packet = &Probe->Scratch;
    NTSTATUS status = AicSdioSyncStatus(SdBusSubmitRequest(Probe->Bus.Context, packet));

    *ResponseLength = packet->ResponseLength;
    *R5 = packet->ResponseLength == sizeof(*R5) ? packet->ResponseData.AsULONG[0] : 0;
    if (!NT_SUCCESS(status)) return status;
    if (packet->ResponseLength != sizeof(*R5) || (*R5 & AIC_R5_ERROR) != 0) {
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioReadByte(AIC_SDIO_PROBE_CONTEXT *Probe, UCHAR Function, ULONG Address,
                ULONG *R5, UCHAR *ResponseLength)
{
    PSDBUS_REQUEST_PACKET packet = &Probe->Scratch;
    SD_RW_DIRECT_ARGUMENT argument = {0};

    argument.u.bits.Function = Function;
    argument.u.bits.Address = Address;
    RtlZeroMemory(packet, sizeof(*packet));
    packet->RequestFunction = SDRF_DEVICE_COMMAND;
    packet->Parameters.DeviceCommand.CmdDesc.Cmd = SDCMD_IO_RW_DIRECT;
    packet->Parameters.DeviceCommand.CmdDesc.CmdClass = SDCC_STANDARD;
    packet->Parameters.DeviceCommand.CmdDesc.TransferDirection = SDTD_READ;
    packet->Parameters.DeviceCommand.CmdDesc.TransferType = SDTT_CMD_ONLY;
    packet->Parameters.DeviceCommand.CmdDesc.ResponseType = SDRT_5;
    packet->Parameters.DeviceCommand.Argument = argument.u.AsULONG;
    return AicSdioSubmitR5(Probe, R5, ResponseLength);
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80WriteFunctionByte(AIC_SDIO_PROBE_CONTEXT *Probe, ULONG Address, UCHAR Value,
                            AIC_D80_IO_STAGE Stage, AIC_D80_IO_RESULT *Result)
{
    PSDBUS_REQUEST_PACKET packet = &Probe->Scratch;
    SD_RW_DIRECT_ARGUMENT argument = {0};
    argument.u.bits.Function = D80_WLAN_FUNCTION;
    argument.u.bits.Address = Address;
    argument.u.bits.Data = Value;
    argument.u.bits.WriteToDevice = 1;
    RtlZeroMemory(packet, sizeof(*packet));
    packet->RequestFunction = SDRF_DEVICE_COMMAND;
    packet->Parameters.DeviceCommand.CmdDesc.Cmd = SDCMD_IO_RW_DIRECT;
    packet->Parameters.DeviceCommand.CmdDesc.CmdClass = SDCC_STANDARD;
    packet->Parameters.DeviceCommand.CmdDesc.TransferDirection = SDTD_WRITE;
    packet->Parameters.DeviceCommand.CmdDesc.TransferType = SDTT_CMD_ONLY;
    packet->Parameters.DeviceCommand.CmdDesc.ResponseType = SDRT_5;
    packet->Parameters.DeviceCommand.Argument = argument.u.AsULONG;
    Result->Stage = Stage;
    Result->Argument = argument.u.AsULONG;
    return AicSdioSubmitR5(Probe, &Result->LastR5, &Result->ResponseLength);
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioReadFunctionZero(AIC_SDIO_PROBE_CONTEXT *Probe, ULONG Address,
                       AIC_SDIO_PROBE_RESULT *Result, UCHAR *Value)
{
    NTSTATUS status;
    Result->LastCmd52Address = Address;
    status = AicSdioReadByte(Probe, 0, Address, &Result->LastR5, &Result->ResponseLength);
    if (NT_SUCCESS(status)) *Value = (UCHAR)Result->LastR5;
    return status;
}

typedef struct _AIC_CIS_READER {
    AIC_SDIO_PROBE_CONTEXT *Probe;
    AIC_SDIO_PROBE_RESULT *Result;
    NTSTATUS Status;
} AIC_CIS_READER;

_IRQL_requires_(PASSIVE_LEVEL)
static int
AicSdioReadCisByte(void *Context, unsigned int Address, unsigned char *Value)
{
    AIC_CIS_READER *reader = Context;

    reader->Status = AicSdioReadFunctionZero(reader->Probe, Address, reader->Result, Value);
    return NT_SUCCESS(reader->Status);
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioReadCisPointer(AIC_SDIO_PROBE_CONTEXT *Probe, AIC_SDIO_PROBE_RESULT *Result,
                      ULONG Base, AIC_SDIO_PROBE_STAGE FirstStage, ULONG *Pointer)
{
    ULONG index;
    UCHAR value;
    NTSTATUS status;

    *Pointer = 0;
    for (index = 0; index < 3; ++index) {
        Result->Stage = (AIC_SDIO_PROBE_STAGE)(FirstStage + index);
        status = AicSdioReadFunctionZero(Probe, Base + AIC_FBR_CIS + index, Result, &value);
        if (!NT_SUCCESS(status)) return status;
        *Pointer |= (ULONG)value << (8 * index);
    }
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioCheckFunction(AIC_SDIO_PROBE_CONTEXT *Probe, UCHAR ExpectedFunction, AIC_SDIO_PROBE_RESULT *Result)
{
    NTSTATUS status;

    RtlZeroMemory(Result, sizeof(*Result));
    Probe->VerifiedManfid = 0;
    if (ExpectedFunction != 1 && ExpectedFunction != 2) return STATUS_INVALID_PARAMETER;
    if (!Probe->IsOpen) return STATUS_INVALID_DEVICE_STATE;

    Result->Stage = AicSdioGetFunctionType;
    status = AicSdioGetProperty(Probe, SDP_FUNCTION_TYPE, &Probe->FunctionType, sizeof(Probe->FunctionType));
    if (!NT_SUCCESS(status)) return status;
    Result->FunctionType = Probe->FunctionType;
    if (Probe->FunctionType != SDBUS_FUNCTION_TYPE_SDIO) return STATUS_NOT_SUPPORTED;

    Result->Stage = AicSdioGetFunctionNumber;
    status = AicSdioGetProperty(Probe, SDP_FUNCTION_NUMBER, &Probe->FunctionNumber, sizeof(Probe->FunctionNumber));
    if (!NT_SUCCESS(status)) return status;
    Result->FunctionNumber = Probe->FunctionNumber;
    if (Probe->FunctionNumber != ExpectedFunction) return STATUS_NO_SUCH_DEVICE;

    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioCheckPdoHardwareId(AIC_SDIO_PROBE_CONTEXT *Probe, PDEVICE_OBJECT Pdo,
                         UCHAR ExpectedFunction, AIC_SDIO_PROBE_RESULT *Result)
{
    WCHAR *ids = Probe->HardwareIds;
    ULONG bytes, count, first, last;
    const UNICODE_STRING *expectedId;
    BOOLEAN matched = FALSE;
    NTSTATUS status;

    Result->Stage = AicSdioGetHardwareIds;
    status = AicSdioSyncStatus(IoGetDeviceProperty(Pdo, DevicePropertyHardwareID,
                                                  sizeof(Probe->HardwareIds), ids, &bytes));
    if (status != STATUS_SUCCESS) return status;
    Result->Stage = AicSdioCheckHardwareId;
    if (bytes < 2 * sizeof(WCHAR) || bytes > sizeof(Probe->HardwareIds) || bytes % sizeof(WCHAR) != 0) {
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }
    count = bytes / sizeof(WCHAR);
    if (ids[count - 1] != 0 || ids[count - 2] != 0) return STATUS_DEVICE_PROTOCOL_ERROR;
    if (count == 2 && ids[0] == 0) return STATUS_NO_SUCH_DEVICE;

    expectedId = &D80FunctionIds[ExpectedFunction - 1];
    for (first = 0; first < count - 1; first = last + 1) {
        UNICODE_STRING id;
        for (last = first; ids[last] != 0; ++last) { /* Final NUL is checked above. */ }
        if (last == first) return STATUS_DEVICE_PROTOCOL_ERROR;
        id.Buffer = &ids[first];
        id.Length = (USHORT)((last - first) * sizeof(WCHAR));
        id.MaximumLength = id.Length + sizeof(WCHAR);
        if (RtlEqualUnicodeString(&id, expectedId, TRUE)) matched = TRUE;
    }
    return matched ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioProbeVerifyPdo(AIC_SDIO_PROBE_CONTEXT *Probe, UCHAR ExpectedFunction, AIC_SDIO_PROBE_RESULT *Result)
{
    NTSTATUS status = AicSdioCheckFunction(Probe, ExpectedFunction, Result);

    if (status != STATUS_SUCCESS) return status;
    status = AicSdioCheckPdoHardwareId(Probe, Probe->Pdo, ExpectedFunction, Result);
    if (status != STATUS_SUCCESS) return status;
    Result->Manfid = ExpectedFunction == 1 ? AIC8800D80_FN1_ID : AIC8800D80_FN2_ID;
    Probe->VerifiedManfid = Result->Manfid;
    Result->Stage = AicSdioProbeComplete;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioProbeRead(AIC_SDIO_PROBE_CONTEXT *Probe, UCHAR ExpectedFunction, AIC_SDIO_PROBE_RESULT *Result)
{
    ULONG base;
    AIC_SDIO_CIS_STATUS cis;
    AIC_CIS_READER reader = { Probe, Result, STATUS_SUCCESS };
    NTSTATUS status = AicSdioCheckFunction(Probe, ExpectedFunction, Result);

    if (!NT_SUCCESS(status)) return status;
    base = (ULONG)Probe->FunctionNumber * AIC_FBR_STRIDE;
    Result->Stage = AicSdioReadFbrInterface;
    status = AicSdioReadFunctionZero(Probe, base, Result, &Result->StandardInterface);
    if (!NT_SUCCESS(status)) return status;
    status = AicSdioReadCisPointer(Probe, Result, base, AicSdioReadFbrCisLow, &Result->CisPointer);
    if (!NT_SUCCESS(status)) return status;
    Result->Stage = AicSdioCheckCisPointer;
    if (Result->CisPointer < AIC_SDIO_CIS_START || Result->CisPointer >= AIC_SDIO_CIS_END) {
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }

    Result->Stage = AicSdioReadFunctionManfid;
    cis = AicSdioFindManfid(AicSdioReadCisByte, &reader, Result->CisPointer, &Result->Manfid);
    if (cis == AicCisAbsent) {
        status = AicSdioReadCisPointer(Probe, Result, 0, AicSdioReadCommonCisLow, &Result->CommonCisPointer);
        if (!NT_SUCCESS(status)) return status;

        Result->Stage = AicSdioReadCommonManfid;
        cis = AicSdioFindManfid(AicSdioReadCisByte, &reader, Result->CommonCisPointer, &Result->Manfid);
        Result->ManfidFromCommonCis = cis == AicCisFound;
    }
    if (cis == AicCisReadFailed) return reader.Status;
    if (cis == AicCisInvalid) return STATUS_DEVICE_PROTOCOL_ERROR;

    Result->Stage = AicSdioCheckManfid;
    if (cis != AicCisFound || Result->Manfid != (ExpectedFunction == 1 ? AIC8800D80_FN1_ID : AIC8800D80_FN2_ID)) {
        return STATUS_NO_SUCH_DEVICE;
    }
    Probe->VerifiedManfid = Result->Manfid;
    Result->Stage = AicSdioProbeComplete;
    return STATUS_SUCCESS;
}

static BOOLEAN
AicSdioD80CanTransfer(const AIC_SDIO_PROBE_CONTEXT *Probe)
{
    return Probe->IsOpen && Probe->FunctionNumber == D80_WLAN_FUNCTION &&
        Probe->VerifiedManfid == AIC8800D80_FN1_ID;
}

static BOOLEAN
AicSdioD80HasNonpagedMdl(PMDL Mdl)
{
    return Mdl != NULL && Mdl->Next == NULL &&
        (Mdl->MdlFlags & MDL_SOURCE_IS_NONPAGED_POOL) != 0 && MmGetMdlVirtualAddress(Mdl) != NULL;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80QueryBlockSize(AIC_SDIO_PROBE_CONTEXT *Probe, USHORT *BlockSize)
{
    *BlockSize = 0;
    if (!AicSdioD80CanTransfer(Probe)) return STATUS_INVALID_DEVICE_STATE;
    return AicSdioGetProperty(Probe, SDP_FUNCTION_BLOCK_LENGTH, BlockSize, sizeof(*BlockSize));
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80CheckBlockSize(AIC_SDIO_PROBE_CONTEXT *Probe, AIC_D80_IO_RESULT *Result)
{
    NTSTATUS status;

    Result->Stage = AicD80IoBlockSize;
    status = AicSdioD80QueryBlockSize(Probe, &Result->BlockSize);
    if (!NT_SUCCESS(status)) return status;
    if (Result->BlockSize != AIC_D80_SDIO_BLOCK_SIZE) return STATUS_DEVICE_NOT_READY;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80SetBlockSize(AIC_SDIO_PROBE_CONTEXT *Probe, AIC_D80_IO_RESULT *Result)
{
    USHORT length = AIC_D80_SDIO_BLOCK_SIZE;
    PSDBUS_REQUEST_PACKET packet = &Probe->Scratch;

    Result->Stage = AicD80IoSetBlockSize;
    RtlZeroMemory(packet, sizeof(*packet));
    packet->RequestFunction = SDRF_SET_PROPERTY;
    packet->Parameters.GetSetProperty.Property = SDP_FUNCTION_BLOCK_LENGTH;
    packet->Parameters.GetSetProperty.Buffer = &length;
    packet->Parameters.GetSetProperty.Length = sizeof(length);
    return AicSdioSyncStatus(SdBusSubmitRequest(Probe->Bus.Context, packet));
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80TransferFifo(AIC_SDIO_PROBE_CONTEXT *Probe, PMDL Mdl, BOOLEAN Write, BOOLEAN BlockMode,
                      AIC_D80_IO_RESULT *Result)
{
    SD_RW_EXTENDED_ARGUMENT argument = {0};
    PSDBUS_REQUEST_PACKET packet = &Probe->Scratch;
    ULONG length = MmGetMdlByteCount(Mdl);
    ULONG count = BlockMode ? length / AIC_D80_SDIO_BLOCK_SIZE : length;
    NTSTATUS status;

    argument.u.bits.Function = D80_WLAN_FUNCTION;
    argument.u.bits.Address = Write ? D80_TX_FIFO : D80_RX_FIFO;
    argument.u.bits.WriteToDevice = Write;
    argument.u.bits.BlockMode = BlockMode;
    /* A zero byte count encodes 512 bytes; a zero block count is open-ended. */
    argument.u.bits.Count = count & 0x1FFU;
    /* OpCode remains zero: every byte goes through the same FIFO register. */
    RtlZeroMemory(packet, sizeof(*packet));
    packet->RequestFunction = SDRF_DEVICE_COMMAND;
    packet->Parameters.DeviceCommand.CmdDesc.Cmd = SDCMD_IO_RW_EXTENDED;
    packet->Parameters.DeviceCommand.CmdDesc.CmdClass = SDCC_STANDARD;
    packet->Parameters.DeviceCommand.CmdDesc.TransferDirection = Write ? SDTD_WRITE : SDTD_READ;
    packet->Parameters.DeviceCommand.CmdDesc.TransferType = BlockMode && count > 1
        ? SDTT_MULTI_BLOCK_NO_CMD12 : SDTT_SINGLE_BLOCK;
    packet->Parameters.DeviceCommand.CmdDesc.ResponseType = SDRT_5;
    packet->Parameters.DeviceCommand.Argument = argument.u.AsULONG;
    packet->Parameters.DeviceCommand.Mdl = Mdl;
    packet->Parameters.DeviceCommand.Length = length;

    Result->Stage = AicD80IoFifo;
    Result->Argument = argument.u.AsULONG;
    status = AicSdioSubmitR5(Probe, &Result->LastR5, &Result->ResponseLength);
    Result->BytesTransferred = packet->Information;
    if (!NT_SUCCESS(status)) return status;
    if (packet->Information != length) return STATUS_IO_DEVICE_ERROR;
    Result->Stage = AicD80IoComplete;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80ReadTxCredits(AIC_SDIO_PROBE_CONTEXT *Probe, AIC_D80_IO_RESULT *Result)
{
    NTSTATUS status;

    status = AicSdioD80CheckBlockSize(Probe, Result);
    if (!NT_SUCCESS(status)) return status;

    Result->Stage = AicD80IoTxCredits;
    status = AicSdioReadByte(Probe, D80_WLAN_FUNCTION, D80_TX_CREDIT_REG, &Result->LastR5, &Result->ResponseLength);
    if (!NT_SUCCESS(status)) return status;
    Result->TxCredits = (UCHAR)Result->LastR5;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80CheckTxReady(AIC_SDIO_PROBE_CONTEXT *Probe, size_t Length, AIC_D80_IO_RESULT *Result)
{
    NTSTATUS status = AicSdioD80ReadTxCredits(Probe, Result);
    if (status != STATUS_SUCCESS) return status;
    /* D80 v3 BSP requires the command to fit strictly below the credit budget. */
    if (Length >= (ULONG)Result->TxCredits * D80_CREDIT_BYTES) return STATUS_DEVICE_NOT_READY;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80SendBootCommand(AIC_SDIO_PROBE_CONTEXT *Probe, const AIC_D80_BOOT_REQUEST *Request, PMDL Mdl,
                         AIC_D80_IO_RESULT *Result)
{
    size_t length;
    NTSTATUS status;

    RtlZeroMemory(Result, sizeof(*Result));
    if (!AicSdioD80CanTransfer(Probe)) return STATUS_INVALID_DEVICE_STATE;
    length = AicD80BootFrameSize(Request);
    if (length == 0 || !AicSdioD80HasNonpagedMdl(Mdl) || MmGetMdlByteCount(Mdl) != length) {
        return STATUS_INVALID_PARAMETER;
    }
    status = AicSdioD80CheckTxReady(Probe, length, Result);
    if (!NT_SUCCESS(status)) return status;

    if (AicD80BuildBootFrame(Request, MmGetMdlVirtualAddress(Mdl), length) != length) {
        return STATUS_INVALID_PARAMETER;
    }
    return AicSdioD80TransferFifo(Probe, Mdl, TRUE, TRUE, Result);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80ReadRxIndication(AIC_SDIO_PROBE_CONTEXT *Probe, AIC_D80_RX_INDICATION *Indication)
{
    UCHAR raw, queueStatus, blocks;
    NTSTATUS status;

    RtlZeroMemory(Indication, sizeof(*Indication));
    if (!AicSdioD80CanTransfer(Probe)) return STATUS_INVALID_DEVICE_STATE;
    Indication->Stage = AicD80IoRxStatus;
    status = AicSdioReadByte(Probe, D80_WLAN_FUNCTION, D80_RX_STATUS_REG,
                            &Indication->LastR5, &Indication->ResponseLength);
    if (!NT_SUCCESS(status)) return status;
    raw = (UCHAR)Indication->LastR5;
    Indication->RawStatus = raw;
    if (raw == 0) return STATUS_NO_MORE_ENTRIES;
    /* Soft IRQ acknowledgement belongs to the interrupt owner. The BSP's
     * combined status branches do not establish length semantics for bit 7. */
    if ((raw & D80_RX_SOFT_IRQ) != 0) return STATUS_NOT_SUPPORTED;

    /* Both D80 v3 queue encodings are consumed via the function 1 FIFO. */
    queueStatus = raw | D80_RX_QUEUE_BIT;
    if (raw == D80_RX_BYTE_MODE || queueStatus == 0x7FU) {
        Indication->Stage = AicD80IoRxByteLength;
        status = AicSdioReadByte(Probe, D80_WLAN_FUNCTION, D80_RX_LENGTH_REG,
                                &Indication->LastR5, &Indication->ResponseLength);
        if (!NT_SUCCESS(status)) return status;
        Indication->ByteLengthWords = (UCHAR)Indication->LastR5;
        Indication->Bytes = (ULONG)Indication->ByteLengthWords * D80_RX_WORD_BYTES;
        if (Indication->Bytes == 0 || Indication->Bytes > AIC_D80_SDIO_BLOCK_SIZE) {
            Indication->Bytes = 0;
            return STATUS_DEVICE_PROTOCOL_ERROR;
        }
    } else {
        blocks = queueStatus > D80_RX_BYTE_MODE ? raw & D80_RX_COUNT_MASK : raw;
        Indication->BlockMode = TRUE;
        Indication->Bytes = (ULONG)blocks * AIC_D80_SDIO_BLOCK_SIZE;
    }
    Indication->Stage = AicD80IoComplete;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80ReceiveBootFramesTimed(AIC_SDIO_PROBE_CONTEXT *Probe, PMDL Mdl, BOOLEAN BlockMode,
                                AIC_D80_IO_RESULT *Result, AIC_D80_READ_CLOCK Clock,
                                PVOID Context, ULONGLONG Deadline)
{
    ULONG length;
    NTSTATUS status;

    RtlZeroMemory(Result, sizeof(*Result));
    if (!AicSdioD80CanTransfer(Probe)) return STATUS_INVALID_DEVICE_STATE;
    if (!AicSdioD80HasNonpagedMdl(Mdl)) return STATUS_INVALID_PARAMETER;
    length = MmGetMdlByteCount(Mdl);
    if (length == 0) return STATUS_INVALID_PARAMETER;
    if (BlockMode) {
        if (length > SDIO_MAX_BLOCKS * AIC_D80_SDIO_BLOCK_SIZE || length % AIC_D80_SDIO_BLOCK_SIZE != 0) {
            return STATUS_INVALID_PARAMETER;
        }
        status = AicSdioD80CheckBlockSize(Probe, Result);
        if (!NT_SUCCESS(status)) return status;
    } else if (length > AIC_D80_SDIO_BLOCK_SIZE) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Clock != NULL && Clock(Context) >= Deadline) return STATUS_IO_TIMEOUT;
    return AicSdioD80TransferFifo(Probe, Mdl, FALSE, BlockMode, Result);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80ReceiveBootFrames(AIC_SDIO_PROBE_CONTEXT *Probe, PMDL Mdl, BOOLEAN BlockMode,
                           AIC_D80_IO_RESULT *Result)
{
    return AicSdioD80ReceiveBootFramesTimed(Probe, Mdl, BlockMode, Result, NULL, NULL, 0);
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80SendRuntimeTimed(AIC_SDIO_PROBE_CONTEXT *Probe, AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                          PMDL Mdl, AIC_D80_IO_RESULT *Result, AIC_D80_READ_CLOCK Clock,
                          PVOID Context, ULONGLONG Deadline)
{
    size_t bytes;
    NTSTATUS status;
    const size_t length = AIC_D80_SDIO_BLOCK_SIZE;

    RtlZeroMemory(Result, sizeof(*Result));
    if (!AicSdioD80CanTransfer(Probe) || Handshake == NULL || Handshake->Pending ||
        Handshake->Phase < AicD80RuntimeNeedStackStart || Handshake->Phase > AicD80RuntimeNeedVersion)
        return STATUS_INVALID_DEVICE_STATE;
    if (!AicSdioD80HasNonpagedMdl(Mdl) || MmGetMdlByteCount(Mdl) != length)
        return STATUS_INVALID_PARAMETER;
    status = AicSdioD80CheckTxReady(Probe, length, Result);
    if (!NT_SUCCESS(status)) return status;
    if (Clock != NULL && Clock(Context) >= Deadline) return STATUS_IO_TIMEOUT;
    if (AicD80RuntimeNext(Handshake, MmGetMdlVirtualAddress(Mdl), length, &bytes) != AicD80Ok)
        return STATUS_INVALID_DEVICE_STATE;
    if (Clock != NULL && Clock(Context) >= Deadline) {
        AicD80RuntimeAbort(Handshake);
        return STATUS_IO_TIMEOUT;
    }
    status = AicSdioD80TransferFifo(Probe, Mdl, TRUE, TRUE, Result);
    if (!NT_SUCCESS(status)) AicD80RuntimeAbort(Handshake);
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80SendRuntimeCommand(AIC_SDIO_PROBE_CONTEXT *Probe, AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                            PMDL Mdl, AIC_D80_IO_RESULT *Result)
{
    return AicSdioD80SendRuntimeTimed(Probe, Handshake, Mdl, Result, NULL, NULL, 0);
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80ReceiveRuntimeTimed(AIC_SDIO_PROBE_CONTEXT *Probe, AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                             const AIC_D80_RX_INDICATION *Indication, PMDL Mdl,
                             AIC_D80_IO_RESULT *Result, AIC_D80_READ_CLOCK Clock,
                             PVOID Context, ULONGLONG Deadline)
{
    NTSTATUS status;
    AIC_D80_RESULT parsed;

    RtlZeroMemory(Result, sizeof(*Result));
    if (!AicSdioD80CanTransfer(Probe) || Handshake == NULL || !Handshake->Pending)
        return STATUS_INVALID_DEVICE_STATE;
    if (Indication == NULL || Indication->Bytes == 0 || !AicSdioD80HasNonpagedMdl(Mdl) ||
        MmGetMdlByteCount(Mdl) != Indication->Bytes) return STATUS_INVALID_PARAMETER;
    status = AicSdioD80ReceiveBootFramesTimed(Probe, Mdl, Indication->BlockMode, Result, Clock, Context, Deadline);
    if (!NT_SUCCESS(status)) {
        AicD80RuntimeAbort(Handshake);
        return status;
    }
    parsed = AicD80RuntimeAcceptAggregate(Handshake, MmGetMdlVirtualAddress(Mdl), Result->BytesTransferred);
    if (parsed == AicD80Ok) return STATUS_SUCCESS;
    if (parsed == AicD80OtherMessage) return STATUS_NO_MORE_ENTRIES;
    AicD80RuntimeAbort(Handshake);
    return STATUS_DEVICE_PROTOCOL_ERROR;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80ReceiveRuntimeConfirmation(AIC_SDIO_PROBE_CONTEXT *Probe, AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                     const AIC_D80_RX_INDICATION *Indication, PMDL Mdl,
                                     AIC_D80_IO_RESULT *Result)
{
    return AicSdioD80ReceiveRuntimeTimed(Probe, Handshake, Indication, Mdl, Result, NULL, NULL, 0);
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80RuntimeBeginOnBus(AIC_D80_RUNTIME_D0 *Run, AIC_SDIO_PROBE_CONTEXT *Probe,
                           AIC_D80_FMAC_BOOT *Boot, ULONGLONG Deadline, BOOLEAN OwnsStartup)
{
    if (Run == NULL || Probe == NULL || Deadline == 0) return STATUS_INVALID_PARAMETER;
    if (Run->Probe != NULL || !AicSdioD80CanTransfer(Probe) ||
        AicD80RuntimeBegin(&Run->Handshake, Boot) != AicD80Ok) return STATUS_INVALID_DEVICE_STATE;
    RtlZeroMemory(&Run->Lmac, sizeof(Run->Lmac));
    Run->ScanPhase = AicD80ScanIdle;
    Run->ConnectPhase = AicD80ConnectIdle;
    Run->FirmwareScanResultCount = 0;
    Run->Deadline = Deadline;
    Run->Probe = Probe;
    Run->OwnsStartup = OwnsStartup;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80RuntimeEnter(AIC_D80_RUNTIME_D0 *Run, AIC_SDIO_PROBE_CONTEXT *Probe,
                      AIC_D80_FMAC_BOOT *Boot, ULONGLONG Deadline)
{
    if (Probe != NULL && Probe->BusManagesIoEnable) return STATUS_INVALID_DEVICE_STATE;
    return AicSdioD80RuntimeBeginOnBus(Run, Probe, Boot, Deadline, FALSE);
}

static BOOLEAN
AicSdioD80HasRuntimeOwner(const AIC_D80_RUNTIME_D0 *Run)
{
    return Run != NULL && Run->Probe != NULL && AicSdioD80CanTransfer(Run->Probe) &&
        (Run->OwnsStartup ? Run->Probe->StartupOwner == Run : !Run->Probe->BusManagesIoEnable);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80RuntimeStep(AIC_D80_RUNTIME_D0 *Run, PMDL TxMdl,
                     AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                     PVOID Context, AIC_D80_IO_RESULT *Result)
{
    AIC_D80_RX_INDICATION indication;
    AIC_D80_RUNTIME_HANDSHAKE *handshake;
    NTSTATUS status;
    PMDL mdl;

    if (Result == NULL || Clock == NULL || GetRxMdl == NULL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Result, sizeof(*Result));
    if (!AicSdioD80HasRuntimeOwner(Run) || Run->Handshake.LmacTaken)
        return STATUS_INVALID_DEVICE_STATE;
    handshake = &Run->Handshake;
    if (handshake->Phase == AicD80RuntimeFailed) return STATUS_INVALID_DEVICE_STATE;
    if (handshake->Phase == AicD80RuntimeControlConfirmed) return STATUS_SUCCESS;
    if (Clock(Context) >= Run->Deadline) goto timeout;

    if (!handshake->Pending) {
        status = AicSdioD80SendRuntimeTimed(Run->Probe, handshake, TxMdl, Result,
                                          Clock, Context, Run->Deadline);
        if (status == STATUS_SUCCESS ||
            (status == STATUS_DEVICE_NOT_READY && Result->Stage == AicD80IoTxCredits))
            status = STATUS_PENDING;
    } else {
        status = AicSdioD80ReadRxIndication(Run->Probe, &indication);
        Result->Stage = indication.Stage;
        Result->LastR5 = indication.LastR5;
        Result->ResponseLength = indication.ResponseLength;
        if (status == STATUS_SUCCESS) {
            if (Clock(Context) >= Run->Deadline) goto timeout;
            mdl = GetRxMdl(Context, indication.Bytes);
            if (Clock(Context) >= Run->Deadline) goto timeout;
            status = mdl != NULL ? AicSdioD80ReceiveRuntimeTimed(Run->Probe, handshake, &indication, mdl,
                                                        Result, Clock, Context, Run->Deadline) : STATUS_INSUFFICIENT_RESOURCES;
        }
        if (status == STATUS_NO_MORE_ENTRIES ||
            (status == STATUS_SUCCESS && handshake->Phase != AicD80RuntimeControlConfirmed))
            status = STATUS_PENDING;
    }
    if (!NT_SUCCESS(status)) {
        AicD80RuntimeAbort(handshake);
        return status;
    }
    if (Clock(Context) >= Run->Deadline) goto timeout;
    return status;

timeout:
    AicD80RuntimeAbort(handshake);
    return STATUS_IO_TIMEOUT;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80LmacEnter(AIC_D80_RUNTIME_D0 *Run, const AIC_D80_PASSIVE_PROFILE *Profile,
                   ULONGLONG Deadline)
{
    AIC_D80_RESULT parsed;

    if (Profile == NULL || Deadline == 0) return STATUS_INVALID_PARAMETER;
    if (!AicSdioD80HasRuntimeOwner(Run) || Run->Handshake.Phase != AicD80RuntimeControlConfirmed ||
        Run->Handshake.LmacTaken) return STATUS_INVALID_DEVICE_STATE;
    parsed = AicD80LmacBegin(&Run->Lmac, &Run->Handshake, Profile);
    if (parsed != AicD80Ok) return parsed == AicD80DeviceRejected ? STATUS_NOT_SUPPORTED : STATUS_INVALID_PARAMETER;
    Run->Deadline = Deadline;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80LmacStep(AIC_D80_RUNTIME_D0 *Run, PMDL TxMdl,
                  AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                  PVOID Context, AIC_D80_IO_RESULT *Result)
{
    AIC_D80_RX_INDICATION indication;
    AIC_D80_LMAC_SETUP *setup;
    AIC_D80_RESULT parsed;
    NTSTATUS status;
    size_t bytes;
    PMDL mdl;

    if (Result == NULL || Clock == NULL || GetRxMdl == NULL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Result, sizeof(*Result));
    if (!AicSdioD80HasRuntimeOwner(Run) || !Run->Handshake.LmacTaken || Run->ScanPhase != AicD80ScanIdle)
        return STATUS_INVALID_DEVICE_STATE;
    setup = &Run->Lmac;
    if (setup->Phase == AicD80LmacFailed || setup->Phase == AicD80LmacInvalid) return STATUS_INVALID_DEVICE_STATE;
    if (setup->Phase == AicD80LmacStaConfirmed) return STATUS_SUCCESS;
    if (Clock(Context) >= Run->Deadline) goto timeout;

    if (!setup->Pending) {
        if (!AicSdioD80HasNonpagedMdl(TxMdl) || MmGetMdlByteCount(TxMdl) != AIC_D80_SDIO_BLOCK_SIZE)
            return STATUS_INVALID_PARAMETER;
        status = AicSdioD80CheckTxReady(Run->Probe, AIC_D80_SDIO_BLOCK_SIZE, Result);
        if (status == STATUS_DEVICE_NOT_READY && Result->Stage == AicD80IoTxCredits) goto pending;
        if (status != STATUS_SUCCESS) goto fail;
        if (Clock(Context) >= Run->Deadline) goto timeout;
        if (AicD80LmacNext(setup, MmGetMdlVirtualAddress(TxMdl), AIC_D80_SDIO_BLOCK_SIZE, &bytes) != AicD80Ok ||
            bytes != AIC_D80_SDIO_BLOCK_SIZE) {
            status = STATUS_INVALID_DEVICE_STATE;
            goto fail;
        }
        if (Clock(Context) >= Run->Deadline) goto timeout;
        status = AicSdioD80TransferFifo(Run->Probe, TxMdl, TRUE, TRUE, Result);
        if (status != STATUS_SUCCESS) goto fail;
        goto pending;
    }

    status = AicSdioD80ReadRxIndication(Run->Probe, &indication);
    Result->Stage = indication.Stage;
    Result->LastR5 = indication.LastR5;
    Result->ResponseLength = indication.ResponseLength;
    if (status == STATUS_NO_MORE_ENTRIES) goto pending;
    if (status != STATUS_SUCCESS) goto fail;
    if (Clock(Context) >= Run->Deadline) goto timeout;
    mdl = GetRxMdl(Context, indication.Bytes);
    if (Clock(Context) >= Run->Deadline) goto timeout;
    if (!AicSdioD80HasNonpagedMdl(mdl) || MmGetMdlByteCount(mdl) != indication.Bytes) {
        status = mdl == NULL ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_PARAMETER;
        goto fail;
    }
    status = AicSdioD80ReceiveBootFramesTimed(Run->Probe, mdl, indication.BlockMode, Result, Clock, Context, Run->Deadline);
    if (status != STATUS_SUCCESS) goto fail;
    if (Clock(Context) >= Run->Deadline) goto timeout;
    parsed = AicD80LmacAcceptAggregate(setup, MmGetMdlVirtualAddress(mdl), Result->BytesTransferred);
    if (parsed == AicD80OtherMessage) goto pending;
    if (parsed != AicD80Ok) {
        status = STATUS_DEVICE_PROTOCOL_ERROR;
        goto fail;
    }
    if (Clock(Context) >= Run->Deadline) goto timeout;
    if (setup->Phase == AicD80LmacStaConfirmed) return STATUS_SUCCESS;

pending:
    if (Clock(Context) < Run->Deadline) return STATUS_PENDING;
timeout:
    status = STATUS_IO_TIMEOUT;
fail:
    AicD80LmacAbort(setup);
    return status;
}

static BOOLEAN
AicSdioD80HasChannel(const AIC_D80_SCAN_CHANNEL *Channels, size_t Count, uint16_t FrequencyMhz, uint8_t Band)
{
    size_t i;
    for (i = 0; i < Count; ++i)
        if (Channels[i].FrequencyMhz == FrequencyMhz && Channels[i].Band == Band) return TRUE;
    return FALSE;
}

static AIC_D80_RESULT
AicSdioD80WalkScanRx(const AIC_D80_RUNTIME_D0 *Run, const uint8_t *Buffer, size_t Bytes,
                    AIC_D80_SCAN_RESULT *Bss, AIC_D80_REPORT_SCAN_RESULT Report, PVOID Context, UCHAR *Count)
{
    AIC_D80_RX_MESSAGE message;
    AIC_D80_RESULT next, parsed;
    size_t cursor = 0;
    BOOLEAN complete = FALSE;
    UCHAR count;

    while ((next = AicD80NextRxMessage(Buffer, Bytes, &cursor, &message)) == AicD80Ok) {
        if (message.Id == AIC_D80_DBG_BINDING_IND) return AicD80DeviceRejected;
        if (message.Id == AIC_D80_SCAN_START_CFM) {
            parsed = AicD80ParseScanCompletion(message.Id, message.Parameters, message.ParameterBytes, Run->Lmac.Vif, &count);
            if (parsed == AicD80OtherMessage) continue;
            if (parsed != AicD80Ok) return parsed;
            if (complete) return AicD80Malformed;
            complete = TRUE;
            *Count = count;
        } else if (message.Id == AIC_D80_SCAN_RESULT_IND) {
            parsed = AicD80ParseScanResult(message.Id, message.Parameters, message.ParameterBytes, Bss);
            if (parsed != AicD80Ok) return parsed;
            if (Report != NULL && (Bss->VifIndex == 0xFFU || Bss->VifIndex == Run->Lmac.Vif) &&
                AicSdioD80HasChannel(Run->ScanChannels, Run->ScanChannelCount, Bss->FrequencyMhz, Bss->Band))
                Report(Context, Bss);
            Bss->Frame = NULL;
            Bss->FrameBytes = 0;
            Bss->Ies = NULL;
            Bss->IeBytes = 0;
        }
    }
    if (next != AicD80EndOfMessages) return next;
    return complete ? AicD80Ok : AicD80OtherMessage;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80ScanEnter(AIC_D80_RUNTIME_D0 *Run, const AIC_D80_SCAN_CHANNEL *Channels,
                   size_t ChannelCount, ULONGLONG Deadline)
{
    size_t i;
    if (Deadline == 0) return STATUS_INVALID_PARAMETER;
    if (!AicSdioD80HasRuntimeOwner(Run) || Run->Lmac.Phase != AicD80LmacStaConfirmed ||
        Run->ConnectPhase != AicD80ConnectIdle ||
        (Run->ScanPhase != AicD80ScanIdle && Run->ScanPhase != AicD80ScanComplete &&
         Run->ScanPhase != AicD80ScanCancelledBeforeTx &&
         Run->ScanPhase != AicD80ScanExpiredBeforeTx)) return STATUS_INVALID_DEVICE_STATE;
    if (Channels == NULL && ChannelCount == 0) {
        Channels = Run->Lmac.Profile.Channels;
        ChannelCount = Run->Lmac.Profile.ChannelCount;
    }
    if (!AicD80ValidateScanChannels(Channels, ChannelCount)) return STATUS_INVALID_PARAMETER;
    for (i = 0; i < ChannelCount; ++i) {
        if (!AicSdioD80HasChannel(Run->Lmac.Profile.Channels, Run->Lmac.Profile.ChannelCount,
                                  Channels[i].FrequencyMhz, Channels[i].Band)) return STATUS_INVALID_PARAMETER;
    }
    RtlMoveMemory(Run->ScanChannels, Channels, ChannelCount * sizeof(Channels[0]));
    Run->ScanChannelCount = ChannelCount;
    Run->FirmwareScanResultCount = 0;
    Run->Deadline = Deadline;
    Run->ScanPhase = AicD80ScanNeedTx;
    return STATUS_SUCCESS;
}

static AIC_D80_RESULT
AicSdioD80FindCancelConfirmation(const uint8_t *Buffer, size_t Bytes)
{
    AIC_D80_RX_MESSAGE message;
    AIC_D80_RESULT parsed;
    size_t cursor = 0;
    BOOLEAN found = FALSE;

    while ((parsed = AicD80NextRxMessage(Buffer, Bytes, &cursor, &message)) == AicD80Ok) {
        if (message.Id == AIC_D80_DBG_BINDING_IND) return AicD80DeviceRejected;
        if (message.Id != AIC_D80_SCAN_CANCEL_CFM) continue;
        if (found || message.ParameterBytes != 1) return AicD80Malformed;
        if (message.Parameters[0] != 0) return AicD80DeviceRejected;
        found = TRUE;
    }
    if (parsed != AicD80EndOfMessages) return parsed;
    return found ? AicD80Ok : AicD80OtherMessage;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80ScanCancel(AIC_D80_RUNTIME_D0 *Run)
{
    if (!AicSdioD80HasRuntimeOwner(Run) || Run->Lmac.Phase != AicD80LmacStaConfirmed)
        return STATUS_INVALID_DEVICE_STATE;
    switch (Run->ScanPhase) {
    case AicD80ScanNeedTx:
        Run->ScanPhase = AicD80ScanCancelledBeforeTx;
        return STATUS_CANCELLED;
    case AicD80ScanAwaitRx:
        Run->ScanPhase = AicD80ScanNeedCancelTx;
        return STATUS_PENDING;
    case AicD80ScanNeedCancelTx:
    case AicD80ScanAwaitCancel:
        return STATUS_PENDING;
    case AicD80ScanCancelled:
    case AicD80ScanCancelledBeforeTx:
        return STATUS_CANCELLED;
    default:
        return STATUS_INVALID_DEVICE_STATE;
    }
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80ScanStep(AIC_D80_RUNTIME_D0 *Run, PMDL TxMdl,
                  AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                  AIC_D80_REPORT_SCAN_RESULT Report, PVOID Context, AIC_D80_IO_RESULT *Result)
{
    AIC_D80_RX_INDICATION indication;
    AIC_D80_RESULT parsed;
    NTSTATUS status;
    PMDL mdl;
    const uint8_t *buffer;
    UCHAR count = 0;
    BOOLEAN cancel;
    size_t bytes;

    if (Result == NULL || Clock == NULL || GetRxMdl == NULL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Result, sizeof(*Result));
    if (!AicSdioD80HasRuntimeOwner(Run) || Run->Lmac.Phase != AicD80LmacStaConfirmed)
        return STATUS_INVALID_DEVICE_STATE;
    if (Run->ScanPhase == AicD80ScanComplete) return STATUS_SUCCESS;
    if (Run->ScanPhase == AicD80ScanExpiredBeforeTx) return STATUS_IO_TIMEOUT;
    if (Run->ScanPhase == AicD80ScanCancelled || Run->ScanPhase == AicD80ScanCancelledBeforeTx)
        return STATUS_CANCELLED;
    cancel = Run->ScanPhase == AicD80ScanNeedCancelTx || Run->ScanPhase == AicD80ScanAwaitCancel;
    if (!cancel && Run->ScanPhase != AicD80ScanNeedTx && Run->ScanPhase != AicD80ScanAwaitRx)
        return STATUS_INVALID_DEVICE_STATE;
    if (Clock(Context) >= Run->Deadline) goto timeout;

    if (Run->ScanPhase == AicD80ScanNeedTx || Run->ScanPhase == AicD80ScanNeedCancelTx) {
        if (!AicSdioD80HasNonpagedMdl(TxMdl) || MmGetMdlByteCount(TxMdl) != AIC_D80_SDIO_BLOCK_SIZE)
            return STATUS_INVALID_PARAMETER;
        status = AicSdioD80CheckTxReady(Run->Probe, AIC_D80_SDIO_BLOCK_SIZE, Result);
        if (status == STATUS_DEVICE_NOT_READY && Result->Stage == AicD80IoTxCredits) goto pending;
        if (status != STATUS_SUCCESS) goto fail;
        if (Clock(Context) >= Run->Deadline) goto timeout;
        bytes = cancel ? AicD80BuildScanCancel(MmGetMdlVirtualAddress(TxMdl), AIC_D80_SDIO_BLOCK_SIZE)
            : AicD80BuildPassiveScan(Run->Lmac.Vif, Run->ScanChannels, Run->ScanChannelCount,
                                     MmGetMdlVirtualAddress(TxMdl), AIC_D80_SDIO_BLOCK_SIZE);
        if (bytes != AIC_D80_SDIO_BLOCK_SIZE) {
            status = STATUS_INVALID_DEVICE_STATE;
            goto fail;
        }
        if (Clock(Context) >= Run->Deadline) goto timeout;
        Run->ScanPhase = cancel ? AicD80ScanAwaitCancel : AicD80ScanAwaitRx;
        status = AicSdioD80TransferFifo(Run->Probe, TxMdl, TRUE, TRUE, Result);
        if (status != STATUS_SUCCESS) goto fail;
        goto pending;
    }

    status = AicSdioD80ReadRxIndication(Run->Probe, &indication);
    Result->Stage = indication.Stage;
    Result->LastR5 = indication.LastR5;
    Result->ResponseLength = indication.ResponseLength;
    if (status == STATUS_NO_MORE_ENTRIES) goto pending;
    if (status != STATUS_SUCCESS) goto fail;
    if (Clock(Context) >= Run->Deadline) goto timeout;
    mdl = GetRxMdl(Context, indication.Bytes);
    if (Clock(Context) >= Run->Deadline) goto timeout;
    if (!AicSdioD80HasNonpagedMdl(mdl) || MmGetMdlByteCount(mdl) != indication.Bytes) {
        status = mdl == NULL ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_PARAMETER;
        goto fail;
    }
    status = AicSdioD80ReceiveBootFramesTimed(Run->Probe, mdl, indication.BlockMode, Result, Clock, Context, Run->Deadline);
    if (status != STATUS_SUCCESS) goto fail;
    if (Clock(Context) >= Run->Deadline) goto timeout;
    buffer = MmGetMdlVirtualAddress(mdl);
    if (cancel) {
        parsed = AicSdioD80FindCancelConfirmation(buffer, Result->BytesTransferred);
        if (parsed == AicD80OtherMessage) goto pending;
        if (parsed != AicD80Ok) {
            status = STATUS_DEVICE_PROTOCOL_ERROR;
            goto fail;
        }
        if (Clock(Context) >= Run->Deadline) goto timeout;
        Run->ScanPhase = AicD80ScanCancelled;
        return STATUS_CANCELLED;
    }
    /* Validate the entire aggregate before exposing any borrowed BSS views. */
    parsed = AicSdioD80WalkScanRx(Run, buffer, Result->BytesTransferred, &Run->ScanScratch, NULL, Context, &count);
    if (parsed != AicD80Ok && parsed != AicD80OtherMessage) {
        status = STATUS_DEVICE_PROTOCOL_ERROR;
        goto fail;
    }
    if (Clock(Context) >= Run->Deadline) goto timeout;
    if (Report != NULL) (void)AicSdioD80WalkScanRx(Run, buffer, Result->BytesTransferred,
                                                  &Run->ScanScratch, Report, Context, &count);
    if (Clock(Context) >= Run->Deadline) goto timeout;
    if (parsed == AicD80Ok) {
        Run->FirmwareScanResultCount = count;
        Run->ScanPhase = AicD80ScanComplete;
        return STATUS_SUCCESS;
    }

pending:
    if (Clock(Context) < Run->Deadline) return STATUS_PENDING;
timeout:
    // No scan command reached the FIFO. Transport errors bypass this path.
    if (Run->ScanPhase == AicD80ScanNeedTx) {
        Run->ScanPhase = AicD80ScanExpiredBeforeTx;
        return STATUS_IO_TIMEOUT;
    }
    status = STATUS_IO_TIMEOUT;
fail:
    Run->ScanPhase = AicD80ScanFailed;
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80OpenConnectEnter(AIC_D80_RUNTIME_D0 *Run, const AIC_D80_OPEN_TARGET *Target,
                          BOOLEAN OpenTargetApproved, ULONGLONG Deadline)
{
    if (Target == NULL || Deadline == 0 || Target->Vif == 0xFFU ||
        Target->SsidBytes == 0 || Target->SsidBytes > sizeof(Target->Ssid) ||
        !AicD80IsUnicastMac(Target->Bssid) || !AicD80ValidateScanChannels(&Target->Channel, 1))
        return STATUS_INVALID_PARAMETER;
    if (!AicSdioD80HasRuntimeOwner(Run) || Run->Lmac.Phase != AicD80LmacStaConfirmed ||
        Run->ScanPhase != AicD80ScanComplete || Run->ConnectPhase != AicD80ConnectIdle)
        return STATUS_INVALID_DEVICE_STATE;
    if (Target->Vif != Run->Lmac.Vif) return STATUS_INVALID_PARAMETER;
    if (!OpenTargetApproved || !AicSdioD80HasChannel(Run->ScanChannels, Run->ScanChannelCount,
                                                   Target->Channel.FrequencyMhz, Target->Channel.Band))
        return STATUS_NOT_SUPPORTED;
    Run->ConnectTarget = *Target;
    Run->Deadline = Deadline;
    Run->ConnectPhase = AicD80ConnectNeedTx;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80OpenConnectCancel(AIC_D80_RUNTIME_D0 *Run)
{
    if (!AicSdioD80HasRuntimeOwner(Run) || Run->ScanPhase != AicD80ScanComplete)
        return STATUS_INVALID_DEVICE_STATE;
    switch (Run->ConnectPhase) {
    case AicD80ConnectNeedTx:
        RtlZeroMemory(&Run->ConnectTarget, sizeof(Run->ConnectTarget));
        Run->Deadline = 0;
        Run->ConnectPhase = AicD80ConnectIdle;
        break;
    case AicD80ConnectAwaitCfm:
    case AicD80ConnectAwaitInd:
        /* No firmware cancellation or disconnect is established. */
        Run->ConnectPhase = AicD80ConnectFailed;
        break;
    default:
        return STATUS_INVALID_DEVICE_STATE;
    }
    return STATUS_CANCELLED;
}

static NTSTATUS
AicSdioD80WalkConnectRx(const AIC_D80_RUNTIME_D0 *Run, const uint8_t *Buffer, size_t Bytes,
                       AIC_D80_CONNECT_PHASE *Phase, AIC_D80_OPEN_LINK *Link, BOOLEAN *HaveLink)
{
    size_t cursor = 0;
    AIC_D80_RESULT parsed, linkResult = AicD80OtherMessage;
    AIC_D80_RX_MESSAGE msg;
    BOOLEAN rejected = FALSE;

    while ((parsed = AicD80NextRxMessage(Buffer, Bytes, &cursor, &msg)) == AicD80Ok) {
        if (msg.Id == AIC_D80_DBG_BINDING_IND) return STATUS_DEVICE_PROTOCOL_ERROR;
        if (msg.Id == AIC_D80_SM_CONNECT_CFM) {
            if (*Phase != AicD80ConnectAwaitCfm || rejected) return STATUS_DEVICE_PROTOCOL_ERROR;
            parsed = AicD80ParseConnectCfm(msg.Id, msg.Parameters, msg.ParameterBytes);
            if (parsed == AicD80DeviceRejected) rejected = TRUE;
            else if (parsed == AicD80Ok) *Phase = AicD80ConnectAwaitInd;
            else return STATUS_DEVICE_PROTOCOL_ERROR;
        } else if (msg.Id == AIC_D80_SM_CONNECT_IND) {
            AIC_D80_OPEN_LINK candidate;
            parsed = AicD80ParseOpenConnectInd(msg.Id, msg.Parameters, msg.ParameterBytes,
                                               &Run->ConnectTarget, &candidate);
            if (parsed == AicD80OtherMessage) continue;
            if (*Phase != AicD80ConnectAwaitInd || *HaveLink ||
                (parsed != AicD80Ok && parsed != AicD80DeviceRejected)) return STATUS_DEVICE_PROTOCOL_ERROR;
            *Link = candidate;
            *HaveLink = TRUE;
            linkResult = parsed;
        } else if (msg.Id == AIC_D80_SM_DISCONNECT_IND) {
            uint16_t reason;
            if (AicD80ParseOpenDisconnectInd(msg.Id, msg.Parameters, msg.ParameterBytes,
                                             Run->ConnectTarget.Vif, &reason) != AicD80OtherMessage)
                return STATUS_DEVICE_PROTOCOL_ERROR;
        }
    }
    if (parsed != AicD80EndOfMessages) return STATUS_DEVICE_PROTOCOL_ERROR;
    if (rejected || linkResult == AicD80DeviceRejected) return STATUS_CONNECTION_REFUSED;
    return *HaveLink ? STATUS_SUCCESS : STATUS_PENDING;
}

static NTSTATUS
AicSdioD80ReadLinkFrames(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline, AIC_D80_READ_CLOCK Clock,
                         AIC_D80_GET_RX_MDL GetRxMdl, PVOID Context, AIC_D80_IO_RESULT *Result,
                         const uint8_t **Buffer)
{
    AIC_D80_RX_INDICATION indication;
    PMDL mdl;
    NTSTATUS status = AicSdioD80ReadRxIndication(Run->Probe, &indication);
    Result->Stage = indication.Stage;
    Result->LastR5 = indication.LastR5;
    Result->ResponseLength = indication.ResponseLength;
    if (status != STATUS_SUCCESS) return status;
    if (Clock(Context) >= Deadline) return STATUS_IO_TIMEOUT;
    mdl = GetRxMdl(Context, indication.Bytes);
    if (Clock(Context) >= Deadline) return STATUS_IO_TIMEOUT;
    if (!AicSdioD80HasNonpagedMdl(mdl) || MmGetMdlByteCount(mdl) != indication.Bytes)
        return mdl == NULL ? STATUS_INSUFFICIENT_RESOURCES : STATUS_INVALID_PARAMETER;
    status = AicSdioD80ReceiveBootFramesTimed(Run->Probe, mdl, indication.BlockMode, Result, Clock, Context, Deadline);
    if (status != STATUS_SUCCESS) return status;
    if (Clock(Context) >= Deadline) return STATUS_IO_TIMEOUT;
    *Buffer = MmGetMdlVirtualAddress(mdl);
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80OpenConnectStep(AIC_D80_RUNTIME_D0 *Run, PMDL TxMdl,
                         AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                         AIC_D80_REPORT_OPEN_LINK Report, PVOID Context, AIC_D80_IO_RESULT *Result)
{
    AIC_D80_OPEN_LINK link;
    AIC_D80_CONNECT_PHASE phase;
    BOOLEAN haveLink = FALSE;
    NTSTATUS status;
    const uint8_t *buffer;

    if (Result == NULL || Clock == NULL || GetRxMdl == NULL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Result, sizeof(*Result));
    if (!AicSdioD80HasRuntimeOwner(Run) || Run->ScanPhase != AicD80ScanComplete)
        return STATUS_INVALID_DEVICE_STATE;
    phase = Run->ConnectPhase;
    if (phase != AicD80ConnectNeedTx && phase != AicD80ConnectAwaitCfm && phase != AicD80ConnectAwaitInd)
        return STATUS_INVALID_DEVICE_STATE;
    if (Clock(Context) >= Run->Deadline) goto timeout;

    if (phase == AicD80ConnectNeedTx) {
        if (!AicSdioD80HasNonpagedMdl(TxMdl) || MmGetMdlByteCount(TxMdl) != AIC_D80_SDIO_BLOCK_SIZE)
            return STATUS_INVALID_PARAMETER;
        status = AicSdioD80CheckTxReady(Run->Probe, AIC_D80_SDIO_BLOCK_SIZE, Result);
        if (status == STATUS_DEVICE_NOT_READY && Result->Stage == AicD80IoTxCredits) goto pending;
        if (status != STATUS_SUCCESS) goto fail;
        if (AicD80BuildOpenConnect(&Run->ConnectTarget, MmGetMdlVirtualAddress(TxMdl),
                                   AIC_D80_SDIO_BLOCK_SIZE) != AIC_D80_SDIO_BLOCK_SIZE) {
            status = STATUS_INVALID_DEVICE_STATE;
            goto fail;
        }
        if (Clock(Context) >= Run->Deadline) goto timeout;
        Run->ConnectPhase = AicD80ConnectAwaitCfm;
        status = AicSdioD80TransferFifo(Run->Probe, TxMdl, TRUE, TRUE, Result);
        if (status != STATUS_SUCCESS) goto fail;
        goto pending;
    }

    status = AicSdioD80ReadLinkFrames(Run, Run->Deadline, Clock, GetRxMdl, Context, Result, &buffer);
    if (status == STATUS_NO_MORE_ENTRIES) goto pending;
    if (status != STATUS_SUCCESS) goto fail;
    status = AicSdioD80WalkConnectRx(Run, buffer, Result->BytesTransferred, &phase, &link, &haveLink);
    if (Clock(Context) >= Run->Deadline) goto timeout;
    if (status == STATUS_PENDING) {
        Run->ConnectPhase = phase;
        return status;
    }
    if (status != STATUS_SUCCESS && status != STATUS_CONNECTION_REFUSED) goto fail;
    if (status == STATUS_SUCCESS) {
        Run->ConnectApIndex = link.ApIndex;
        Run->ConnectQos = link.Qos;
    }
    Run->ConnectPhase = status == STATUS_SUCCESS ? AicD80ConnectComplete : AicD80ConnectFailed;
    if (haveLink && Report != NULL) Report(Context, &link);
    return status;

pending:
    if (Clock(Context) < Run->Deadline) return STATUS_PENDING;
timeout:
    // Only a locally detected expiry before CMD53 can preserve the scan.
    // A bus failure goes directly to fail, even during TX preflight.
    if (Run->ConnectPhase == AicD80ConnectNeedTx) {
        (void)AicSdioD80OpenConnectCancel(Run);
        return STATUS_IO_TIMEOUT;
    }
    status = STATUS_IO_TIMEOUT;
fail:
    Run->ConnectPhase = AicD80ConnectFailed;
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80OpenLinkPollCore(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline, AIC_D80_READ_CLOCK Clock,
                           AIC_D80_GET_RX_MDL GetRxMdl, AIC_D80_REPORT_RAW_DATA ReportData,
                           uint8_t *Scratch, size_t Capacity, AIC_D80_REPORT_ETHERNET ReportEthernet,
                           PVOID Context, AIC_D80_IO_RESULT *Result, uint16_t *Reason)
{
    const uint8_t *buffer;
    size_t cursor = 0;
    uint16_t reason = 0;
    BOOLEAN found = FALSE;
    AIC_D80_RX_FRAME frame;
    AIC_D80_RESULT parsed;
    NTSTATUS status;

    if (Deadline == 0 || Clock == NULL || GetRxMdl == NULL || Result == NULL || Reason == NULL)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Result, sizeof(*Result));
    if (!AicSdioD80HasRuntimeOwner(Run) || Run->ConnectPhase != AicD80ConnectComplete)
        return STATUS_INVALID_DEVICE_STATE;
    if (Clock(Context) >= Deadline) return STATUS_IO_TIMEOUT; /* Nothing consumed. */
    status = AicSdioD80ReadLinkFrames(Run, Deadline, Clock, GetRxMdl, Context, Result, &buffer);
    if (status == STATUS_NO_MORE_ENTRIES)
        return Clock(Context) < Deadline ? STATUS_PENDING : STATUS_IO_TIMEOUT;
    if (status != STATUS_SUCCESS) goto fail;

    /* Validate the entire loan before reporting any data or link event. */
    while ((parsed = AicD80NextRxFrame(buffer, Result->BytesTransferred, &cursor, &frame)) == AicD80Ok) {
        const AIC_D80_RX_MESSAGE *msg = &frame.Message;
        if (!frame.IsMessage) continue;
        if (msg->Id == AIC_D80_DBG_BINDING_IND || msg->Id == AIC_D80_SM_CONNECT_CFM ||
            (msg->Id == AIC_D80_SM_CONNECT_IND &&
             (msg->ParameterBytes != 852U || msg->Parameters[9] == Run->ConnectTarget.Vif))) goto protocol;
        parsed = AicD80ParseOpenDisconnectInd(msg->Id, msg->Parameters, msg->ParameterBytes,
                                               Run->ConnectTarget.Vif, &reason);
        if (parsed == AicD80OtherMessage) continue;
        if (parsed != AicD80Ok || found) goto protocol;
        found = TRUE;
    }
    if (parsed != AicD80EndOfMessages) goto protocol;
    if (Clock(Context) >= Deadline) {
        status = STATUS_IO_TIMEOUT;
        goto fail;
    }
    if (!found) {
        if (ReportData != NULL || ReportEthernet != NULL) {
            cursor = 0;
            while (AicD80NextRxFrame(buffer, Result->BytesTransferred, &cursor, &frame) == AicD80Ok) {
                if (!frame.IsData) continue;
                if (ReportEthernet != NULL) {
                    size_t bytes = AicD80OpenRxEthernet(frame.Raw, frame.RawBytes, &Run->ConnectTarget,
                                                       Run->Lmac.Mac, Scratch, Capacity);
                    if (bytes != 0) ReportEthernet(Context, Scratch, bytes);
                } else {
                    ReportData(Context, frame.Raw, frame.RawBytes);
                }
            }
        }
        return STATUS_PENDING;
    }
    Run->ConnectPhase = AicD80ConnectDisconnected;
    *Reason = reason;
    return STATUS_SUCCESS;

protocol:
    status = STATUS_DEVICE_PROTOCOL_ERROR;
fail:
    Run->ConnectPhase = AicD80ConnectFailed;
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80OpenLinkPoll(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline, AIC_D80_READ_CLOCK Clock,
                       AIC_D80_GET_RX_MDL GetRxMdl, AIC_D80_REPORT_RAW_DATA ReportData,
                       PVOID Context, AIC_D80_IO_RESULT *Result, uint16_t *Reason)
{
    return AicSdioD80OpenLinkPollCore(Run, Deadline, Clock, GetRxMdl, ReportData,
                                     NULL, 0, NULL, Context, Result, Reason);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80OpenEthernetPoll(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline, AIC_D80_READ_CLOCK Clock,
                           AIC_D80_GET_RX_MDL GetRxMdl, uint8_t *Scratch, size_t Capacity,
                           AIC_D80_REPORT_ETHERNET Report, PVOID Context, AIC_D80_IO_RESULT *Result,
                           uint16_t *Reason)
{
    if (Scratch == NULL || Capacity < AIC_D80_OPEN_ETHERNET_MAX_BYTES || Report == NULL)
        return STATUS_INVALID_PARAMETER;
    return AicSdioD80OpenLinkPollCore(Run, Deadline, Clock, GetRxMdl, NULL,
                                     Scratch, Capacity, Report, Context, Result, Reason);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80OpenEthernetSend(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline,
                           AIC_D80_READ_CLOCK Clock, PVOID Context,
                           const uint8_t *Ethernet, size_t Bytes, PMDL TxMdl,
                           AIC_D80_IO_RESULT *Result)
{
    size_t transfer = AicD80OpenEthernetTxSize(Bytes);
    NTSTATUS status;

    if (Deadline == 0 || Clock == NULL || Ethernet == NULL || Result == NULL || transfer == 0)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Result, sizeof(*Result));
    if (!AicSdioD80HasRuntimeOwner(Run) || Run->ConnectPhase != AicD80ConnectComplete)
        return STATUS_INVALID_DEVICE_STATE;
    if (Clock(Context) >= Deadline) return STATUS_IO_TIMEOUT;
    if (!AicSdioD80HasNonpagedMdl(TxMdl) || MmGetMdlByteCount(TxMdl) != transfer ||
        AicD80BuildOpenEthernetTx(Run->ConnectTarget.Vif, Run->ConnectApIndex, Run->ConnectQos,
                                 Run->Lmac.Mac, Ethernet, Bytes, MmGetMdlVirtualAddress(TxMdl),
                                 transfer) != transfer) return STATUS_INVALID_PARAMETER;
    if (Clock(Context) >= Deadline) return STATUS_IO_TIMEOUT;
    status = AicSdioD80ReadTxCredits(Run->Probe, Result);
    if (status != STATUS_SUCCESS) goto fail;
    if (Clock(Context) >= Deadline) return STATUS_IO_TIMEOUT;
    if (Result->TxCredits <= D80_DATA_CONTROL_RESERVE) return STATUS_PENDING;
    status = AicSdioD80TransferFifo(Run->Probe, TxMdl, TRUE, TRUE, Result);
    if (status == STATUS_SUCCESS) return status;

fail:
    Run->ConnectPhase = AicD80ConnectFailed;
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
BOOLEAN
AicSdioD80RuntimeLeave(AIC_D80_RUNTIME_D0 *Run)
{
    if (Run == NULL || Run->Probe == NULL) return FALSE;
    if (Run->OwnsStartup && Run->Probe->StartupOwner == Run) Run->Probe->StartupOwner = NULL;
    Run->OwnsStartup = FALSE;
    Run->Probe = NULL;
    Run->Deadline = 0;
    Run->ScanPhase = AicD80ScanFailed;
    Run->ConnectPhase = AicD80ConnectFailed;
    Run->FirmwareScanResultCount = 0;
    AicD80LmacAbort(&Run->Lmac);
    AicD80RuntimeAbort(&Run->Handshake);
    return TRUE;
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80RomBegin(AIC_D80_ROM_D0 *Run, AIC_SDIO_PROBE_CONTEXT *Probe,
                   AIC_D80_CONFIGURE_F0 ConfigureF0, PVOID F0Context, AIC_D80_ROM_F0_PAD_SETUP F0PadSetup,
                   AIC_D80_ROM_PHASE Phase, ULONGLONG DeadlineUs)
{
    if (Run == NULL || Probe == NULL || DeadlineUs == 0)
        return STATUS_INVALID_PARAMETER;
    if (Run->Probe != NULL || !AicSdioD80CanTransfer(Probe) || !Probe->BusManagesIoEnable || Probe->StartupUsed)
        return STATUS_INVALID_DEVICE_STATE;
    if (ConfigureF0 == NULL || F0PadSetup != AicD80RomF0PadNotRequired)
        return STATUS_NOT_SUPPORTED;
    RtlZeroMemory(Run, sizeof(*Run));
    Run->ConfigureF0 = ConfigureF0;
    Run->F0Context = F0Context;
    Run->Probe = Probe;
    Run->DeadlineUs = DeadlineUs;
    Run->Phase = Phase;
    Probe->StartupUsed = TRUE;
    Probe->StartupOwner = Run;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80RomEnter(AIC_D80_ROM_D0 *Run, AIC_SDIO_PROBE_CONTEXT *Probe,
                   AIC_D80_CONFIGURE_F0 ConfigureF0, PVOID F0Context, AIC_D80_ROM_F0_PAD_SETUP F0PadSetup,
                   const AIC_D80_U02_ASSETS *Assets,
                   const AIC_D80_PATCH_SETTINGS *Settings, ULONGLONG DeadlineUs)
{
    NTSTATUS status;

    if (Assets == NULL || Settings == NULL) return STATUS_INVALID_PARAMETER;
    status = AicSdioD80RomBegin(Run, Probe, ConfigureF0, F0Context, F0PadSetup,
                               AicD80RomBootSession, DeadlineUs);
    if (status == STATUS_SUCCESS) {
        Run->Assets = *Assets;
        Run->Settings = *Settings;
    }
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80RomIdentityEnter(AIC_D80_ROM_D0 *Run, AIC_SDIO_PROBE_CONTEXT *Probe,
                           AIC_D80_CONFIGURE_F0 ConfigureF0, PVOID F0Context,
                           AIC_D80_ROM_F0_PAD_SETUP F0PadSetup, ULONGLONG DeadlineUs)
{
    return AicSdioD80RomBegin(Run, Probe, ConfigureF0, F0Context, F0PadSetup,
                              AicD80RomIdentitySession, DeadlineUs);
}

_IRQL_requires_(PASSIVE_LEVEL)
static NTSTATUS
AicSdioD80RomStepCore(AIC_D80_ROM_D0 *Run, BOOLEAN IdentityOnly, AIC_D80_READ_CLOCK Clock,
                      AIC_D80_GET_RX_MDL GetTxMdl, AIC_D80_GET_RX_MDL GetRxMdl,
                      PVOID Context, ULONG *WaitUs, AIC_D80_IO_RESULT *Result)
{
    AIC_D80_RX_INDICATION *indication;
    AIC_D80_RESULT parsed;
    NTSTATUS status;
    ULONGLONG now;
    uint32_t delay;
    size_t bytes;
    PMDL mdl;

    if (Clock == NULL || GetTxMdl == NULL || GetRxMdl == NULL || WaitUs == NULL || Result == NULL)
        return STATUS_INVALID_PARAMETER;
    *WaitUs = 0;
    RtlZeroMemory(Result, sizeof(*Result));
    if (Run == NULL || Run->Probe == NULL || !AicSdioD80CanTransfer(Run->Probe) ||
        Run->Probe->StartupOwner != Run)
        return STATUS_INVALID_DEVICE_STATE;
    if (IdentityOnly) {
        if (Run->Phase == AicD80RomIdentityConfirmed) return STATUS_SUCCESS;
        if (Run->Phase != AicD80RomIdentitySession) return STATUS_INVALID_DEVICE_STATE;
    } else {
        if (Run->Phase != AicD80RomBootSession || Run->Boot.Phase == AicD80U02Failed)
            return STATUS_INVALID_DEVICE_STATE;
        if (Run->Boot.Phase == AicD80U02RomConfirmed) return STATUS_SUCCESS;
    }
    now = Clock(Context);
    if (now >= Run->DeadlineUs) goto timeout;

    if (!Run->FunctionModeSet) {
        /* Pinned BSP D80 sdiov3 setup, without a host clock change or the
         * optional F0 pad writes. The bus owner enables F1 before entry. */
        if (Run->ModeReadyUs == 0) {
            Result->Stage = AicD80IoBlockSize;
            status = AicSdioD80QueryBlockSize(Run->Probe, &Result->BlockSize);
            if (status != STATUS_SUCCESS) goto failed;
            if (Result->BlockSize != AIC_D80_SDIO_BLOCK_SIZE) {
                now = Clock(Context);
                if (now >= Run->DeadlineUs || Run->DeadlineUs - now <= D80_F0_SETUP_US) goto timeout;
                status = AicSdioD80SetBlockSize(Run->Probe, Result);
                if (status != STATUS_SUCCESS) goto failed;
                if (Clock(Context) >= Run->DeadlineUs) goto timeout;
                status = AicSdioD80CheckBlockSize(Run->Probe, Result);
                if (status != STATUS_SUCCESS) goto failed;
            }
            now = Clock(Context);
            if (now >= Run->DeadlineUs || Run->DeadlineUs - now <= D80_F0_SETUP_US) goto timeout;
            Result->Stage = AicD80IoVendorF0;
            Result->Argument = 0x8001E400UL | D80_F0_SETUP_DATA;
            status = AicSdioSyncStatus(Run->ConfigureF0(Run->F0Context, &Result->LastR5, &Result->ResponseLength));
            if (status != STATUS_SUCCESS) goto failed;
            /* SDIO 3.00 section 5.2.1: a RAW=0 write echoes the data,
             * not a readback of the register. */
            if (Result->ResponseLength != sizeof(Result->LastR5) || (Result->LastR5 & AIC_R5_ERROR) != 0 ||
                (UCHAR)Result->LastR5 != D80_F0_SETUP_DATA)
                goto protocol_error;
            now = Clock(Context);
            if (now >= Run->DeadlineUs || Run->DeadlineUs - now <= D80_F0_SETUP_US) goto timeout;
            Run->ModeReadyUs = now + D80_F0_SETUP_US;
        }
        if (now < Run->ModeReadyUs) {
            *WaitUs = (ULONG)(Run->ModeReadyUs - now);
            return STATUS_PENDING;
        }
        status = AicSdioD80WriteFunctionByte(Run->Probe, D80_FUNCTION_MODE_REG, 1, AicD80IoFunctionMode, Result);
        if (status != STATUS_SUCCESS) goto failed;
        Run->FunctionModeSet = TRUE;
        goto pending;
    }

    if (!Run->AwaitingReply) {
        /* A prepared request remains pending across credit waits only. */
        if (!Run->PreIdWriteConfirmed) {
            /* Mandatory SDIO setup in aicbsp_8800d80_fw_init. This is a
             * ROM chip-address write over F1, not a CMD52 write to F0. */
            RtlZeroMemory(&Run->Request, sizeof(Run->Request));
            Run->Request.Command = AicD80WriteWord;
            Run->Request.Address = 0x40500058U;
            Run->Request.Word = 0x40U;
        } else if (Run->IdentityReads < 2) {
            /* aicbsp_8800d80_fw_init: chip ID followed by subrevision. */
            RtlZeroMemory(&Run->Request, sizeof(Run->Request));
            Run->Request.Command = AicD80ReadWord;
            Run->Request.Address = Run->IdentityReads == 0 ? 0x40500000U : 0x00000004U;
        } else if (IdentityOnly) {
            goto protocol_error;
        } else if (!Run->Boot.Bt.Pending && !Run->Boot.Fmac.Pending) {
            parsed = AicD80U02BootNext(&Run->Boot, now, &Run->Request, &delay);
            if (parsed != AicD80Ok) goto protocol_error;
            if (delay != 0) {
                ULONGLONG armTime = Clock(Context);
                if (armTime >= Run->DeadlineUs || (ULONGLONG)delay >= Run->DeadlineUs - now) goto timeout;
                if (armTime < now) goto protocol_error;
                if (armTime - now < delay) *WaitUs = delay - (ULONG)(armTime - now);
                return STATUS_PENDING;
            }
        }
        bytes = AicD80BootFrameSize(&Run->Request);
        if (bytes == 0) goto protocol_error;
        status = AicSdioD80CheckTxReady(Run->Probe, bytes, Result);
        if (status == STATUS_DEVICE_NOT_READY && Result->Stage == AicD80IoTxCredits) goto pending;
        if (status != STATUS_SUCCESS) goto failed;
        mdl = GetTxMdl(Context, (ULONG)bytes);
        if (Clock(Context) >= Run->DeadlineUs) goto timeout;
        if (!AicSdioD80HasNonpagedMdl(mdl) || MmGetMdlByteCount(mdl) != bytes ||
            AicD80BuildBootFrame(&Run->Request, MmGetMdlVirtualAddress(mdl), bytes) != bytes) {
            status = STATUS_INVALID_PARAMETER;
            goto failed;
        }
        if (Clock(Context) >= Run->DeadlineUs) goto timeout;
        status = AicSdioD80TransferFifo(Run->Probe, mdl, TRUE, TRUE, Result);
        if (status != STATUS_SUCCESS) goto failed;
        Run->AwaitingReply = TRUE;
        goto pending;
    }

    indication = &Run->RxIndication;
    status = AicSdioD80ReadRxIndication(Run->Probe, indication);
    Result->Stage = indication->Stage;
    Result->LastR5 = indication->LastR5;
    Result->ResponseLength = indication->ResponseLength;
    if (status == STATUS_NO_MORE_ENTRIES) goto pending;
    if (status != STATUS_SUCCESS) goto failed;
    if (Clock(Context) >= Run->DeadlineUs) goto timeout;
    mdl = GetRxMdl(Context, indication->Bytes);
    if (Clock(Context) >= Run->DeadlineUs) goto timeout;
    if (!AicSdioD80HasNonpagedMdl(mdl) || MmGetMdlByteCount(mdl) != indication->Bytes) {
        status = STATUS_INVALID_PARAMETER;
        goto failed;
    }
    status = AicSdioD80ReceiveBootFramesTimed(Run->Probe, mdl, indication->BlockMode, Result,
                                             Clock, Context, Run->DeadlineUs);
    if (status != STATUS_SUCCESS) goto failed;
    parsed = AicD80FindBootReply(&Run->Request, MmGetMdlVirtualAddress(mdl), Result->BytesTransferred, &Run->Reply);
    now = Clock(Context);
    if (now >= Run->DeadlineUs) goto timeout;
    if (parsed == AicD80OtherMessage) return STATUS_PENDING;
    if (!Run->PreIdWriteConfirmed) {
        if (parsed != AicD80Ok || Run->Reply.Word != Run->Request.Word) goto protocol_error;
        Run->PreIdWriteConfirmed = TRUE;
    } else if (Run->IdentityReads < 2) {
        if (parsed != AicD80Ok) goto protocol_error;
        if (Run->IdentityReads == 0) {
            Run->ChipIdWord = Run->Reply.Word;
        } else {
            int known;

            Run->SubrevisionWord = Run->Reply.Word;
            known = AicD80DecodeSiliconInfo(Run->ChipIdWord, Run->SubrevisionWord, &Run->Silicon);
            if (IdentityOnly) {
                ++Run->IdentityReads;
                Run->AwaitingReply = FALSE;
                Run->Phase = AicD80RomIdentityConfirmed;
                return STATUS_SUCCESS;
            }
            if (!known ||
                AicD80SelectFirmware(Run->Silicon.Revision, Run->Silicon.IsChipIdH) != AicD80FirmwareU02) {
                status = STATUS_NOT_SUPPORTED;
                goto failed;
            }
            if (AicD80U02BootInit(&Run->Boot, &Run->Silicon, &Run->Assets, &Run->Settings) != AicD80Ok)
                goto protocol_error;
        }
        ++Run->IdentityReads;
    } else if (IdentityOnly || AicD80U02BootCommit(&Run->Boot, now, parsed, &Run->Reply) != AicD80Ok) {
        goto protocol_error;
    }
    Run->AwaitingReply = FALSE;
    return !IdentityOnly && Run->Boot.Phase == AicD80U02RomConfirmed ? STATUS_SUCCESS : STATUS_PENDING;

pending:
    if (Clock(Context) < Run->DeadlineUs) return STATUS_PENDING;
timeout:
    status = STATUS_IO_TIMEOUT;
    goto failed;
protocol_error:
    status = STATUS_DEVICE_PROTOCOL_ERROR;
failed:
    if (IdentityOnly) {
        Run->Phase = AicD80RomIdentityFailed;
    } else {
        RtlZeroMemory(&Run->Boot, sizeof(Run->Boot));
        Run->Boot.Phase = AicD80U02Failed;
    }
    RtlZeroMemory(&Run->Request, sizeof(Run->Request));
    Run->AwaitingReply = FALSE;
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80RomStep(AIC_D80_ROM_D0 *Run, AIC_D80_READ_CLOCK Clock,
                  AIC_D80_GET_RX_MDL GetTxMdl, AIC_D80_GET_RX_MDL GetRxMdl,
                  PVOID Context, ULONG *WaitUs, AIC_D80_IO_RESULT *Result)
{
    return AicSdioD80RomStepCore(Run, FALSE, Clock, GetTxMdl, GetRxMdl, Context, WaitUs, Result);
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80RomIdentityStep(AIC_D80_ROM_D0 *Run, AIC_D80_READ_CLOCK Clock,
                          AIC_D80_GET_RX_MDL GetTxMdl, AIC_D80_GET_RX_MDL GetRxMdl,
                          PVOID Context, ULONG *WaitUs, AIC_D80_IO_RESULT *Result)
{
    return AicSdioD80RomStepCore(Run, TRUE, Clock, GetTxMdl, GetRxMdl, Context, WaitUs, Result);
}

_IRQL_requires_(PASSIVE_LEVEL)
BOOLEAN
AicSdioD80RomLeave(AIC_D80_ROM_D0 *Run)
{
    if (Run == NULL || Run->Probe == NULL) return FALSE;
    if (Run->Probe->StartupOwner == Run) Run->Probe->StartupOwner = NULL;
    RtlZeroMemory(Run, sizeof(*Run));
    return TRUE;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80RomPostStart(AIC_D80_ROM_D0 *Run, AIC_D80_READ_CLOCK Clock,
                       PVOID Context, AIC_D80_IO_RESULT *Result)
{
    NTSTATUS status;

    if (Result == NULL || Clock == NULL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Result, sizeof(*Result));
    if (Run == NULL || Run->Phase != AicD80RomBootSession || Run->Probe == NULL ||
        !AicSdioD80CanTransfer(Run->Probe) || Run->Probe->StartupOwner != Run || Run->AwaitingReply ||
        Run->Boot.Phase != AicD80U02RomConfirmed) return STATUS_INVALID_DEVICE_STATE;
    if (Run->PostStartComplete) return STATUS_SUCCESS;

    status = STATUS_IO_TIMEOUT;
    if (Clock(Context) < Run->DeadlineUs) {
        status = AicSdioD80WriteFunctionByte(Run->Probe, D80_WAKEUP_REG, 4, AicD80IoPostStartWake, Result);
        if (status == STATUS_SUCCESS && Clock(Context) >= Run->DeadlineUs) status = STATUS_IO_TIMEOUT;
    }
    if (status != STATUS_SUCCESS) {
        Run->Boot.Phase = AicD80U02Failed;
        return status;
    }

    Run->PostStartComplete = TRUE;
    return STATUS_SUCCESS;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80RuntimeTakeRom(AIC_D80_RUNTIME_D0 *Runtime, AIC_D80_ROM_D0 *Rom,
                         ULONGLONG Deadline)
{
    NTSTATUS status;

    if (Runtime == NULL || Rom == NULL || Deadline == 0) return STATUS_INVALID_PARAMETER;
    if (Rom->Phase != AicD80RomBootSession || !Rom->PostStartComplete || Rom->Probe == NULL ||
        Rom->AwaitingReply || Rom->Probe->StartupOwner != Rom || Rom->Boot.Phase != AicD80U02RomConfirmed)
        return STATUS_INVALID_DEVICE_STATE;

    status = AicSdioD80RuntimeBeginOnBus(Runtime, Rom->Probe, &Rom->Boot.Fmac, Deadline, TRUE);
    if (status == STATUS_SUCCESS) {
        Rom->Probe->StartupOwner = Runtime;
        RtlZeroMemory(Rom, sizeof(*Rom));
    }
    return status;
}

static BOOLEAN
AicSdioD80ValidStartupPower(const AIC_D80_RUNTIME_POWER_PROFILE *Power)
{
    return Power == NULL || (Power->FirmwareVersionLength != 0 &&
        Power->FirmwareVersionLength <= AIC_D80_RUNTIME_FW_VERSION_MAX && Power->FirmwareVersion[0] != '\0');
}

NTSTATUS
AicSdioD80StartupTakeRom(AIC_D80_RUNTIME_D0 *Runtime, AIC_D80_ROM_D0 *Rom,
                        const AIC_D80_RUNTIME_POWER_PROFILE *Power,
                        ULONGLONG RuntimeDeadline)
{
    NTSTATUS status;
    if (!AicSdioD80ValidStartupPower(Power)) return STATUS_INVALID_PARAMETER;
    status = AicSdioD80RuntimeTakeRom(Runtime, Rom, RuntimeDeadline);
    if (status != STATUS_SUCCESS) return status;
    if (Power != NULL && AicD80RuntimeSetTxPower(&Runtime->Handshake, Power) != AicD80Ok) {
        AicD80RuntimeAbort(&Runtime->Handshake);
        return STATUS_INVALID_DEVICE_STATE;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
AicSdioD80StartupStep(AIC_D80_RUNTIME_D0 *Run, const AIC_D80_PASSIVE_PROFILE *LmacProfile,
                     ULONGLONG LmacDeadline, PMDL TxMdl, AIC_D80_READ_CLOCK Clock,
                     AIC_D80_GET_RX_MDL GetRxMdl, PVOID Context, AIC_D80_IO_RESULT *Result)
{
    NTSTATUS status;
    if (!Result) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(Result, sizeof(*Result));
    if (!LmacProfile || !LmacDeadline || !Clock || !GetRxMdl) return STATUS_INVALID_PARAMETER;
    if (!AicSdioD80HasRuntimeOwner(Run) || !Run->OwnsStartup || Run->ScanPhase != AicD80ScanIdle ||
        Run->ConnectPhase != AicD80ConnectIdle) return STATUS_INVALID_DEVICE_STATE;
    if (Run->Handshake.LmacTaken) {
        status = AicSdioD80LmacStep(Run, TxMdl, Clock, GetRxMdl, Context, Result);
    } else {
        status = AicSdioD80RuntimeStep(Run, TxMdl, Clock, GetRxMdl, Context, Result);
        if (status == STATUS_SUCCESS) {
            status = Clock(Context) >= LmacDeadline ? STATUS_IO_TIMEOUT :
                AicSdioD80LmacEnter(Run, LmacProfile, LmacDeadline);
            if (status == STATUS_SUCCESS) return STATUS_PENDING;
        }
    }
    if (status != STATUS_SUCCESS && status != STATUS_PENDING) {
        AicD80RuntimeAbort(&Run->Handshake);
        AicD80LmacAbort(&Run->Lmac);
    }
    return status;
}

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS
AicSdioD80PollStartup(AIC_D80_ROM_D0 *Rom, AIC_D80_RUNTIME_D0 *Runtime,
                      const AIC_D80_RUNTIME_POWER_PROFILE *Power, ULONGLONG RuntimeDeadline,
                      const AIC_D80_PASSIVE_PROFILE *LmacProfile, ULONGLONG LmacDeadline,
                      AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetTxMdl,
                      AIC_D80_GET_RX_MDL GetRxMdl, PVOID Context, ULONG *WaitUs,
                      AIC_D80_IO_RESULT *Result)
{
    NTSTATUS status;
    PMDL txMdl = NULL;

    if (WaitUs == NULL || Result == NULL) return STATUS_INVALID_PARAMETER;
    *WaitUs = 0;
    RtlZeroMemory(Result, sizeof(*Result));
    if (Rom == NULL || Runtime == NULL || LmacProfile == NULL || RuntimeDeadline == 0 ||
        LmacDeadline == 0 || Clock == NULL || GetTxMdl == NULL || GetRxMdl == NULL ||
        !AicSdioD80ValidStartupPower(Power))
        return STATUS_INVALID_PARAMETER;

    if (Rom->Probe != NULL) {
        if (Rom->Phase != AicD80RomBootSession || Runtime->Probe != NULL) return STATUS_INVALID_DEVICE_STATE;
        if (Rom->Boot.Phase != AicD80U02RomConfirmed) {
            status = AicSdioD80RomStep(Rom, Clock, GetTxMdl, GetRxMdl, Context, WaitUs, Result);
        } else {
            if (!AicSdioD80CanTransfer(Rom->Probe) || Rom->Probe->StartupOwner != Rom || Rom->AwaitingReply)
                return STATUS_INVALID_DEVICE_STATE;
            status = Clock(Context) >= RuntimeDeadline ? STATUS_IO_TIMEOUT :
                AicSdioD80RomPostStart(Rom, Clock, Context, Result);
            if (status == STATUS_SUCCESS) {
                status = Clock(Context) >= RuntimeDeadline ? STATUS_IO_TIMEOUT :
                    AicSdioD80StartupTakeRom(Runtime, Rom, Power, RuntimeDeadline);
            }
            if (status != STATUS_SUCCESS && Rom->Probe != NULL) {
                Rom->PostStartComplete = FALSE;
                Rom->Boot.Phase = AicD80U02Failed;
            }
        }
        return status == STATUS_SUCCESS ? STATUS_PENDING : status;
    }

    if (!AicSdioD80HasRuntimeOwner(Runtime) || !Runtime->OwnsStartup ||
        Runtime->ScanPhase != AicD80ScanIdle || Runtime->ConnectPhase != AicD80ConnectIdle)
        return STATUS_INVALID_DEVICE_STATE;
    if (Runtime->Handshake.LmacTaken ?
        (!Runtime->Lmac.Pending && Runtime->Lmac.Phase != AicD80LmacFailed &&
         Runtime->Lmac.Phase != AicD80LmacInvalid && Runtime->Lmac.Phase != AicD80LmacStaConfirmed) :
        (!Runtime->Handshake.Pending && Runtime->Handshake.Phase != AicD80RuntimeFailed &&
         Runtime->Handshake.Phase != AicD80RuntimeControlConfirmed)) {
        if (Clock(Context) < Runtime->Deadline) txMdl = GetTxMdl(Context, AIC_D80_SDIO_BLOCK_SIZE);
    }
    return AicSdioD80StartupStep(Runtime, LmacProfile, LmacDeadline, txMdl, Clock, GetRxMdl, Context, Result);
}
