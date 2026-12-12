#ifndef AIC_D80_FIRMWARE_H
#define AIC_D80_FIRMWARE_H

#include <stdint.h>
#include "aic_d80_boot.h"

typedef struct _AIC_D80_SILICON_INFO {
    uint8_t Revision;
    uint8_t Subrevision;
    uint8_t IsChipIdH;
} AIC_D80_SILICON_INFO;

#define AIC_D80_PATCH_TABLE_MAX_RECORDS 64U
#define AIC_D80_PATCH_TABLE_NAME_BYTES 16U

typedef enum _AIC_D80_PATCH_TYPE {
    AicD80PatchInfo = 0,
    AicD80PatchTrap = 1,
    AicD80PatchB4 = 2,
    AicD80PatchBtMode = 3,
    AicD80PatchPowerOn = 4,
    AicD80PatchAf = 5,
    AicD80PatchVersion = 6
} AIC_D80_PATCH_TYPE;

typedef struct _AIC_D80_PATCH_TABLE {
    const uint8_t *Buffer;
    size_t BufferBytes;
    uint32_t RecordCount;
} AIC_D80_PATCH_TABLE;

typedef struct _AIC_D80_PATCH_RECORD {
    const uint8_t *Name; /* Fixed-width 16-byte field in the source image. */
    AIC_D80_PATCH_TYPE Type;
    uint32_t PairCount;
    const uint8_t *Pairs; /* PairCount little-endian {address,value} pairs. */
} AIC_D80_PATCH_RECORD;

typedef struct _AIC_D80_PATCH_INFO {
    uint32_t AdidInfoAddress;
    uint32_t AdidAddress;
    uint32_t PatchInfoAddress;
    uint32_t PatchAddress;
    uint32_t ResetAddress;
    uint32_t ResetValue;
    uint32_t AdidFlagAddress;
    uint32_t AdidFlag;
    uint32_t ExtendedPatchCountAddress;
    uint32_t ExtendedPatchCount;
    const uint8_t *ExtendedPatchPairs; /* ExtendedPatchCount little-endian {id,address}. */
} AIC_D80_PATCH_INFO;

typedef enum _AIC_D80_FIRMWARE_VARIANT {
    AicD80FirmwareUnsupported = 0,
    AicD80FirmwareU02 = 1
} AIC_D80_FIRMWARE_VARIANT;

/* Decode the two debug-memory words returned by reads at 0x40500000 and 0x4. */
int AicD80DecodeSiliconInfo(uint32_t ChipIdWord, uint32_t SubrevisionWord,
                            AIC_D80_SILICON_INFO *Info);

/* This source tree carries only ordinary U02 blobs. Fail closed for H, U01,
 * U04, and unknown silicon until their complete matching assets are present. */
AIC_D80_FIRMWARE_VARIANT AicD80SelectFirmware(uint8_t Revision, uint8_t IsChipIdH);

/* Parse the fixed-width AICBT_PT_TAG record table without allocation or
 * unaligned casts. Views borrow Buffer, which must remain alive. */
AIC_D80_RESULT AicD80PatchTableOpen(const uint8_t *Buffer, size_t BufferBytes,
                                    AIC_D80_PATCH_TABLE *Table);
AIC_D80_RESULT AicD80PatchTableGetRecord(const AIC_D80_PATCH_TABLE *Table,
                                         uint32_t Index,
                                         AIC_D80_PATCH_RECORD *Record);
AIC_D80_RESULT AicD80PatchTableGetInfo(const AIC_D80_PATCH_TABLE *Table,
                                       AIC_D80_PATCH_INFO *Info);

typedef struct _AIC_D80_PATCH_SETTINGS {
    int32_t HwInfo;
    uint32_t BtMode;
    uint32_t BtPort;
    uint32_t UartBaud;
    uint32_t UartFlowControl;
    uint32_t LowPowerMode;
    uint32_t TxPowerLevel;
} AIC_D80_PATCH_SETTINGS;

typedef struct _AIC_D80_PATCH_WRITE_ITERATOR {
    AIC_D80_PATCH_TABLE Table;
    AIC_D80_PATCH_SETTINGS Settings;
    uint32_t RecordIndex;
    uint32_t PairIndex;
    uint32_t CurrentPairCount;
    AIC_D80_PATCH_TYPE CurrentType;
    uint32_t PendingAddress;
    uint32_t PendingValue;
    uint8_t CurrentLoaded;
    uint8_t Pending;
} AIC_D80_PATCH_WRITE_ITERATOR;

typedef struct _AIC_D80_PATCH_WRITE {
    AIC_D80_BOOT_REQUEST Request;
    uint32_t DelayAfterMicroseconds;
} AIC_D80_PATCH_WRITE;

/* Prepare vendor patch-table memory writes. INFO and VERSION records are
 * metadata and are skipped. BT_MODE values are injected from explicit caller
 * settings; PWRON's final write carries the required 500-us post-write delay. */
AIC_D80_RESULT AicD80PatchWriteIteratorInit(AIC_D80_PATCH_WRITE_ITERATOR *Iterator,
                                            const AIC_D80_PATCH_TABLE *Table,
                                            const AIC_D80_PATCH_SETTINGS *Settings);
AIC_D80_RESULT AicD80PatchWriteIteratorNext(AIC_D80_PATCH_WRITE_ITERATOR *Iterator,
                                            AIC_D80_PATCH_WRITE *Write);
AIC_D80_RESULT AicD80PatchWriteIteratorCommit(AIC_D80_PATCH_WRITE_ITERATOR *Iterator,
                                              AIC_D80_RESULT ParseResult,
                                              const AIC_D80_BOOT_REPLY *Reply);

typedef struct _AIC_D80_FIRMWARE_UPLOAD {
    const uint8_t *Image;
    size_t ImageBytes;
    size_t Offset;
    size_t PendingBytes;
    uint32_t BaseAddress;
} AIC_D80_FIRMWARE_UPLOAD;

/* Initialize a bounded image transfer. Base address must be word aligned and
 * the complete image must fit in the 32-bit D80 address space. */
AIC_D80_RESULT AicD80FirmwareUploadInit(AIC_D80_FIRMWARE_UPLOAD *Upload,
                                        const uint8_t *Image, size_t ImageBytes,
                                        uint32_t BaseAddress);

/* Prepare one <=1024-byte block request. Exactly one request may be pending.
 * The caller must not advance until the matching ROM confirmation succeeds. */
AIC_D80_RESULT AicD80FirmwareUploadNext(AIC_D80_FIRMWARE_UPLOAD *Upload,
                                        AIC_D80_BOOT_REQUEST *Request);

/* Commit only a parsed, successful WriteBlock confirmation for the pending
 * chunk. Failed/ambiguous I/O leaves the upload blocked; restart chip setup
 * rather than blindly resending a possibly delivered FIFO write. */
AIC_D80_RESULT AicD80FirmwareUploadCommit(AIC_D80_FIRMWARE_UPLOAD *Upload,
                                          AIC_D80_RESULT ParseResult,
                                          const AIC_D80_BOOT_REPLY *Reply);

typedef struct _AIC_D80_BT_BOOT {
    AIC_D80_FIRMWARE_UPLOAD Adid;
    AIC_D80_FIRMWARE_UPLOAD Patch;
    AIC_D80_PATCH_WRITE_ITERATOR Writes;
    uint64_t ConfirmedAtUs;
    uint32_t DelayUs;
    uint8_t Stage;
    uint8_t Pending;
} AIC_D80_BT_BOOT;

/* Ordinary U02 only. Caller supplies immutable, digest-verified assets and
 * explicit board settings after the earlier BSP setup. No device I/O here. */
AIC_D80_RESULT AicD80BtBootInit(AIC_D80_BT_BOOT *Boot, const AIC_D80_SILICON_INFO *Silicon,
                                const uint8_t *Adid, size_t AdidBytes,
                                const uint8_t *Patch, size_t PatchBytes,
                                const uint8_t *Table, size_t TableBytes,
                                const AIC_D80_PATCH_SETTINGS *Settings);
/* On Ok with a nonzero WaitUs, no request is produced. Sample the same
 * monotonic clock for Next and Commit, in microseconds. EndOfMessages means
 * ADID, BT patch and table writes are confirmed; FMAC is a separate phase. */
AIC_D80_RESULT AicD80BtBootNext(AIC_D80_BT_BOOT *Boot, uint64_t NowUs,
                                AIC_D80_BOOT_REQUEST *Request, uint32_t *WaitUs);
/* Commit a matching parsed confirmation or a terminal failure. After
 * failure, reset/reinitialize the chip before starting a new sequence. */
AIC_D80_RESULT AicD80BtBootCommit(AIC_D80_BT_BOOT *Boot, uint64_t NowUs,
                                  AIC_D80_RESULT ParseResult, const AIC_D80_BOOT_REPLY *Reply);

typedef struct _AIC_D80_FMAC_PATCH {
    uint8_t Step;
    uint8_t Active;
    uint8_t Pending;
} AIC_D80_FMAC_PATCH;

/* Staged ordinary U02 FMAC image, SDIO AMSDU pair only. Call after a
 * confirmed upload at 0x00120000, before Wi-Fi system config. Validate all
 * four readbacks before generating a write. Pass the terminal parse result
 * to Commit (skip unrelated RX frames first). Failure invalidates the run:
 * reset the chip out of band before reinitializing. This does not start FMAC. */
AIC_D80_RESULT AicD80FmacPatchInit(AIC_D80_FMAC_PATCH *Patch,
                                    const AIC_D80_SILICON_INFO *Silicon);
AIC_D80_RESULT AicD80FmacPatchNext(AIC_D80_FMAC_PATCH *Patch,
                                    AIC_D80_BOOT_REQUEST *Request);
AIC_D80_RESULT AicD80FmacPatchCommit(AIC_D80_FMAC_PATCH *Patch,
                                      AIC_D80_RESULT ParseResult,
                                      const AIC_D80_BOOT_REPLY *Reply);

typedef enum _AIC_D80_FMAC_PHASE {
    AicD80FmacInvalid = 0,
    AicD80FmacUploading,
    AicD80FmacPatching,
    AicD80FmacStarting,
    AicD80FmacAwaitingRuntime,
    AicD80FmacRuntimeTaken,
    AicD80FmacFailed
} AIC_D80_FMAC_PHASE;

typedef struct _AIC_D80_FMAC_BOOT {
    AIC_D80_FIRMWARE_UPLOAD Upload;
    AIC_D80_FMAC_PATCH Patch;
    AIC_D80_FMAC_PHASE Phase;
    uint32_t RomBootStatus; /* Meaningful in AwaitingRuntime and RuntimeTaken. */
    uint8_t Pending;
} AIC_D80_FMAC_BOOT;

/* ROM phase only, following completed BSP/BT prerequisites. Caller owns
 * serialization, reset, and immutable storage for the SHA-256-verified image.
 * Init verifies its size/layout (not its digest) before offering any write.
 * Only the pinned SDIO profile without OOB is supported. */
AIC_D80_RESULT AicD80FmacBootInit(AIC_D80_FMAC_BOOT *Boot,
                                   const AIC_D80_SILICON_INFO *Silicon,
                                   const uint8_t *Image, size_t ImageBytes);
/* EndOfMessages means ROM phase complete, not WLAN readiness. */
AIC_D80_RESULT AicD80FmacBootNext(AIC_D80_FMAC_BOOT *Boot,
                                   AIC_D80_BOOT_REQUEST *Request);
/* Keep the exact request for reply parsing. Call only with a matching parsed
 * reply or final I/O/parse failure (skip unrelated frames before calling).
 * Final failure poisons the run; only reinitialize after out-of-band reset. */
AIC_D80_RESULT AicD80FmacBootCommit(AIC_D80_FMAC_BOOT *Boot,
                                     AIC_D80_RESULT ParseResult,
                                     const AIC_D80_BOOT_REPLY *Reply);

typedef struct _AIC_D80_IMAGE_VIEW {
    const uint8_t *Data;
    size_t Bytes;
} AIC_D80_IMAGE_VIEW;

typedef struct _AIC_D80_U02_ASSETS {
    AIC_D80_IMAGE_VIEW Adid, BtPatch, PatchTable, Fmac;
} AIC_D80_U02_ASSETS;

typedef enum _AIC_D80_U02_PHASE {
    AicD80U02Invalid = 0,
    AicD80U02Coexistence,
    AicD80U02Fmac,
    AicD80U02RomConfirmed,
    AicD80U02Failed
} AIC_D80_U02_PHASE;

typedef struct _AIC_D80_U02_BOOT {
    AIC_D80_BT_BOOT Bt;
    AIC_D80_FMAC_BOOT Fmac;
    AIC_D80_U02_PHASE Phase;
} AIC_D80_U02_BOOT;

/* After platform/BSP setup. All four assets must already be hash-verified
 * and remain immutable. Init checks both stages before issuing any write. */
AIC_D80_RESULT AicD80U02BootInit(AIC_D80_U02_BOOT *Boot, const AIC_D80_SILICON_INFO *Silicon,
                                 const AIC_D80_U02_ASSETS *Assets, const AIC_D80_PATCH_SETTINGS *Settings);
/* On Ok, either a request or a nonzero delay is returned, never both.
 * RomConfirmed permits the one-shot Fmac runtime handoff only after any
 * required BSP post-start work. It does not indicate WLAN readiness. */
AIC_D80_RESULT AicD80U02BootNext(AIC_D80_U02_BOOT *Boot, uint64_t NowUs,
                                 AIC_D80_BOOT_REQUEST *Request, uint32_t *WaitUs);
/* Pass a parsed matching reply or terminal error. A failed run is not
 * resumable: perform out-of-band reset before reinitializing. */
AIC_D80_RESULT AicD80U02BootCommit(AIC_D80_U02_BOOT *Boot, uint64_t NowUs,
                                   AIC_D80_RESULT ParseResult, const AIC_D80_BOOT_REPLY *Reply);

typedef enum _AIC_D80_RUNTIME_PHASE {
    AicD80RuntimeInvalid = 0,
    AicD80RuntimeNeedStackStart,
    AicD80RuntimeNeedFirmwareVersion,
    AicD80RuntimeNeedTxPower,
    AicD80RuntimeNeedRfCalib,
    AicD80RuntimeNeedMac,
    AicD80RuntimeNeedReset,
    AicD80RuntimeNeedVersion,
    AicD80RuntimeControlConfirmed,
    AicD80RuntimeFailed
} AIC_D80_RUNTIME_PHASE;

typedef struct _AIC_D80_RUNTIME_POWER_PROFILE {
    AIC_D80_TX_POWER_V3 Table;
    char FirmwareVersion[AIC_D80_RUNTIME_FW_VERSION_MAX];
    uint8_t FirmwareVersionLength;
    uint8_t VendorInfo;
} AIC_D80_RUNTIME_POWER_PROFILE;

typedef struct _AIC_D80_RUNTIME_HANDSHAKE {
    AIC_D80_RUNTIME_PHASE Phase;
    AIC_D80_RUNTIME_REPLY Stack;
    AIC_D80_RUNTIME_REPLY Firmware;
    AIC_D80_RUNTIME_REPLY Rf;
    AIC_D80_RUNTIME_REPLY Identity;
    AIC_D80_RUNTIME_REPLY Version;
    uint8_t Pending;
    uint8_t LmacTaken;
    AIC_D80_RUNTIME_POWER_PROFILE Power;
} AIC_D80_RUNTIME_HANDSHAKE;

/* Take the completed ROM phase once. Before starting runtime traffic the
 * caller must complete any conditional BSP post-start steps and acquire
 * exclusive runtime SDIO ownership. No bus I/O is performed here. */
AIC_D80_RESULT AicD80RuntimeBegin(AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                  AIC_D80_FMAC_BOOT *Boot);
/* Prototype only. Copy a separately validated profile once before any TX.
 * Match the exact firmware version wire bytes (including NUL if counted)
 * and vendor-info byte. This does not prove profile suitability or that
 * the firmware uses the modeled empty confirmation. */
AIC_D80_RESULT AicD80RuntimeSetTxPower(AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                      const AIC_D80_RUNTIME_POWER_PROFILE *Profile);
AIC_D80_RESULT AicD80RuntimeNext(AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                 uint8_t *Buffer, size_t Capacity, size_t *FrameBytes);
/* Consume one RX config frame. OtherMessage supplies a checked skip length;
 * EndOfMessages is a padding marker, not success. For terminal transport
 * failure/no matching reply by deadline, call AicD80RuntimeAbort. */
AIC_D80_RESULT AicD80RuntimeAccept(AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                   const uint8_t *Buffer, size_t Length, size_t *FrameBytes);
/* Startup only: examine a complete FIFO aggregate for the one pending
 * confirmation. Other traffic is not delivered. No match leaves it pending;
 * malformed or truncated aggregates fail the handshake without advancing. */
AIC_D80_RESULT AicD80RuntimeAcceptAggregate(AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                            const uint8_t *Buffer, size_t Length);
void AicD80RuntimeAbort(AIC_D80_RUNTIME_HANDSHAKE *Handshake);

typedef enum _AIC_D80_LMAC_PHASE {
    AicD80LmacInvalid = 0,
    AicD80LmacNeedMe,
    AicD80LmacNeedChannels,
    AicD80LmacNeedStart,
    AicD80LmacNeedSta,
    AicD80LmacStaConfirmed,
    AicD80LmacFailed
} AIC_D80_LMAC_PHASE;

typedef struct _AIC_D80_PASSIVE_PROFILE {
    uint32_t PhyVersion1, PhyVersion2;
    AIC_D80_MM_START_CONFIG Start;
    uint16_t TxLifetimeTu;
    uint8_t ChannelCount;
    AIC_D80_SCAN_CHANNEL Channels[AIC_D80_SCAN_MAX_CHANNELS];
} AIC_D80_PASSIVE_PROFILE;

typedef struct _AIC_D80_LMAC_SETUP {
    AIC_D80_LMAC_PHASE Phase;
    AIC_D80_PASSIVE_PROFILE Profile;
    uint8_t Mac[AIC_D80_RUNTIME_MAC_BYTES];
    uint8_t MaxInterfaces, Vif, Pending;
} AIC_D80_LMAC_SETUP;

/* Candidate passive lab protocol only. Zero-init Setup once per device
 * reset, and keep exclusive serialized FIFO ownership throughout. Profile
 * must have an independently validated PHY configuration and allowed channels.
 * On successful entry the identity handoff is consumed and the profile is
 * copied; a PHY version match alone does not validate it. */
AIC_D80_RESULT AicD80LmacBegin(AIC_D80_LMAC_SETUP *Setup, AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                               const AIC_D80_PASSIVE_PROFILE *Profile);
/* Next marks the request outstanding before the caller submits it. Abort on
 * ambiguous submission, timeout or other terminal transport error; do not replay. */
AIC_D80_RESULT AicD80LmacNext(AIC_D80_LMAC_SETUP *Setup, uint8_t *Buffer, size_t Capacity,
                              size_t *FrameBytes);
/* Examine the whole aggregate before committing. OtherMessage leaves the
 * current request pending. StaConfirmed exposes Vif, but does not imply scan readiness on hardware. */
AIC_D80_RESULT AicD80LmacAcceptAggregate(AIC_D80_LMAC_SETUP *Setup, const uint8_t *Buffer, size_t Length);
void AicD80LmacAbort(AIC_D80_LMAC_SETUP *Setup);

#endif
