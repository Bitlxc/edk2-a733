#ifndef AIC_D80_BOOT_PROTOCOL_H
#define AIC_D80_BOOT_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>
#include "aic_d80_ethernet_limits.h"

#define AIC_D80_SDIO_BLOCK_SIZE 512U
#define AIC_D80_BOOT_CHUNK_SIZE 1024U
#define AIC_D80_BOOT_MAX_TX (3U * AIC_D80_SDIO_BLOCK_SIZE)
#define AIC_D80_DBG_BINDING_IND 0x0417U

/* D80 SDIO v3 ROM debug messages. Values describe the on-wire request IDs. */
typedef enum _AIC_D80_REQUEST {
    AicD80ReadWord = 0x0400,
    AicD80WriteWord = 0x0402,
    AicD80WriteBlock = 0x040B,
    AicD80StartApp = 0x040D,
    AicD80WriteMasked = 0x0411
} AIC_D80_REQUEST;

typedef enum _AIC_D80_RESULT {
    AicD80Ok,
    AicD80BadArgument,
    AicD80Truncated,
    AicD80Malformed,
    AicD80OtherMessage,
    AicD80AddressMismatch,
    AicD80DeviceRejected,
    AicD80EndOfMessages
} AIC_D80_RESULT;

/* Use one outstanding boot command. Keep arguments until its confirmation.
 * Word is a write value. Mask is only used for a masked write. Data and
 * DataBytes belong to a block write and must not alias the output buffer.
 * StartApp uses the D80 automatic start mode. */
typedef struct _AIC_D80_BOOT_REQUEST {
    AIC_D80_REQUEST Command;
    uint32_t Address;
    uint32_t Word;
    uint32_t Mask;
    const uint8_t *Data;
    size_t DataBytes;
} AIC_D80_BOOT_REQUEST;

typedef struct _AIC_D80_BOOT_REPLY {
    AIC_D80_REQUEST Command; /* Request the frame was parsed against. */
    uint32_t Address;        /* Echoed address for short read/write confirmations. */
    size_t FrameBytes; /* Includes inter-frame pad, excludes following frames. */
    uint32_t Word;     /* Read value, write echo, block status or app boot status. */
} AIC_D80_BOOT_REPLY;

/* Returns the exact byte count to describe in the write MDL. Invalid requests return zero. */
size_t AicD80BootFrameSize(const AIC_D80_BOOT_REQUEST *Request);

/* Builds a zero-padded FIFO write. Returns the complete CMD53 byte count, or
 * zero on invalid arguments / insufficient capacity. No bus access. */
size_t AicD80BuildBootFrame(const AIC_D80_BOOT_REQUEST *Request, uint8_t *Buffer, size_t Capacity);

/* Parse one RX config frame for the pending request. If a different valid
 * config message arrives, OtherMessage supplies its frame length for skipping.
 * The ROM's start-app status is returned raw; it contains board information.
 * No writes are retried on an unmatched or malformed confirmation. */
AIC_D80_RESULT AicD80ParseBootReply(const AIC_D80_BOOT_REQUEST *Pending,
                                   const uint8_t *Buffer, size_t Length,
                                   AIC_D80_BOOT_REPLY *Reply);

typedef enum _AIC_D80_RUNTIME_COMMAND {
    AicD80RuntimeStackStart = 0x007B,
    AicD80RuntimeFirmwareVersion = 0x0080,
    AicD80RuntimeRfCalib = 0x0069,
    AicD80RuntimeTxPowerV3 = 0x0077,
    AicD80RuntimeGetMac = 0x0073,
    AicD80RuntimeReset = 0x0000,
    AicD80RuntimeVersion = 0x0004
} AIC_D80_RUNTIME_COMMAND;

#define AIC_D80_RUNTIME_FW_VERSION_MAX 63U
#define AIC_D80_RUNTIME_MAC_BYTES 6U

int AicD80IsUnicastMac(const uint8_t Mac[AIC_D80_RUNTIME_MAC_BYTES]);

typedef struct _AIC_D80_RF_CALIB_REPLY {
    uint32_t RxGain24G, RxGain5G, TxGain24G, TxGain5G;
} AIC_D80_RF_CALIB_REPLY;

typedef struct _AIC_D80_RUNTIME_REPLY {
    size_t FrameBytes;
    uint32_t LmacVersion;
    uint32_t PhyVersion1;
    uint32_t PhyVersion2;
    uint32_t Features;
    uint16_t MaxStations;
    uint8_t MaxInterfaces;
    uint8_t Supports5G;
    uint8_t VendorInfo;
    uint8_t FirmwareVersionLength; /* Wire length; can include a terminator. */
    char FirmwareVersion[AIC_D80_RUNTIME_FW_VERSION_MAX + 1U];
    uint8_t MacAddress[AIC_D80_RUNTIME_MAC_BYTES];
    AIC_D80_RF_CALIB_REPLY RfCalib;
} AIC_D80_RUNTIME_REPLY;

/* D80 SDIO, non-TL4 runtime ABI. Stack start uses the D80 normal
 * profile without efuse override or firmware trace redirection. TX power
 * requires AicD80BuildTxPowerV3 with an explicit table instead. */
size_t AicD80BuildRuntimeRequest(AIC_D80_RUNTIME_COMMAND Command, uint8_t *Buffer, size_t Capacity);
/* Reply storage must not overlap the input frame. */
AIC_D80_RESULT AicD80ParseRuntimeReply(AIC_D80_RUNTIME_COMMAND Command,
                                      const uint8_t *Buffer, size_t Length,
                                      AIC_D80_RUNTIME_REPLY *Reply);

/* Locate one matching confirmation in a complete FIFO read. Data and other
 * control frames are walked by their wire lengths, not delivered. */
AIC_D80_RESULT AicD80FindRuntimeReply(AIC_D80_RUNTIME_COMMAND Command,
                                     const uint8_t *Buffer, size_t Length,
                                     size_t *Offset, size_t *FrameBytes);

typedef struct _AIC_D80_RX_MESSAGE {
    uint16_t Id;
    const uint8_t *Parameters; /* Borrowed from the aggregate. */
    size_t ParameterBytes;
    size_t FrameOffset;
    size_t FrameBytes;
} AIC_D80_RX_MESSAGE;

typedef struct _AIC_D80_RX_FRAME {
    const uint8_t *Raw;
    size_t RawBytes; /* Includes hardware header, excludes alignment. */
    uint8_t IsData;
    uint8_t IsMessage;
    AIC_D80_RX_MESSAGE Message;
} AIC_D80_RX_FRAME;

/* Iterate all bounded frames in wire order. Raw is a borrowed SDIO frame,
 * not an Ethernet packet. Cursor advances only on success or terminator. */
AIC_D80_RESULT AicD80NextRxFrame(const uint8_t *Buffer, size_t Length,
                                 size_t *Cursor, AIC_D80_RX_FRAME *Frame);

/* Start Cursor at zero. Return one control message at a time, skipping
 * non-message frames. EndOfMessages consumes the aggregate; malformed input
 * returns no message and leaves Cursor unchanged. Output must not alias input. */
AIC_D80_RESULT AicD80NextRxMessage(const uint8_t *Buffer, size_t Length,
                                   size_t *Cursor, AIC_D80_RX_MESSAGE *Message);

#define AIC_D80_ADD_STA_CFM 0x0007U
#define AIC_D80_MM_START_CFM 0x0003U
#define AIC_D80_MM_RF_CALIB_CFM 0x006AU
#define AIC_D80_ME_CONFIG_CFM 0x1401U
#define AIC_D80_ME_CHAN_CONFIG_CFM 0x1403U
#define AIC_D80_PHY_CONFIG_WORDS 16U
#define AIC_D80_SCAN_START_CFM 0x1001U
#define AIC_D80_SCAN_RESULT_IND 0x1004U
#define AIC_D80_SCAN_CANCEL_CFM 0x100BU
#define AIC_D80_SCAN_MAX_SSID_BYTES 32U
#define AIC_D80_SCAN_MAX_CHANNELS 42U

/* Build MM_ADD_IF_REQ for a non-P2P station using a nonzero unicast MAC.
 * Requires a separately started/configured LMAC before submission.
 * Mac and Buffer must not overlap. */
size_t AicD80BuildAddSta(const uint8_t Mac[AIC_D80_RUNTIME_MAC_BYTES],
                        uint8_t *Buffer, size_t Capacity);

/* These parse demultiplexed messages. Output storage must not alias input.
 * On failure, Vif is 0xFF and ResultCount is zero. A confirmation for a
 * different VIF returns OtherMessage and must not complete a pending scan. */
AIC_D80_RESULT AicD80ParseAddStaReply(uint16_t MessageId, const uint8_t *Parameters,
                                    size_t ParameterBytes, uint8_t *Vif);
AIC_D80_RESULT AicD80ParseScanCompletion(uint16_t MessageId, const uint8_t *Parameters,
                                        size_t ParameterBytes, uint8_t ExpectedVif,
                                        uint8_t *ResultCount);

typedef struct _AIC_D80_SCAN_CHANNEL {
    uint16_t FrequencyMhz;
    uint8_t Band; /* 0 = 2.4 GHz, 1 = 5 GHz. */
} AIC_D80_SCAN_CHANNEL;

int AicD80ValidateScanChannels(const AIC_D80_SCAN_CHANNEL *Channels, size_t Count);

#define AIC_D80_SM_CONNECT_CFM 0x1801U
#define AIC_D80_SM_CONNECT_IND 0x1802U
#define AIC_D80_SM_DISCONNECT_IND 0x1805U
#define AIC_D80_ASSOC_IE_CAPACITY 800U

typedef struct _AIC_D80_OPEN_TARGET {
    AIC_D80_SCAN_CHANNEL Channel;
    uint8_t Bssid[AIC_D80_RUNTIME_MAC_BYTES];
    uint8_t Ssid[AIC_D80_SCAN_MAX_SSID_BYTES];
    uint8_t SsidBytes, Vif;
} AIC_D80_OPEN_TARGET;

typedef struct _AIC_D80_OPEN_LINK {
    uint16_t StatusCode;
    uint8_t ApIndex, ChannelIndex, Qos;
    uint16_t RequestIeBytes, ResponseIeBytes;
    const uint8_t *RequestIes, *ResponseIes;
} AIC_D80_OPEN_LINK;

/* Offline codec for a directed open-system lab association. The owner must
 * separately validate that the BSS is open and initiating radiation on the
 * selected channel is permitted. Target and Buffer must not overlap. */
size_t AicD80BuildOpenConnect(const AIC_D80_OPEN_TARGET *Target, uint8_t *Buffer, size_t Capacity);

/* A successful confirmation only accepts the procedure; the separate
 * indication reports its outcome. On rejection only StatusCode is valid.
 * Other failures do not modify Link. Link must not overlap the inputs.
 * IE views borrow Parameters; they are bounded but not semantically parsed. */
AIC_D80_RESULT AicD80ParseConnectCfm(uint16_t Id, const uint8_t *Parameters, size_t Bytes);
AIC_D80_RESULT AicD80ParseOpenConnectInd(uint16_t Id, const uint8_t *Parameters, size_t Bytes,
                                        const AIC_D80_OPEN_TARGET *Target, AIC_D80_OPEN_LINK *Link);

/* Open STA only; FT/reassociation of this VIF is unsupported. Reason is
 * updated only on success and must not alias the received parameters. */
AIC_D80_RESULT AicD80ParseOpenDisconnectInd(uint16_t Id, const uint8_t *Parameters, size_t Bytes,
                                           uint8_t Vif, uint16_t *Reason);

typedef struct _AIC_D80_MM_START_CONFIG {
    uint32_t PhyWords[AIC_D80_PHY_CONFIG_WORDS];
    uint32_t UapsdTimeoutMs;
    uint16_t LowPowerClockPpm;
} AIC_D80_MM_START_CONFIG;

/* Distinct from MM_SET_STACK_START in the identity handshake. Use PHY
 * words selected for the actual firmware/RF, not a fabricated default. */
size_t AicD80BuildMmStart(const AIC_D80_MM_START_CONFIG *Config,
                         uint8_t *Buffer, size_t Capacity);

/* Offline candidate matching the BSP D80 profile with no crystal trim
 * override or Bluetooth calibration. Does not submit any bus I/O. */
size_t AicD80BuildRfCalib(uint8_t *Buffer, size_t Capacity);

typedef struct _AIC_D80_TX_POWER_V3 {
    int8_t Legacy24G[12], HtVht24G[10], He24G[12];
    int8_t Legacy5G[12], HtVht5G[10], He5G[12];
} AIC_D80_TX_POWER_V3;

/* Offline encoder for an enabled MM_SET_TXPWR_IDX_LVL_REQ v3 table.
 * Values are opaque signed BSP levels, not validated dBm limits. Use
 * only a separately approved board/firmware profile. No bus I/O. */
size_t AicD80BuildTxPowerV3(const AIC_D80_TX_POWER_V3 *Profile, uint8_t *Buffer, size_t Capacity);
/* Addresses are opaque firmware diagnostics, not proof of calibration and
 * not authorized targets for follow-up reads or writes. */
AIC_D80_RESULT AicD80ParseRfCalibReply(uint16_t MessageId, const uint8_t *Parameters,
                                      size_t ParameterBytes, AIC_D80_RF_CALIB_REPLY *Reply);

/* Minimal ME_CONFIG_REQ for passive lab scanning only: 20 MHz, no
 * HT/VHT/HE, power save or antenna diversity. No I/O is performed. */
size_t AicD80BuildPassiveMeConfig(uint16_t TxLifetimeTu, uint8_t *Buffer, size_t Capacity);

/* ME_CHAN_CONFIG_REQ for a receive-only bring-up profile. The caller
 * supplies only allowed channels from its regulatory policy. This must
 * not be used for association or as a substitute for regulatory policy. */
size_t AicD80BuildPassiveChannelConfig(const AIC_D80_SCAN_CHANNEL *Channels,
                                     size_t ChannelCount, uint8_t *Buffer, size_t Capacity);

/* The caller supplies a regulatory-filtered list and a firmware-assigned VIF.
 * No SSIDs, probe IEs, or transmission permitted by this request. Returns
 * the padded CMD53 size, or zero without touching Buffer on invalid input.
 * Channels and Buffer must not overlap. */
size_t AicD80BuildPassiveScan(uint8_t Vif, const AIC_D80_SCAN_CHANNEL *Channels,
                              size_t ChannelCount, uint8_t *Buffer, size_t Capacity);

/* BSP SCANU_CANCEL_REQ applies to the sole outstanding scan. */
size_t AicD80BuildScanCancel(uint8_t *Buffer, size_t Capacity);

typedef struct _AIC_D80_SCAN_RESULT {
    uint16_t FrequencyMhz;
    uint16_t BeaconIntervalTu;
    uint16_t Capability;
    int16_t RssiDbm;
    uint8_t Band;
    uint8_t VifIndex; /* 0xFF means the firmware did not identify a VIF. */
    uint8_t Bssid[6];
    uint8_t Ssid[AIC_D80_SCAN_MAX_SSID_BYTES]; /* Binary SSID, not a string. */
    uint8_t SsidBytes;
    uint8_t HasSsid;
    uint8_t IsProbeResponse;
    uint8_t HasSecurityIe; /* RSN, WAPI, OSEN or legacy WPA advertisement. */
    const uint8_t *Frame; /* Borrowed MAC header, fixed fields and IEs. */
    size_t FrameBytes; /* Firmware-reported length; excludes SDIO/LMAC padding. */
    const uint8_t *Ies; /* Borrows from Parameters; copy before reusing the RX buffer. */
    size_t IeBytes;
} AIC_D80_SCAN_RESULT;

/* Parse one already-demultiplexed LMAC message parameter buffer. Nothing is
 * published on malformed input; result storage must not alias Parameters. */
AIC_D80_RESULT AicD80ParseScanResult(uint16_t MessageId, const uint8_t *Parameters,
                                     size_t ParameterBytes, AIC_D80_SCAN_RESULT *Result);

/* Snapshot an open infrastructure BSS while handling a parsed scan result.
 * This is an advertisement filter, not authentication or TX authorization.
 * The target retains no RX pointer and is unchanged on rejection.
 * Result and Target must not overlap. */
int AicD80OpenTargetFromScan(const AIC_D80_SCAN_RESULT *Result, uint8_t Vif, AIC_D80_OPEN_TARGET *Target);

/* Convert one raw D80 SDIO frame from an established open STA link to
 * Ethernet II. No FCS, reordering, A-MSDU, fragmentation or crypto support.
 * All inputs must be separate from Ethernet. Returns 0 without writing on
 * rejection or short capacity. The caller owns link state and RX ordering. */
size_t AicD80OpenRxEthernet(const uint8_t *Raw, size_t RawBytes, const AIC_D80_OPEN_TARGET *Target,
                            const uint8_t Station[AIC_D80_RUNTIME_MAC_BYTES], uint8_t *Ethernet, size_t Capacity);

/* Encode one best-effort FullMAC SDIO data descriptor and Ethernet payload.
 * The owner supplies the confirmed AP station index, VIF and QoS state.
 * No encryption, control-port frames, I/O or over-the-air confirmation.
 * Inputs and output must not overlap. Returns 0 without writing on rejection. */
size_t AicD80OpenEthernetTxSize(size_t Bytes);
size_t AicD80BuildOpenEthernetTx(uint8_t Vif, uint8_t ApIndex, int Qos,
                                 const uint8_t Station[AIC_D80_RUNTIME_MAC_BYTES],
                                 const uint8_t *Ethernet, size_t Bytes, uint8_t *Buffer, size_t Capacity);

/* Copy a parsed frame while the RX loan is valid. The caller owns Buffer;
 * it must not overlap the RX buffer or Result. No partial copy on failure. */
size_t AicD80CopyScanFrame(const AIC_D80_SCAN_RESULT *Result, uint8_t *Buffer, size_t Capacity);

/* ROM aggregate: find one confirmation, but never ignore a binding request. */
AIC_D80_RESULT AicD80FindBootReply(const AIC_D80_BOOT_REQUEST *Pending,
                                  const uint8_t *Buffer, size_t Length, AIC_D80_BOOT_REPLY *Reply);

#endif
