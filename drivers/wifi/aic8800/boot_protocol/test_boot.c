#include "aic_d80_boot.h"
#include "aic_d80_firmware.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(Condition) do { if (!(Condition)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #Condition); return 1; \
} } while (0)

static int IsZero(const uint8_t *Buffer, size_t Count)
{
    size_t index;
    for (index = 0; index < Count; ++index) {
        if (Buffer[index] != 0) return 0;
    }
    return 1;
}

static void PutLe32Test(uint8_t *Buffer, uint32_t Value)
{
    Buffer[0] = (uint8_t)Value;
    Buffer[1] = (uint8_t)(Value >> 8);
    Buffer[2] = (uint8_t)(Value >> 16);
    Buffer[3] = (uint8_t)(Value >> 24);
}

static void MakeInfoTable(uint8_t *Buffer, uint32_t PairCount, uint32_t ExtensionCount)
{
    static const uint8_t tag[16] = {'A','I','C','B','T','_','P','T','_','T','A','G',0,0,0,0};
    static const uint8_t name[16] = {'A','I','C','B','T','_','P','I','N','F','_','T',0,0,0,0};
    uint32_t values[12] = {
        0x001E6DBCU, 0x00201940U, 0x001E6DC0U, 0x001E0000U,
        0x40500150U, 1U, 0x40500150U, 1U,
        0x40500010U, ExtensionCount, 7U, 0x00203000U
    };
    size_t index;

    memset(Buffer, 0, 16 + 24 + (size_t)PairCount * 8);
    memcpy(Buffer, tag, sizeof(tag));
    memcpy(Buffer + 16, name, sizeof(name));
    PutLe32Test(Buffer + 32, AicD80PatchInfo);
    PutLe32Test(Buffer + 36, PairCount);
    for (index = 0; index < (size_t)PairCount * 2; ++index)
        PutLe32Test(Buffer + 40 + index * 4, values[index]);
}

static int TestPatchTable(void)
{
    uint8_t buffer[16 + 2 * (24 + 6 * 8)];
    AIC_D80_PATCH_TABLE table, forged;
    AIC_D80_PATCH_RECORD record;
    AIC_D80_PATCH_INFO info;
    size_t oneRecordBytes = 16 + 24 + 4 * 8;
    size_t sixPairBytes = 16 + 24 + 6 * 8;
    size_t fivePairBytes = 16 + 24 + 5 * 8;

    MakeInfoTable(buffer, 6, 1);
    CHECK(AicD80PatchTableOpen(buffer, sixPairBytes, &table) == AicD80Ok);
    CHECK(table.RecordCount == 1);
    CHECK(AicD80PatchTableGetRecord(&table, 0, &record) == AicD80Ok);
    CHECK(record.Type == AicD80PatchInfo && record.PairCount == 6);
    CHECK(AicD80PatchTableGetInfo(&table, &info) == AicD80Ok);
    CHECK(info.AdidInfoAddress == 0x001E6DBCU && info.AdidAddress == 0x00201940U);
    CHECK(info.PatchInfoAddress == 0x001E6DC0U && info.PatchAddress == 0x001E0000U);
    CHECK(info.ResetAddress == 0x40500150U && info.ResetValue == 1U);
    CHECK(info.AdidFlagAddress == 0x40500150U && info.AdidFlag == 1U);
    CHECK(info.ExtendedPatchCountAddress == 0x40500010U && info.ExtendedPatchCount == 1U);
    CHECK(info.ExtendedPatchPairs != NULL && info.ExtendedPatchPairs[0] == 7U && info.ExtendedPatchPairs[5] == 0x30U && info.ExtendedPatchPairs[6] == 0x20U);
    CHECK(AicD80PatchTableOpen(buffer, sixPairBytes - 1, &table) == AicD80Truncated);
    buffer[36] = 0xFF; buffer[37] = 0xFF; buffer[38] = 0xFF; buffer[39] = 0xFF;
    CHECK(AicD80PatchTableOpen(buffer, sixPairBytes, &table) == AicD80Truncated);
    MakeInfoTable(buffer, 6, 1);
    forged = table; forged.Buffer = buffer; forged.BufferBytes = sixPairBytes; forged.RecordCount = 2;
    CHECK(AicD80PatchTableGetRecord(&forged, 0, &record) == AicD80Malformed);
    MakeInfoTable(buffer, 5, 2);
    CHECK(AicD80PatchTableOpen(buffer, fivePairBytes, &table) == AicD80Ok);
    CHECK(AicD80PatchTableGetInfo(&table, &info) == AicD80Malformed);
    CHECK(info.AdidAddress == 0 && info.PatchAddress == 0 && info.ExtendedPatchPairs == NULL);
    PutLe32Test(buffer + 32, 99U);
    CHECK(AicD80PatchTableOpen(buffer, fivePairBytes, &table) == AicD80Malformed);
    MakeInfoTable(buffer, 4, 0);
    memcpy(buffer + oneRecordBytes, buffer + 16, 24 + 4 * 8);
    CHECK(AicD80PatchTableOpen(buffer, 2 * oneRecordBytes - 16, &table) == AicD80Ok);
    CHECK(AicD80PatchTableGetInfo(&table, &info) == AicD80Malformed);
    CHECK(info.AdidAddress == 0 && info.PatchAddress == 0 && info.ExtendedPatchPairs == NULL);
    return 0;
}

static int ReadExactImage(const char *Path, uint8_t *Buffer, size_t Bytes)
{
    FILE *file = NULL;
    int ok;
#if defined(_MSC_VER)
    if (fopen_s(&file, Path, "rb") != 0) return 0;
#else
    file = fopen(Path, "rb");
#endif
    if (file == NULL) return 0;
    ok = fread(Buffer, 1, Bytes, file) == Bytes && fgetc(file) == EOF && !ferror(file);
    return fclose(file) == 0 && ok;
}

static int TestRuntime(AIC_D80_FMAC_BOOT *Boot);

static int TestU02Boot(const uint8_t *Table, size_t TableBytes, const char *AdidPath,
                       const char *PatchPath, const char *FmacPath)
{
    static uint8_t adid[1708], patch[28468], fmac[332536];
    const AIC_D80_PATCH_SETTINGS settings = {-1, 5, 2, 1500000, 1, 1, 0x6F2F};
    const AIC_D80_SILICON_INFO silicon = {0x07, 0x82, 0};
    static const size_t failures[] = {1, 29, 2880, 2903, 2904, 3243};
    AIC_D80_U02_ASSETS assets = {{adid, sizeof(adid)}, {patch, sizeof(patch)},
                                {Table, TableBytes}, {fmac, sizeof(fmac)}};
    AIC_D80_U02_BOOT boot;
    AIC_D80_BOOT_REQUEST request, extra;
    AIC_D80_BOOT_REPLY reply;
    uint8_t rx[24];
    uint64_t now;
    size_t scenario, step, offset, bytes;
    uint32_t wait;

    CHECK(ReadExactImage(AdidPath, adid, sizeof(adid)));
    CHECK(ReadExactImage(PatchPath, patch, sizeof(patch)));
    CHECK(ReadExactImage(FmacPath, fmac, sizeof(fmac)));
    --assets.Adid.Bytes;
    CHECK(AicD80U02BootInit(&boot, &silicon, &assets, &settings) == AicD80BadArgument);
    CHECK(AicD80U02BootNext(&boot, 0, &request, &wait) == AicD80BadArgument);
    ++assets.Adid.Bytes;
    fmac[0x1A4] ^= 1;
    CHECK(AicD80U02BootInit(&boot, &silicon, &assets, &settings) == AicD80Malformed);
    CHECK(AicD80U02BootNext(&boot, 0, &request, &wait) == AicD80BadArgument);
    CHECK(AicD80BootFrameSize(&request) == 0);
    fmac[0x1A4] ^= 1;
    for (scenario = 0; scenario <= sizeof(failures) / sizeof(failures[0]); ++scenario) {
        CHECK(AicD80U02BootInit(&boot, &silicon, &assets, &settings) == AicD80Ok);
        now = 1000;
        for (step = 0; step < 3244U; ++step) {
            CHECK(AicD80U02BootNext(&boot, now, &request, &wait) == AicD80Ok && wait == 0);
            CHECK(AicD80U02BootNext(&boot, now, &extra, &wait) == AicD80BadArgument);
            CHECK(boot.Phase == (step < 2904U ? AicD80U02Coexistence : AicD80U02Fmac));
            memset(rx, 0, sizeof(rx));
            rx[2] = 0x11;
            rx[4] = (uint8_t)(request.Command + 1);
            rx[5] = 4;
            if (step < 30U) {
                const uint8_t *image = step < 2 ? adid : patch;
                const size_t imageBytes = step < 2 ? sizeof(adid) : sizeof(patch);
                const uint32_t base = step < 2 ? 0x00201940U : 0x001E0000U;
                offset = (step < 2 ? step : step - 2) * 1024U;
                bytes = imageBytes - offset;
                CHECK(request.Command == AicD80WriteBlock && request.Address == base + offset);
                CHECK(request.Data == image + offset && request.DataBytes == (bytes > 1024U ? 1024U : bytes));
                rx[0] = 16;
                rx[10] = 4;
                bytes = 20;
            } else if (step < 2904U) {
                CHECK(request.Command == AicD80WriteWord);
                rx[0] = 20;
                rx[10] = 8;
                PutLe32Test(rx + 16, request.Address);
                PutLe32Test(rx + 20, request.Word);
                bytes = 24;
            } else if (step < 3229U) {
                offset = (step - 2904U) * 1024U;
                CHECK(request.Command == AicD80WriteBlock && request.Address == 0x00120000U + offset);
                CHECK(request.Data == fmac + offset && request.DataBytes == (step == 3228U ? 760U : 1024U));
                rx[0] = 16;
                rx[10] = 4;
                bytes = 20;
            } else if (step < 3243U) {
                CHECK(request.Command == (step < 3233U ? AicD80ReadWord : AicD80WriteWord));
                rx[0] = 20;
                rx[10] = 8;
                PutLe32Test(rx + 16, request.Address);
                if (request.Command == AicD80ReadWord) {
                    CHECK(request.Address >= 0x00120000U && request.Address <= 0x001201A4U);
                    memcpy(rx + 20, fmac + (request.Address - 0x00120000U), 4);
                } else {
                    PutLe32Test(rx + 20, request.Word);
                }
                bytes = 24;
            } else {
                CHECK(request.Command == AicD80StartApp && request.Address == 0x00120000U);
                rx[0] = 16;
                rx[10] = 4;
                rx[16] = 0xA5;
                bytes = 20;
            }
            if (scenario != 0 && step == failures[scenario - 1]) {
                CHECK(AicD80U02BootCommit(&boot, now, AicD80Truncated, NULL) == AicD80Truncated);
                CHECK(boot.Phase == AicD80U02Failed);
                CHECK(AicD80U02BootNext(&boot, now, &request, &wait) == AicD80BadArgument);
                CHECK(AicD80BootFrameSize(&request) == 0);
                if (step < 2904U) CHECK(boot.Fmac.Upload.Offset == 0 && boot.Fmac.Upload.PendingBytes == 0);
                break;
            }
            CHECK(AicD80ParseBootReply(&request, rx, bytes, &reply) == AicD80Ok);
            CHECK(AicD80U02BootCommit(&boot, now, AicD80Ok, &reply) == AicD80Ok);
            if (step == 2880U) {
                CHECK(AicD80U02BootNext(&boot, now, &request, &wait) == AicD80Ok && wait == 500U);
                CHECK(AicD80U02BootNext(&boot, now + 499U, &request, &wait) == AicD80Ok && wait == 1U);
                CHECK(AicD80BootFrameSize(&request) == 0);
                now += 500U;
            }
        }
        if (scenario == 0) {
            CHECK(boot.Phase == AicD80U02RomConfirmed);
            CHECK(AicD80U02BootNext(&boot, now, &request, &wait) == AicD80EndOfMessages);
            CHECK(AicD80BootFrameSize(&request) == 0 && wait == 0);
            CHECK(TestRuntime(&boot.Fmac) == 0);
        }
    }
    puts("AIC8800D80 U02 combined mock: 3244 ROM requests, 500-us wait, runtime handoff and fail-stop boundaries passed.");
    return 0;
}

static int TestPatchTableFile(const char *Path, const char *AdidPath, const char *PatchPath, const char *FmacPath)
{
    static const char *names[7] = {
        "AICBT_PINF_T", "AICBT_TRAP_T", "AICBT_PATCH_TB4", "AICBT_MODE_T",
        "AICBT_POWER_ON", "AICBT_PATCH_TAF", "AICBT_VER_INFO"
    };
    static const uint32_t types[7] = {0, 1, 2, 3, 4, 5, 6};
    static const uint32_t pairs[7] = {4, 2790, 49, 9, 3, 23, 8};
    FILE *file = NULL;
    long fileBytes;
    uint8_t *data = NULL;
    AIC_D80_PATCH_TABLE table;
    AIC_D80_PATCH_RECORD record;
    AIC_D80_PATCH_INFO info;
    AIC_D80_PATCH_SETTINGS settings = {-1, 5, 2, 1500000, 1, 1, 0x6F2F};
    AIC_D80_PATCH_WRITE_ITERATOR iterator;
    AIC_D80_PATCH_WRITE write;
    AIC_D80_BOOT_REPLY reply;
    uint32_t index, writeCount = 0, delayCount = 0;
    int result = 1;

#if defined(_MSC_VER)
    if (fopen_s(&file, Path, "rb") != 0) goto Done;
#else
    file = fopen(Path, "rb");
#endif
    if (file == NULL || fseek(file, 0, SEEK_END) != 0) goto Done;
    fileBytes = ftell(file);
    if (fileBytes <= 0 || fileBytes > 1024 * 1024 || fseek(file, 0, SEEK_SET) != 0) goto Done;
    data = (uint8_t *)malloc((size_t)fileBytes);
    if (data == NULL || fread(data, 1, (size_t)fileBytes, file) != (size_t)fileBytes) goto Done;
    if (AicD80PatchTableOpen(data, (size_t)fileBytes, &table) != AicD80Ok || table.RecordCount != 7) goto Done;
    for (index = 0; index < table.RecordCount; ++index) {
        if (AicD80PatchTableGetRecord(&table, index, &record) != AicD80Ok ||
            (uint32_t)record.Type != types[index] || record.PairCount != pairs[index] ||
            strncmp((const char *)record.Name, names[index], AIC_D80_PATCH_TABLE_NAME_BYTES) != 0) goto Done;
    }
    if (AicD80PatchTableGetInfo(&table, &info) != AicD80Ok ||
        info.AdidInfoAddress != 0x001E6DBCU || info.AdidAddress != 0x00201940U ||
        info.PatchInfoAddress != 0x001E6DC0U || info.PatchAddress != 0x001E0000U ||
        info.ResetAddress != 0x40500150U || info.ResetValue != 1U ||
        info.AdidFlagAddress != 0x40500150U || info.AdidFlag != 1U ||
        info.ExtendedPatchCount != 0U || info.ExtendedPatchPairs != NULL) goto Done;
    if (AicD80PatchWriteIteratorInit(&iterator, &table, &settings) != AicD80Ok) goto Done;
    for (;;) {
        AIC_D80_RESULT nextResult = AicD80PatchWriteIteratorNext(&iterator, &write);
        uint32_t expectedBtModeValues[9] = {1U, UINT32_MAX, 0U, 5U, 2U, 1500000U, 1U, 1U, 0x6F2FU};
        if (nextResult == AicD80EndOfMessages) break;
        if (nextResult != AicD80Ok || write.Request.Command != AicD80WriteWord) goto Done;
        if (writeCount >= 2839U && writeCount < 2848U &&
            write.Request.Word != expectedBtModeValues[writeCount - 2839U]) goto Done;
        if (writeCount == 2850U) {
            if (write.DelayAfterMicroseconds != 500U) goto Done;
            delayCount++;
        } else if (write.DelayAfterMicroseconds != 0) goto Done;
        reply.Command = AicD80WriteWord;
        reply.Address = write.Request.Address;
        reply.FrameBytes = 16;
        reply.Word = write.Request.Word;
        if (writeCount == 0) {
            AIC_D80_BOOT_REPLY wrong = reply;
            wrong.Address += 4;
            if (AicD80PatchWriteIteratorCommit(&iterator, AicD80Ok, &wrong) != AicD80Malformed ||
                AicD80PatchWriteIteratorNext(&iterator, &write) != AicD80BadArgument) goto Done;
        }
        if (AicD80PatchWriteIteratorCommit(&iterator, AicD80Ok, &reply) != AicD80Ok) goto Done;
        writeCount++;
    }
    if (writeCount != 2874U || delayCount != 1U) goto Done;
    if (AdidPath != NULL && TestU02Boot(data, (size_t)fileBytes, AdidPath, PatchPath, FmacPath) != 0) goto Done;
    result = 0;

Done:
    if (data != NULL) free(data);
    if (file != NULL) fclose(file);
    return result;
}

static int TestFmacPatch(const char *ImagePath)
{
    static const struct {
        AIC_D80_REQUEST Command;
        uint32_t Address;
        uint32_t Word;
    } expected[] = {
        { AicD80ReadWord, 0x00120198U, 0x00170F40U },
        { AicD80ReadWord, 0x001201A0U, 0x00174000U },
        { AicD80ReadWord, 0x0012001CU, 0x06090101U },
        { AicD80ReadWord, 0x001201A4U, 0x0017B57CU },
        { AicD80WriteWord, 0x00174000U, 0x48435450U },
        { AicD80WriteWord, 0x00174008U, 0x50544348U },
        { AicD80WriteWord, 0x00174004U, 0x0017B57CU },
        { AicD80WriteWord, 0x0017400CU, 1 },
        { AicD80WriteWord, 0x0017B57CU, 0x001710B0U },
        { AicD80WriteWord, 0x0017B580U, 0x0100000AU },
        { AicD80WriteWord, 0x00174030U, 0 },
        { AicD80WriteWord, 0x00174034U, 0 },
        { AicD80WriteWord, 0x00174038U, 0 },
        { AicD80WriteWord, 0x0017403CU, 0 }
    };
    const size_t steps = sizeof(expected) / sizeof(expected[0]);
    AIC_D80_SILICON_INFO silicon = {0x07, 0x82, 0};
    AIC_D80_FMAC_PATCH patch;
    AIC_D80_BOOT_REQUEST request, extra;
    AIC_D80_BOOT_REPLY reply;
    AIC_D80_RESULT parse;
    uint8_t header[0x1A8];
    size_t count, step, scenario;

    if (ImagePath != NULL) {
        FILE *image = NULL;
#if defined(_MSC_VER)
        CHECK(fopen_s(&image, ImagePath, "rb") == 0);
#else
        image = fopen(ImagePath, "rb");
#endif
        CHECK(image != NULL);
        count = fread(header, 1, sizeof(header), image);
        CHECK(fclose(image) == 0);
        CHECK(count == sizeof(header));
        for (step = 0; step < 4; ++step) {
            uint8_t word[4];
            PutLe32Test(word, expected[step].Word);
            CHECK(memcmp(header + (expected[step].Address - 0x00120000U), word, sizeof(word)) == 0);
        }
    }

    for (scenario = 0; scenario <= steps; ++scenario) {
        CHECK(AicD80FmacPatchInit(&patch, &silicon) == AicD80Ok);
        CHECK(AicD80FmacPatchCommit(&patch, AicD80Ok, NULL) == AicD80BadArgument);
        for (step = 0; step < steps; ++step) {
            CHECK(AicD80FmacPatchNext(&patch, &request) == AicD80Ok);
            CHECK(request.Command == expected[step].Command && request.Address == expected[step].Address);
            CHECK(request.Word == (step < 4 ? 0 : expected[step].Word));
            CHECK(AicD80BootFrameSize(&request) == 512);
            CHECK(AicD80FmacPatchNext(&patch, &extra) == AicD80BadArgument);
            CHECK(AicD80BootFrameSize(&extra) == 0);
            reply.Command = request.Command;
            reply.Address = request.Address;
            reply.Word = expected[step].Word;
            reply.FrameBytes = 20;
            if (step == scenario) {
                parse = AicD80Ok;
                switch (step) {
                case 2: reply.Word = 0x06090100U; break;
                case 4: parse = AicD80Truncated; break;
                case 5: reply.FrameBytes = 0; break;
                case 6: reply.Address += 4; break;
                case 7: reply.Command = AicD80ReadWord; break;
                default: reply.Word ^= 1U; break;
                }
                CHECK(AicD80FmacPatchCommit(&patch, parse, parse == AicD80Ok ? &reply : NULL) ==
                      (parse == AicD80Ok ? AicD80Malformed : parse));
                CHECK(AicD80FmacPatchCommit(&patch, AicD80Ok, &reply) == AicD80BadArgument);
                CHECK(AicD80FmacPatchNext(&patch, &request) == AicD80BadArgument);
                CHECK(AicD80BootFrameSize(&request) == 0);
                break;
            }
            CHECK(AicD80FmacPatchCommit(&patch, AicD80Ok, &reply) == AicD80Ok);
        }
        if (scenario == steps) CHECK(AicD80FmacPatchNext(&patch, &request) == AicD80EndOfMessages);
    }
    silicon.IsChipIdH = 1;
    CHECK(AicD80FmacPatchInit(&patch, &silicon) == AicD80BadArgument);
    CHECK(AicD80FmacPatchNext(&patch, &request) == AicD80BadArgument);
    puts("AIC8800D80 U02 FMAC patch mock: four reads, ten writes, failure at every step passed.");
    return 0;
}

static int TestRuntime(AIC_D80_FMAC_BOOT *Boot)
{
    static const uint8_t stackRequest[] = {
        16, 0, 0x11, 0xD5, 0, 0, 0, 0, 0x7B, 0, 0, 0, 100, 0, 4, 0, 1, 0, 0x20, 0
    };
    static const uint8_t resetRequest[] = {12, 0, 0x11, 0x8D, 0, 0, 0, 0, 0, 0, 0, 0, 100, 0, 0, 0};
    static const uint8_t firmwareRequest[] = {13, 0, 0x11, 0xE6, 0, 0, 0, 0, 0x80, 0, 0, 0, 100, 0, 1, 0, 0};
    static const uint8_t macRequest[] = {16, 0, 0x11, 0xD5, 0, 0, 0, 0, 0x73, 0, 0, 0, 100, 0, 4, 0, 1, 0, 0, 0};
    static const uint8_t versionRequest[] = {12, 0, 0x11, 0x8D, 0, 0, 0, 0, 4, 0, 0, 0, 100, 0, 0, 0};
    static const uint8_t stackReply[] = {14, 0, 0x91, 0, 0x7C, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 1, 0x20, 0, 0};
    static const uint8_t resetReply[] = {12, 0, 0x11, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    static const uint8_t romReply[] = {16, 0, 0x11, 0, 0x0E, 4, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0xA5, 0, 0, 0};
    static const uint8_t binding[] = {12, 0, 0x11, 0, 0x17, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    static const uint8_t padding[4] = {0};
    static const uint8_t macReply[] = {18, 0, 0x11, 0, 0x74, 0, 0, 0, 0, 0, 6, 0, 0, 0, 0, 0,
                                      0x02, 0x23, 0x45, 0x67, 0x89, 0xAB, 0, 0};
    AIC_D80_RUNTIME_HANDSHAKE handshake;
    AIC_D80_RUNTIME_REPLY reply;
    AIC_D80_FMAC_BOOT invalid = {0};
    uint8_t tx[512], versionReply[44] = {40, 0, 0x11, 0, 5, 0, 0, 0, 0, 0, 28};
    uint8_t firmwareReply[80] = {76, 0, 0x11, 0, 0x81, 0, 0, 0, 0, 0, 64};
    uint8_t rfReply[32] = {28, 0, 0x11, 0, 0x6A, 0, 0, 0, 0, 0, 16};
    uint8_t badMac[sizeof(macReply)], mixed[sizeof(stackReply) + sizeof(binding)];
    size_t bytes, length;

    CHECK(AicD80RuntimeBegin(&handshake, &invalid) == AicD80BadArgument);
    CHECK(AicD80RuntimeBegin(&handshake, Boot) == AicD80Ok);
    CHECK(Boot->Phase == AicD80FmacRuntimeTaken && Boot->RomBootStatus == 0xA5);
    CHECK(AicD80RuntimeBegin(&handshake, Boot) == AicD80BadArgument);
    CHECK(AicD80RuntimeAccept(&handshake, stackReply, sizeof(stackReply), &bytes) == AicD80BadArgument);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx) - 1, &bytes) == AicD80BadArgument && bytes == 0);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80Ok && bytes == sizeof(tx));
    CHECK(memcmp(tx, stackRequest, sizeof(stackRequest)) == 0);
    CHECK(IsZero(tx + sizeof(stackRequest), sizeof(tx) - sizeof(stackRequest)));
    CHECK(AicD80RuntimeAccept(&handshake, romReply, sizeof(romReply), &bytes) == AicD80OtherMessage);
    CHECK(bytes == sizeof(romReply));
    CHECK(AicD80RuntimeAccept(&handshake, padding, sizeof(padding), &bytes) == AicD80EndOfMessages && bytes == 0);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80BadArgument);
    CHECK(AicD80RuntimeAccept(&handshake, stackReply, sizeof(stackReply), &bytes) == AicD80Ok);
    CHECK(bytes == sizeof(stackReply) && handshake.Stack.Supports5G == 1 && handshake.Stack.VendorInfo == 0x20);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80Ok);
    CHECK(memcmp(tx, firmwareRequest, sizeof(firmwareRequest)) == 0);
    CHECK(IsZero(tx + sizeof(firmwareRequest), sizeof(tx) - sizeof(firmwareRequest)));
    firmwareReply[16] = 63;
    memset(firmwareReply + 17, 'A', 63);
    CHECK(AicD80RuntimeAccept(&handshake, macReply, sizeof(macReply), &bytes) == AicD80OtherMessage);
    CHECK(handshake.Phase == AicD80RuntimeNeedFirmwareVersion && bytes == sizeof(macReply));
    CHECK(AicD80RuntimeAccept(&handshake, firmwareReply, sizeof(firmwareReply), &bytes) == AicD80Ok);
    CHECK(handshake.Firmware.FirmwareVersionLength == 63 && strlen(handshake.Firmware.FirmwareVersion) == 63);
    CHECK(handshake.Phase == AicD80RuntimeNeedRfCalib);
    CHECK(AicD80RuntimeAcceptAggregate(&handshake, rfReply, sizeof(rfReply)) == AicD80BadArgument);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80Ok && tx[8] == 0x69);
    CHECK(AicD80RuntimeAcceptAggregate(&handshake, resetReply, sizeof(resetReply)) == AicD80OtherMessage);
    CHECK(handshake.Phase == AicD80RuntimeNeedRfCalib && handshake.Pending);
    {
        AIC_D80_RUNTIME_HANDSHAKE failed = handshake;
        rfReply[10] = 15;
        CHECK(AicD80RuntimeAcceptAggregate(&failed, rfReply, sizeof(rfReply)) == AicD80Truncated);
        CHECK(failed.Phase == AicD80RuntimeFailed && !failed.Pending);
        CHECK(AicD80RuntimeNext(&failed, tx, sizeof(tx), &bytes) == AicD80BadArgument && bytes == 0);
        rfReply[10] = 16;
    }
    PutLe32Test(rfReply + 16, 0x01020304U);
    CHECK(AicD80RuntimeAcceptAggregate(&handshake, rfReply, sizeof(rfReply)) == AicD80Ok);
    CHECK(handshake.Phase == AicD80RuntimeNeedMac && handshake.Rf.RfCalib.RxGain24G == 0x01020304U);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80Ok);
    CHECK(memcmp(tx, macRequest, sizeof(macRequest)) == 0);
    CHECK(IsZero(tx + sizeof(macRequest), sizeof(tx) - sizeof(macRequest)));
    CHECK(AicD80RuntimeAccept(&handshake, macReply, sizeof(macReply), &bytes) == AicD80Ok);
    CHECK(bytes == sizeof(macReply) && memcmp(handshake.Identity.MacAddress, macReply + 16, 6) == 0);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80Ok);
    CHECK(memcmp(tx, resetRequest, sizeof(resetRequest)) == 0);
    CHECK(AicD80RuntimeAccept(&handshake, resetReply, sizeof(resetReply), &bytes) == AicD80Ok);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80Ok);
    CHECK(memcmp(tx, versionRequest, sizeof(versionRequest)) == 0);
    PutLe32Test(versionReply + 16, 0x12345678U);
    PutLe32Test(versionReply + 28, 0xA1020304U);
    PutLe32Test(versionReply + 32, 0xB5060708U);
    PutLe32Test(versionReply + 36, 0x10203040U);
    versionReply[40] = 0x02;
    versionReply[41] = 0x01;
    versionReply[42] = 4;
    CHECK(AicD80RuntimeAccept(&handshake, versionReply, sizeof(versionReply), &bytes) == AicD80Ok);
    CHECK(handshake.Phase == AicD80RuntimeControlConfirmed && bytes == sizeof(versionReply));
    CHECK(handshake.Version.LmacVersion == 0x12345678U && handshake.Version.Features == 0x10203040U);
    CHECK(handshake.Version.PhyVersion1 == 0xA1020304U && handshake.Version.PhyVersion2 == 0xB5060708U);
    CHECK(handshake.Version.MaxStations == 258 && handshake.Version.MaxInterfaces == 4);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80EndOfMessages && bytes == 0);

    firmwareReply[16] = 64;
    CHECK(AicD80ParseRuntimeReply(AicD80RuntimeFirmwareVersion, firmwareReply, sizeof(firmwareReply), &reply) == AicD80Malformed);
    firmwareReply[16] = 0;
    CHECK(AicD80ParseRuntimeReply(AicD80RuntimeFirmwareVersion, firmwareReply, sizeof(firmwareReply), &reply) == AicD80DeviceRejected);
    CHECK(AicD80ParseRuntimeReply(AicD80RuntimeFirmwareVersion, firmwareReply, sizeof(firmwareReply) - 1, &reply) == AicD80Truncated);
    memcpy(badMac, macReply, sizeof(badMac));
    memset(badMac + 16, 0, 6);
    CHECK(AicD80ParseRuntimeReply(AicD80RuntimeGetMac, badMac, sizeof(badMac), &reply) == AicD80DeviceRejected);
    memset(badMac + 16, 0xFF, 6);
    CHECK(AicD80ParseRuntimeReply(AicD80RuntimeGetMac, badMac, sizeof(badMac), &reply) == AicD80DeviceRejected);
    badMac[16] = 0x01;
    CHECK(AicD80ParseRuntimeReply(AicD80RuntimeGetMac, badMac, sizeof(badMac), &reply) == AicD80DeviceRejected);
    badMac[10] = 5;
    CHECK(AicD80ParseRuntimeReply(AicD80RuntimeGetMac, badMac, sizeof(badMac), &reply) == AicD80Malformed);

    versionReply[0] = 39;
    versionReply[10] = 27;
    for (length = 0; length < sizeof(versionReply); ++length) {
        CHECK(AicD80ParseRuntimeReply(AicD80RuntimeVersion, versionReply, length, &reply) == AicD80Truncated);
        CHECK(reply.FrameBytes == 0);
    }
    CHECK(AicD80ParseRuntimeReply(AicD80RuntimeVersion, versionReply, sizeof(versionReply), &reply) == AicD80Ok);
    versionReply[10] = 28;
    CHECK(AicD80ParseRuntimeReply(AicD80RuntimeVersion, versionReply, sizeof(versionReply), &reply) == AicD80Malformed);
    versionReply[10] = 27;
    PutLe32Test(versionReply + 16, UINT32_MAX);
    CHECK(AicD80ParseRuntimeReply(AicD80RuntimeVersion, versionReply, sizeof(versionReply), &reply) == AicD80DeviceRejected);

    invalid.Phase = AicD80FmacAwaitingRuntime; /* A fresh ROM handoff in the failure fixture. */
    CHECK(AicD80RuntimeBegin(&handshake, &invalid) == AicD80Ok);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80Ok);
    CHECK(AicD80RuntimeAccept(&handshake, stackReply, sizeof(stackReply) - 1, &bytes) == AicD80Truncated);
    CHECK(handshake.Phase == AicD80RuntimeFailed);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80BadArgument);
    CHECK(AicD80RuntimeBegin(&handshake, &invalid) == AicD80BadArgument);
    invalid.Phase = AicD80FmacAwaitingRuntime;
    CHECK(AicD80RuntimeBegin(&handshake, &invalid) == AicD80Ok);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80Ok);
    AicD80RuntimeAbort(&handshake);
    CHECK(handshake.Phase == AicD80RuntimeFailed);
    CHECK(AicD80RuntimeAccept(&handshake, stackReply, sizeof(stackReply), &bytes) == AicD80BadArgument);
    invalid.Phase = AicD80FmacAwaitingRuntime;
    CHECK(AicD80RuntimeBegin(&handshake, &invalid) == AicD80Ok);
    CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80Ok);
    CHECK(AicD80RuntimeAccept(&handshake, binding, sizeof(binding), &bytes) == AicD80DeviceRejected);
    CHECK(handshake.Phase == AicD80RuntimeFailed && !handshake.Pending);
    for (length = 0; length < 2; ++length) {
        invalid.Phase = AicD80FmacAwaitingRuntime;
        CHECK(AicD80RuntimeBegin(&handshake, &invalid) == AicD80Ok);
        CHECK(AicD80RuntimeNext(&handshake, tx, sizeof(tx), &bytes) == AicD80Ok);
        memcpy(mixed + (length ? sizeof(binding) : 0), stackReply, sizeof(stackReply));
        memcpy(mixed + (length ? 0 : sizeof(stackReply)), binding, sizeof(binding));
        CHECK(AicD80RuntimeAcceptAggregate(&handshake, mixed, sizeof(mixed)) == AicD80DeviceRejected);
        CHECK(handshake.Phase == AicD80RuntimeFailed && !handshake.Pending);
    }
    puts("AIC8800D80 runtime mock: stack start, FW version string, MAC read, reset, LMAC version, late binding rejection and failure paths passed.");
    return 0;
}

static int TestFmacBoot(const char *ImagePath)
{
    static uint8_t image[332536];
    const AIC_D80_SILICON_INFO silicon = {0x07, 0x82, 0};
    AIC_D80_FMAC_BOOT boot;
    AIC_D80_BOOT_REQUEST request, extra;
    AIC_D80_BOOT_REPLY reply;
    uint8_t rx[24], tx[AIC_D80_BOOT_MAX_TX];
    size_t size, offset, step, scenario;

    if (ImagePath != NULL) {
        FILE *file = NULL;
        int tail;
#if defined(_MSC_VER)
        CHECK(fopen_s(&file, ImagePath, "rb") == 0);
#else
        file = fopen(ImagePath, "rb");
#endif
        CHECK(file != NULL);
        size = fread(image, 1, sizeof(image), file);
        tail = fgetc(file);
        CHECK(fclose(file) == 0);
        CHECK(size == sizeof(image) && tail == EOF);
    } else {
        PutLe32Test(image + 0x198, 0x00170F40U);
        PutLe32Test(image + 0x1A0, 0x00174000U);
        PutLe32Test(image + 0x01C, 0x06090101U);
        PutLe32Test(image + 0x1A4, 0x0017B57CU);
    }

    CHECK(AicD80FmacBootInit(&boot, &silicon, image, sizeof(image) - 1) == AicD80BadArgument);
    CHECK(AicD80FmacBootNext(&boot, &request) == AicD80BadArgument);
    image[0x1A4] ^= 1;
    CHECK(AicD80FmacBootInit(&boot, &silicon, image, sizeof(image)) == AicD80Malformed);
    CHECK(AicD80FmacBootNext(&boot, &request) == AicD80BadArgument);
    image[0x1A4] ^= 1;

    for (scenario = 0; scenario < 4; ++scenario) {
        CHECK(AicD80FmacBootInit(&boot, &silicon, image, sizeof(image)) == AicD80Ok);
        offset = 0;
        for (step = 0; ; ++step) {
            uint32_t word = 0;
            AIC_D80_RESULT parsed;
            CHECK(AicD80FmacBootNext(&boot, &request) == AicD80Ok);
            CHECK(AicD80FmacBootNext(&boot, &extra) == AicD80BadArgument);
            CHECK(AicD80BootFrameSize(&extra) == 0);
            CHECK(AicD80BuildBootFrame(&request, tx, sizeof(tx)) != 0);
            memset(rx, 0, sizeof(rx));
            rx[2] = 0x11;
            rx[4] = (uint8_t)(request.Command + 1);
            rx[5] = 4;
            if (step < 325) {
                size = step == 324 ? 760 : 1024;
                CHECK(boot.Phase == AicD80FmacUploading && request.Command == AicD80WriteBlock);
                CHECK(request.Address == 0x00120000U + offset);
                CHECK(request.Data == image + offset && request.DataBytes == size);
                CHECK(memcmp(tx + 24, image + offset, size) == 0);
                offset += size;
                if (scenario == 1 && step == 324) word = 1;
            } else if (step < 339) {
                CHECK(offset == sizeof(image) && boot.Phase == AicD80FmacPatching);
                CHECK(request.Command == (step < 329 ? AicD80ReadWord : AicD80WriteWord));
                if (request.Command == AicD80ReadWord) {
                    CHECK(request.Address >= 0x00120000U && request.Address < 0x001201A8U);
                    memcpy(rx + 20, image + (request.Address - 0x00120000U), 4);
                } else {
                    PutLe32Test(rx + 20, request.Word);
                }
                PutLe32Test(rx + 16, request.Address);
                if (scenario == 2 && step == 338) rx[20] ^= 1;
            } else {
                CHECK(step == 339 && boot.Phase == AicD80FmacStarting);
                CHECK(request.Command == AicD80StartApp && request.Address == 0x00120000U);
                word = 0xA5;
            }
            size = step >= 325 && step < 339 ? 24 : 20;
            rx[0] = (uint8_t)(size - 4);
            rx[10] = (uint8_t)(size - 16);
            if (size == 20) PutLe32Test(rx + 16, word);
            if (scenario == 3 && step == 339) --size;
            parsed = AicD80ParseBootReply(&request, rx, size, &reply);
            if ((scenario == 1 && step == 324) || (scenario == 2 && step == 338) ||
                (scenario == 3 && step == 339)) {
                CHECK(AicD80FmacBootCommit(&boot, parsed, &reply) ==
                      (scenario == 1 ? AicD80DeviceRejected :
                       scenario == 2 ? AicD80Malformed : AicD80Truncated));
                CHECK(boot.Phase == AicD80FmacFailed && boot.RomBootStatus == 0);
                CHECK(AicD80FmacBootNext(&boot, &request) == AicD80BadArgument);
                CHECK(AicD80BootFrameSize(&request) == 0);
                CHECK(AicD80FmacBootCommit(&boot, AicD80Ok, &reply) == AicD80BadArgument);
                break;
            }
            CHECK(parsed == AicD80Ok && AicD80FmacBootCommit(&boot, parsed, &reply) == AicD80Ok);
            if (step == 339) {
                CHECK(boot.Phase == AicD80FmacAwaitingRuntime && boot.RomBootStatus == 0xA5);
                CHECK(AicD80FmacBootNext(&boot, &request) == AicD80EndOfMessages);
                CHECK(AicD80BootFrameSize(&request) == 0);
                CHECK(TestRuntime(&boot) == 0);
                break;
            }
        }
    }
    puts("AIC8800D80 FMAC ROM mock: 325 blocks, 14 patch requests, StartApp, and fail-stop paths passed.");
    return 0;
}

static int TestStaAndScanCompletion(void)
{
    static const uint8_t prefix[] = {
        0x16, 0x00, 0x11, 0xA8, 0, 0, 0, 0, 0x06, 0, 0, 0, 100, 0, 10, 0,
        0, 0, 0x02, 0x11, 0x22, 0x33, 0x44, 0x55, 0, 0
    };
    const uint8_t goodMac[] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    const uint8_t zeroMac[6] = {0};
    const uint8_t groupMac[6] = {0x01};
    uint8_t tx[513], sta[3] = {0, 3, 0}, scan[4] = {3, 0, 7, 0};
    uint8_t vif, count;
    size_t i;

    memset(tx, 0xA5, sizeof(tx));
    CHECK(AicD80BuildAddSta(goodMac, tx, sizeof(tx)) == 512);
    CHECK(memcmp(tx, prefix, sizeof(prefix)) == 0 && tx[512] == 0xA5);
    for (i = sizeof(prefix); i < 512; ++i) CHECK(tx[i] == 0);
    memset(tx, 0xA5, sizeof(tx));
    CHECK(AicD80BuildAddSta(zeroMac, tx, sizeof(tx)) == 0);
    CHECK(AicD80BuildAddSta(groupMac, tx, sizeof(tx)) == 0);
    CHECK(AicD80BuildAddSta(goodMac, tx, 511) == 0);
    for (i = 0; i < sizeof(tx); ++i) CHECK(tx[i] == 0xA5);

    CHECK(AicD80ParseAddStaReply(AIC_D80_ADD_STA_CFM, sta, 2, &vif) == AicD80Ok && vif == 3);
    for (i = 0; i < 2; ++i) {
        CHECK(AicD80ParseAddStaReply(AIC_D80_ADD_STA_CFM, sta, i, &vif) == AicD80Truncated && vif == 0xFF);
    }
    CHECK(AicD80ParseAddStaReply(AIC_D80_ADD_STA_CFM, sta, 3, &vif) == AicD80Malformed && vif == 0xFF);
    CHECK(AicD80ParseAddStaReply(0x0006, sta, 2, &vif) == AicD80OtherMessage && vif == 0xFF);
    sta[0] = 1;
    CHECK(AicD80ParseAddStaReply(AIC_D80_ADD_STA_CFM, sta, 2, &vif) == AicD80DeviceRejected && vif == 0xFF);
    sta[0] = 0; sta[1] = 0xFF;
    CHECK(AicD80ParseAddStaReply(AIC_D80_ADD_STA_CFM, sta, 2, &vif) == AicD80Malformed && vif == 0xFF);
    sta[1] = 0;
    CHECK(AicD80ParseAddStaReply(AIC_D80_ADD_STA_CFM, sta, 2, &vif) == AicD80Ok && vif == 0);

    CHECK(AicD80ParseScanCompletion(AIC_D80_SCAN_START_CFM, scan, 3, 3, &count) == AicD80Ok && count == 7);
    CHECK(AicD80ParseScanCompletion(0x1009, scan, 3, 3, &count) == AicD80OtherMessage && count == 0);
    CHECK(AicD80ParseScanCompletion(AIC_D80_SCAN_START_CFM, scan, 3, 2, &count) == AicD80OtherMessage && count == 0);
    for (i = 0; i < 3; ++i) {
        CHECK(AicD80ParseScanCompletion(AIC_D80_SCAN_START_CFM, scan, i, 3, &count) == AicD80Truncated && count == 0);
    }
    CHECK(AicD80ParseScanCompletion(AIC_D80_SCAN_START_CFM, scan, 4, 3, &count) == AicD80Malformed && count == 0);
    CHECK(AicD80ParseScanCompletion(AIC_D80_SCAN_START_CFM, scan, 3, 0xFF, &count) == AicD80BadArgument && count == 0);
    scan[1] = 1;
    CHECK(AicD80ParseScanCompletion(AIC_D80_SCAN_START_CFM, scan, 3, 3, &count) == AicD80DeviceRejected && count == 0);
    scan[0] = 0xFF;
    CHECK(AicD80ParseScanCompletion(AIC_D80_SCAN_START_CFM, scan, 3, 3, &count) == AicD80Malformed && count == 0);
    scan[0] = 3; scan[1] = 0; scan[2] = 0;
    CHECK(AicD80ParseScanCompletion(AIC_D80_SCAN_START_CFM, scan, 3, 3, &count) == AicD80Ok && count == 0);
    puts("D80 STA and scan completion mocks passed: wire vector, invalid MAC, status, length and VIF checks.");
    return 0;
}

static int TestTxPowerV3Codec(void)
{
    static const uint8_t prefix[] = {
        0x51, 0, 0x11, 0x38, 0, 0, 0, 0, 0x77, 0, 0, 0, 100, 0, 69, 0, 1
    };
    AIC_D80_TX_POWER_V3 profile = {0};
    uint8_t tx[513];
    size_t i;

    /* Distinct ranges catch reordered bands/rate groups and signed-byte errors. */
    for (i = 0; i < 12; ++i) {
        profile.Legacy24G[i] = (int8_t)((int)i - 34);
        profile.He24G[i] = (int8_t)((int)i - 12);
        profile.Legacy5G[i] = (int8_t)i;
        profile.He5G[i] = (int8_t)(22 + i);
    }
    for (i = 0; i < 10; ++i) {
        profile.HtVht24G[i] = (int8_t)((int)i - 22);
        profile.HtVht5G[i] = (int8_t)(12 + i);
    }
    memset(tx, 0xA5, sizeof(tx));
    CHECK(AicD80BuildTxPowerV3(NULL, tx, sizeof(tx)) == 0);
    CHECK(AicD80BuildTxPowerV3(&profile, NULL, sizeof(tx)) == 0);
    CHECK(AicD80BuildTxPowerV3(&profile, tx, 511) == 0);
    for (i = 0; i < sizeof(tx); ++i) CHECK(tx[i] == 0xA5);
    CHECK(AicD80BuildTxPowerV3(&profile, tx, sizeof(tx)) == 512 && tx[512] == 0xA5);
    CHECK(memcmp(tx, prefix, sizeof(prefix)) == 0);
    for (i = 0; i < 68; ++i) CHECK(tx[sizeof(prefix) + i] == (uint8_t)((int)i - 34));
    CHECK(IsZero(tx + 85, 512 - 85));
    puts("D80 TX power v3 codec mock passed: BSP ID, signed group order, padding and capacity checks.");
    return 0;
}

static int TestRfCalibCodec(void)
{
    static const uint8_t expected[] = {
        0x24, 0, 0x11, 0x9F, 0, 0, 0, 0, 0x69, 0, 0, 0, 100, 0, 24, 0,
        0x8F, 0x0F, 0, 0, 0x0F, 0x0F, 0, 0, 0x08, 0xC0, 0x34, 0x0C,
        0, 0, 0, 0, 0x03, 0x42, 0x26, 0, 0, 0, 0, 0
    };
    static const uint8_t params[17] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    uint8_t tx[513];
    AIC_D80_RF_CALIB_REPLY reply;
    size_t i;

    memset(tx, 0xA5, sizeof(tx));
    CHECK(AicD80BuildRfCalib(tx, 511) == 0 && tx[0] == 0xA5 && tx[510] == 0xA5);
    CHECK(AicD80BuildRfCalib(tx, sizeof(tx)) == 512 && tx[512] == 0xA5);
    CHECK(memcmp(tx, expected, sizeof(expected)) == 0 && IsZero(tx + sizeof(expected), 512 - sizeof(expected)));
    CHECK(AicD80ParseRfCalibReply(0x006A, params, 16, &reply) == AicD80Ok);
    CHECK(reply.RxGain24G == 0x04030201 && reply.RxGain5G == 0x08070605 &&
          reply.TxGain24G == 0x0C0B0A09 && reply.TxGain5G == 0x100F0E0D);
    for (i = 0; i < 16; ++i) {
        CHECK(AicD80ParseRfCalibReply(0x006A, params, 16, &reply) == AicD80Ok);
        CHECK(AicD80ParseRfCalibReply(0x006A, params, i, &reply) == AicD80Truncated);
        CHECK(reply.RxGain24G == 0 && reply.RxGain5G == 0 && reply.TxGain24G == 0 && reply.TxGain5G == 0);
    }
    CHECK(AicD80ParseRfCalibReply(0x006A, params, 17, &reply) == AicD80Malformed);
    CHECK(AicD80ParseRfCalibReply(0x0069, params, 16, &reply) == AicD80OtherMessage);
    CHECK(AicD80ParseRfCalibReply(0x006A, NULL, 16, &reply) == AicD80BadArgument);
    puts("D80 RF calibration codec mock passed: fixed request, opaque reply and strict size checks.");
    return 0;
}

static int TestLmacStartupFrames(void)
{
    static const uint8_t mmPrefix[] = {
        0x54, 0, 0x11, 0xF8, 0, 0, 0, 0, 0x02, 0, 0, 0, 100, 0, 72, 0
    };
    static const uint8_t mePrefix[] = {
        0x7C, 0, 0x11, 0xEA, 0, 0, 0, 0, 0x00, 0x14, 5, 0, 100, 0, 112, 0
    };
    static const uint8_t chanPrefix[] = {
        0x0A, 0x01, 0x11, 0xE5, 0, 0, 0, 0, 0x02, 0x14, 5, 0, 100, 0, 254, 0
    };
    static const uint8_t fiveG[] = {0x3C, 0x14, 1, 1, 0, 0, 0x50, 0x14, 1, 1, 0, 0};
    static const uint8_t twoG[] = {0x6C, 0x09, 0, 1, 0, 0};
    AIC_D80_MM_START_CONFIG config = {{0}, 300, 20};
    AIC_D80_SCAN_CHANNEL channels[29] = {{5180, 1}, {2412, 0}, {5200, 1}};
    uint8_t expected[512] = {0}, tx[513];
    size_t i;

    config.PhyWords[0] = 0x12345678U;
    config.PhyWords[15] = 0x9ABCDEF0U;
    memcpy(expected, mmPrefix, sizeof(mmPrefix));
    expected[16] = 0x78; expected[17] = 0x56; expected[18] = 0x34; expected[19] = 0x12;
    expected[76] = 0xF0; expected[77] = 0xDE; expected[78] = 0xBC; expected[79] = 0x9A;
    expected[80] = 0x2C; expected[81] = 0x01; expected[84] = 20;
    memset(tx, 0xA5, sizeof(tx));
    CHECK(AicD80BuildMmStart(&config, tx, sizeof(tx)) == 512);
    CHECK(memcmp(tx, expected, sizeof(expected)) == 0 && tx[512] == 0xA5);

    memset(expected, 0, sizeof(expected));
    memcpy(expected, mePrefix, sizeof(mePrefix));
    expected[116] = 0xCD; expected[117] = 0xAB;
    memset(tx, 0xA5, sizeof(tx));
    CHECK(AicD80BuildPassiveMeConfig(0xABCD, tx, sizeof(tx)) == 512);
    CHECK(memcmp(tx, expected, sizeof(expected)) == 0 && tx[512] == 0xA5);

    memset(expected, 0, sizeof(expected));
    memcpy(expected, chanPrefix, sizeof(chanPrefix));
    memcpy(expected + 16, twoG, sizeof(twoG));
    memcpy(expected + 100, fiveG, sizeof(fiveG));
    expected[268] = 1; expected[269] = 2;
    memset(tx, 0xA5, sizeof(tx));
    CHECK(AicD80BuildPassiveChannelConfig(channels, 3, tx, sizeof(tx)) == 512);
    CHECK(memcmp(tx, expected, sizeof(expected)) == 0 && tx[512] == 0xA5);

    for (i = 0; i < 29; ++i) {
        channels[i].Band = 1;
        channels[i].FrequencyMhz = (uint16_t)(5180U + 5U * i);
    }
    CHECK(AicD80BuildPassiveChannelConfig(channels, 28, tx, sizeof(tx)) == 512);
    CHECK(tx[268] == 0 && tx[269] == 28 && tx[267] == 0 && tx[270] == 0);
    memset(tx, 0xA5, sizeof(tx));
    CHECK(AicD80BuildMmStart(NULL, tx, sizeof(tx)) == 0);
    CHECK(AicD80BuildPassiveMeConfig(0, tx, 511) == 0);
    CHECK(AicD80BuildPassiveMeConfig(0, NULL, sizeof(tx)) == 0);
    CHECK(AicD80BuildMmStart(&config, tx, 511) == 0);
    config.LowPowerClockPpm = 0;
    CHECK(AicD80BuildMmStart(&config, tx, sizeof(tx)) == 0);
    CHECK(AicD80BuildPassiveChannelConfig(channels, 29, tx, sizeof(tx)) == 0);
    CHECK(AicD80BuildPassiveChannelConfig(channels, 0, tx, sizeof(tx)) == 0);
    CHECK(AicD80BuildPassiveChannelConfig(channels, 1, tx, 511) == 0);
    channels[1].FrequencyMhz = channels[0].FrequencyMhz;
    CHECK(AicD80BuildPassiveChannelConfig(channels, 2, tx, sizeof(tx)) == 0);
    for (i = 0; i < sizeof(tx); ++i) CHECK(tx[i] == 0xA5);
    puts("D80 LMAC startup frame mocks passed: MM_START, passive ME and channel config, limits and padding.");
    return 0;
}

static void MakeLmacConfirmation(uint8_t *Buffer, uint16_t Id, uint8_t Params, uint8_t Status, uint8_t Vif)
{
    memset(Buffer, 0, Params ? 20 : 16);
    Buffer[0] = (uint8_t)(12U + Params);
    Buffer[2] = 0x11;
    Buffer[4] = (uint8_t)Id;
    Buffer[5] = (uint8_t)(Id >> 8);
    Buffer[10] = Params;
    if (Params) { Buffer[16] = Status; Buffer[17] = Vif; }
}

static int TestLmacSetup(void)
{
    static const uint16_t requests[] = {0x1400, 0x1402, 0x0002, 0x0006};
    static const uint16_t confirmations[] = {0x1401, 0x1403, 0x0003, 0x0007};
    AIC_D80_RUNTIME_HANDSHAKE handshake = {0};
    AIC_D80_LMAC_SETUP setup = {0}, second = {0}, bad;
    AIC_D80_PASSIVE_PROFILE profile = {0};
    uint8_t tx[512], rx[36];
    size_t bytes, i;

    profile.PhyVersion1 = 0x3412;
    profile.PhyVersion2 = 0x7856;
    profile.Start.LowPowerClockPpm = 20;
    profile.ChannelCount = 1;
    profile.Channels[0].FrequencyMhz = 5180;
    profile.Channels[0].Band = 1;
    CHECK(AicD80LmacBegin(&setup, &handshake, &profile) == AicD80BadArgument);
    handshake.Phase = AicD80RuntimeControlConfirmed;
    handshake.Identity.MacAddress[0] = 2;
    handshake.Version.MaxInterfaces = 2;
    CHECK(AicD80LmacBegin(&setup, &handshake, &profile) == AicD80DeviceRejected);
    handshake.Version.PhyVersion1 = profile.PhyVersion1;
    handshake.Version.PhyVersion2 = profile.PhyVersion2;
    CHECK(AicD80LmacBegin(&setup, &handshake, &profile) == AicD80DeviceRejected);
    handshake.Stack.Supports5G = 1;
    CHECK(AicD80LmacBegin(&setup, &handshake, &profile) == AicD80Ok);
    CHECK(AicD80LmacBegin(&second, &handshake, &profile) == AicD80BadArgument);
    profile.ChannelCount = 0; /* The caller's copy can go away after Begin. */
    for (i = 0; i < sizeof(requests) / sizeof(requests[0]); ++i) {
        CHECK(AicD80LmacAcceptAggregate(&setup, rx, sizeof(rx)) == AicD80BadArgument);
        CHECK(AicD80LmacNext(&setup, tx, sizeof(tx) - 1U, &bytes) == AicD80BadArgument && !setup.Pending);
        CHECK(AicD80LmacNext(&setup, tx, sizeof(tx), &bytes) == AicD80Ok && bytes == sizeof(tx));
        CHECK(tx[8] == (uint8_t)requests[i] && tx[9] == (uint8_t)(requests[i] >> 8));
        CHECK(AicD80LmacNext(&setup, tx, sizeof(tx), &bytes) == AicD80BadArgument && bytes == 0);
        MakeLmacConfirmation(rx, 0x1009, 0, 0, 0);
        CHECK(AicD80LmacAcceptAggregate(&setup, rx, 16) == AicD80OtherMessage && setup.Pending);
        MakeLmacConfirmation(rx, confirmations[i], (uint8_t)(i == 3 ? 2 : 0), 0, 1);
        bytes = i == 3 ? 20 : 16;
        bad = setup;
        MakeLmacConfirmation(rx + bytes, AIC_D80_DBG_BINDING_IND, 0, 0, 0);
        CHECK(AicD80LmacAcceptAggregate(&bad, rx, bytes + 16) == AicD80DeviceRejected);
        CHECK(bad.Phase == AicD80LmacFailed && bad.Vif == 0xFF && !bad.Pending);
        CHECK(AicD80LmacNext(&bad, tx, sizeof(tx), &bytes) == AicD80BadArgument);
        bytes = i == 3 ? 20 : 16;
        bad = setup;
        CHECK(AicD80LmacAcceptAggregate(&bad, rx, bytes + 15) == AicD80Truncated);
        CHECK(bad.Phase == AicD80LmacFailed);
        if (i != 3) {
            bad = setup;
            MakeLmacConfirmation(rx + bytes, confirmations[i], 0, 0, 0);
            CHECK(AicD80LmacAcceptAggregate(&bad, rx, bytes + 16) == AicD80Malformed);
            bad = setup;
            MakeLmacConfirmation(rx, confirmations[i], 1, 1, 0);
            CHECK(AicD80LmacAcceptAggregate(&bad, rx, 20) == AicD80Malformed);
            MakeLmacConfirmation(rx, confirmations[i], 0, 0, 0);
        } else {
            bad = setup;
            rx[17] = 2;
            CHECK(AicD80LmacAcceptAggregate(&bad, rx, bytes) == AicD80Malformed);
            bad = setup;
            rx[16] = 1;
            CHECK(AicD80LmacAcceptAggregate(&bad, rx, bytes) == AicD80DeviceRejected);
            rx[16] = 0; rx[17] = 1;
        }
        CHECK(AicD80LmacAcceptAggregate(&setup, rx, bytes) == AicD80Ok && !setup.Pending);
        CHECK(setup.Vif == (i == 3 ? 1 : 0xFF));
    }
    CHECK(setup.Phase == AicD80LmacStaConfirmed);
    CHECK(AicD80LmacNext(&setup, tx, sizeof(tx), &bytes) == AicD80EndOfMessages);
    puts("D80 LMAC setup mock passed: one-shot PHY-matched profile, ordered confirmations, and fail-stop RX.");
    return 0;
}

static int TestPassiveScan(void)
{
    static const uint8_t prefix[] = {
        0x84, 1, 0x11, 0xC2, 0, 0, 0, 0, 0, 0x10, 4, 0, 100, 0, 0x78, 1,
        0x6C, 9, 0, 1, 0, 0, 0x3C, 0x14, 1, 1, 0, 0
    };
    AIC_D80_SCAN_CHANNEL channels[] = {{2412, 0}, {5180, 1}};
    uint8_t frame[513];
    size_t i;

    memset(frame, 0xA5, sizeof(frame));
    CHECK(AicD80BuildPassiveScan(3, channels, 2, frame, sizeof(frame)) == 512);
    CHECK(memcmp(frame, prefix, sizeof(prefix)) == 0);
    CHECK(frame[382] == 3 && frame[383] == 2 && frame[512] == 0xA5);
    for (i = sizeof(prefix); i < 512; ++i) {
        if (i == 382 || i == 383) continue;
        CHECK(frame[i] == ((i >= 368 && i < 374) ? 0xFF : 0));
    }

    memset(frame, 0xA5, sizeof(frame));
    CHECK(AicD80BuildPassiveScan(0xFF, channels, 2, frame, sizeof(frame)) == 0);
    CHECK(AicD80BuildPassiveScan(3, channels, 0, frame, sizeof(frame)) == 0);
    CHECK(AicD80BuildPassiveScan(3, channels, 43, frame, sizeof(frame)) == 0);
    CHECK(AicD80BuildPassiveScan(3, channels, 2, frame, 511) == 0);
    channels[1].Band = 0;
    CHECK(AicD80BuildPassiveScan(3, channels, 2, frame, sizeof(frame)) == 0);
    channels[1].FrequencyMhz = 2412;
    CHECK(AicD80BuildPassiveScan(3, channels, 2, frame, sizeof(frame)) == 0);
    for (i = 0; i < sizeof(frame); ++i) CHECK(frame[i] == 0xA5);
    puts("D80 passive scan TX mock passed: exact ABI, CRC, no-IR channels, padding and invalid-input isolation.");
    return 0;
}

static int TestOpenConnectCodec(void)
{
    static const uint8_t expected[512] = {
        0x4C, 1, 0x11, 0x1E, 0, 0, 0, 0, 0, 0x18, 6, 0, 100, 0, 0x40, 1,
        3, 'L', 0, 'B', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 2, 0xAB, 0xCD, 0xEF, 0x10, 0x20, 0x3C, 0x14, 1, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3
    };
    AIC_D80_OPEN_TARGET target = {{5180, 1}, {2, 0xAB, 0xCD, 0xEF, 0x10, 0x20}, {'L', 0, 'B'}, 3, 3};
    AIC_D80_OPEN_TARGET invalid = target;
    AIC_D80_OPEN_LINK link = {0};
    uint8_t frame[513], ind[853] = {0}, cfm[] = {0, 0};

    memset(frame, 0xA5, sizeof(frame));
    CHECK(AicD80BuildOpenConnect(&target, frame, sizeof(frame)) == sizeof(expected));
    CHECK(memcmp(frame, expected, sizeof(expected)) == 0 && frame[512] == 0xA5);
    memset(frame, 0xA5, sizeof(frame));
    CHECK(AicD80BuildOpenConnect(&target, frame, 511) == 0);
    invalid.SsidBytes = 0;
    CHECK(AicD80BuildOpenConnect(&invalid, frame, sizeof(frame)) == 0);
    invalid.SsidBytes = 33;
    CHECK(AicD80BuildOpenConnect(&invalid, frame, sizeof(frame)) == 0);
    invalid = target;
    invalid.Bssid[0] = 3;
    CHECK(AicD80BuildOpenConnect(&invalid, frame, sizeof(frame)) == 0);
    invalid = target;
    invalid.Channel.Band = 0;
    CHECK(AicD80BuildOpenConnect(&invalid, frame, sizeof(frame)) == 0);
    invalid = target;
    invalid.Vif = 0xFF;
    CHECK(AicD80BuildOpenConnect(&invalid, frame, sizeof(frame)) == 0);
    for (size_t i = 0; i < sizeof(frame); ++i) CHECK(frame[i] == 0xA5);

    CHECK(AicD80ParseConnectCfm(AIC_D80_SM_CONNECT_IND, cfm, 1) == AicD80OtherMessage);
    CHECK(AicD80ParseConnectCfm(AIC_D80_SM_CONNECT_CFM, cfm, 0) == AicD80Truncated);
    CHECK(AicD80ParseConnectCfm(AIC_D80_SM_CONNECT_CFM, cfm, 2) == AicD80Malformed);
    CHECK(AicD80ParseConnectCfm(AIC_D80_SM_CONNECT_CFM, cfm, 1) == AicD80Ok);
    cfm[0] = 1;
    CHECK(AicD80ParseConnectCfm(AIC_D80_SM_CONNECT_CFM, cfm, 1) == AicD80DeviceRejected);

    memcpy(ind + 2, target.Bssid, sizeof(target.Bssid));
    ind[9] = 3; ind[10] = 7; ind[11] = 2;
    ind[14] = 3; ind[16] = 4;
    memcpy(ind + 20, "\x01\x01\x82\x32\x02\x0C\x12", 7);
    ind[822] = 1; ind[824] = 0x3C; ind[825] = 0x14;
    link.StatusCode = 0xA55A;
    CHECK(AicD80ParseOpenConnectInd(AIC_D80_SM_CONNECT_CFM, ind, 852, &target, &link) == AicD80OtherMessage);
    CHECK(AicD80ParseOpenConnectInd(AIC_D80_SM_CONNECT_IND, ind, 851, &target, &link) == AicD80Truncated);
    CHECK(AicD80ParseOpenConnectInd(AIC_D80_SM_CONNECT_IND, ind, 853, &target, &link) == AicD80Malformed);
    ind[9] = 4;
    CHECK(AicD80ParseOpenConnectInd(AIC_D80_SM_CONNECT_IND, ind, 852, &target, &link) == AicD80OtherMessage);
    ind[9] = 3; ind[8] = 1;
    CHECK(AicD80ParseOpenConnectInd(AIC_D80_SM_CONNECT_IND, ind, 852, &target, &link) == AicD80OtherMessage);
    ind[8] = 0; ++ind[7];
    CHECK(AicD80ParseOpenConnectInd(AIC_D80_SM_CONNECT_IND, ind, 852, &target, &link) == AicD80Malformed);
    --ind[7]; ind[824] = 0x50;
    CHECK(AicD80ParseOpenConnectInd(AIC_D80_SM_CONNECT_IND, ind, 852, &target, &link) == AicD80Malformed);
    ind[824] = 0x3C; ind[16] = 0x20; ind[17] = 3; /* 3 + 800 exceeds the shared buffer. */
    CHECK(AicD80ParseOpenConnectInd(AIC_D80_SM_CONNECT_IND, ind, 852, &target, &link) == AicD80Malformed);
    CHECK(link.StatusCode == 0xA55A && link.RequestIes == NULL);
    ind[14] = 0; ind[16] = 0x20; /* Exactly 800 bytes is in bounds. */
    CHECK(AicD80ParseOpenConnectInd(AIC_D80_SM_CONNECT_IND, ind, 852, &target, &link) == AicD80Ok);
    CHECK(link.RequestIeBytes == 0 && link.ResponseIeBytes == 800 && link.ResponseIes == ind + 20);
    ind[14] = 3; ind[16] = 4; ind[17] = 0;
    CHECK(AicD80ParseOpenConnectInd(AIC_D80_SM_CONNECT_IND, ind, 852, &target, &link) == AicD80Ok);
    CHECK(link.StatusCode == 0 && link.ApIndex == 7 && link.ChannelIndex == 2);
    CHECK(link.RequestIeBytes == 3 && link.RequestIes == ind + 20);
    CHECK(link.ResponseIeBytes == 4 && link.ResponseIes == ind + 23);
    memset(ind + 2, 0, 6); /* A failed attempt need not report a usable BSSID. */
    ind[0] = 17;
    CHECK(AicD80ParseOpenConnectInd(AIC_D80_SM_CONNECT_IND, ind, 852, &target, &link) == AicD80DeviceRejected);
    CHECK(link.StatusCode == 17 && link.RequestIes == NULL && link.ResponseIes == NULL);
    puts("D80 open STA connect codec mock passed: golden request, separate acceptance, matched result and bounded IEs.");
    return 0;
}

static int TestOpenEthernetTx(void)
{
    static const uint8_t station[] = {2, 0, 0, 0, 0, 3};
    static const uint8_t expected[] = {
        30, 0, 1, 0x89, 2, 0, 0, 0, 0, 0, 0, 0,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 2, 0, 0, 0, 0, 3, 8, 6,
        1, 0xFF, 1, 7, 0, 0, 0xAB, 0xCD
    };
    uint8_t ethernet[1515] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 2, 0, 0, 0, 0, 3, 8, 6, 0xAB, 0xCD};
    uint8_t output[1537];

    memset(output, 0xA5, sizeof(output));
    CHECK(AicD80BuildOpenEthernetTx(1, 7, 0, station, ethernet, 16, output, sizeof(output)) == 512);
    CHECK(memcmp(output, expected, sizeof(expected)) == 0 && output[512] == 0xA5);
    for (size_t i = sizeof(expected); i < 512; ++i) CHECK(output[i] == 0);
    CHECK(AicD80BuildOpenEthernetTx(1, 7, 1, station, ethernet, 494, output, sizeof(output)) == 512);
    CHECK(output[27] == 0);
    CHECK(AicD80BuildOpenEthernetTx(1, 7, 1, station, ethernet, 495, output, sizeof(output)) == 1024);
    CHECK(AicD80BuildOpenEthernetTx(1, 7, 1, station, ethernet, 1514, output, sizeof(output)) == 1536);
    CHECK(output[1535] == 0 && output[1536] == 0xA5);

    memset(output, 0xA5, sizeof(output));
    CHECK(AicD80BuildOpenEthernetTx(1, 7, 0, station, ethernet, 16, output, 511) == 0);
    CHECK(AicD80BuildOpenEthernetTx(1, 7, 0, station, ethernet, 1515, output, sizeof(output)) == 0);
    CHECK(AicD80BuildOpenEthernetTx(1, 0xFF, 0, station, ethernet, 16, output, sizeof(output)) == 0);
    ethernet[12] = 0x88; ethernet[13] = 0x8E;
    CHECK(AicD80BuildOpenEthernetTx(1, 7, 0, station, ethernet, 16, output, sizeof(output)) == 0);
    ethernet[12] = 8; ethernet[13] = 6; ethernet[11] ^= 1;
    CHECK(AicD80BuildOpenEthernetTx(1, 7, 0, station, ethernet, 16, output, sizeof(output)) == 0);
    for (size_t i = 0; i < sizeof(output); ++i) CHECK(output[i] == 0xA5);
    puts("D80 open Ethernet TX codec mock passed: descriptor bytes, CRC, block boundaries and rejection.");
    return 0;
}

static int TestOpenRxEthernet(void)
{
    static const uint8_t sta[] = {2, 0, 0, 0, 0, 1};
    static const uint8_t ap[] = {2, 0, 0, 0, 0, 2};
    static const uint8_t source[] = {2, 0, 0, 0, 0, 3};
    static const uint8_t llc[] = {0xAA, 0xAA, 3, 0, 0, 0, 8, 6, 0xAB, 0xCD};
    static const uint8_t expected[] = {2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 3, 8, 6, 0xAB, 0xCD};
    static const struct { size_t Offset; uint8_t Flip; } bad[] = {
        {0, 1}, {2, 0x10}, {36, 4}, {37, 1}, {37, 0x20}, {37, 0x40},
        {48, 1}, {48, 2}, {48, 0x20}, {48, 0x40}, {49, 1},
        {60, 0x40}, {61, 1}, {61, 4}, {61, 0x40}, {61, 0x80},
        {65, 1}, {71, 1}, {76, 1}, {82, 1}, {86, 1}
    };
    AIC_D80_OPEN_TARGET target = {{2412, 0}, {2, 0, 0, 0, 0, 2}, {'A'}, 1, 3};
    uint8_t raw[96] = {34}, eth[17], *mpdu = raw + 60;

    raw[37] = 0x60; raw[48] = 0x40; raw[49] = 3;
    mpdu[0] = 8; mpdu[1] = 2;
    memcpy(mpdu + 4, sta, sizeof(sta));
    memcpy(mpdu + 10, ap, sizeof(ap));
    memcpy(mpdu + 16, source, sizeof(source));
    memcpy(mpdu + 24, llc, sizeof(llc));
    memset(eth, 0xA5, sizeof(eth));
    CHECK(AicD80OpenRxEthernet(raw, 94, &target, sta, eth, sizeof(eth)) == sizeof(expected));
    CHECK(memcmp(eth, expected, sizeof(expected)) == 0 && eth[16] == 0xA5);

    memset(eth, 0xA5, sizeof(eth));
    CHECK(AicD80OpenRxEthernet(raw, 94, &target, sta, eth, 15) == 0);
    for (size_t n = 0; n < 94; ++n) CHECK(AicD80OpenRxEthernet(raw, n, &target, sta, eth, sizeof(eth)) == 0);
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        raw[bad[i].Offset] ^= bad[i].Flip;
        CHECK(AicD80OpenRxEthernet(raw, 94, &target, sta, eth, sizeof(eth)) == 0);
        raw[bad[i].Offset] ^= bad[i].Flip;
    }
    for (size_t i = 0; i < sizeof(eth); ++i) CHECK(eth[i] == 0xA5);

    {
        const size_t prefix = 60 + 24 + 8, mpduBytes = 24 + 8 + 1500;
        uint8_t fullRaw[60 + 24 + 8 + 1501], fullEth[1515];

        memcpy(fullRaw, raw, prefix);
        memset(fullRaw + prefix, 0x5A, sizeof(fullRaw) - prefix);
        fullRaw[0] = (uint8_t)mpduBytes;
        fullRaw[1] = (uint8_t)(mpduBytes >> 8);
        memset(fullEth, 0xA5, sizeof(fullEth));
        CHECK(AicD80OpenRxEthernet(fullRaw, sizeof(fullRaw) - 1, &target, sta, fullEth, 1513) == 0);
        ++fullRaw[0];
        CHECK(AicD80OpenRxEthernet(fullRaw, sizeof(fullRaw), &target, sta, fullEth, sizeof(fullEth)) == 0);
        for (size_t i = 0; i < sizeof(fullEth); ++i) CHECK(fullEth[i] == 0xA5);
        --fullRaw[0];
        CHECK(AicD80OpenRxEthernet(fullRaw, sizeof(fullRaw) - 1, &target, sta, fullEth, 1514) == 1514);
        CHECK(memcmp(fullEth, expected, 14) == 0 && fullEth[1513] == 0x5A && fullEth[1514] == 0xA5);
    }

    raw[0] = 36; mpdu[0] = 0x88; mpdu[24] = 0; mpdu[25] = 0;
    memcpy(mpdu + 26, llc, sizeof(llc));
    memset(mpdu + 4, 0xFF, 6);
    CHECK(AicD80OpenRxEthernet(raw, sizeof(raw), &target, sta, eth, sizeof(eth)) == sizeof(expected));
    CHECK(memcmp(eth, mpdu + 4, 6) == 0 && memcmp(eth + 6, expected + 6, 10) == 0);
    mpdu[24] = 0x80;
    CHECK(AicD80OpenRxEthernet(raw, sizeof(raw), &target, sta, eth, sizeof(eth)) == 0);
    puts("D80 open RX Ethernet codec mock passed: exact downlink unicast and QoS broadcast, with fail-closed filtering.");
    return 0;
}

static int TestOpenTargetFromScan(void)
{
    uint8_t p[60] = {0}, *f = p + 12, *ie = f + 36;
    static const uint8_t vendor[][4] = {{0, 0x50, 0xF2, 1}, {0x50, 0x6F, 0x9A, 0x12}, {0, 0x50, 0xF2, 2}};
    AIC_D80_SCAN_RESULT result;
    AIC_D80_OPEN_TARGET target;

    p[0] = 46; p[2] = f[0] = 0x80; p[4] = 0x6C; p[5] = 9; p[8] = 0xFF;
    f[16] = 2; f[21] = 6; f[34] = 1;
    ie[1] = 2; ie[2] = 'A'; ie[3] = 0;
    ie[4] = 221; ie[5] = 4;
    for (size_t i = 0; i < sizeof(vendor) / sizeof(vendor[0]); ++i) {
        memcpy(ie + 6, vendor[i], 4);
        CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, p, sizeof(p), &result) == AicD80Ok);
        CHECK(result.HasSecurityIe == (i < 2));
        CHECK(AicD80OpenTargetFromScan(&result, 1, &target) == (i == 2));
    }
    CHECK(target.SsidBytes == 2 && target.Ssid[0] == 'A' && target.Ssid[1] == 0 && target.Bssid[5] == 6);
    CHECK(target.Channel.FrequencyMhz == 2412 && target.Vif == 1);
    for (unsigned i = 0; i < 2; ++i) {
        ie[4] = i == 0 ? 48 : 68;
        CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, p, sizeof(p), &result) == AicD80Ok);
        CHECK(result.HasSecurityIe && !AicD80OpenTargetFromScan(&result, 2, &target));
    }
    result.HasSecurityIe = 0;
    result.Capability = 0x11;
    CHECK(!AicD80OpenTargetFromScan(&result, 2, &target));
    result.Capability = 0x02;
    CHECK(!AicD80OpenTargetFromScan(&result, 2, &target));
    result.Capability = 0x01; result.VifIndex = 1;
    CHECK(!AicD80OpenTargetFromScan(&result, 2, &target));
    result.VifIndex = 0xFF; result.SsidBytes = 0;
    CHECK(!AicD80OpenTargetFromScan(&result, 2, &target));
    CHECK(target.Vif == 1 && target.SsidBytes == 2);
    return 0;
}

static int TestScanResult(void)
{
    uint8_t p[96] = {0};
    uint8_t copy[45];
    uint8_t *f = p + 12, *ie = f + 36;
    AIC_D80_SCAN_RESULT r;
    size_t n;

    p[0] = 44;
    p[2] = f[0] = 0x80;
    p[4] = 0x3C; p[5] = 0x14; /* 5180 MHz */
    p[6] = 1; p[8] = 0xFF; p[9] = 205;
    f[16] = 2; f[21] = 6;
    f[32] = 100; f[34] = 0x11;
    ie[1] = 3; ie[2] = 'A'; ie[3] = 0; ie[4] = 'B';
    ie[5] = 1; ie[6] = 1; ie[7] = 0x82;
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, p, sizeof(p), &r) == AicD80Ok);
    CHECK(r.FrequencyMhz == 5180 && r.Band == 1 && r.VifIndex == 0xFF && r.RssiDbm == -51);
    CHECK(r.BeaconIntervalTu == 100 && r.Capability == 0x11 && r.Bssid[5] == 6);
    CHECK(r.HasSsid && r.SsidBytes == 3 && r.Ssid[2] == 'B' && r.Ssid[1] == 0 && !r.IsProbeResponse);
    CHECK(r.Ies == ie && r.IeBytes == 8);
    CHECK(r.Frame == f && r.FrameBytes == 44);
    memset(copy, 0xA5, sizeof(copy));
    CHECK(AicD80CopyScanFrame(&r, copy, 43) == 0);
    for (n = 0; n < sizeof(copy); ++n) CHECK(copy[n] == 0xA5);
    CHECK(AicD80CopyScanFrame(&r, copy, 44) == 44);
    CHECK(memcmp(copy, f, 44) == 0 && copy[44] == 0xA5);
    {
        /* Data and diagnostics, result, foreign VIF completion, current VIF completion. */
        uint8_t aggregate[188] = {0};
        AIC_D80_RX_MESSAGE message;
        size_t cursor = 0;
        uint8_t count;
        aggregate[0] = 1; /* ALIGN(1 + 60, 4) = 64. */
        aggregate[64] = 3; aggregate[66] = 0x13;
        aggregate[72] = 68; aggregate[74] = 0x11;
        aggregate[76] = 0x04; aggregate[77] = 0x10; aggregate[82] = 56;
        memcpy(aggregate + 88, p, 56);
        aggregate[144] = aggregate[164] = 15;
        aggregate[146] = aggregate[166] = 0x11;
        aggregate[148] = aggregate[168] = 0x01;
        aggregate[149] = aggregate[169] = 0x10;
        aggregate[154] = aggregate[174] = 3;
        aggregate[160] = 2; /* Unrelated VIF. */
        aggregate[180] = 3; aggregate[182] = 1;
        CHECK(AicD80NextRxMessage(aggregate, sizeof(aggregate), &cursor, &message) == AicD80Ok);
        CHECK(message.FrameOffset == 72 && message.FrameBytes == 72 && cursor == 144);
        CHECK(AicD80ParseScanResult(message.Id, message.Parameters, message.ParameterBytes, &r) == AicD80Ok);
        CHECK(r.Ies == aggregate + 136 && r.IeBytes == 8 && r.RssiDbm == -51);
        CHECK(AicD80NextRxMessage(aggregate, sizeof(aggregate), &cursor, &message) == AicD80Ok && cursor == 164);
        CHECK(AicD80ParseScanCompletion(message.Id, message.Parameters, message.ParameterBytes, 3, &count) == AicD80OtherMessage);
        CHECK(AicD80NextRxMessage(aggregate, sizeof(aggregate), &cursor, &message) == AicD80Ok && cursor == 184);
        CHECK(AicD80ParseScanCompletion(message.Id, message.Parameters, message.ParameterBytes, 3, &count) == AicD80Ok && count == 1);
        CHECK(AicD80NextRxMessage(aggregate, sizeof(aggregate), &cursor, &message) == AicD80EndOfMessages);
        CHECK(cursor == sizeof(aggregate) && message.Parameters == NULL);
        cursor = 0;
        CHECK(AicD80NextRxMessage(aggregate, 143, &cursor, &message) == AicD80Truncated);
        CHECK(cursor == 0 && message.Parameters == NULL);
        aggregate[82] = 57; /* Internal length exceeds the enclosing message. */
        CHECK(AicD80NextRxMessage(aggregate, sizeof(aggregate), &cursor, &message) == AicD80Malformed);
        CHECK(cursor == 0 && message.Parameters == NULL);
    }
    for (n = 0; n < 56; ++n) {
        CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, p, n, &r) == AicD80Truncated);
        CHECK(r.Ies == NULL && !r.HasSsid && r.Frame == NULL && r.FrameBytes == 0);
        CHECK(AicD80CopyScanFrame(&r, copy, sizeof(copy)) == 0);
    }
    CHECK(AicD80ParseScanResult(0x1000, p, sizeof(p), &r) == AicD80OtherMessage);
    f[0] = 0x50;
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, p, sizeof(p), &r) == AicD80Malformed);
    p[2] = 0x50;
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, p, sizeof(p), &r) == AicD80Ok && r.IsProbeResponse);
    CHECK(AicD80CopyScanFrame(&r, copy, sizeof(copy)) == 44 && copy[0] == 0x50);
    f[16] |= 1;
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, p, sizeof(p), &r) == AicD80Malformed);
    f[16] &= 0xFE;
    ie[5] = 0;
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, p, sizeof(p), &r) == AicD80Malformed && r.Ies == NULL);
    ie[5] = 1; ie[6] = 2;
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, p, sizeof(p), &r) == AicD80Malformed);
    p[0] = 38; ie[1] = 0;
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, p, sizeof(p), &r) == AicD80Ok && r.HasSsid && !r.SsidBytes);
    p[0] = 71; ie[1] = 33;
    CHECK(AicD80ParseScanResult(AIC_D80_SCAN_RESULT_IND, p, sizeof(p), &r) == AicD80Malformed);
    puts("D80 scan result mock passed: beacon/probe, binary/hidden SSID, malformed IEs and exact frame copy.");
    return 0;
}

int main(int argc, char **argv)
{
    static const uint8_t readExpected[] = {
        0x10, 0x00, 0x11, 0xD5, 0, 0, 0, 0, 0x00, 0x04, 1, 0, 100, 0, 4, 0,
        0x00, 0x00, 0x50, 0x40
    };
    static const uint8_t writeExpected[] = {
        0x14, 0x00, 0x11, 0x7E, 0, 0, 0, 0, 0x02, 0x04, 1, 0, 100, 0, 8, 0,
        0x58, 0x00, 0x50, 0x40, 0x40, 0, 0, 0
    };
    static const uint8_t blockExpected[] = {
        0x14, 0x04, 0x11, 0x2A, 0, 0, 0, 0, 0x0B, 0x04, 1, 0, 100, 0, 8, 4,
        0x00, 0x00, 0x12, 0x00, 3, 0, 0, 0, 0x40, 0x21, 0x9C
    };
    static const uint8_t maskedExpected[] = {
        0x18, 0x00, 0x11, 0x84, 0, 0, 0, 0, 0x11, 0x04, 1, 0, 100, 0, 12, 0,
        0x58, 0x00, 0x50, 0x40, 0xFF, 0, 0, 0, 0x40, 0, 0, 0
    };
    static const uint8_t startExpected[] = {
        0x14, 0x00, 0x11, 0x7E, 0, 0, 0, 0, 0x0D, 0x04, 1, 0, 100, 0, 8, 0,
        0x00, 0x00, 0x12, 0x00, 1, 0, 0, 0
    };
    static const uint8_t readReply[] = {
        20, 0, 0x11, 0, 1, 4, 0, 0, 0, 0, 8, 0, 0xAD, 0xDE, 0xAD, 0xDE,
        0x00, 0x00, 0x50, 0x40, 0x00, 0x00, 0x07, 0x00
    };
    static const uint8_t blockReply[] = {
        16, 0, 0x91, 0, 0x0C, 4, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0
    };
    static const uint8_t startReply[] = {
        16, 0, 0x11, 0, 0x0E, 4, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0xA5, 0, 0, 0
    };
    static const uint8_t payload[] = {0x40, 0x21, 0x9C};
    uint8_t buffer[AIC_D80_BOOT_MAX_TX + 1], full[AIC_D80_BOOT_CHUNK_SIZE];
    AIC_D80_BOOT_REQUEST req = { AicD80ReadWord, 0x40500000, 0, 0, NULL, 0 };
    AIC_D80_BOOT_REPLY reply;
    AIC_D80_SILICON_INFO silicon;
    AIC_D80_FIRMWARE_UPLOAD upload;
    AIC_D80_BOOT_REQUEST uploadRequest;
    uint8_t uploadImage[2305];
    size_t i;

    CHECK(argc <= 3 || argc == 5);
    CHECK(TestStaAndScanCompletion() == 0);
    CHECK(TestTxPowerV3Codec() == 0);
    CHECK(TestRfCalibCodec() == 0);
    CHECK(TestLmacStartupFrames() == 0);
    CHECK(TestLmacSetup() == 0);
    CHECK(TestPassiveScan() == 0);
    CHECK(TestOpenConnectCodec() == 0);
    CHECK(TestOpenTargetFromScan() == 0);
    CHECK(TestOpenRxEthernet() == 0);
    CHECK(TestOpenEthernetTx() == 0);
    CHECK(TestScanResult() == 0);
    CHECK(TestPatchTable() == 0);
    if (argc >= 2) {
        CHECK(TestPatchTableFile(argv[1], argc == 5 ? argv[3] : NULL,
                                 argc == 5 ? argv[4] : NULL, argc == 5 ? argv[2] : NULL) == 0);
        puts("AIC U02 patch-table C parser passed the staged firmware asset.");
    }
    CHECK(TestFmacPatch(argc >= 3 ? argv[2] : NULL) == 0);
    CHECK(TestFmacBoot(argc >= 3 ? argv[2] : NULL) == 0);
    memset(buffer, 0xAA, sizeof(buffer));
    CHECK(AicD80BuildBootFrame(&req, buffer, 511) == 0 && buffer[0] == 0xAA);
    CHECK(AicD80BuildBootFrame(&req, buffer, sizeof(buffer)) == 512);
    CHECK(memcmp(buffer, readExpected, sizeof(readExpected)) == 0);
    CHECK(IsZero(buffer + sizeof(readExpected), 512 - sizeof(readExpected)) && buffer[512] == 0xAA);
    for (i = 0; i < sizeof(readReply); ++i) {
        CHECK(AicD80ParseBootReply(&req, readReply, i, &reply) == AicD80Truncated);
    }
    CHECK(AicD80ParseBootReply(&req, readReply, sizeof(readReply), &reply) == AicD80Ok);
    CHECK(reply.Word == 0x00070000 && reply.FrameBytes == sizeof(readReply));
    req.Address += 4;
    CHECK(AicD80ParseBootReply(&req, readReply, sizeof(readReply), &reply) == AicD80AddressMismatch);
    CHECK(reply.FrameBytes == 0 && reply.Word == 0);
    memcpy(buffer, readReply, sizeof(readReply));
    buffer[10] = 9;
    CHECK(AicD80ParseBootReply(&req, buffer, sizeof(readReply), &reply) == AicD80Malformed);
    buffer[10] = 4;
    CHECK(AicD80ParseBootReply(&req, buffer, sizeof(readReply), &reply) == AicD80Malformed);
    buffer[2] = 0;
    CHECK(AicD80ParseBootReply(&req, buffer, sizeof(readReply), &reply) == AicD80Malformed);
    memset(buffer, 0, sizeof(buffer));
    CHECK(AicD80ParseBootReply(&req, buffer, sizeof(buffer), &reply) == AicD80EndOfMessages);
    memcpy(buffer, readReply, sizeof(readReply));
    buffer[0] = 21;
    buffer[4] = 9;
    CHECK(AicD80ParseBootReply(&req, buffer, 25, &reply) == AicD80Truncated);
    CHECK(AicD80ParseBootReply(&req, buffer, 28, &reply) == AicD80OtherMessage && reply.FrameBytes == 28);

    req.Command = AicD80WriteWord;
    req.Address = 0x40500058;
    req.Word = 0x40;
    CHECK(AicD80BuildBootFrame(&req, buffer, sizeof(buffer)) == 512);
    CHECK(memcmp(buffer, writeExpected, sizeof(writeExpected)) == 0);
    req.Command = AicD80WriteMasked;
    req.Mask = 0xFF;
    CHECK(AicD80BuildBootFrame(&req, buffer, sizeof(buffer)) == 512);
    CHECK(memcmp(buffer, maskedExpected, sizeof(maskedExpected)) == 0);
    memcpy(buffer, readReply, sizeof(readReply));
    buffer[4] = 0x12;
    buffer[16] = 0x58;
    buffer[20] = 0x40;
    buffer[22] = 0;
    CHECK(AicD80ParseBootReply(&req, buffer, sizeof(readReply), &reply) == AicD80Ok && reply.Word == 0x40);

    req.Command = AicD80WriteBlock;
    req.Address = 0x00120000;
    req.Data = payload;
    req.DataBytes = sizeof(payload);
    memset(buffer, 0xAA, sizeof(buffer));
    CHECK(AicD80BuildBootFrame(&req, buffer, sizeof(buffer)) == AIC_D80_BOOT_MAX_TX);
    CHECK(memcmp(buffer, blockExpected, sizeof(blockExpected)) == 0);
    CHECK(IsZero(buffer + sizeof(blockExpected), AIC_D80_BOOT_MAX_TX - sizeof(blockExpected)));
    CHECK(buffer[AIC_D80_BOOT_MAX_TX] == 0xAA);
    CHECK(AicD80BuildBootFrame(&req, buffer, AIC_D80_BOOT_MAX_TX - 1) == 0);
    req.DataBytes = 0;
    CHECK(AicD80BuildBootFrame(&req, buffer, sizeof(buffer)) == 0);
    req.DataBytes = AIC_D80_BOOT_CHUNK_SIZE + 1;
    CHECK(AicD80BuildBootFrame(&req, buffer, sizeof(buffer)) == 0);
    memset(full, 0xAC, sizeof(full));
    req.Data = full;
    req.DataBytes = sizeof(full);
    CHECK(AicD80BuildBootFrame(&req, buffer, sizeof(buffer)) == AIC_D80_BOOT_MAX_TX);
    CHECK(buffer[20] == 0 && buffer[21] == 4 && memcmp(buffer + 24, full, sizeof(full)) == 0);
    CHECK(IsZero(buffer + 24 + sizeof(full), AIC_D80_BOOT_MAX_TX - 24 - sizeof(full)));
    req.Address = 0xFFFFFFFC;
    CHECK(AicD80BuildBootFrame(&req, buffer, sizeof(buffer)) == 0);
    req.Address = 0x00120000;
    CHECK(AicD80ParseBootReply(&req, blockReply, sizeof(blockReply), &reply) == AicD80Ok);
    CHECK(reply.Word == 0 && reply.FrameBytes == sizeof(blockReply));

    req.Command = AicD80StartApp;
    CHECK(AicD80BuildBootFrame(&req, buffer, sizeof(buffer)) == 512);
    CHECK(memcmp(buffer, startExpected, sizeof(startExpected)) == 0);
    CHECK(AicD80ParseBootReply(&req, startReply, sizeof(startReply), &reply) == AicD80Ok && reply.Word == 0xA5);
    CHECK(AicD80ParseBootReply(&req, blockReply, sizeof(blockReply), &reply) == AicD80OtherMessage);
    CHECK(reply.FrameBytes == sizeof(blockReply));
    req.Address |= 1;
    CHECK(AicD80BuildBootFrame(&req, buffer, sizeof(buffer)) == 0);
    CHECK(!AicD80DecodeSiliconInfo(0, 0, NULL));
    CHECK(AicD80DecodeSiliconInfo(0x00070000U, 0x00000820U, &silicon));
    CHECK(silicon.Revision == 0x07 && silicon.Subrevision == 0x82 && silicon.IsChipIdH == 0);
    CHECK(AicD80SelectFirmware(silicon.Revision, silicon.IsChipIdH) == AicD80FirmwareU02);
    CHECK(AicD80DecodeSiliconInfo(0x00C70000U, 0x00000820U, &silicon));
    CHECK(silicon.Revision == 0x07 && silicon.IsChipIdH == 1);
    CHECK(AicD80SelectFirmware(silicon.Revision, silicon.IsChipIdH) == AicD80FirmwareUnsupported);
    CHECK(AicD80DecodeSiliconInfo(0x00030000U, 0x00000820U, &silicon));
    CHECK(AicD80SelectFirmware(silicon.Revision, silicon.IsChipIdH) == AicD80FirmwareU02);
    CHECK(AicD80DecodeSiliconInfo(0x00010000U, 0x00000820U, &silicon));
    CHECK(AicD80SelectFirmware(silicon.Revision, silicon.IsChipIdH) == AicD80FirmwareUnsupported);
    CHECK(AicD80DecodeSiliconInfo(0x000F0000U, 0x00000820U, &silicon));
    CHECK(AicD80SelectFirmware(silicon.Revision, silicon.IsChipIdH) == AicD80FirmwareUnsupported);
    CHECK(!AicD80DecodeSiliconInfo(0x00020000U, 0x00000820U, &silicon));
    CHECK(AicD80SelectFirmware(0x07, 2) == AicD80FirmwareUnsupported);
    memset(uploadImage, 0x5A, sizeof(uploadImage));
    CHECK(AicD80FirmwareUploadInit(&upload, uploadImage, sizeof(uploadImage), 0x00200000) == AicD80Ok);
    CHECK(AicD80FirmwareUploadInit(&upload, uploadImage, sizeof(uploadImage), 0x00200002) == AicD80BadArgument);
    CHECK(AicD80FirmwareUploadNext(&upload, &uploadRequest) == AicD80BadArgument);
    CHECK(AicD80FirmwareUploadInit(&upload, uploadImage, UINT32_MAX, 4) == AicD80BadArgument);
    CHECK(AicD80FirmwareUploadNext(&upload, &uploadRequest) == AicD80BadArgument);
    CHECK(AicD80FirmwareUploadInit(&upload, uploadImage, sizeof(uploadImage), 0x00200000) == AicD80Ok);
    CHECK(AicD80FirmwareUploadNext(&upload, &uploadRequest) == AicD80Ok);
    CHECK(uploadRequest.Command == AicD80WriteBlock && uploadRequest.Address == 0x00200000 &&
          uploadRequest.Data == uploadImage && uploadRequest.DataBytes == 1024 && upload.PendingBytes == 1024);
    CHECK(AicD80FirmwareUploadNext(&upload, &req) == AicD80BadArgument);
    CHECK(AicD80FirmwareUploadCommit(&upload, AicD80Truncated, &reply) == AicD80Truncated && upload.Offset == 0);
    CHECK(AicD80ParseBootReply(&uploadRequest, blockReply, sizeof(blockReply), &reply) == AicD80Ok);
    reply.Command = AicD80StartApp;
    CHECK(AicD80FirmwareUploadCommit(&upload, AicD80Ok, &reply) == AicD80Malformed && upload.Offset == 0);
    reply.Command = AicD80WriteBlock; reply.Word = 1;
    CHECK(AicD80FirmwareUploadCommit(&upload, AicD80Ok, &reply) == AicD80DeviceRejected && upload.Offset == 0);
    reply.Word = 0;
    CHECK(AicD80FirmwareUploadCommit(&upload, AicD80Ok, &reply) == AicD80Ok && upload.Offset == 1024);
    CHECK(AicD80FirmwareUploadNext(&upload, &uploadRequest) == AicD80Ok);
    CHECK(uploadRequest.Address == 0x00200400 && uploadRequest.DataBytes == 1024 && uploadRequest.Data == uploadImage + 1024);
    CHECK(AicD80ParseBootReply(&uploadRequest, blockReply, sizeof(blockReply), &reply) == AicD80Ok);
    CHECK(AicD80FirmwareUploadCommit(&upload, AicD80Ok, &reply) == AicD80Ok && upload.Offset == 2048);
    CHECK(AicD80FirmwareUploadNext(&upload, &uploadRequest) == AicD80Ok);
    CHECK(uploadRequest.Address == 0x00200800 && uploadRequest.DataBytes == 257 && uploadRequest.Data == uploadImage + 2048);
    CHECK(AicD80ParseBootReply(&uploadRequest, blockReply, sizeof(blockReply), &reply) == AicD80Ok);
    CHECK(AicD80FirmwareUploadCommit(&upload, AicD80Ok, &reply) == AicD80Ok && upload.Offset == sizeof(uploadImage));
    CHECK(AicD80FirmwareUploadNext(&upload, &uploadRequest) == AicD80EndOfMessages);
    puts("AIC8800D80 tests passed: boot frame/CRC vectors, zero padding, bounded confirmations, transfer sizes, silicon decoding and fail-closed U02 selection.");
    return 0;
}
