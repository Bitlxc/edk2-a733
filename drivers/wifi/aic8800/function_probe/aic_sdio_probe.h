#ifndef AIC_SDIO_PROBE_H
#define AIC_SDIO_PROBE_H

#include <ntddk.h>
#include <ntddsd.h>
#include "../boot_protocol/aic_d80_firmware.h"

/* Embed in the future function driver's nonpaged device context, zeroed at creation.
 * Serialize calls with one another and PnP/power transitions. Close the
 * interface before leaving D0; re-open and verify before use after restart. */
typedef struct _AIC_SDIO_PROBE_CONTEXT {
    PDEVICE_OBJECT Pdo; /* Owned by the attached stack while this interface is open. */
    SDBUS_INTERFACE_STANDARD Bus;
    SDBUS_REQUEST_PACKET Scratch;
    WCHAR HardwareIds[128]; /* SD bus supplies one short hardware ID (REG_MULTI_SZ). */
    SDBUS_FUNCTION_TYPE FunctionType;
    ULONG VerifiedManfid;
    UCHAR FunctionNumber;
    BOOLEAN IsOpen;
    BOOLEAN BusManagesIoEnable;
    BOOLEAN StartupUsed;
    const VOID *StartupOwner;
} AIC_SDIO_PROBE_CONTEXT;

typedef enum _AIC_SDIO_PROBE_STAGE {
    AicSdioGetFunctionType = 1,
    AicSdioGetFunctionNumber,
    AicSdioReadFbrInterface,
    AicSdioReadFbrCisLow,
    AicSdioReadFbrCisMid,
    AicSdioReadFbrCisHigh,
    AicSdioCheckCisPointer,
    AicSdioReadFunctionManfid,
    AicSdioReadCommonCisLow,
    AicSdioReadCommonCisMid,
    AicSdioReadCommonCisHigh,
    AicSdioReadCommonManfid,
    AicSdioCheckManfid,
    AicSdioProbeComplete,
    AicSdioGetHardwareIds,
    AicSdioCheckHardwareId
} AIC_SDIO_PROBE_STAGE;

typedef struct _AIC_SDIO_PROBE_RESULT {
    AIC_SDIO_PROBE_STAGE Stage;
    SDBUS_FUNCTION_TYPE FunctionType;
    ULONG CisPointer;
    ULONG LastR5;
    ULONG LastCmd52Address;
    ULONG CommonCisPointer;
    unsigned int Manfid; /* VID in bits 31:16, PID in bits 15:0. */
    UCHAR FunctionNumber;
    UCHAR StandardInterface;  /* Raw FBR byte; includes bits other than interface code. */
    UCHAR ResponseLength;
    BOOLEAN ManfidFromCommonCis;
} AIC_SDIO_PROBE_RESULT;

/* Called with an attached, matching SD child PDO and the next-lower device object.
 * No IO enable management or interrupt callback is requested. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioProbeOpen(_Inout_ AIC_SDIO_PROBE_CONTEXT *Probe,
                         _In_ PDEVICE_OBJECT Pdo,
                         _In_ PDEVICE_OBJECT LowerDevice);

/* Startup-only path. Call after lower START on an exclusively bound D80 F1
 * PDO in D0. Allow sdbus to manage IO_ENA; no IRQ callback is registered.
 * On failure the interface is closed, except when it was already open. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80OpenManaged(_Inout_ AIC_SDIO_PROBE_CONTEXT *Probe,
                              _In_ PDEVICE_OBJECT Pdo,
                              _In_ PDEVICE_OBJECT LowerDevice,
                              _Out_ AIC_SDIO_PROBE_RESULT *Result);

/* Stop/drain I/O and leave the managed session before close. Returns
 * STATUS_DEVICE_BUSY without dereferencing the bus if a managed owner remains.
 * Invoke before forwarding query/remove/surprise-removal.
 * Integration must handle cancel-remove by re-establishing the interface if needed. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioProbeClose(_Inout_ AIC_SDIO_PROBE_CONTEXT *Probe);

/* Normal Windows identity path. Reads the SD bus enumerator's exact hardware
 * ID from the PDO and verifies its SDBUS function type and number. Call after
 * successful lower START_DEVICE, while in D0. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioProbeVerifyPdo(_Inout_ AIC_SDIO_PROBE_CONTEXT *Probe,
                              _In_ UCHAR ExpectedFunction,
                              _Out_ AIC_SDIO_PROBE_RESULT *Result);

/* Raw function-0 CIS diagnostic for a controlled test stack. Windows sdbus
 * reserves most function-0 registers. Use VerifyPdo in an inbox stack.
 * Call only after successful lower START_DEVICE, while in D0. ExpectedFunction
 * must come from the verified binding (1=WLAN, 2=BSP), not an IOCTL argument.
 * The CIS MANFID must match the expected AIC8800D80 function ID. Result
 * identifies the last attempted stage and CMD52 address on failure. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioProbeRead(_Inout_ AIC_SDIO_PROBE_CONTEXT *Probe,
                         _In_ UCHAR ExpectedFunction,
                         _Out_ AIC_SDIO_PROBE_RESULT *Result);

typedef enum _AIC_D80_IO_STAGE {
    AicD80IoValidate = 0,
    AicD80IoBlockSize,
    AicD80IoTxCredits,
    AicD80IoFifo,
    AicD80IoComplete,
    AicD80IoRxStatus,
    AicD80IoRxByteLength,
    AicD80IoVendorF0,
    AicD80IoFunctionMode,
    AicD80IoSetBlockSize,
    AicD80IoPostStartWake
} AIC_D80_IO_STAGE;

typedef struct _AIC_D80_IO_RESULT {
    AIC_D80_IO_STAGE Stage;
    ULONG Argument;       /* SD command argument, when submitted. */
    ULONG LastR5;
    ULONG_PTR BytesTransferred;
    USHORT BlockSize;
    UCHAR ResponseLength;
    UCHAR TxCredits;
} AIC_D80_IO_RESULT;

/* This SD bus property is available after verifying function 1. The query
 * does not enable the function or change the configured block size. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80QueryBlockSize(_Inout_ AIC_SDIO_PROBE_CONTEXT *Probe, _Out_ USHORT *BlockSize);

/* Internal function 1 I/O after identity verification, IO enable and D80
 * initialization by the owning function driver. Calls are serialized in D0.
 * The caller owns a single MDL built with MmBuildMdlForNonPagedPool over exactly
 * AicD80BootFrameSize(Request) bytes. Do not alias request data with the TX MDL.
 * If a FIFO submission fails, delivery is ambiguous. Do not resend blindly. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80SendBootCommand(_Inout_ AIC_SDIO_PROBE_CONTEXT *Probe,
                                  _In_ const AIC_D80_BOOT_REQUEST *Request,
                                  _In_ PMDL Mdl,
                                  _Out_ AIC_D80_IO_RESULT *Result);

typedef struct _AIC_D80_RX_INDICATION {
    ULONG Bytes;
    ULONG LastR5;
    AIC_D80_IO_STAGE Stage;
    UCHAR ResponseLength;
    UCHAR RawStatus;
    UCHAR ByteLengthWords;
    BOOLEAN BlockMode;
} AIC_D80_RX_INDICATION;

/* Observe the next function 1 RX indication without consuming the FIFO.
 * STATUS_NO_MORE_ENTRIES means idle. STATUS_NOT_SUPPORTED with status bit 7
 * set means the owner must handle a soft interrupt and sample again before
 * using any length. Serialize the sample through the matching FIFO read. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80ReadRxIndication(_Inout_ AIC_SDIO_PROBE_CONTEXT *Probe,
                                   _Out_ AIC_D80_RX_INDICATION *Indication);

/* Use the length/mode from the device's RX indication to build the nonpaged
 * receive MDL. The buffer may hold multiple frames. Its owner must dispatch
 * all indications; AicD80ParseBootReply handles one frame at a time. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80ReceiveBootFrames(_Inout_ AIC_SDIO_PROBE_CONTEXT *Probe,
                                    _In_ PMDL Mdl,
                                    _In_ BOOLEAN BlockMode,
                                    _Out_ AIC_D80_IO_RESULT *Result);

/* Runtime startup only. Same D0, function enable, ownership and MDL rules as
 * the ROM path. TX MDL is exactly one block. A preflight failure never
 * submits CMD53; failure after submission invalidates the handshake. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80SendRuntimeCommand(AIC_SDIO_PROBE_CONTEXT *Probe,
                                    AIC_D80_RUNTIME_HANDSHAKE *Handshake, PMDL Mdl,
                                    AIC_D80_IO_RESULT *Result);

/* Use a fresh RX indication under the same serialized ownership. The MDL
 * must match its byte count exactly. NO_MORE_ENTRIES means the read supplied
 * no match; keep waiting within the caller's deadline, without TX replay.
 * For an expired deadline or terminal indication error, the caller aborts. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80ReceiveRuntimeConfirmation(AIC_SDIO_PROBE_CONTEXT *Probe,
                                             AIC_D80_RUNTIME_HANDSHAKE *Handshake,
                                             const AIC_D80_RX_INDICATION *Indication, PMDL Mdl,
                                             AIC_D80_IO_RESULT *Result);

typedef enum _AIC_D80_SCAN_PHASE {
    AicD80ScanIdle = 0, AicD80ScanNeedTx, AicD80ScanAwaitRx, AicD80ScanComplete, AicD80ScanFailed,
    AicD80ScanNeedCancelTx, AicD80ScanAwaitCancel, AicD80ScanCancelled, AicD80ScanCancelledBeforeTx,
    AicD80ScanExpiredBeforeTx
} AIC_D80_SCAN_PHASE;

typedef enum _AIC_D80_CONNECT_PHASE {
    AicD80ConnectIdle = 0, AicD80ConnectNeedTx, AicD80ConnectAwaitCfm,
    AicD80ConnectAwaitInd, AicD80ConnectComplete, AicD80ConnectFailed, AicD80ConnectDisconnected
} AIC_D80_CONNECT_PHASE;

typedef struct _AIC_D80_RUNTIME_D0 {
    AIC_SDIO_PROBE_CONTEXT *Probe; /* Borrowed until Leave. */
    AIC_D80_RUNTIME_HANDSHAKE Handshake;
    ULONGLONG Deadline;
    BOOLEAN OwnsStartup;
    AIC_D80_LMAC_SETUP Lmac;
    AIC_D80_SCAN_PHASE ScanPhase;
    UCHAR FirmwareScanResultCount;
    size_t ScanChannelCount;
    AIC_D80_SCAN_CHANNEL ScanChannels[AIC_D80_SCAN_MAX_CHANNELS];
    AIC_D80_SCAN_RESULT ScanScratch; /* Private to ScanStep; never retains a borrowed RX pointer. */
    AIC_D80_CONNECT_PHASE ConnectPhase;
    AIC_D80_OPEN_TARGET ConnectTarget;
    UCHAR ConnectApIndex, ConnectQos;
} AIC_D80_RUNTIME_D0;

typedef ULONGLONG (*AIC_D80_READ_CLOCK)(PVOID Context);
typedef PMDL (*AIC_D80_GET_RX_MDL)(PVOID Context, ULONG Bytes);

/* Zero-initialize once. The owner serializes these calls at PASSIVE_LEVEL,
 * arms polling only in D0, and quiesces it before Leave/closing the bus.
 * This direct entry is for an externally managed test interface only. A
 * bus-managed startup must use RuntimeTakeRom. Deadline and Clock use the
 * same monotonic units. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80RuntimeEnter(AIC_D80_RUNTIME_D0 *Run, AIC_SDIO_PROBE_CONTEXT *Probe,
                               AIC_D80_FMAC_BOOT *Boot, ULONGLONG Deadline);

/* STATUS_PENDING means schedule another step, not an asynchronous IRP.
 * STATUS_SUCCESS means all startup confirmations were consumed. The RX MDL
 * callback lends an exact-sized nonpaged MDL until this step returns. A
 * deadline cannot cancel an already-running synchronous SD bus request. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80RuntimeStep(AIC_D80_RUNTIME_D0 *Run, PMDL TxMdl,
                              AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                              PVOID Context, AIC_D80_IO_RESULT *Result);

/* Continue under the same exclusive D0 owner, with a new absolute deadline.
 * Enter performs no I/O. Step success identifies the assigned STA VIF only;
 * it does not start a scan. Quiesce before RuntimeLeave. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80LmacEnter(AIC_D80_RUNTIME_D0 *Run, const AIC_D80_PASSIVE_PROFILE *Profile,
                            ULONGLONG Deadline);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80LmacStep(AIC_D80_RUNTIME_D0 *Run, PMDL TxMdl,
                           AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                           PVOID Context, AIC_D80_IO_RESULT *Result);

typedef VOID (*AIC_D80_REPORT_SCAN_RESULT)(PVOID Context, const AIC_D80_SCAN_RESULT *Result);

/* Serialized passive scans. Rearm after completion or cancellation before
 * transmit only, and never after an association attempt. A channel list must
 * be a subset of the configured LMAC profile and is copied on entry.
 * NULL with count zero selects the whole profile.
 * Enter is I/O-free. The report and its Frame/IE views are valid only in the
 * callback; use AicD80CopyScanFrame for deferred delivery. The callback must
 * not modify RX or reenter the SDIO owner. Results remain provisional until
 * Step succeeds; discard them on cancellation or failure. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80ScanEnter(AIC_D80_RUNTIME_D0 *Run, const AIC_D80_SCAN_CHANNEL *Channels,
                            size_t ChannelCount, ULONGLONG Deadline);

/* Call in the serialized D0 worker, not from the bus or a cancel callback.
 * STATUS_PENDING schedules ScanStep with the existing deadline. A terminal
 * STATUS_CANCELLED discards provisional results. No retry after uncertain I/O. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80ScanCancel(AIC_D80_RUNTIME_D0 *Run);

_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80ScanStep(AIC_D80_RUNTIME_D0 *Run, PMDL TxMdl,
                           AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                           AIC_D80_REPORT_SCAN_RESULT Report, PVOID Context, AIC_D80_IO_RESULT *Result);

typedef VOID (*AIC_D80_REPORT_OPEN_LINK)(PVOID Context, const AIC_D80_OPEN_LINK *Link);

/* I/O-free admission after a successful scan. The serialized owner must
 * independently establish that the BSS is open and has an approved active
 * transmit profile before setting OpenTargetApproved. The passive profile
 * and mock confirmation do not constitute approval. At most one submission per D0. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80OpenConnectEnter(AIC_D80_RUNTIME_D0 *Run, const AIC_D80_OPEN_TARGET *Target,
                                   BOOLEAN OpenTargetApproved, ULONGLONG Deadline);

/* Serialized owner only. Cancellation before submission preserves the scan
 * and allows another attempt; after submission the session is terminal. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80OpenConnectCancel(AIC_D80_RUNTIME_D0 *Run);

/* Report borrows Link and its IEs only during this callback. It must not
 * reenter the worker. A validated AP rejection can also be reported (only
 * StatusCode is valid). Local expiry before submission returns to Idle;
 * expiry after submission or uncertain I/O requires a fresh chip reset. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80OpenConnectStep(AIC_D80_RUNTIME_D0 *Run, PMDL TxMdl,
                                  AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                                  AIC_D80_REPORT_OPEN_LINK Report, PVOID Context, AIC_D80_IO_RESULT *Result);

typedef VOID (*AIC_D80_REPORT_RAW_DATA)(PVOID Context, const uint8_t *Frame, size_t Bytes);
typedef VOID (*AIC_D80_REPORT_ETHERNET)(PVOID Context, const uint8_t *Frame, size_t Bytes);

/* Sole post-association RX poll. On a valid aggregate that leaves the link
 * up, ReportData (optional) receives bounded raw frames in wire order, not
 * Ethernet packets. The loan expires on return; do not mutate RX or reenter
 * the worker. A disconnect or failed validation suppresses all data in that
 * aggregate. STATUS_PENDING leaves the link up; SUCCESS emits one Reason.
 * Expiry with no RX consumed or advertised leaves the link intact. Bus or
 * protocol failure, or expiry with RX pending or consumed, invalidates it. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80OpenLinkPoll(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline,
                               AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                               AIC_D80_REPORT_RAW_DATA ReportData,
                               PVOID Context, AIC_D80_IO_RESULT *Result, uint16_t *Reason);

/* Same single RX owner as OpenLinkPoll; choose one entry point per poll.
 * Scratch (at least 1514 bytes) must not alias RX, run state or outputs.
 * A callback borrows it only until return and must not reenter the worker.
 * Unsupported individual MPDUs are dropped without invalidating the link. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80OpenEthernetPoll(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline,
                                   AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetRxMdl,
                                   uint8_t *Scratch, size_t Capacity, AIC_D80_REPORT_ETHERNET Report,
                                   PVOID Context, AIC_D80_IO_RESULT *Result, uint16_t *Reason);

/* Submit one frame under the same serialized D0 owner as RX. TxMdl must
 * describe separate nonpaged storage of AicD80OpenEthernetTxSize(Bytes).
 * STATUS_PENDING means no frame submitted (credits reserved for control).
 * SUCCESS means only FIFO write success. The deadline gates submission;
 * it cannot cancel a started write. A failed write invalidates this link. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80OpenEthernetSend(AIC_D80_RUNTIME_D0 *Run, ULONGLONG Deadline,
                                   AIC_D80_READ_CLOCK Clock, PVOID Context,
                                   const uint8_t *Ethernet, size_t Bytes, PMDL TxMdl,
                                   AIC_D80_IO_RESULT *Result);

/* TRUE hands back an initialized chip that must be reset/reinitialized
 * before a new ROM handoff. This function does not perform the reset. */
_IRQL_requires_(PASSIVE_LEVEL)
BOOLEAN AicSdioD80RuntimeLeave(AIC_D80_RUNTIME_D0 *Run);

/* Fixed operation: CMD52 F0 0xF2 <- 0x7F with RAW=0. Return the raw R5
 * and byte length, without synthesizing the data echo. Only the
 * exclusive platform bus owner may implement it. Do not send this through
 * the child sdbus interface or access controller MMIO behind the bus. */
typedef NTSTATUS (*AIC_D80_CONFIGURE_F0)(PVOID Context, ULONG *R5, UCHAR *ResponseLength);

typedef enum _AIC_D80_ROM_PHASE {
    AicD80RomInactive = 0,
    AicD80RomBootSession,
    AicD80RomIdentitySession,
    AicD80RomIdentityConfirmed,
    AicD80RomIdentityFailed
} AIC_D80_ROM_PHASE;

typedef struct _AIC_D80_ROM_D0 {
    AIC_SDIO_PROBE_CONTEXT *Probe;
    AIC_D80_CONFIGURE_F0 ConfigureF0;
    PVOID F0Context;
    AIC_D80_U02_ASSETS Assets;
    AIC_D80_PATCH_SETTINGS Settings;
    AIC_D80_SILICON_INFO Silicon;
    AIC_D80_U02_BOOT Boot;
    AIC_D80_BOOT_REQUEST Request;
    AIC_D80_RX_INDICATION RxIndication;
    AIC_D80_BOOT_REPLY Reply;
    ULONGLONG DeadlineUs;
    ULONGLONG ModeReadyUs;
    AIC_D80_ROM_PHASE Phase;
    ULONG ChipIdWord;
    ULONG SubrevisionWord;
    UCHAR IdentityReads;
    BOOLEAN FunctionModeSet;
    BOOLEAN PreIdWriteConfirmed;
    BOOLEAN AwaitingReply;
    BOOLEAN PostStartComplete;
} AIC_D80_ROM_D0;

typedef enum _AIC_D80_ROM_F0_PAD_SETUP {
    AicD80RomF0PadUnknown = 0,
    AicD80RomF0PadNotRequired,
    AicD80RomF0PadRequired
} AIC_D80_ROM_F0_PAD_SETUP;

/* Same serialized D0 ownership as RuntimeStep. Clock and deadline are in
 * monotonic microseconds. The caller lends exact-length MDLs for each step.
 * On STATUS_PENDING, WaitUs is the minimum delay (zero for normal polling).
 * Enter requires the exclusive, verified bus-managed interface, a live F0
 * provider, and evidence that no optional F0 pad writes are needed. The
 * provider is borrowed for the ROM session and called at PASSIVE_LEVEL.
 * Asset buffers must be digest-verified and remain live and immutable.
 * On RomStep success, BSP post-start handling is still required before
 * transferring ownership to runtime.
 * An interface admits only one session. Before retry, the platform owner
 * must drain, close, reset the device, and reopen. Close alone is not reset. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80RomEnter(AIC_D80_ROM_D0 *Run, AIC_SDIO_PROBE_CONTEXT *Probe,
                            AIC_D80_CONFIGURE_F0 ConfigureF0, PVOID F0Context,
                            AIC_D80_ROM_F0_PAD_SETUP F0PadSetup,
                            const AIC_D80_U02_ASSETS *Assets,
                            const AIC_D80_PATCH_SETTINGS *Settings, ULONGLONG DeadlineUs);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80RomStep(AIC_D80_ROM_D0 *Run, AIC_D80_READ_CLOCK Clock,
                           AIC_D80_GET_RX_MDL GetTxMdl, AIC_D80_GET_RX_MDL GetRxMdl,
                           PVOID Context, ULONG *WaitUs, AIC_D80_IO_RESULT *Result);

/* Same admission, clock and MDL rules, but no assets or download. This is
 * not read-only: it performs F0/F1 setup and the confirmed pre-ID ROM write.
 * On IdentityStep success, both raw words and decoded fields are available
 * until Leave. Success confirms the exchange, not firmware compatibility.
 * Further polls issue no I/O; full startup still requires a fresh session. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80RomIdentityEnter(AIC_D80_ROM_D0 *Run, AIC_SDIO_PROBE_CONTEXT *Probe,
                                    AIC_D80_CONFIGURE_F0 ConfigureF0, PVOID F0Context,
                                    AIC_D80_ROM_F0_PAD_SETUP F0PadSetup, ULONGLONG DeadlineUs);
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80RomIdentityStep(AIC_D80_ROM_D0 *Run, AIC_D80_READ_CLOCK Clock,
                                   AIC_D80_GET_RX_MDL GetTxMdl, AIC_D80_GET_RX_MDL GetRxMdl,
                                   PVOID Context, ULONG *WaitUs, AIC_D80_IO_RESULT *Result);
_IRQL_requires_(PASSIVE_LEVEL)
BOOLEAN AicSdioD80RomLeave(AIC_D80_ROM_D0 *Run);

/* Pinned SDIO power-control profile. Only a confirmed, successful F1 wake
 * write permits handoff. A failed or uncertain write is never replayed. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80RomPostStart(AIC_D80_ROM_D0 *Run, AIC_D80_READ_CLOCK Clock,
                               PVOID Context, AIC_D80_IO_RESULT *Result);

/* Transfer the verified bus and the reset obligation to Runtime. The owner
 * must complete RomPostStart before calling and serialize this
 * with both pollers. On failure, ownership stays with Rom. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80RuntimeTakeRom(AIC_D80_RUNTIME_D0 *Runtime, AIC_D80_ROM_D0 *Rom,
                                 ULONGLONG Deadline);

/* Managed startup after ROM confirmation and RomPostStart.
 * Power is optional only if the board policy explicitly permits its omission.
 * Both deadlines use Clock units. Pass the same LMAC profile and deadline
 * throughout the sequence. A terminal error ends this session; leave the
 * recorded owner, then reset/close/reopen through the platform owner. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80StartupTakeRom(AIC_D80_RUNTIME_D0 *Runtime, AIC_D80_ROM_D0 *Rom,
                                 const AIC_D80_RUNTIME_POWER_PROFILE *Power,
                                 ULONGLONG RuntimeDeadline);

/* PENDING asks the caller to schedule another poll. SUCCESS means the
 * firmware assigned a STA VIF, not that Windows has started WiFiCx. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80StartupStep(AIC_D80_RUNTIME_D0 *Run, const AIC_D80_PASSIVE_PROFILE *LmacProfile,
                              ULONGLONG LmacDeadline, PMDL TxMdl, AIC_D80_READ_CLOCK Clock,
                              AIC_D80_GET_RX_MDL GetRxMdl, PVOID Context, AIC_D80_IO_RESULT *Result);

/* Serialized D0 startup poll. Begin with RomEnter on an exclusive, verified
 * F1 session and zeroed Runtime storage. Pass immutable configuration and
 * absolute monotonic microsecond deadlines on each call. STATUS_PENDING
 * schedules another poll after at least WaitUs. The caller must leave the
 * current owner on failure; after success, stop/join any workers first. */
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicSdioD80PollStartup(AIC_D80_ROM_D0 *Rom, AIC_D80_RUNTIME_D0 *Runtime,
                              const AIC_D80_RUNTIME_POWER_PROFILE *Power, ULONGLONG RuntimeDeadline,
                              const AIC_D80_PASSIVE_PROFILE *LmacProfile, ULONGLONG LmacDeadline,
                              AIC_D80_READ_CLOCK Clock, AIC_D80_GET_RX_MDL GetTxMdl,
                              AIC_D80_GET_RX_MDL GetRxMdl, PVOID Context, ULONG *WaitUs,
                              AIC_D80_IO_RESULT *Result);

#endif
