#include "aic_d80_firmware.h"

#define AIC_D80_REV_U01 0x01U
#define AIC_D80_REV_U02 0x03U
#define AIC_D80_REV_U03 0x07U
#define AIC_D80_REV_U04 0x0FU
#define AIC_D80_CHIP_ID_H_MASK 0xC0U

int AicD80DecodeSiliconInfo(uint32_t ChipIdWord, uint32_t SubrevisionWord,
                            AIC_D80_SILICON_INFO *Info)
{
    uint32_t chipId;

    if (Info == 0) return 0;
    chipId = ChipIdWord >> 16;
    Info->Revision = (uint8_t)(chipId & 0x3FU);
    Info->Subrevision = (uint8_t)((SubrevisionWord >> 4) & 0xFFU);
    Info->IsChipIdH = (uint8_t)((chipId & AIC_D80_CHIP_ID_H_MASK) == AIC_D80_CHIP_ID_H_MASK);

    return Info->Revision == AIC_D80_REV_U01 ||
           Info->Revision == AIC_D80_REV_U02 ||
           Info->Revision == AIC_D80_REV_U03 ||
           Info->Revision == AIC_D80_REV_U04;
}

AIC_D80_FIRMWARE_VARIANT AicD80SelectFirmware(uint8_t Revision, uint8_t IsChipIdH)
{
    if (IsChipIdH > 1U || IsChipIdH != 0U) return AicD80FirmwareUnsupported;
    if (Revision == AIC_D80_REV_U02 || Revision == AIC_D80_REV_U03) {
        return AicD80FirmwareU02;
    }
    return AicD80FirmwareUnsupported;
}


AIC_D80_RESULT AicD80FirmwareUploadInit(AIC_D80_FIRMWARE_UPLOAD *Upload,
                                        const uint8_t *Image, size_t ImageBytes,
                                        uint32_t BaseAddress)
{
    if (Upload == 0) return AicD80BadArgument;
    Upload->Image = 0;
    Upload->ImageBytes = 0;
    Upload->Offset = 0;
    Upload->PendingBytes = 0;
    Upload->BaseAddress = 0;
    if (Image == 0 || ImageBytes == 0 || (BaseAddress & 3U) != 0 ||
        ImageBytes - 1U > (size_t)(UINT32_MAX - BaseAddress)) {
        return AicD80BadArgument;
    }

    Upload->Image = Image;
    Upload->ImageBytes = ImageBytes;
    Upload->Offset = 0;
    Upload->PendingBytes = 0;
    Upload->BaseAddress = BaseAddress;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80FirmwareUploadNext(AIC_D80_FIRMWARE_UPLOAD *Upload,
                                        AIC_D80_BOOT_REQUEST *Request)
{
    size_t remaining, chunkBytes;

    if (Upload == 0 || Request == 0 || Upload->Image == 0 || Upload->ImageBytes == 0 ||
        Upload->Offset > Upload->ImageBytes) {
        return AicD80BadArgument;
    }
    if (Upload->PendingBytes != 0) return AicD80BadArgument;
    if (Upload->Offset == Upload->ImageBytes) return AicD80EndOfMessages;

    remaining = Upload->ImageBytes - Upload->Offset;
    chunkBytes = remaining > AIC_D80_BOOT_CHUNK_SIZE ? AIC_D80_BOOT_CHUNK_SIZE : remaining;
    Request->Command = AicD80WriteBlock;
    Request->Address = Upload->BaseAddress + (uint32_t)Upload->Offset;
    Request->Word = 0;
    Request->Mask = 0;
    Request->Data = Upload->Image + Upload->Offset;
    Request->DataBytes = chunkBytes;
    Upload->PendingBytes = chunkBytes;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80FirmwareUploadCommit(AIC_D80_FIRMWARE_UPLOAD *Upload,
                                          AIC_D80_RESULT ParseResult,
                                          const AIC_D80_BOOT_REPLY *Reply)
{
    size_t remaining, expectedBytes;

    if (Upload == 0 || Reply == 0 || Upload->Image == 0 || Upload->PendingBytes == 0 ||
        Upload->Offset > Upload->ImageBytes) return AicD80BadArgument;
    if (ParseResult != AicD80Ok) return ParseResult;
    if (Reply->Command != AicD80WriteBlock || Reply->FrameBytes == 0) return AicD80Malformed;
    if (Reply->Word != 0) return AicD80DeviceRejected;
    remaining = Upload->ImageBytes - Upload->Offset;
    expectedBytes = remaining > AIC_D80_BOOT_CHUNK_SIZE ? AIC_D80_BOOT_CHUNK_SIZE : remaining;
    if (Upload->PendingBytes != expectedBytes) return AicD80Malformed;

    Upload->Offset += Upload->PendingBytes;
    Upload->PendingBytes = 0;
    return AicD80Ok;
}


#define AIC_D80_PATCH_HEADER_BYTES 24U
#define AIC_D80_PATCH_PAIR_BYTES 8U

static const uint8_t AicD80PatchTag[AIC_D80_PATCH_TABLE_NAME_BYTES] = {
    'A','I','C','B','T','_','P','T','_','T','A','G',0,0,0,0
};

static void AicD80ZeroBytes(void *Buffer, size_t Bytes)
{
    uint8_t *bytes = (uint8_t *)Buffer;
    size_t index;
    for (index = 0; index < Bytes; ++index) bytes[index] = 0;
}

static int AicD80BytesEqual(const uint8_t *Left, const uint8_t *Right, size_t Bytes)
{
    size_t index;
    for (index = 0; index < Bytes; ++index) {
        if (Left[index] != Right[index]) return 0;
    }
    return 1;
}

static uint32_t AicD80ReadLe32(const uint8_t *Buffer)
{
    return (uint32_t)Buffer[0] |
           ((uint32_t)Buffer[1] << 8) |
           ((uint32_t)Buffer[2] << 16) |
           ((uint32_t)Buffer[3] << 24);
}

static AIC_D80_RESULT AicD80ScanPatchTable(const uint8_t *Buffer, size_t BufferBytes,
                                            uint32_t *RecordCount)
{
    size_t offset;
    uint32_t count = 0;

    if (Buffer == 0 || RecordCount == 0 || BufferBytes < AIC_D80_PATCH_TABLE_NAME_BYTES)
        return AicD80BadArgument;
    if (!AicD80BytesEqual(Buffer, AicD80PatchTag, sizeof(AicD80PatchTag)))
        return AicD80Malformed;

    offset = AIC_D80_PATCH_TABLE_NAME_BYTES;
    while (offset < BufferBytes) {
        uint32_t type, pairs;
        size_t remaining, payloadBytes;
        uint8_t nameOr = 0;
        size_t i;

        remaining = BufferBytes - offset;
        if (remaining < AIC_D80_PATCH_HEADER_BYTES || count >= AIC_D80_PATCH_TABLE_MAX_RECORDS)
            return AicD80Malformed;
        for (i = 0; i < AIC_D80_PATCH_TABLE_NAME_BYTES; ++i) nameOr |= Buffer[offset + i];
        if (nameOr == 0) return AicD80Malformed;
        type = AicD80ReadLe32(Buffer + offset + AIC_D80_PATCH_TABLE_NAME_BYTES);
        pairs = AicD80ReadLe32(Buffer + offset + AIC_D80_PATCH_TABLE_NAME_BYTES + 4U);
        if (type > AicD80PatchVersion || pairs == 0 || pairs > (SIZE_MAX / AIC_D80_PATCH_PAIR_BYTES))
            return AicD80Malformed;
        payloadBytes = (size_t)pairs * AIC_D80_PATCH_PAIR_BYTES;
        if (payloadBytes > remaining - AIC_D80_PATCH_HEADER_BYTES)
            return AicD80Truncated;
        offset += AIC_D80_PATCH_HEADER_BYTES + payloadBytes;
        ++count;
    }
    if (offset != BufferBytes || count == 0) return AicD80Malformed;
    *RecordCount = count;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80PatchTableOpen(const uint8_t *Buffer, size_t BufferBytes,
                                    AIC_D80_PATCH_TABLE *Table)
{
    uint32_t count = 0;
    AIC_D80_RESULT result;

    if (Table == 0) return AicD80BadArgument;
    Table->Buffer = 0;
    Table->BufferBytes = 0;
    Table->RecordCount = 0;
    result = AicD80ScanPatchTable(Buffer, BufferBytes, &count);
    if (result != AicD80Ok) return result;
    Table->Buffer = Buffer;
    Table->BufferBytes = BufferBytes;
    Table->RecordCount = count;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80PatchTableGetRecord(const AIC_D80_PATCH_TABLE *Table,
                                         uint32_t Index,
                                         AIC_D80_PATCH_RECORD *Record)
{
    size_t offset = AIC_D80_PATCH_TABLE_NAME_BYTES;
    uint32_t current, verifiedCount = 0;
    AIC_D80_RESULT scanResult;

    if (Record == 0 || Table == 0 || Table->Buffer == 0 || Index >= Table->RecordCount)
        return AicD80BadArgument;
    scanResult = AicD80ScanPatchTable(Table->Buffer, Table->BufferBytes, &verifiedCount);
    if (scanResult != AicD80Ok || verifiedCount != Table->RecordCount) return AicD80Malformed;
    for (current = 0; current <= Index; ++current) {
        uint32_t type = AicD80ReadLe32(Table->Buffer + offset + AIC_D80_PATCH_TABLE_NAME_BYTES);
        uint32_t pairs = AicD80ReadLe32(Table->Buffer + offset + AIC_D80_PATCH_TABLE_NAME_BYTES + 4U);
        size_t payloadBytes = (size_t)pairs * AIC_D80_PATCH_PAIR_BYTES;
        if (current == Index) {
            Record->Name = Table->Buffer + offset;
            Record->Type = (AIC_D80_PATCH_TYPE)type;
            Record->PairCount = pairs;
            Record->Pairs = Table->Buffer + offset + AIC_D80_PATCH_HEADER_BYTES;
            return AicD80Ok;
        }
        offset += AIC_D80_PATCH_HEADER_BYTES + payloadBytes;
    }
    return AicD80Malformed;
}

AIC_D80_RESULT AicD80PatchTableGetInfo(const AIC_D80_PATCH_TABLE *Table,
                                       AIC_D80_PATCH_INFO *Info)
{
    AIC_D80_PATCH_RECORD record;
    AIC_D80_RESULT result;
    uint32_t index, found = 0;
    uint32_t pairCount;
    const uint8_t *pairs;
    AIC_D80_PATCH_INFO parsed;

    if (Info == 0 || Table == 0 || Table->Buffer == 0) return AicD80BadArgument;
    AicD80ZeroBytes(Info, sizeof(*Info));
    AicD80ZeroBytes(&parsed, sizeof(parsed));
    for (index = 0; index < Table->RecordCount; ++index) {
        result = AicD80PatchTableGetRecord(Table, index, &record);
        if (result != AicD80Ok) return result;
        if (record.Type != AicD80PatchInfo) continue;
        if (++found != 1U) return AicD80Malformed;
        if (record.PairCount < 4U) return AicD80Malformed;
        pairs = record.Pairs;
        parsed.AdidInfoAddress = AicD80ReadLe32(pairs + 0U);
        parsed.AdidAddress = AicD80ReadLe32(pairs + 4U);
        parsed.PatchInfoAddress = AicD80ReadLe32(pairs + 8U);
        parsed.PatchAddress = AicD80ReadLe32(pairs + 12U);
        parsed.ResetAddress = AicD80ReadLe32(pairs + 16U);
        parsed.ResetValue = AicD80ReadLe32(pairs + 20U);
        parsed.AdidFlagAddress = AicD80ReadLe32(pairs + 24U);
        parsed.AdidFlag = AicD80ReadLe32(pairs + 28U);
        if (record.PairCount == 4U) continue;
        if (record.PairCount < 5U) return AicD80Malformed;
        parsed.ExtendedPatchCountAddress = AicD80ReadLe32(pairs + 32U);
        parsed.ExtendedPatchCount = AicD80ReadLe32(pairs + 36U);
        pairCount = record.PairCount;
        if (parsed.ExtendedPatchCount > UINT32_MAX - 5U ||
            pairCount != 5U + parsed.ExtendedPatchCount) return AicD80Malformed;
        if (parsed.ExtendedPatchCount != 0)
            parsed.ExtendedPatchPairs = pairs + 5U * AIC_D80_PATCH_PAIR_BYTES;
    }
    if (found != 1U) return AicD80Malformed;
    *Info = parsed;
    return AicD80Ok;
}


AIC_D80_RESULT AicD80PatchWriteIteratorInit(AIC_D80_PATCH_WRITE_ITERATOR *Iterator,
                                            const AIC_D80_PATCH_TABLE *Table,
                                            const AIC_D80_PATCH_SETTINGS *Settings)
{
    AIC_D80_PATCH_INFO info;

    if (Iterator == 0 || Table == 0 || Settings == 0) return AicD80BadArgument;
    AicD80ZeroBytes(Iterator, sizeof(*Iterator));
    if (AicD80PatchTableGetInfo(Table, &info) != AicD80Ok) return AicD80Malformed;
    Iterator->Table = *Table;
    Iterator->Settings = *Settings;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80PatchWriteIteratorNext(AIC_D80_PATCH_WRITE_ITERATOR *Iterator,
                                            AIC_D80_PATCH_WRITE *Write)
{
    AIC_D80_PATCH_RECORD record;
    AIC_D80_RESULT result;
    uint32_t address, value;
    const uint8_t *pair;

    if (Iterator == 0 || Write == 0 || Iterator->Table.Buffer == 0)
        return AicD80BadArgument;
    if (Iterator->Pending != 0) return AicD80BadArgument;
    AicD80ZeroBytes(Write, sizeof(*Write));

    for (;;) {
        if (Iterator->CurrentLoaded != 0 && Iterator->PairIndex >= Iterator->CurrentPairCount) {
            Iterator->RecordIndex++;
            Iterator->PairIndex = 0;
            Iterator->CurrentLoaded = 0;
        }
        if (Iterator->CurrentLoaded == 0) {
            while (Iterator->RecordIndex < Iterator->Table.RecordCount) {
                result = AicD80PatchTableGetRecord(&Iterator->Table, Iterator->RecordIndex, &record);
                if (result != AicD80Ok) return result;
                if (record.Type == AicD80PatchInfo || record.Type == AicD80PatchVersion) {
                    Iterator->RecordIndex++;
                    continue;
                }
                if (record.Type == AicD80PatchBtMode && record.PairCount < 9U)
                    return AicD80Malformed;
                Iterator->CurrentPairCount = record.PairCount;
                Iterator->CurrentType = record.Type;
                Iterator->PairIndex = 0;
                Iterator->CurrentLoaded = 1;
                break;
            }
            if (Iterator->CurrentLoaded == 0) return AicD80EndOfMessages;
        }

        result = AicD80PatchTableGetRecord(&Iterator->Table, Iterator->RecordIndex, &record);
        if (result != AicD80Ok) return result;
        if (Iterator->PairIndex >= record.PairCount) return AicD80Malformed;
        pair = record.Pairs + (size_t)Iterator->PairIndex * AIC_D80_PATCH_PAIR_BYTES;
        address = AicD80ReadLe32(pair);
        value = AicD80ReadLe32(pair + 4);
        if (record.Type == AicD80PatchBtMode) {
            switch (Iterator->PairIndex) {
            case 0: value = Iterator->Settings.HwInfo < 0 ? 1U : 0U; break;
            case 1: value = (uint32_t)Iterator->Settings.HwInfo; break;
            case 2: value = 0; break;
            case 3: value = Iterator->Settings.BtMode; break;
            case 4: value = Iterator->Settings.BtPort; break;
            case 5: value = Iterator->Settings.UartBaud; break;
            case 6: value = Iterator->Settings.UartFlowControl; break;
            case 7: value = Iterator->Settings.LowPowerMode; break;
            case 8: value = Iterator->Settings.TxPowerLevel; break;
            default: break;
            }
        }

        Write->Request.Command = AicD80WriteWord;
        Write->Request.Address = address;
        Write->Request.Word = value;
        Write->Request.Mask = 0;
        Write->Request.Data = 0;
        Write->Request.DataBytes = 0;
        if (record.Type == AicD80PatchPowerOn &&
            Iterator->PairIndex + 1U == record.PairCount) {
            Write->DelayAfterMicroseconds = 500U;
        }
        Iterator->PendingAddress = address;
        Iterator->PendingValue = value;
        Iterator->Pending = 1;
        return AicD80Ok;
    }
}

AIC_D80_RESULT AicD80PatchWriteIteratorCommit(AIC_D80_PATCH_WRITE_ITERATOR *Iterator,
                                              AIC_D80_RESULT ParseResult,
                                              const AIC_D80_BOOT_REPLY *Reply)
{
    if (Iterator == 0 || Reply == 0 || Iterator->Table.Buffer == 0 || Iterator->Pending == 0)
        return AicD80BadArgument;
    if (ParseResult != AicD80Ok) return ParseResult;
    if (Reply->Command != AicD80WriteWord || Reply->FrameBytes == 0 ||
        Reply->Address != Iterator->PendingAddress || Reply->Word != Iterator->PendingValue)
        return AicD80Malformed;

    Iterator->Pending = 0;
    Iterator->PairIndex++;
    return AicD80Ok;
}

enum {
    BtInactive, BtAdid, BtPatch, BtWrites, BtSettling, BtComplete
};

AIC_D80_RESULT AicD80BtBootInit(AIC_D80_BT_BOOT *Boot, const AIC_D80_SILICON_INFO *Silicon,
                                const uint8_t *Adid, size_t AdidBytes,
                                const uint8_t *Patch, size_t PatchBytes,
                                const uint8_t *Table, size_t TableBytes,
                                const AIC_D80_PATCH_SETTINGS *Settings)
{
    AIC_D80_PATCH_TABLE table;
    AIC_D80_PATCH_INFO info;
    AIC_D80_RESULT result;

    if (Boot == 0) return AicD80BadArgument;
    AicD80ZeroBytes(Boot, sizeof(*Boot));
    if (Silicon == 0 || Adid == 0 || Patch == 0 || Table == 0 || Settings == 0 ||
        AicD80SelectFirmware(Silicon->Revision, Silicon->IsChipIdH) != AicD80FirmwareU02 ||
        AdidBytes != 1708U || PatchBytes != 28468U || TableBytes != 23272U)
        return AicD80BadArgument;
    result = AicD80PatchTableOpen(Table, TableBytes, &table);
    if (result != AicD80Ok) return result;
    result = AicD80PatchTableGetInfo(&table, &info);
    if (result != AicD80Ok) return result;
    /* Use the staged INFO addresses, not BSP fallback addresses or extensions. */
    if (info.AdidAddress != 0x00201940U || info.PatchAddress != 0x001E0000U ||
        info.ExtendedPatchCount != 0) return AicD80Malformed;
    result = AicD80FirmwareUploadInit(&Boot->Adid, Adid, AdidBytes, info.AdidAddress);
    if (result != AicD80Ok) return result;
    result = AicD80FirmwareUploadInit(&Boot->Patch, Patch, PatchBytes, info.PatchAddress);
    if (result != AicD80Ok) return result;
    result = AicD80PatchWriteIteratorInit(&Boot->Writes, &table, Settings);
    if (result == AicD80Ok) Boot->Stage = BtAdid;
    return result;
}

AIC_D80_RESULT AicD80BtBootNext(AIC_D80_BT_BOOT *Boot, uint64_t NowUs,
                                AIC_D80_BOOT_REQUEST *Request, uint32_t *WaitUs)
{
    AIC_D80_RESULT result;
    AIC_D80_PATCH_WRITE write;

    if (Request == 0 || WaitUs == 0) return AicD80BadArgument;
    AicD80ZeroBytes(Request, sizeof(*Request));
    *WaitUs = 0;
    if (Boot == 0 || Boot->Pending) return AicD80BadArgument;
    if (Boot->Stage == BtSettling) {
        if (NowUs < Boot->ConfirmedAtUs) {
            Boot->Stage = BtInactive;
            return AicD80BadArgument;
        }
        if (NowUs - Boot->ConfirmedAtUs < Boot->DelayUs) {
            *WaitUs = Boot->DelayUs - (uint32_t)(NowUs - Boot->ConfirmedAtUs);
            return AicD80Ok;
        }
        Boot->DelayUs = 0;
        Boot->Stage = BtWrites;
    }
    if (Boot->Stage == BtAdid) {
        result = AicD80FirmwareUploadNext(&Boot->Adid, Request);
        if (result != AicD80EndOfMessages) goto issued;
        Boot->Stage = BtPatch;
    }
    if (Boot->Stage == BtPatch) {
        result = AicD80FirmwareUploadNext(&Boot->Patch, Request);
        if (result != AicD80EndOfMessages) goto issued;
        Boot->Stage = BtWrites;
    }
    if (Boot->Stage == BtWrites) {
        result = AicD80PatchWriteIteratorNext(&Boot->Writes, &write);
        if (result == AicD80EndOfMessages) {
            Boot->Stage = BtComplete;
            return result;
        }
        if (result == AicD80Ok) {
            *Request = write.Request;
            Boot->DelayUs = write.DelayAfterMicroseconds;
        }
        goto issued;
    }
    return Boot->Stage == BtComplete ? AicD80EndOfMessages : AicD80BadArgument;

issued:
    if (result == AicD80Ok) Boot->Pending = 1;
    else Boot->Stage = BtInactive;
    return result;
}

AIC_D80_RESULT AicD80BtBootCommit(AIC_D80_BT_BOOT *Boot, uint64_t NowUs,
                                  AIC_D80_RESULT ParseResult, const AIC_D80_BOOT_REPLY *Reply)
{
    AIC_D80_RESULT result = ParseResult;

    if (Boot == 0 || !Boot->Pending) return AicD80BadArgument;
    Boot->Pending = 0;
    if (result == AicD80Ok) {
        switch (Boot->Stage) {
        case BtAdid: result = AicD80FirmwareUploadCommit(&Boot->Adid, result, Reply); break;
        case BtPatch: result = AicD80FirmwareUploadCommit(&Boot->Patch, result, Reply); break;
        case BtWrites: result = AicD80PatchWriteIteratorCommit(&Boot->Writes, result, Reply); break;
        default: result = AicD80BadArgument; break;
        }
    }
    if (result != AicD80Ok) Boot->Stage = BtInactive;
    else if (Boot->DelayUs != 0) {
        Boot->ConfirmedAtUs = NowUs;
        Boot->Stage = BtSettling;
    }
    return result;
}

/* Orange Pi BSP SDIO aicwifi_patch_config(), pinned to the staged image.
 * v0x06090101 takes the new map (>0x06090100); no legacy-map fallback. */
#define AIC_D80_FMAC_BASE 0x00120000U
#define AIC_D80_FMAC_IMAGE_BYTES 332536U
#define AIC_D80_FMAC_CONFIG_BASE 0x00170F40U
#define AIC_D80_FMAC_PATCH_STRUCT 0x00174000U
#define AIC_D80_FMAC_PATCH_PAIRS 0x0017B57CU

static const struct {
    AIC_D80_REQUEST Command;
    uint32_t Address;
    uint32_t Word; /* Expected readback or write value. */
} AicD80FmacPatchSteps[] = {
    { AicD80ReadWord,  AIC_D80_FMAC_BASE + 0x198U, AIC_D80_FMAC_CONFIG_BASE },
    { AicD80ReadWord,  AIC_D80_FMAC_BASE + 0x1A0U, AIC_D80_FMAC_PATCH_STRUCT },
    { AicD80ReadWord,  AIC_D80_FMAC_BASE + 0x01CU, 0x06090101U },
    { AicD80ReadWord,  AIC_D80_FMAC_BASE + 0x1A4U, AIC_D80_FMAC_PATCH_PAIRS },
    { AicD80WriteWord, AIC_D80_FMAC_PATCH_STRUCT + 0x00U, 0x48435450U },
    { AicD80WriteWord, AIC_D80_FMAC_PATCH_STRUCT + 0x08U, 0x50544348U },
    { AicD80WriteWord, AIC_D80_FMAC_PATCH_STRUCT + 0x04U, AIC_D80_FMAC_PATCH_PAIRS },
    { AicD80WriteWord, AIC_D80_FMAC_PATCH_STRUCT + 0x0CU, 1 },
    { AicD80WriteWord, AIC_D80_FMAC_PATCH_PAIRS, AIC_D80_FMAC_CONFIG_BASE + 0x170U },
    { AicD80WriteWord, AIC_D80_FMAC_PATCH_PAIRS + 4U, 0x0100000AU },
    { AicD80WriteWord, AIC_D80_FMAC_PATCH_STRUCT + 0x30U, 0 },
    { AicD80WriteWord, AIC_D80_FMAC_PATCH_STRUCT + 0x34U, 0 },
    { AicD80WriteWord, AIC_D80_FMAC_PATCH_STRUCT + 0x38U, 0 },
    { AicD80WriteWord, AIC_D80_FMAC_PATCH_STRUCT + 0x3CU, 0 }
};

#define AIC_D80_FMAC_STEP_COUNT (sizeof(AicD80FmacPatchSteps) / sizeof(AicD80FmacPatchSteps[0]))

AIC_D80_RESULT AicD80FmacPatchInit(AIC_D80_FMAC_PATCH *Patch,
                                    const AIC_D80_SILICON_INFO *Silicon)
{
    if (Patch == 0) return AicD80BadArgument;
    AicD80ZeroBytes(Patch, sizeof(*Patch));
    if (Silicon == 0 ||
        AicD80SelectFirmware(Silicon->Revision, Silicon->IsChipIdH) != AicD80FirmwareU02)
        return AicD80BadArgument;
    Patch->Active = 1;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80FmacPatchNext(AIC_D80_FMAC_PATCH *Patch,
                                    AIC_D80_BOOT_REQUEST *Request)
{
    uint8_t step;
    if (Request == 0) return AicD80BadArgument;
    AicD80ZeroBytes(Request, sizeof(*Request));
    if (Patch == 0 || !Patch->Active || Patch->Pending) return AicD80BadArgument;
    step = Patch->Step;
    if (step >= AIC_D80_FMAC_STEP_COUNT) return AicD80EndOfMessages;
    Request->Command = AicD80FmacPatchSteps[step].Command;
    Request->Address = AicD80FmacPatchSteps[step].Address;
    if (Request->Command == AicD80WriteWord) Request->Word = AicD80FmacPatchSteps[step].Word;
    Patch->Pending = 1;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80FmacPatchCommit(AIC_D80_FMAC_PATCH *Patch,
                                      AIC_D80_RESULT ParseResult,
                                      const AIC_D80_BOOT_REPLY *Reply)
{
    uint8_t step;
    if (Patch == 0 || !Patch->Active || !Patch->Pending || Patch->Step >= AIC_D80_FMAC_STEP_COUNT)
        return AicD80BadArgument;
    step = Patch->Step;
    Patch->Pending = 0;
    if (ParseResult != AicD80Ok) {
        Patch->Active = 0;
        return ParseResult;
    }
    if (Reply == 0 || Reply->FrameBytes == 0 || Reply->Command != AicD80FmacPatchSteps[step].Command ||
        Reply->Address != AicD80FmacPatchSteps[step].Address || Reply->Word != AicD80FmacPatchSteps[step].Word) {
        Patch->Active = 0;
        return AicD80Malformed;
    }
    Patch->Step++;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80FmacBootInit(AIC_D80_FMAC_BOOT *Boot,
                                   const AIC_D80_SILICON_INFO *Silicon,
                                   const uint8_t *Image, size_t ImageBytes)
{
    size_t index;
    AIC_D80_RESULT result;

    if (Boot == 0) return AicD80BadArgument;
    AicD80ZeroBytes(Boot, sizeof(*Boot));
    if (Image == 0 || ImageBytes != AIC_D80_FMAC_IMAGE_BYTES) return AicD80BadArgument;
    for (index = 0; index < AIC_D80_FMAC_STEP_COUNT; ++index) {
        if (AicD80FmacPatchSteps[index].Command != AicD80ReadWord) break;
        if (AicD80ReadLe32(Image + (AicD80FmacPatchSteps[index].Address - AIC_D80_FMAC_BASE)) !=
            AicD80FmacPatchSteps[index].Word) return AicD80Malformed;
    }
    result = AicD80FmacPatchInit(&Boot->Patch, Silicon);
    if (result != AicD80Ok) return result;
    result = AicD80FirmwareUploadInit(&Boot->Upload, Image, ImageBytes, AIC_D80_FMAC_BASE);
    if (result == AicD80Ok) Boot->Phase = AicD80FmacUploading;
    return result;
}

AIC_D80_RESULT AicD80FmacBootNext(AIC_D80_FMAC_BOOT *Boot,
                                   AIC_D80_BOOT_REQUEST *Request)
{
    AIC_D80_RESULT result;

    if (Request == 0) return AicD80BadArgument;
    AicD80ZeroBytes(Request, sizeof(*Request));
    if (Boot == 0 || Boot->Pending) return AicD80BadArgument;
    if (Boot->Phase == AicD80FmacUploading) {
        result = AicD80FirmwareUploadNext(&Boot->Upload, Request);
        if (result != AicD80EndOfMessages) goto finish;
        Boot->Phase = AicD80FmacPatching;
    }
    if (Boot->Phase == AicD80FmacPatching) {
        result = AicD80FmacPatchNext(&Boot->Patch, Request);
        if (result != AicD80EndOfMessages) goto finish;
        /* BSP aicwifi_sys_config() has no transactions for SDIO without
         * CONFIG_OOB: both syscfg_tbl_masked and rf_tbl_masked are empty. */
        Boot->Phase = AicD80FmacStarting;
        Request->Command = AicD80StartApp;
        Request->Address = AIC_D80_FMAC_BASE;
        result = AicD80Ok;
        goto finish;
    }
    if (Boot->Phase == AicD80FmacAwaitingRuntime || Boot->Phase == AicD80FmacRuntimeTaken)
        return AicD80EndOfMessages;
    return AicD80BadArgument;

finish:
    if (result == AicD80Ok) Boot->Pending = 1;
    else Boot->Phase = AicD80FmacFailed;
    return result;
}

AIC_D80_RESULT AicD80FmacBootCommit(AIC_D80_FMAC_BOOT *Boot,
                                     AIC_D80_RESULT ParseResult,
                                     const AIC_D80_BOOT_REPLY *Reply)
{
    AIC_D80_RESULT result = ParseResult;

    if (Boot == 0 || !Boot->Pending) return AicD80BadArgument;
    Boot->Pending = 0;
    if (result == AicD80Ok) {
        if (Reply == 0 || Reply->FrameBytes == 0) {
            result = AicD80Malformed;
        } else if (Boot->Phase == AicD80FmacUploading) {
            result = AicD80FirmwareUploadCommit(&Boot->Upload, AicD80Ok, Reply);
        } else if (Boot->Phase == AicD80FmacPatching) {
            result = AicD80FmacPatchCommit(&Boot->Patch, AicD80Ok, Reply);
        } else if (Boot->Phase == AicD80FmacStarting && Reply->Command == AicD80StartApp) {
            /* This word includes board information, not a runtime-ready bit. */
            Boot->RomBootStatus = Reply->Word;
            Boot->Phase = AicD80FmacAwaitingRuntime;
        } else {
            result = AicD80Malformed;
        }
    }
    if (result != AicD80Ok) Boot->Phase = AicD80FmacFailed;
    return result;
}

AIC_D80_RESULT AicD80U02BootInit(AIC_D80_U02_BOOT *Boot, const AIC_D80_SILICON_INFO *Silicon,
                                 const AIC_D80_U02_ASSETS *Assets, const AIC_D80_PATCH_SETTINGS *Settings)
{
    AIC_D80_RESULT result;
    if (Boot == 0) return AicD80BadArgument;
    AicD80ZeroBytes(Boot, sizeof(*Boot));
    if (Assets == 0) return AicD80BadArgument;
    result = AicD80FmacBootInit(&Boot->Fmac, Silicon, Assets->Fmac.Data, Assets->Fmac.Bytes);
    if (result != AicD80Ok) return result;
    result = AicD80BtBootInit(&Boot->Bt, Silicon, Assets->Adid.Data, Assets->Adid.Bytes,
                             Assets->BtPatch.Data, Assets->BtPatch.Bytes,
                             Assets->PatchTable.Data, Assets->PatchTable.Bytes, Settings);
    if (result == AicD80Ok) Boot->Phase = AicD80U02Coexistence;
    return result;
}

AIC_D80_RESULT AicD80U02BootNext(AIC_D80_U02_BOOT *Boot, uint64_t NowUs,
                                 AIC_D80_BOOT_REQUEST *Request, uint32_t *WaitUs)
{
    AIC_D80_RESULT result;
    if (Request == 0 || WaitUs == 0) return AicD80BadArgument;
    AicD80ZeroBytes(Request, sizeof(*Request));
    *WaitUs = 0;
    if (Boot == 0 || Boot->Bt.Pending || Boot->Fmac.Pending) return AicD80BadArgument;
    if (Boot->Phase == AicD80U02Coexistence) {
        result = AicD80BtBootNext(&Boot->Bt, NowUs, Request, WaitUs);
        if (result != AicD80EndOfMessages) {
            if (result != AicD80Ok) Boot->Phase = AicD80U02Failed;
            return result;
        }
        Boot->Phase = AicD80U02Fmac;
    }
    if (Boot->Phase == AicD80U02RomConfirmed) return AicD80EndOfMessages;
    if (Boot->Phase != AicD80U02Fmac) return AicD80BadArgument;
    result = AicD80FmacBootNext(&Boot->Fmac, Request);
    if (result != AicD80Ok) Boot->Phase = AicD80U02Failed;
    return result;
}

AIC_D80_RESULT AicD80U02BootCommit(AIC_D80_U02_BOOT *Boot, uint64_t NowUs,
                                   AIC_D80_RESULT ParseResult, const AIC_D80_BOOT_REPLY *Reply)
{
    AIC_D80_RESULT result;
    if (Boot == 0) return AicD80BadArgument;
    if (Boot->Phase == AicD80U02Coexistence && Boot->Bt.Pending) {
        result = AicD80BtBootCommit(&Boot->Bt, NowUs, ParseResult, Reply);
    } else if (Boot->Phase == AicD80U02Fmac && Boot->Fmac.Pending) {
        result = AicD80FmacBootCommit(&Boot->Fmac, ParseResult, Reply);
        if (result == AicD80Ok && Boot->Fmac.Phase == AicD80FmacAwaitingRuntime)
            Boot->Phase = AicD80U02RomConfirmed;
    } else {
        return AicD80BadArgument;
    }
    if (result != AicD80Ok) Boot->Phase = AicD80U02Failed;
    return result;
}

AIC_D80_RESULT AicD80RuntimeBegin(AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                  AIC_D80_FMAC_BOOT *Boot)
{
    if (Handshake == 0 || Boot == 0 || Boot->Phase != AicD80FmacAwaitingRuntime || Boot->Pending)
        return AicD80BadArgument;
    AicD80ZeroBytes(Handshake, sizeof(*Handshake));
    Boot->Phase = AicD80FmacRuntimeTaken;
    Handshake->Phase = AicD80RuntimeNeedStackStart;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80RuntimeSetTxPower(AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                      const AIC_D80_RUNTIME_POWER_PROFILE *Profile)
{
    if (Handshake == NULL || Profile == NULL || Handshake->Phase != AicD80RuntimeNeedStackStart ||
        Handshake->Pending || Handshake->Power.FirmwareVersionLength != 0 ||
        Profile->FirmwareVersionLength == 0 || Profile->FirmwareVersionLength > AIC_D80_RUNTIME_FW_VERSION_MAX ||
        Profile->FirmwareVersion[0] == '\0') return AicD80BadArgument;
    Handshake->Power = *Profile;
    return AicD80Ok;
}

static int AicD80RuntimePowerMatches(const AIC_D80_RUNTIME_HANDSHAKE *Handshake)
{
    size_t i, length = Handshake->Power.FirmwareVersionLength;
    if (length != Handshake->Firmware.FirmwareVersionLength ||
        Handshake->Power.VendorInfo != Handshake->Stack.VendorInfo) return 0;
    for (i = 0; i < length; ++i) {
        if (Handshake->Power.FirmwareVersion[i] != Handshake->Firmware.FirmwareVersion[i]) return 0;
    }
    return 1;
}

static int AicD80RuntimePendingCommand(AIC_D80_RUNTIME_PHASE Phase, AIC_D80_RUNTIME_COMMAND *Command)
{
    switch (Phase) {
    case AicD80RuntimeNeedStackStart: *Command = AicD80RuntimeStackStart; return 1;
    case AicD80RuntimeNeedFirmwareVersion: *Command = AicD80RuntimeFirmwareVersion; return 1;
    case AicD80RuntimeNeedTxPower: *Command = AicD80RuntimeTxPowerV3; return 1;
    case AicD80RuntimeNeedRfCalib: *Command = AicD80RuntimeRfCalib; return 1;
    case AicD80RuntimeNeedMac: *Command = AicD80RuntimeGetMac; return 1;
    case AicD80RuntimeNeedReset: *Command = AicD80RuntimeReset; return 1;
    case AicD80RuntimeNeedVersion: *Command = AicD80RuntimeVersion; return 1;
    default: return 0;
    }
}

AIC_D80_RESULT AicD80RuntimeNext(AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                 uint8_t *Buffer, size_t Capacity, size_t *FrameBytes)
{
    AIC_D80_RUNTIME_COMMAND command;
    if (FrameBytes == 0) return AicD80BadArgument;
    *FrameBytes = 0;
    if (Handshake == 0 || Handshake->Pending) return AicD80BadArgument;
    if (Handshake->Phase == AicD80RuntimeControlConfirmed) return AicD80EndOfMessages;
    if (!AicD80RuntimePendingCommand(Handshake->Phase, &command)) return AicD80BadArgument;
    *FrameBytes = command == AicD80RuntimeTxPowerV3
        ? AicD80BuildTxPowerV3(&Handshake->Power.Table, Buffer, Capacity)
        : AicD80BuildRuntimeRequest(command, Buffer, Capacity);
    if (*FrameBytes == 0) return AicD80BadArgument;
    Handshake->Pending = 1;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80RuntimeAccept(AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                   const uint8_t *Buffer, size_t Length, size_t *FrameBytes)
{
    AIC_D80_RUNTIME_COMMAND command;
    AIC_D80_RUNTIME_REPLY *reply;
    AIC_D80_RUNTIME_PHASE next;
    AIC_D80_RESULT result;
    if (FrameBytes == 0) return AicD80BadArgument;
    *FrameBytes = 0;
    if (Handshake == 0 || !Handshake->Pending || !AicD80RuntimePendingCommand(Handshake->Phase, &command))
        return AicD80BadArgument;
    switch (command) {
    case AicD80RuntimeStackStart:
        reply = &Handshake->Stack;
        next = AicD80RuntimeNeedFirmwareVersion;
        break;
    case AicD80RuntimeFirmwareVersion:
        reply = &Handshake->Firmware;
        next = Handshake->Power.FirmwareVersionLength != 0 ? AicD80RuntimeNeedTxPower : AicD80RuntimeNeedRfCalib;
        break;
    case AicD80RuntimeTxPowerV3:
        reply = &Handshake->Rf; /* RF diagnostics are not populated yet. */
        next = AicD80RuntimeNeedRfCalib;
        break;
    case AicD80RuntimeRfCalib:
        reply = &Handshake->Rf;
        next = AicD80RuntimeNeedMac;
        break;
    case AicD80RuntimeGetMac:
        reply = &Handshake->Identity;
        next = AicD80RuntimeNeedReset;
        break;
    case AicD80RuntimeReset:
        /* RESET has no payload; the Version slot is not yet populated. */
        reply = &Handshake->Version;
        next = AicD80RuntimeNeedVersion;
        break;
    default:
        reply = &Handshake->Version;
        next = AicD80RuntimeControlConfirmed;
        break;
    }
    result = AicD80ParseRuntimeReply(command, Buffer, Length, reply);
    *FrameBytes = reply->FrameBytes;
    if (result == AicD80OtherMessage || result == AicD80EndOfMessages) return result;
    if (result != AicD80Ok) {
        AicD80RuntimeAbort(Handshake);
        return result;
    }
    if (next == AicD80RuntimeNeedTxPower && !AicD80RuntimePowerMatches(Handshake)) {
        AicD80RuntimeAbort(Handshake);
        return AicD80DeviceRejected;
    }
    Handshake->Pending = 0;
    Handshake->Phase = next;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80RuntimeAcceptAggregate(AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                            const uint8_t *Buffer, size_t Length)
{
    AIC_D80_RUNTIME_COMMAND command;
    AIC_D80_RESULT result;
    size_t offset, bytes;

    if (Handshake == 0 || !Handshake->Pending || Buffer == 0 || Length == 0 ||
        !AicD80RuntimePendingCommand(Handshake->Phase, &command)) return AicD80BadArgument;
    result = AicD80FindRuntimeReply(command, Buffer, Length, &offset, &bytes);
    if (result == AicD80Ok) return AicD80RuntimeAccept(Handshake, Buffer + offset, bytes, &bytes);
    if (result != AicD80OtherMessage) AicD80RuntimeAbort(Handshake);
    return result;
}

void AicD80RuntimeAbort(AIC_D80_RUNTIME_HANDSHAKE *Handshake)
{
    if (Handshake == 0) return;
    AicD80ZeroBytes(Handshake, sizeof(*Handshake));
    Handshake->Phase = AicD80RuntimeFailed;
}

AIC_D80_RESULT AicD80LmacBegin(AIC_D80_LMAC_SETUP *Setup, AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                               const AIC_D80_PASSIVE_PROFILE *Profile)
{
    size_t i;

    if (Setup == NULL || Setup->Phase != AicD80LmacInvalid || Handshake == NULL || Profile == NULL ||
        Handshake->Phase != AicD80RuntimeControlConfirmed || Handshake->Pending || Handshake->LmacTaken)
        return AicD80BadArgument;
    if ((Profile->PhyVersion1 == 0 && Profile->PhyVersion2 == 0) ||
        Profile->PhyVersion1 != Handshake->Version.PhyVersion1 || Profile->PhyVersion2 != Handshake->Version.PhyVersion2 ||
        Handshake->Version.MaxInterfaces == 0) return AicD80DeviceRejected;
    if (!AicD80ValidateScanChannels(Profile->Channels, Profile->ChannelCount) ||
        Profile->Start.LowPowerClockPpm == 0 || !AicD80IsUnicastMac(Handshake->Identity.MacAddress))
        return AicD80BadArgument;
    for (i = 0; i < Profile->ChannelCount; ++i) {
        if (Profile->Channels[i].Band == 1 && !Handshake->Stack.Supports5G) return AicD80DeviceRejected;
    }

    Setup->Profile = *Profile;
    for (i = 0; i < sizeof(Setup->Mac); ++i) Setup->Mac[i] = Handshake->Identity.MacAddress[i];
    Setup->MaxInterfaces = Handshake->Version.MaxInterfaces;
    Setup->Vif = 0xFFU;
    Setup->Pending = 0;
    Setup->Phase = AicD80LmacNeedMe;
    Handshake->LmacTaken = 1;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80LmacNext(AIC_D80_LMAC_SETUP *Setup, uint8_t *Buffer, size_t Capacity,
                              size_t *FrameBytes)
{
    if (FrameBytes == NULL) return AicD80BadArgument;
    *FrameBytes = 0;
    if (Setup == NULL || Setup->Pending) return AicD80BadArgument;
    switch (Setup->Phase) {
    case AicD80LmacNeedMe:
        *FrameBytes = AicD80BuildPassiveMeConfig(Setup->Profile.TxLifetimeTu, Buffer, Capacity);
        break;
    case AicD80LmacNeedChannels:
        *FrameBytes = AicD80BuildPassiveChannelConfig(Setup->Profile.Channels, Setup->Profile.ChannelCount, Buffer, Capacity);
        break;
    case AicD80LmacNeedStart:
        *FrameBytes = AicD80BuildMmStart(&Setup->Profile.Start, Buffer, Capacity);
        break;
    case AicD80LmacNeedSta:
        *FrameBytes = AicD80BuildAddSta(Setup->Mac, Buffer, Capacity);
        break;
    case AicD80LmacStaConfirmed:
        return AicD80EndOfMessages;
    default:
        return AicD80BadArgument;
    }
    if (*FrameBytes == 0) return AicD80BadArgument;
    Setup->Pending = 1;
    return AicD80Ok;
}

AIC_D80_RESULT AicD80LmacAcceptAggregate(AIC_D80_LMAC_SETUP *Setup, const uint8_t *Buffer, size_t Length)
{
    AIC_D80_RX_MESSAGE message;
    AIC_D80_RESULT result;
    AIC_D80_LMAC_PHASE next;
    size_t cursor = 0;
    uint16_t expected;
    uint8_t vif = 0xFFU;
    int found = 0;

    if (Setup == NULL || !Setup->Pending || Buffer == NULL || Length == 0) return AicD80BadArgument;
    switch (Setup->Phase) {
    case AicD80LmacNeedMe: expected = AIC_D80_ME_CONFIG_CFM; next = AicD80LmacNeedChannels; break;
    case AicD80LmacNeedChannels: expected = AIC_D80_ME_CHAN_CONFIG_CFM; next = AicD80LmacNeedStart; break;
    case AicD80LmacNeedStart: expected = AIC_D80_MM_START_CFM; next = AicD80LmacNeedSta; break;
    case AicD80LmacNeedSta: expected = AIC_D80_ADD_STA_CFM; next = AicD80LmacStaConfirmed; break;
    default: return AicD80BadArgument;
    }

    while ((result = AicD80NextRxMessage(Buffer, Length, &cursor, &message)) == AicD80Ok) {
        if (message.Id == AIC_D80_DBG_BINDING_IND) { result = AicD80DeviceRejected; break; }
        if (message.Id != expected) continue;
        if (found) { result = AicD80Malformed; break; }
        if (next == AicD80LmacStaConfirmed) {
            result = AicD80ParseAddStaReply(message.Id, message.Parameters, message.ParameterBytes, &vif);
            if (result != AicD80Ok) break;
            if (vif >= Setup->MaxInterfaces) { result = AicD80Malformed; break; }
        } else if (message.ParameterBytes != 0) {
            /* Candidate bare-confirmation ABI; don't silently accept an unknown status payload. */
            result = AicD80Malformed;
            break;
        }
        found = 1;
    }
    if (result != AicD80EndOfMessages) {
        AicD80LmacAbort(Setup);
        return result;
    }
    if (!found) return AicD80OtherMessage;
    Setup->Vif = vif;
    Setup->Pending = 0;
    Setup->Phase = next;
    return AicD80Ok;
}

void AicD80LmacAbort(AIC_D80_LMAC_SETUP *Setup)
{
    if (Setup == NULL) return;
    AicD80ZeroBytes(Setup, sizeof(*Setup));
    Setup->Vif = 0xFFU;
    Setup->Phase = AicD80LmacFailed;
}
