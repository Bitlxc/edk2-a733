#include "aic_d80_boot.h"

#define AIC_D80_SCAN_FRAME_FIXED_BYTES 36U
#define SDIO_HEADER_BYTES 4U
#define HOST_HEADER_BYTES 8U  /* LMAC id, destination, source and length. */
#define REPLY_HEADER_BYTES 12U /* Includes the firmware IPC pattern word. */
#define HOST_PREFIX_BYTES 4U
#define SDIO_CONFIG_MESSAGE 0x11U
#define SDIO_CONFIG_BIT 0x10U
#define SDIO_RX_DATA_HARDWARE_BYTES 60U
#define DEBUG_TASK 1U
#define DBG_BINDING_IND AIC_D80_DBG_BINDING_IND
#define HOST_TASK 100U
#define START_APP_AUTO 1U

static void PutLe16(uint8_t *Buffer, uint16_t Value)
{
    Buffer[0] = (uint8_t)Value;
    Buffer[1] = (uint8_t)(Value >> 8);
}

static void PutLe32(uint8_t *Buffer, uint32_t Value)
{
    PutLe16(Buffer, (uint16_t)Value);
    PutLe16(Buffer + 2, (uint16_t)(Value >> 16));
}

static uint16_t GetLe16(const uint8_t *Buffer)
{
    return (uint16_t)(Buffer[0] | ((uint16_t)Buffer[1] << 8));
}

static uint32_t GetLe32(const uint8_t *Buffer)
{
    return GetLe16(Buffer) | ((uint32_t)GetLe16(Buffer + 2) << 16);
}

static uint8_t D80HeaderCrc(const uint8_t *Buffer)
{
    uint8_t crc = 0;
    unsigned int index, bit;

    for (index = 0; index < 3; ++index) {
        crc ^= Buffer[index];
        for (bit = 0; bit < 8; ++bit) {
            crc = (uint8_t)((crc << 1) ^ ((crc & 0x80U) != 0 ? 0x07U : 0));
        }
    }
    return crc;
}

static uint16_t BootParameterBytes(const AIC_D80_BOOT_REQUEST *Request)
{
    if (Request == NULL || (Request->Address & 3U) != 0) return 0;
    switch (Request->Command) {
    case AicD80ReadWord:
        return 4;
    case AicD80WriteWord:
    case AicD80StartApp:
        return 8;
    case AicD80WriteMasked:
        return 12;
    case AicD80WriteBlock:
        if (Request->Data == NULL || Request->DataBytes == 0 || Request->DataBytes > AIC_D80_BOOT_CHUNK_SIZE ||
            Request->DataBytes - 1 > UINT32_MAX - Request->Address) return 0;
        return 8 + AIC_D80_BOOT_CHUNK_SIZE;
    default:
        return 0;
    }
}

static size_t BootTransferBytes(uint16_t Parameters)
{
    /* All supported payloads are word-aligned. The remaining block padding
     * includes the zero link-tail word and any unused bytes of the chunk. */
    return (SDIO_HEADER_BYTES + HOST_PREFIX_BYTES + HOST_HEADER_BYTES + Parameters + AIC_D80_SDIO_BLOCK_SIZE - 1) &
        ~(size_t)(AIC_D80_SDIO_BLOCK_SIZE - 1);
}

size_t AicD80BootFrameSize(const AIC_D80_BOOT_REQUEST *Request)
{
    uint16_t parameters = BootParameterBytes(Request);
    return parameters == 0 ? 0 : BootTransferBytes(parameters);
}

size_t AicD80BuildBootFrame(const AIC_D80_BOOT_REQUEST *Request, uint8_t *Buffer, size_t Capacity)
{
    uint16_t parameters = BootParameterBytes(Request);
    uint16_t body;
    size_t transfer, index;
    uint8_t *message, *payload;

    if (parameters == 0 || Buffer == NULL) return 0;
    body = HOST_PREFIX_BYTES + HOST_HEADER_BYTES + parameters;
    transfer = BootTransferBytes(parameters);
    if (Capacity < transfer) return 0;
    for (index = 0; index < transfer; ++index) Buffer[index] = 0;

    PutLe16(Buffer, body);
    Buffer[2] = SDIO_CONFIG_MESSAGE;
    Buffer[3] = D80HeaderCrc(Buffer);
    message = Buffer + SDIO_HEADER_BYTES + HOST_PREFIX_BYTES;
    PutLe16(message, (uint16_t)Request->Command);
    PutLe16(message + 2, DEBUG_TASK);
    PutLe16(message + 4, HOST_TASK);
    PutLe16(message + 6, parameters);
    payload = message + HOST_HEADER_BYTES;
    PutLe32(payload, Request->Address);

    switch (Request->Command) {
    case AicD80WriteWord:
        PutLe32(payload + 4, Request->Word);
        break;
    case AicD80WriteMasked:
        PutLe32(payload + 4, Request->Mask);
        PutLe32(payload + 8, Request->Word);
        break;
    case AicD80WriteBlock:
        PutLe32(payload + 4, (uint32_t)Request->DataBytes);
        for (index = 0; index < Request->DataBytes; ++index) payload[8 + index] = Request->Data[index];
        break;
    case AicD80StartApp:
        PutLe32(payload + 4, START_APP_AUTO);
        break;
    default:
        break;
    }
    return transfer;
}

AIC_D80_RESULT AicD80ParseBootReply(const AIC_D80_BOOT_REQUEST *Pending,
                                   const uint8_t *Buffer, size_t Length,
                                   AIC_D80_BOOT_REPLY *Reply)
{
    const uint8_t *message, *payload;
    size_t bytes, body, parameters;
    uint16_t expectedParameters;
    int echoAddress;

    if (Reply == NULL) return AicD80BadArgument;
    Reply->Command = AicD80ReadWord;
    Reply->Address = 0;
    Reply->FrameBytes = 0;
    Reply->Word = 0;
    if (Pending == NULL || Buffer == NULL) return AicD80BadArgument;
    Reply->Command = Pending->Command;
    switch (Pending->Command) {
    case AicD80ReadWord:
    case AicD80WriteWord:
    case AicD80WriteMasked:
        expectedParameters = 8;
        echoAddress = 1;
        break;
    case AicD80WriteBlock:
    case AicD80StartApp:
        expectedParameters = 4;
        echoAddress = 0;
        break;
    default:
        return AicD80BadArgument;
    }
    if (Length < SDIO_HEADER_BYTES) return AicD80Truncated;
    body = GetLe16(Buffer);
    if (body == 0) return AicD80EndOfMessages;
    if ((Buffer[2] & 0x7FU) != SDIO_CONFIG_MESSAGE || body < REPLY_HEADER_BYTES) return AicD80Malformed;
    bytes = SDIO_HEADER_BYTES + ((body + 3U) & ~(size_t)3U);
    if (Length < bytes) return AicD80Truncated;
    message = Buffer + SDIO_HEADER_BYTES;
    parameters = GetLe16(message + 6);
    if (parameters > body - REPLY_HEADER_BYTES) return AicD80Malformed;
    if (GetLe16(message) != (uint16_t)(Pending->Command + 1)) {
        Reply->FrameBytes = bytes;
        return AicD80OtherMessage;
    }
    if (parameters != expectedParameters) return AicD80Malformed;
    payload = message + REPLY_HEADER_BYTES;
    if (echoAddress && GetLe32(payload) != Pending->Address) return AicD80AddressMismatch;

    Reply->FrameBytes = bytes;
    if (echoAddress) Reply->Address = GetLe32(payload);
    Reply->Word = GetLe32(payload + (echoAddress ? 4 : 0));
    return AicD80Ok;
}

static int IsRuntimeCommand(AIC_D80_RUNTIME_COMMAND Command)
{
    return Command == AicD80RuntimeStackStart || Command == AicD80RuntimeReset ||
           Command == AicD80RuntimeVersion || Command == AicD80RuntimeFirmwareVersion ||
           Command == AicD80RuntimeGetMac || Command == AicD80RuntimeRfCalib ||
           Command == AicD80RuntimeTxPowerV3;
}

size_t AicD80BuildRuntimeRequest(AIC_D80_RUNTIME_COMMAND Command, uint8_t *Buffer, size_t Capacity)
{
    uint16_t parameters = 0;
    size_t index;
    uint8_t *message;

    if (!IsRuntimeCommand(Command) || Command == AicD80RuntimeTxPowerV3 ||
        Buffer == NULL || Capacity < AIC_D80_SDIO_BLOCK_SIZE) return 0;
    if (Command == AicD80RuntimeRfCalib) return AicD80BuildRfCalib(Buffer, Capacity);
    if (Command == AicD80RuntimeStackStart || Command == AicD80RuntimeGetMac) parameters = 4;
    else if (Command == AicD80RuntimeFirmwareVersion) parameters = 1; /* Zeroed BSP parameter. */
    for (index = 0; index < AIC_D80_SDIO_BLOCK_SIZE; ++index) Buffer[index] = 0;
    PutLe16(Buffer, HOST_PREFIX_BYTES + HOST_HEADER_BYTES + parameters);
    Buffer[2] = SDIO_CONFIG_MESSAGE;
    Buffer[3] = D80HeaderCrc(Buffer);
    message = Buffer + SDIO_HEADER_BYTES + HOST_PREFIX_BYTES;
    PutLe16(message, (uint16_t)Command);
    PutLe16(message + 4, HOST_TASK);
    PutLe16(message + 6, parameters);
    if (Command == AicD80RuntimeStackStart) {
        message[8] = 1;
        message[10] = 0x20;
    } else if (Command == AicD80RuntimeGetMac) {
        PutLe32(message + HOST_HEADER_BYTES, 1U); /* Read selector. */
    }
    return AIC_D80_SDIO_BLOCK_SIZE;
}

AIC_D80_RESULT AicD80ParseRuntimeReply(AIC_D80_RUNTIME_COMMAND Command,
                                      const uint8_t *Buffer, size_t Length,
                                      AIC_D80_RUNTIME_REPLY *Reply)
{
    size_t body, bytes, parameters, index;
    const uint8_t *message, *payload;
    if (Reply == NULL) return AicD80BadArgument;
    for (index = 0; index < sizeof(*Reply); ++index) ((uint8_t *)Reply)[index] = 0;
    if (!IsRuntimeCommand(Command) || Buffer == NULL) return AicD80BadArgument;
    if (Length < SDIO_HEADER_BYTES) return AicD80Truncated;
    body = GetLe16(Buffer);
    if (body == 0) return AicD80EndOfMessages;
    if ((Buffer[2] & 0x7FU) != SDIO_CONFIG_MESSAGE || body < REPLY_HEADER_BYTES) return AicD80Malformed;
    bytes = SDIO_HEADER_BYTES + ((body + 3U) & ~(size_t)3U);
    if (Length < bytes) return AicD80Truncated;
    message = Buffer + SDIO_HEADER_BYTES;
    parameters = GetLe16(message + 6);
    if (parameters > body - REPLY_HEADER_BYTES) return AicD80Malformed;
    if (GetLe16(message) == DBG_BINDING_IND) return AicD80DeviceRejected;
    if (GetLe16(message) != (uint16_t)(Command + 1)) {
        Reply->FrameBytes = bytes;
        return AicD80OtherMessage;
    }
    payload = message + REPLY_HEADER_BYTES;
    if (Command == AicD80RuntimeStackStart) {
        if (parameters != 2 || payload[0] > 1) return AicD80Malformed;
        Reply->Supports5G = payload[0];
        Reply->VendorInfo = payload[1];
    } else if (Command == AicD80RuntimeFirmwareVersion) {
        if (parameters != 1U + AIC_D80_RUNTIME_FW_VERSION_MAX ||
            payload[0] > AIC_D80_RUNTIME_FW_VERSION_MAX) return AicD80Malformed;
        if (payload[0] == 0 || payload[1] == 0) return AicD80DeviceRejected;
        Reply->FirmwareVersionLength = payload[0];
        for (index = 0; index < Reply->FirmwareVersionLength; ++index)
            Reply->FirmwareVersion[index] = (char)payload[index + 1];
    } else if (Command == AicD80RuntimeRfCalib) {
        AIC_D80_RESULT parsed = AicD80ParseRfCalibReply(GetLe16(message), payload, parameters, &Reply->RfCalib);
        if (parsed != AicD80Ok) return parsed;
    } else if (Command == AicD80RuntimeGetMac) {
        uint8_t nonzero = 0;
        if (parameters != AIC_D80_RUNTIME_MAC_BYTES) return AicD80Malformed;
        for (index = 0; index < AIC_D80_RUNTIME_MAC_BYTES; ++index) nonzero |= payload[index];
        if (nonzero == 0 || (payload[0] & 1U) != 0) return AicD80DeviceRejected;
        for (index = 0; index < AIC_D80_RUNTIME_MAC_BYTES; ++index) Reply->MacAddress[index] = payload[index];
    } else if (Command == AicD80RuntimeVersion) {
        /* The last byte can be present as native C structure padding. */
        if (parameters != 27 && parameters != 28) return AicD80Malformed;
        if (GetLe32(payload) == 0 || GetLe32(payload) == UINT32_MAX ||
            GetLe16(payload + 24) == 0 || payload[26] == 0) return AicD80DeviceRejected;
        Reply->LmacVersion = GetLe32(payload);
        Reply->PhyVersion1 = GetLe32(payload + 12);
        Reply->PhyVersion2 = GetLe32(payload + 16);
        Reply->Features = GetLe32(payload + 20);
        Reply->MaxStations = GetLe16(payload + 24);
        Reply->MaxInterfaces = payload[26];
    } else if (parameters != 0) {
        return AicD80Malformed;
    }
    Reply->FrameBytes = bytes;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80NextRxFrame(const uint8_t *Buffer, size_t Length,
                                 size_t *Cursor, AIC_D80_RX_FRAME *Frame)
{
    size_t cursor, body, rawBytes, bytes;
    const uint8_t *frame, *message;
    uint8_t type;
    if (Frame == NULL) return AicD80BadArgument;
    Frame->Raw = NULL;
    Frame->RawBytes = 0;
    Frame->IsData = Frame->IsMessage = 0;
    Frame->Message.Id = 0;
    Frame->Message.Parameters = NULL;
    Frame->Message.ParameterBytes = Frame->Message.FrameOffset = Frame->Message.FrameBytes = 0;
    if (Buffer == NULL || Cursor == NULL || Length == 0 || *Cursor > Length)
        return AicD80BadArgument;

    cursor = *Cursor;
    frame = Buffer + cursor;
    if (cursor == Length) return AicD80EndOfMessages;
    if (Length - cursor < SDIO_HEADER_BYTES) return AicD80Truncated;
    body = GetLe16(frame);
    if (body == 0) {
        *Cursor = Length;
        return AicD80EndOfMessages;
    }
    type = frame[2] & 0x7FU;
    rawBytes = body + ((type & SDIO_CONFIG_BIT) == 0 ? SDIO_RX_DATA_HARDWARE_BYTES : SDIO_HEADER_BYTES);
    bytes = (rawBytes + 3U) & ~(size_t)3U;
    if (bytes > Length - cursor) return AicD80Truncated;
    if (type == SDIO_CONFIG_MESSAGE) {
        message = frame + SDIO_HEADER_BYTES;
        if (body < REPLY_HEADER_BYTES || GetLe16(message + 6) > body - REPLY_HEADER_BYTES)
            return AicD80Malformed;
        Frame->Message.Id = GetLe16(message);
        Frame->Message.Parameters = message + REPLY_HEADER_BYTES;
        Frame->Message.ParameterBytes = GetLe16(message + 6);
        Frame->Message.FrameOffset = cursor;
        Frame->Message.FrameBytes = bytes;
        Frame->IsMessage = 1;
    }
    Frame->Raw = frame;
    Frame->RawBytes = rawBytes;
    Frame->IsData = (type & SDIO_CONFIG_BIT) == 0;
    *Cursor = cursor + bytes;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80NextRxMessage(const uint8_t *Buffer, size_t Length,
                                   size_t *Cursor, AIC_D80_RX_MESSAGE *Message)
{
    AIC_D80_RX_FRAME frame;
    AIC_D80_RESULT result;
    size_t cursor;
    if (Message == NULL) return AicD80BadArgument;
    Message->Id = 0;
    Message->Parameters = NULL;
    Message->ParameterBytes = Message->FrameOffset = Message->FrameBytes = 0;
    if (Cursor == NULL) return AicD80BadArgument;
    cursor = *Cursor;
    while ((result = AicD80NextRxFrame(Buffer, Length, &cursor, &frame)) == AicD80Ok) {
        if (!frame.IsMessage) continue;
        *Message = frame.Message;
        break;
    }
    if (result == AicD80Ok || result == AicD80EndOfMessages) *Cursor = cursor;
    return result;
}

static AIC_D80_RESULT FindConfirmation(uint16_t Id, const uint8_t *Buffer, size_t Length,
                                       size_t *Offset, size_t *FrameBytes)
{
    size_t cursor = 0, found = 0, foundBytes = 0;
    AIC_D80_RX_MESSAGE message;
    AIC_D80_RESULT result;

    if (Offset == NULL || FrameBytes == NULL) return AicD80BadArgument;
    *Offset = 0;
    *FrameBytes = 0;
    while ((result = AicD80NextRxMessage(Buffer, Length, &cursor, &message)) == AicD80Ok) {
        if (message.Id == DBG_BINDING_IND) return AicD80DeviceRejected;
        if (message.Id == Id) {
            if (foundBytes != 0) return AicD80Malformed;
            found = message.FrameOffset;
            foundBytes = message.FrameBytes;
        }
    }
    if (result != AicD80EndOfMessages) return result;
    if (foundBytes == 0) return AicD80OtherMessage;
    *Offset = found;
    *FrameBytes = foundBytes;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80FindRuntimeReply(AIC_D80_RUNTIME_COMMAND Command,
                                     const uint8_t *Buffer, size_t Length,
                                     size_t *Offset, size_t *FrameBytes)
{
    if (!IsRuntimeCommand(Command)) return AicD80BadArgument;
    return FindConfirmation((uint16_t)(Command + 1), Buffer, Length, Offset, FrameBytes);
}

int AicD80IsUnicastMac(const uint8_t Mac[AIC_D80_RUNTIME_MAC_BYTES])
{
    uint8_t anyMacByte = 0;
    size_t i;

    if (Mac == NULL || (Mac[0] & 1U) != 0) return 0;
    for (i = 0; i < AIC_D80_RUNTIME_MAC_BYTES; ++i) anyMacByte |= Mac[i];
    return anyMacByte != 0;
}

size_t AicD80BuildAddSta(const uint8_t Mac[AIC_D80_RUNTIME_MAC_BYTES],
                        uint8_t *Buffer, size_t Capacity)
{
    const uint16_t parameters = 10;
    uint8_t *message;
    size_t i;

    if (Buffer == NULL || Capacity < AIC_D80_SDIO_BLOCK_SIZE || !AicD80IsUnicastMac(Mac)) return 0;

    for (i = 0; i < AIC_D80_SDIO_BLOCK_SIZE; ++i) Buffer[i] = 0;
    PutLe16(Buffer, HOST_PREFIX_BYTES + HOST_HEADER_BYTES + parameters);
    Buffer[2] = SDIO_CONFIG_MESSAGE;
    Buffer[3] = D80HeaderCrc(Buffer);
    message = Buffer + SDIO_HEADER_BYTES + HOST_PREFIX_BYTES;
    PutLe16(message, 0x0006U); /* MM_ADD_IF_REQ to TASK_MM. */
    PutLe16(message + 4, HOST_TASK);
    PutLe16(message + 6, parameters);
    /* MM_STA, alignment byte, MAC, non-P2P flag, tail padding. */
    for (i = 0; i < AIC_D80_RUNTIME_MAC_BYTES; ++i) message[HOST_HEADER_BYTES + 2U + i] = Mac[i];
    return AIC_D80_SDIO_BLOCK_SIZE;
}

AIC_D80_RESULT AicD80ParseAddStaReply(uint16_t MessageId, const uint8_t *Parameters,
                                    size_t ParameterBytes, uint8_t *Vif)
{
    if (Vif == NULL) return AicD80BadArgument;
    *Vif = 0xFFU;
    if (MessageId != AIC_D80_ADD_STA_CFM) return AicD80OtherMessage;
    if (Parameters == NULL) return AicD80BadArgument;
    if (ParameterBytes < 2) return AicD80Truncated;
    if (ParameterBytes != 2) return AicD80Malformed;
    if (Parameters[0] != 0) return AicD80DeviceRejected;
    if (Parameters[1] == 0xFFU) return AicD80Malformed;
    *Vif = Parameters[1];
    return AicD80Ok;
}

AIC_D80_RESULT AicD80ParseScanCompletion(uint16_t MessageId, const uint8_t *Parameters,
                                        size_t ParameterBytes, uint8_t ExpectedVif,
                                        uint8_t *ResultCount)
{
    if (ResultCount == NULL) return AicD80BadArgument;
    *ResultCount = 0;
    if (ExpectedVif == 0xFFU) return AicD80BadArgument;
    if (MessageId != AIC_D80_SCAN_START_CFM) return AicD80OtherMessage;
    if (Parameters == NULL) return AicD80BadArgument;
    if (ParameterBytes < 3) return AicD80Truncated;
    if (ParameterBytes != 3 || Parameters[0] == 0xFFU) return AicD80Malformed;
    if (Parameters[0] != ExpectedVif) return AicD80OtherMessage;
    if (Parameters[1] != 0) return AicD80DeviceRejected;
    *ResultCount = Parameters[2];
    return AicD80Ok;
}

int AicD80ValidateScanChannels(const AIC_D80_SCAN_CHANNEL *Channels, size_t Count)
{
    const size_t maximumByBand[] = {14, 28};
    size_t byBand[2] = {0, 0};
    size_t i, j;

    if (Channels == NULL || Count == 0 || Count > AIC_D80_SCAN_MAX_CHANNELS) return 0;
    for (i = 0; i < Count; ++i) {
        uint16_t freq = Channels[i].FrequencyMhz;
        if (Channels[i].Band == 0) {
            if (freq != 2484U && (freq < 2412U || freq > 2472U || (freq - 2412U) % 5U != 0)) return 0;
        } else if (Channels[i].Band == 1) {
            if (freq < 5000U || freq >= 5925U || freq % 5U != 0) return 0;
        } else return 0;
        if (++byBand[Channels[i].Band] > maximumByBand[Channels[i].Band]) return 0;
        for (j = 0; j < i; ++j) if (Channels[j].FrequencyMhz == freq) return 0;
    }
    return 1;
}

static uint8_t *BuildOneBlockControl(uint16_t Id, uint16_t Task, uint16_t Parameters, uint8_t *Buffer)
{
    size_t i;
    uint8_t *message = Buffer + SDIO_HEADER_BYTES + HOST_PREFIX_BYTES;

    for (i = 0; i < AIC_D80_SDIO_BLOCK_SIZE; ++i) Buffer[i] = 0;
    PutLe16(Buffer, (uint16_t)(HOST_PREFIX_BYTES + HOST_HEADER_BYTES + Parameters));
    Buffer[2] = SDIO_CONFIG_MESSAGE;
    Buffer[3] = D80HeaderCrc(Buffer);
    PutLe16(message, Id);
    PutLe16(message + 2, Task);
    PutLe16(message + 4, HOST_TASK);
    PutLe16(message + 6, Parameters);
    return message + HOST_HEADER_BYTES;
}

static int ValidOpenTarget(const AIC_D80_OPEN_TARGET *Target)
{
    return Target != NULL && Target->Vif != 0xFFU && Target->SsidBytes > 0 &&
           Target->SsidBytes <= sizeof(Target->Ssid) && AicD80IsUnicastMac(Target->Bssid) &&
           AicD80ValidateScanChannels(&Target->Channel, 1);
}

size_t AicD80BuildOpenConnect(const AIC_D80_OPEN_TARGET *Target, uint8_t *Buffer, size_t Capacity)
{
    uint8_t *p;
    size_t i;

    if (Buffer == NULL || Capacity < AIC_D80_SDIO_BLOCK_SIZE || !ValidOpenTarget(Target)) return 0;
    p = BuildOneBlockControl(0x1800U, 6U, 320U, Buffer); /* SM_CONNECT_REQ */
    p[0] = Target->SsidBytes;
    for (i = 0; i < Target->SsidBytes; ++i) p[1 + i] = Target->Ssid[i];
    for (i = 0; i < sizeof(Target->Bssid); ++i) p[34 + i] = Target->Bssid[i];
    PutLe16(p + 40, Target->Channel.FrequencyMhz);
    p[42] = Target->Channel.Band;
    p[61] = Target->Vif;
    /* Open-system auth, no security flags and no optional association IEs. */
    return AIC_D80_SDIO_BLOCK_SIZE;
}

AIC_D80_RESULT AicD80ParseConnectCfm(uint16_t Id, const uint8_t *Parameters, size_t Bytes)
{
    if (Id != AIC_D80_SM_CONNECT_CFM) return AicD80OtherMessage;
    if (Parameters == NULL) return AicD80BadArgument;
    if (Bytes < 1) return AicD80Truncated;
    if (Bytes != 1) return AicD80Malformed;
    return Parameters[0] == 0 ? AicD80Ok : AicD80DeviceRejected;
}

AIC_D80_RESULT AicD80ParseOpenConnectInd(uint16_t Id, const uint8_t *Parameters, size_t Bytes,
                                        const AIC_D80_OPEN_TARGET *Target, AIC_D80_OPEN_LINK *Link)
{
    AIC_D80_OPEN_LINK result = {0};
    size_t i;

    if (Id != AIC_D80_SM_CONNECT_IND) return AicD80OtherMessage;
    if (Parameters == NULL || Link == NULL || !ValidOpenTarget(Target)) return AicD80BadArgument;
    if (Bytes < 852U) return AicD80Truncated;
    if (Bytes != 852U || Parameters[8] > 1U) return AicD80Malformed;
    if (Parameters[9] != Target->Vif || Parameters[8] != 0) return AicD80OtherMessage;

    result.StatusCode = GetLe16(Parameters);
    if (result.StatusCode != 0) {
        *Link = result;
        return AicD80DeviceRejected;
    }

    for (i = 0; i < sizeof(Target->Bssid); ++i) {
        if (Parameters[2 + i] != Target->Bssid[i]) return AicD80Malformed;
    }
    if (Parameters[10] == 0xFFU || Parameters[11] == 0xFFU || Parameters[12] > 1U ||
        Parameters[822] != Target->Channel.Band || GetLe16(Parameters + 824) != Target->Channel.FrequencyMhz)
        return AicD80Malformed;
    result.RequestIeBytes = GetLe16(Parameters + 14);
    result.ResponseIeBytes = GetLe16(Parameters + 16);
    if (result.RequestIeBytes > AIC_D80_ASSOC_IE_CAPACITY ||
        result.ResponseIeBytes > AIC_D80_ASSOC_IE_CAPACITY - result.RequestIeBytes) return AicD80Malformed;
    result.ApIndex = Parameters[10];
    result.ChannelIndex = Parameters[11];
    result.Qos = Parameters[12];
    result.RequestIes = Parameters + 20;
    result.ResponseIes = result.RequestIes + result.RequestIeBytes;
    *Link = result;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80ParseOpenDisconnectInd(uint16_t Id, const uint8_t *Parameters, size_t Bytes,
                                           uint8_t Vif, uint16_t *Reason)
{
    if (Id != AIC_D80_SM_DISCONNECT_IND) return AicD80OtherMessage;
    if (Parameters == NULL || Reason == NULL || Vif == 0xFFU) return AicD80BadArgument;
    if (Bytes < 6) return AicD80Truncated;
    if (Bytes != 6 || Parameters[2] == 0xFFU) return AicD80Malformed;
    if (Parameters[2] != Vif) return AicD80OtherMessage;
    if (Parameters[3] != 0 || Parameters[4] != 0) return AicD80Malformed;
    *Reason = GetLe16(Parameters);
    return AicD80Ok;
}

size_t AicD80BuildTxPowerV3(const AIC_D80_TX_POWER_V3 *Profile, uint8_t *Buffer, size_t Capacity)
{
    uint8_t *payload;
    size_t i;
    if (Profile == NULL || Buffer == NULL || Capacity < AIC_D80_SDIO_BLOCK_SIZE) return 0;
    payload = BuildOneBlockControl(AicD80RuntimeTxPowerV3, 0, 69, Buffer);
    payload[0] = 1; /* Enabled; the BSP does not send a disabled table. */
    for (i = 0; i < 12; ++i) {
        payload[1 + i] = (uint8_t)Profile->Legacy24G[i];
        payload[23 + i] = (uint8_t)Profile->He24G[i];
        payload[35 + i] = (uint8_t)Profile->Legacy5G[i];
        payload[57 + i] = (uint8_t)Profile->He5G[i];
    }
    for (i = 0; i < 10; ++i) {
        payload[13 + i] = (uint8_t)Profile->HtVht24G[i];
        payload[47 + i] = (uint8_t)Profile->HtVht5G[i];
    }
    return AIC_D80_SDIO_BLOCK_SIZE;
}

size_t AicD80BuildRfCalib(uint8_t *Buffer, size_t Capacity)
{
    uint8_t *payload;
    if (Buffer == NULL || Capacity < AIC_D80_SDIO_BLOCK_SIZE) return 0;
    payload = BuildOneBlockControl(AicD80RuntimeRfCalib, 0, 24, Buffer);
    PutLe32(payload, 0x0F8FU);
    PutLe32(payload + 4, 0x0F0FU);
    PutLe32(payload + 8, 0x0C34C008U);
    PutLe32(payload + 16, 0x00264203U); /* BSP seed; BT enable remains zero. */
    return AIC_D80_SDIO_BLOCK_SIZE;
}

AIC_D80_RESULT AicD80ParseRfCalibReply(uint16_t MessageId, const uint8_t *Parameters,
                                      size_t ParameterBytes, AIC_D80_RF_CALIB_REPLY *Reply)
{
    if (Reply == NULL) return AicD80BadArgument;
    Reply->RxGain24G = Reply->RxGain5G = Reply->TxGain24G = Reply->TxGain5G = 0;
    if (MessageId != AIC_D80_MM_RF_CALIB_CFM) return AicD80OtherMessage;
    if (Parameters == NULL) return AicD80BadArgument;
    if (ParameterBytes < 16) return AicD80Truncated;
    if (ParameterBytes != 16) return AicD80Malformed;
    Reply->RxGain24G = GetLe32(Parameters);
    Reply->RxGain5G = GetLe32(Parameters + 4);
    Reply->TxGain24G = GetLe32(Parameters + 8);
    Reply->TxGain5G = GetLe32(Parameters + 12);
    return AicD80Ok;
}

size_t AicD80BuildMmStart(const AIC_D80_MM_START_CONFIG *Config, uint8_t *Buffer, size_t Capacity)
{
    uint8_t *payload;
    size_t i;
    if (Config == NULL || Buffer == NULL || Capacity < AIC_D80_SDIO_BLOCK_SIZE ||
        Config->LowPowerClockPpm == 0) return 0;
    /* 16 PHY words, UAPSD timeout, clock accuracy and two alignment bytes. */
    payload = BuildOneBlockControl(0x0002U, 0, 72, Buffer);
    for (i = 0; i < AIC_D80_PHY_CONFIG_WORDS; ++i) PutLe32(payload + 4U * i, Config->PhyWords[i]);
    PutLe32(payload + 64, Config->UapsdTimeoutMs);
    PutLe16(payload + 68, Config->LowPowerClockPpm);
    return AIC_D80_SDIO_BLOCK_SIZE;
}

size_t AicD80BuildPassiveMeConfig(uint16_t TxLifetimeTu, uint8_t *Buffer, size_t Capacity)
{
    uint8_t *payload;
    if (Buffer == NULL || Capacity < AIC_D80_SDIO_BLOCK_SIZE) return 0;
    /* Natural non-TL4 layout: HT(32), VHT(12), HE(56), then tx_lft,
     * bandwidth, seven one-byte flags and two alignment bytes. */
    payload = BuildOneBlockControl(0x1400U, 5, 112, Buffer);
    PutLe16(payload + 100, TxLifetimeTu);
    return AIC_D80_SDIO_BLOCK_SIZE;
}

size_t AicD80BuildPassiveChannelConfig(const AIC_D80_SCAN_CHANNEL *Channels, size_t ChannelCount,
                                     uint8_t *Buffer, size_t Capacity)
{
    uint8_t *payload;
    size_t i;
    if (Buffer == NULL || Capacity < AIC_D80_SDIO_BLOCK_SIZE ||
        !AicD80ValidateScanChannels(Channels, ChannelCount)) return 0;
    /* 14 + 28 channel records of six bytes each, followed by two counts. */
    payload = BuildOneBlockControl(0x1402U, 5, 254, Buffer);
    for (i = 0; i < ChannelCount; ++i) {
        uint8_t band = Channels[i].Band;
        uint8_t *count = payload + 252U + band;
        uint8_t *entry = payload + 6U * ((band == 0 ? 0U : 14U) + *count);
        PutLe16(entry, Channels[i].FrequencyMhz);
        entry[2] = band;
        entry[3] = 1U; /* CHAN_NO_IR; no TX-power allowance requested. */
        ++*count;
    }
    return AIC_D80_SDIO_BLOCK_SIZE;
}

size_t AicD80BuildPassiveScan(uint8_t Vif, const AIC_D80_SCAN_CHANNEL *Channels,
                              size_t ChannelCount, uint8_t *Buffer, size_t Capacity)
{
    /* Pinned BSP scanu_start_req: 42 x 6-byte channels, 3 x 33-byte
     * SSIDs, aligned BSSID/host pointer, then flags and duration. */
    uint8_t *payload;
    size_t i;
    if (Vif == 0xFFU || Buffer == NULL || Capacity < AIC_D80_SDIO_BLOCK_SIZE ||
        !AicD80ValidateScanChannels(Channels, ChannelCount)) return 0;

    payload = BuildOneBlockControl(0x1000U, 4, 376, Buffer); /* SCANU_START_REQ */
    for (i = 0; i < ChannelCount; ++i) {
        uint8_t *channel = payload + 6U * i;
        PutLe16(channel, Channels[i].FrequencyMhz);
        channel[2] = Channels[i].Band;
        channel[3] = 1U; /* CHAN_NO_IR */
    }
    for (i = 352; i < 358; ++i) payload[i] = 0xFFU; /* Wildcard BSSID. */
    payload[366] = Vif;
    payload[367] = (uint8_t)ChannelCount;
    return AIC_D80_SDIO_BLOCK_SIZE;
}

size_t AicD80BuildScanCancel(uint8_t *Buffer, size_t Capacity)
{
    if (Buffer == NULL || Capacity < AIC_D80_SDIO_BLOCK_SIZE) return 0;
    (void)BuildOneBlockControl(0x100AU, 4, 0, Buffer);
    return AIC_D80_SDIO_BLOCK_SIZE;
}

AIC_D80_RESULT AicD80ParseScanResult(uint16_t MessageId, const uint8_t *Parameters,
                                     size_t ParameterBytes, AIC_D80_SCAN_RESULT *Result)
{
    const uint8_t *frame, *ies, *ssid = NULL;
    size_t frameBytes, ieBytes, cursor, i, ssidBytes = 0;
    unsigned int bssidBits = 0;
    uint16_t kind, frequency;
    uint8_t securityIe = 0;

    if (Result == NULL) return AicD80BadArgument;
    for (i = 0; i < sizeof(*Result); ++i) ((uint8_t *)Result)[i] = 0;
    if (MessageId != AIC_D80_SCAN_RESULT_IND) return AicD80OtherMessage;
    if (Parameters == NULL) return AicD80BadArgument;
    /* BSP scanu_result_ind aligns its u32 payload at byte 12. The beacon
     * and probe response both have 36 bytes before the first IE. */
    if (ParameterBytes < 12U) return AicD80Truncated;
    frameBytes = GetLe16(Parameters);
    if (frameBytes < AIC_D80_SCAN_FRAME_FIXED_BYTES) return AicD80Malformed;
    if (frameBytes > ParameterBytes - 12U) return AicD80Truncated;
    frame = Parameters + 12U;
    kind = GetLe16(frame) & 0x00FFU;
    if (kind != 0x80U && kind != 0x50U) return AicD80Malformed;
    if ((GetLe16(Parameters + 2U) & 0x00FFU) != kind) return AicD80Malformed;

    frequency = GetLe16(Parameters + 4U);
    if (frequency == 0 || Parameters[6] > 1U || (frame[16] & 1U)) return AicD80Malformed;
    for (i = 0; i < sizeof(Result->Bssid); ++i) bssidBits |= frame[16U + i];
    if (bssidBits == 0) return AicD80Malformed;

    ies = frame + AIC_D80_SCAN_FRAME_FIXED_BYTES;
    ieBytes = frameBytes - AIC_D80_SCAN_FRAME_FIXED_BYTES;
    for (cursor = 0; cursor < ieBytes;) {
        size_t bytes;
        if (ieBytes - cursor < 2U) return AicD80Malformed;
        bytes = ies[cursor + 1U];
        if (bytes > ieBytes - cursor - 2U) return AicD80Malformed;
        if (ies[cursor] == 0) {
            if (ssid != NULL || bytes > sizeof(Result->Ssid)) return AicD80Malformed;
            ssid = ies + cursor + 2U;
            ssidBytes = bytes;
        }
        if (ies[cursor] == 48U || ies[cursor] == 68U ||
            (ies[cursor] == 221U && bytes >= 4 &&
             ((ies[cursor + 2] == 0x00U && ies[cursor + 3] == 0x50U &&
               ies[cursor + 4] == 0xF2U && ies[cursor + 5] == 0x01U) ||
              (ies[cursor + 2] == 0x50U && ies[cursor + 3] == 0x6FU &&
               ies[cursor + 4] == 0x9AU && ies[cursor + 5] == 0x12U)))) securityIe = 1;
        cursor += 2U + bytes;
    }
    Result->FrequencyMhz = frequency;
    Result->Band = Parameters[6];
    Result->VifIndex = Parameters[8];
    Result->RssiDbm = Parameters[9] < 128U ? Parameters[9] : (int16_t)Parameters[9] - 256;
    Result->BeaconIntervalTu = GetLe16(frame + 32U);
    Result->Capability = GetLe16(frame + 34U);
    Result->IsProbeResponse = kind == 0x50U;
    Result->HasSecurityIe = securityIe;
    for (i = 0; i < sizeof(Result->Bssid); ++i) Result->Bssid[i] = frame[16U + i];
    Result->HasSsid = ssid != NULL;
    Result->SsidBytes = (uint8_t)ssidBytes;
    for (i = 0; i < ssidBytes; ++i) Result->Ssid[i] = ssid[i];
    Result->Frame = frame;
    Result->FrameBytes = frameBytes;
    Result->Ies = ies;
    Result->IeBytes = ieBytes;
    return AicD80Ok;
}

int AicD80OpenTargetFromScan(const AIC_D80_SCAN_RESULT *Result, uint8_t Vif, AIC_D80_OPEN_TARGET *Target)
{
    AIC_D80_SCAN_CHANNEL channel;
    size_t i;

    /* ESS must be set; IBSS and Privacy must be clear. */
    if (Result == NULL || Target == NULL || Vif == 0xFFU || (Result->Capability & 0x0013U) != 0x0001U ||
        Result->HasSecurityIe || !Result->HasSsid || Result->SsidBytes == 0 ||
        Result->SsidBytes > sizeof(Target->Ssid) || !AicD80IsUnicastMac(Result->Bssid) ||
        (Result->VifIndex != 0xFFU && Result->VifIndex != Vif)) return 0;
    channel.FrequencyMhz = Result->FrequencyMhz;
    channel.Band = Result->Band;
    if (!AicD80ValidateScanChannels(&channel, 1)) return 0;
    Target->Channel.FrequencyMhz = channel.FrequencyMhz;
    Target->Channel.Band = channel.Band;
    Target->Vif = Vif;
    Target->SsidBytes = Result->SsidBytes;
    for (i = 0; i < sizeof(Target->Bssid); ++i) Target->Bssid[i] = Result->Bssid[i];
    for (i = 0; i < sizeof(Target->Ssid); ++i) Target->Ssid[i] = i < Result->SsidBytes ? Result->Ssid[i] : 0;
    return 1;
}

size_t AicD80OpenRxEthernet(const uint8_t *Raw, size_t RawBytes, const AIC_D80_OPEN_TARGET *Target,
                            const uint8_t Station[AIC_D80_RUNTIME_MAC_BYTES], uint8_t *Ethernet, size_t Capacity)
{
    const uint8_t *mpdu, *llc;
    size_t mpduBytes, headerBytes, payloadBytes, i;
    uint16_t fc, etherType;
    uint32_t status;

    if (Raw == NULL || RawBytes < SDIO_RX_DATA_HARDWARE_BYTES || Ethernet == NULL ||
        !ValidOpenTarget(Target) || !AicD80IsUnicastMac(Station) || (Raw[2] & SDIO_CONFIG_BIT)) return 0;
    mpduBytes = GetLe16(Raw);
    if (mpduBytes != RawBytes - SDIO_RX_DATA_HARDWARE_BYTES || mpduBytes < 24U) return 0;
    /* Pinned BSP hw_rxhdr: vector status at 36 and SDIO flags at 48. */
    status = GetLe32(Raw + 36);
    if ((status & 0x03FCU) || (status & 0x6000U) != 0x6000U ||
        (Raw[48] & 0xEFU) != 0x40U || Raw[49] != Target->Vif) return 0;
    mpdu = Raw + SDIO_RX_DATA_HARDWARE_BYTES;
    fc = GetLe16(mpdu);
    /* Downlink Data or QoS Data only; no protection, fragments or HT Control. */
    if ((fc & 0xC703U) != 0x0200U || (mpdu[22] & 0x0FU) != 0 ||
        (mpdu[0] != 0x08U && mpdu[0] != 0x88U)) return 0;
    headerBytes = mpdu[0] == 0x88U ? 26U : 24U;
    if (mpduBytes <= headerBytes + 8U || (headerBytes == 26U && (mpdu[24] & 0x80U))) return 0;
    if (!AicD80IsUnicastMac(mpdu + 16)) return 0;
    for (i = 0; i < 6; ++i) {
        if (mpdu[10 + i] != Target->Bssid[i] || (!(mpdu[4] & 1U) && mpdu[4 + i] != Station[i])) return 0;
    }
    llc = mpdu + headerBytes;
    if (llc[0] != 0xAAU || llc[1] != 0xAAU || llc[2] != 3U || llc[3] != 0 || llc[4] != 0 || llc[5] != 0)
        return 0;
    etherType = (uint16_t)(((uint16_t)llc[6] << 8) | llc[7]);
    if (etherType < 0x0600U || etherType == 0x80F3U || etherType == 0x8137U) return 0;
    payloadBytes = mpduBytes - headerBytes - 8U;
    if (payloadBytes > AIC_D80_OPEN_ETHERNET_MTU || Capacity < AIC_D80_OPEN_ETHERNET_HEADER_BYTES + payloadBytes)
        return 0;
    for (i = 0; i < 6; ++i) {
        Ethernet[i] = mpdu[4 + i];
        Ethernet[6 + i] = mpdu[16 + i];
    }
    for (i = 0; i < 2U + payloadBytes; ++i) Ethernet[12 + i] = llc[6 + i];
    return AIC_D80_OPEN_ETHERNET_HEADER_BYTES + payloadBytes;
}

#define D80_DATA_TX_DESC_BYTES 28U

size_t AicD80OpenEthernetTxSize(size_t Bytes)
{
    size_t wire;
    if (Bytes <= AIC_D80_OPEN_ETHERNET_HEADER_BYTES || Bytes > AIC_D80_OPEN_ETHERNET_MAX_BYTES) return 0;
    wire = (SDIO_HEADER_BYTES + D80_DATA_TX_DESC_BYTES + (Bytes - AIC_D80_OPEN_ETHERNET_HEADER_BYTES) + 3U) & ~(size_t)3U;
    if (wire % AIC_D80_SDIO_BLOCK_SIZE != 0) wire += 4U; /* Aggregate terminator. */
    return (wire + AIC_D80_SDIO_BLOCK_SIZE - 1U) & ~(size_t)(AIC_D80_SDIO_BLOCK_SIZE - 1U);
}

size_t AicD80BuildOpenEthernetTx(uint8_t Vif, uint8_t ApIndex, int Qos,
                                 const uint8_t Station[AIC_D80_RUNTIME_MAC_BYTES],
                                 const uint8_t *Ethernet, size_t Bytes, uint8_t *Buffer, size_t Capacity)
{
    const size_t descBytes = D80_DATA_TX_DESC_BYTES;
    size_t payload, transfer = AicD80OpenEthernetTxSize(Bytes), i;
    uint16_t type;
    uint8_t destinationBits = 0;
    uint8_t *desc;

    if (Vif == 0xFFU || ApIndex == 0xFFU || (Qos != 0 && Qos != 1) ||
        !AicD80IsUnicastMac(Station) || Ethernet == NULL || Buffer == NULL ||
        transfer == 0 || transfer > Capacity) return 0;
    for (i = 0; i < 6; ++i) {
        destinationBits |= Ethernet[i];
        if (Ethernet[6 + i] != Station[i]) return 0;
    }
    type = (uint16_t)(((uint16_t)Ethernet[12] << 8) | Ethernet[13]);
    if (!destinationBits || type < 0x0600U || type == 0x888EU || type == 0x88B4U ||
        type == 0x8100U || type == 0x88A8U) return 0;

    payload = Bytes - AIC_D80_OPEN_ETHERNET_HEADER_BYTES;
    for (i = 0; i < transfer; ++i) Buffer[i] = 0;
    PutLe16(Buffer, (uint16_t)(descBytes + payload));
    Buffer[2] = 1; /* SDIO data, not an LMAC message. */
    Buffer[3] = D80HeaderCrc(Buffer);
    desc = Buffer + SDIO_HEADER_BYTES;
    PutLe16(desc, (uint16_t)payload);
    /* FullMAC non-TL4, MU-MIMO disabled. Address/type bytes stay in network order. */
    for (i = 0; i < AIC_D80_OPEN_ETHERNET_HEADER_BYTES; ++i) desc[8U + i] = Ethernet[i];
    desc[22] = 1; /* AC_BE */
    desc[23] = Qos ? 0 : 0xFFU;
    desc[24] = Vif;
    desc[25] = ApIndex;
    for (i = 0; i < payload; ++i) desc[descBytes + i] = Ethernet[AIC_D80_OPEN_ETHERNET_HEADER_BYTES + i];
    return transfer;
}

size_t AicD80CopyScanFrame(const AIC_D80_SCAN_RESULT *Result, uint8_t *Buffer, size_t Capacity)
{
    size_t i;
    if (Result == NULL || Buffer == NULL || Result->Frame == NULL ||
        Result->FrameBytes < AIC_D80_SCAN_FRAME_FIXED_BYTES || Result->FrameBytes > Capacity) return 0;
    for (i = 0; i < Result->FrameBytes; ++i) Buffer[i] = Result->Frame[i];
    return Result->FrameBytes;
}

AIC_D80_RESULT AicD80FindBootReply(const AIC_D80_BOOT_REQUEST *Pending,
                                  const uint8_t *Buffer, size_t Length, AIC_D80_BOOT_REPLY *Reply)
{
    size_t offset, bytes;
    AIC_D80_RESULT result;
    if (Pending == NULL || Reply == NULL || AicD80BootFrameSize(Pending) == 0) return AicD80BadArgument;
    Reply->FrameBytes = 0;
    result = FindConfirmation((uint16_t)(Pending->Command + 1), Buffer, Length, &offset, &bytes);
    if (result != AicD80Ok) return result;
    return AicD80ParseBootReply(Pending, Buffer + offset, bytes, Reply);
}
