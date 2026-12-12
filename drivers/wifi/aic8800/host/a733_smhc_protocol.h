#ifndef A733_SMHC_PROTOCOL_H
#define A733_SMHC_PROTOCOL_H

/*
 * Portable A733 SMHC command/status encoding helpers.
 *
 * The bit positions below are cross-checked against this project's A733
 * SMHC0 firmware driver (SunxiMmcDxe.c). Keep this header free of WDK types so
 * the encoding can be unit-tested on the build host.
 */

#define A733_SMHC_CMD_INDEX_MASK       0x0000003FUL
#define A733_SMHC_CMD_RESP_EXPIRE      (1UL << 6)
#define A733_SMHC_CMD_LONG_RESPONSE    (1UL << 7)
#define A733_SMHC_CMD_CHECK_CRC        (1UL << 8)
#define A733_SMHC_CMD_DATA_EXPIRE      (1UL << 9)
#define A733_SMHC_CMD_WRITE            (1UL << 10)
#define A733_SMHC_CMD_AUTO_STOP        (1UL << 12)
#define A733_SMHC_CMD_WAIT_PRE_OVER    (1UL << 13)
#define A733_SMHC_CMD_SEND_INIT        (1UL << 15)
#define A733_SMHC_CMD_UPDATE_CLOCK     (1UL << 21)
#define A733_SMHC_CMD_START            (1UL << 31)

#define A733_SMHC_RINT_RESP_ERROR      (1UL << 1)
#define A733_SMHC_RINT_COMMAND_DONE    (1UL << 2)
#define A733_SMHC_RINT_DATA_OVER       (1UL << 3)
#define A733_SMHC_RINT_TX_REQUEST      (1UL << 4)
#define A733_SMHC_RINT_RX_REQUEST      (1UL << 5)
#define A733_SMHC_RINT_RESP_CRC_ERROR  (1UL << 6)
#define A733_SMHC_RINT_DATA_CRC_ERROR  (1UL << 7)
#define A733_SMHC_RINT_RESP_TIMEOUT    (1UL << 8)
#define A733_SMHC_RINT_DATA_TIMEOUT    (1UL << 9)
#define A733_SMHC_RINT_AUTO_CMD_DONE   (1UL << 14)
#define A733_SMHC_RINT_SDIO_INTERRUPT  (1UL << 16)
#define A733_SMHC_RINT_ERROR_MASK      0x0000BBC2UL

/*
 * Build a command register value. ResponseCrc is false for SDIO CMD5 (R4),
 * true for CMD52/CMD53 (R5), and LongResponse is reserved for 136-bit R2.
 * Data commands set DataPresent; byte/block transfer sizing is programmed
 * separately through BLKSZ and BYTECNT.
 */
static __inline int
A733SmhcBuildCommandWord(
    unsigned char Index,
    int ResponsePresent,
    int LongResponse,
    int ResponseCrc,
    int DataPresent,
    int Write,
    int AutoStop,
    unsigned long *CommandWord
    )
{
    unsigned long value;

    if (CommandWord == 0 || Index > 63 ||
        (LongResponse && !ResponsePresent) ||
        (ResponseCrc && !ResponsePresent) ||
        (Write && !DataPresent) || (AutoStop && !DataPresent)) {
        return 0;
    }

    /* CMD0 is a no-response command and starts with the controller's
     * initialization clocks. It must not wait for a prior data transfer.
     */
    if (Index == 0 && (ResponsePresent || DataPresent)) return 0;
    value = (Index == 0) ? A733_SMHC_CMD_SEND_INIT :
                          (unsigned long)Index | A733_SMHC_CMD_WAIT_PRE_OVER;
    if (ResponsePresent) value |= A733_SMHC_CMD_RESP_EXPIRE;
    if (LongResponse) value |= A733_SMHC_CMD_LONG_RESPONSE;
    if (ResponseCrc) value |= A733_SMHC_CMD_CHECK_CRC;
    if (DataPresent) value |= A733_SMHC_CMD_DATA_EXPIRE;
    if (Write) value |= A733_SMHC_CMD_WRITE;
    if (AutoStop) value |= A733_SMHC_CMD_AUTO_STOP;
    *CommandWord = value | A733_SMHC_CMD_START;
    return 1;
}

/* CMD53, SDIO Simplified Specification 3.00 section 5.3: a zero byte
 * count is 512 bytes; a zero block count is open-ended and not supported.
 * In block mode the function's FBR still determines the programmed block
 * size; the SD bus client must pass the same size in the host request.
 */
#define A733_SDIO_CMD53_COUNT_MASK 0x1FFUL
#define A733_SDIO_CMD53_BLOCK_MODE (1UL << 27)
#define A733_SDIO_CMD53_WRITE      (1UL << 31)

static __inline int
A733SmhcCmd53MatchesTransfer(
    unsigned long Argument,
    int Write,
    unsigned int BlockSize,
    unsigned int BlockCount
    )
{
    unsigned int count = (unsigned int)(Argument & A733_SDIO_CMD53_COUNT_MASK);

    if (((Argument & A733_SDIO_CMD53_WRITE) != 0) != (Write != 0) ||
        BlockSize == 0 || BlockSize > 512 || BlockCount == 0) {
        return 0;
    }
    if (Argument & A733_SDIO_CMD53_BLOCK_MODE) {
        return count != 0 && BlockCount == count;
    }
    return BlockCount == 1 && BlockSize == (count == 0 ? 512U : count);
}

/* Pack/unpack a partial FIFO word using the A733's little-endian byte lane. */
static __inline unsigned long
A733SmhcPackFifoWord(const unsigned char *Bytes, unsigned int Count)
{
    unsigned long value = 0;
    unsigned int index;

    if (Bytes == 0 || Count == 0 || Count > 4) return 0;
    for (index = 0; index < Count; ++index) {
        value |= ((unsigned long)Bytes[index]) << (index * 8);
    }
    return value;
}

static __inline void
A733SmhcUnpackFifoWord(unsigned long Value, unsigned char *Bytes, unsigned int Count)
{
    unsigned int index;

    if (Bytes == 0 || Count == 0 || Count > 4) return;
    for (index = 0; index < Count; ++index) {
        Bytes[index] = (unsigned char)(Value >> (index * 8));
    }
}

#endif /* A733_SMHC_PROTOCOL_H */
