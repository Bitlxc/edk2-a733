#include "a733_sdio_probe.h"
#include "../aic_sdio_cis.h"
#include "../host/a733_smhc_regs.h"
#include "../host/a733_smhc_protocol.h"

/* CCU v5.3x SDR: sys24M / ((M+1)*(N+1)) / 2 = 400 kHz;
 * M=29, N=0, mux=0. No peripheral PLL or shared gate writes.
 */
#define CCU_RATE_MASK      ((7U << 24) | (31U << 8) | 31U)
#define CCU_400KHZ_FIELDS  29U
#define CMD7_POLL_US       10U
#define CMD7_BUSY_LIMIT_US 100000U
#define SDIO_OCR_VDD21     (1U << 21)
#define SDIO_R4_READY      (1U << 31)
#define SDIO_R5_ERRORS     0xCB00U
#define PG_SDIO_MUX_MASK   0x00FFFFFFU
#define PG_SDIO_MUX        0x00222222U
#define PG_SDIO_DRIVE      0x00000001U /* PG0: 20 mA; PG1..5: 10 mA */
#define PG_SDIO_PULL_MASK  0x00000FFFU
#define PG_SDIO_PULL_UP    0x00000555U
#define PM1_MUX_MASK       0xF0U
#define PM1_MUX_OUT        0x10U
#define PM1_DATA           (1U << 1)
#define WLAN_SETTLE_US     100000U
#define SDIO_CCCR_IOEX     0x02U
#define SDIO_CCCR_IORX     0x03U
#define SDIO_F1_BIT        0x02U
#define SDIO_F1_BLKSZ_LO   0x110U
#define SDIO_F1_BLKSZ_HI   0x111U

#define READ(io, block, reg) ((io)->Read((io)->Context, (block), (reg)))
#define WRITE(io, block, reg, value) ((io)->Write((io)->Context, (block), (reg), (value)))
#define WAIT(io, us) ((io)->WaitUs((io)->Context, (us)))
#define LOG(io, label, value) ((io)->Log((io)->Context, (label), (value)))
#define HOST_READ(io, reg) READ(io, ProbeSmhc1, reg)
#define HOST_WRITE(io, reg, val) WRITE(io, ProbeSmhc1, reg, val)

int A733SdioPinsReady(uint32_t pgCfg0, uint32_t pmCfg0, uint32_t pmData)
{
    /* PG0..5 use mux 2; PM1 must be mux 1 (GPIO output), high. */
    return (pgCfg0 & PG_SDIO_MUX_MASK) == PG_SDIO_MUX &&
           (pmCfg0 & PM1_MUX_MASK) == PM1_MUX_OUT && (pmData & PM1_DATA) != 0;
}

static int PollClear(const struct ProbeIo *io, uint32_t reg, uint32_t bits,
                     unsigned int attempts)
{
    while (attempts--) {
        if ((HOST_READ(io, reg) & bits) == 0) return 1;
        WAIT(io, 10);
    }
    return 0;
}

static enum ProbeStatus SetCardClock(const struct ProbeIo *io, int enable)
{
    uint32_t clk = HOST_READ(io, A733_SMHC_CLKCR);
    uint32_t raw;

    clk &= ~(A733_SMHC_CLKCR_DIV_MASK | A733_SMHC_CLKCR_LOW_POWER |
             A733_SMHC_CLKCR_MASK_DAT0 | A733_SMHC_CLKCR_CARD_ON);
    if (enable) {
        /* A host soft reset precedes clock start. */
        HOST_WRITE(io, A733_SMHC_NTSR, HOST_READ(io, A733_SMHC_NTSR) | A733_SMHC_NTSR_2X);
        clk |= A733_SMHC_CLKCR_CARD_ON;
    }
    HOST_WRITE(io, A733_SMHC_CLKCR, clk | A733_SMHC_CLKCR_MASK_DAT0);
    HOST_WRITE(io, A733_SMHC_CMDR,
               A733_SMHC_CMD_START | A733_SMHC_CMD_UPDATE_CLOCK | A733_SMHC_CMD_WAIT_PRE_OVER);
    if (!PollClear(io, A733_SMHC_CMDR, A733_SMHC_CMD_START, 25000)) return ProbeClockTimeout;
    raw = HOST_READ(io, A733_SMHC_RINT);
    HOST_WRITE(io, A733_SMHC_RINT, raw & ~A733_SMHC_RINT_SDIO_INTERRUPT);
    HOST_WRITE(io, A733_SMHC_CLKCR, clk);
    if (raw & A733_SMHC_RINT_ERROR_MASK) {
        LOG(io, "clock RINT", raw);
        return ProbeHostError;
    }
    return ProbeOk;
}

static enum ProbeStatus QuiesceForHandoff(const struct ProbeIo *io)
{
    const uint32_t busy = A733_SMHC_STATUS_CARD_BUSY | A733_SMHC_STATUS_DATA_BUSY;
    const uint32_t unsafe = A733_SMHC_GCTRL_HW_RESET | A733_SMHC_GCTRL_DMA_ENABLE |
                            A733_SMHC_GCTRL_INTERRUPT_ENABLE;
    uint32_t clk, status, cmd, mask, control, raw;
    enum ProbeStatus rc;

    if ((HOST_READ(io, A733_SMHC_CMDR) & A733_SMHC_CMD_START) ||
        (HOST_READ(io, A733_SMHC_STATUS) & busy)) return ProbeCardBusy;
    if ((HOST_READ(io, A733_SMHC_RINT) & A733_SMHC_RINT_ERROR_MASK) ||
        HOST_READ(io, A733_SMHC_IMASK) != 0 || (HOST_READ(io, A733_SMHC_GCTRL) & unsafe))
        return ProbeHostError;

    /* Keep the module accessible, but hand it over with no SD clock or IRQ output. */
    rc = SetCardClock(io, 0);
    if (rc != ProbeOk) return rc;
    clk = HOST_READ(io, A733_SMHC_CLKCR);
    status = HOST_READ(io, A733_SMHC_STATUS);
    cmd = HOST_READ(io, A733_SMHC_CMDR);
    mask = HOST_READ(io, A733_SMHC_IMASK);
    control = HOST_READ(io, A733_SMHC_GCTRL);
    raw = HOST_READ(io, A733_SMHC_RINT);
    LOG(io, "handoff CLKCR", clk);
    LOG(io, "handoff STATUS", status);
    LOG(io, "handoff CMDR", cmd);
    LOG(io, "handoff IMASK", mask);
    LOG(io, "handoff GCTRL", control);
    LOG(io, "handoff RINT", raw);
    if (clk & (A733_SMHC_CLKCR_CARD_ON | A733_SMHC_CLKCR_MASK_DAT0)) return ProbeClockReadbackFailed;
    if ((status & busy) || (cmd & A733_SMHC_CMD_START)) return ProbeCardBusy;
    return mask != 0 || (control & unsafe) || (raw & A733_SMHC_RINT_ERROR_MASK) ? ProbeHostError : ProbeOk;
}

static enum ProbeStatus Send(const struct ProbeIo *io, unsigned char index,
                             uint32_t arg, int response, int crc, uint32_t *out)
{
    unsigned long cmd;
    uint32_t raw = 0;
    unsigned int attempts;

    if (!A733SmhcBuildCommandWord(index, response, 0, crc, 0, 0, 0, &cmd))
        return ProbeHostError;
    HOST_WRITE(io, A733_SMHC_RINT, A733_SMHC_RINT_COMMAND_DONE | A733_SMHC_RINT_ERROR_MASK);
    HOST_WRITE(io, A733_SMHC_CARG, arg);
    HOST_WRITE(io, A733_SMHC_CMDR, (uint32_t)cmd);
    for (attempts = 0; attempts < 10000; ++attempts) {
        raw = HOST_READ(io, A733_SMHC_RINT);
        if (raw & A733_SMHC_RINT_ERROR_MASK) {
            LOG(io, "failed CMD", index);
            LOG(io, "failed argument", arg);
            LOG(io, "failed RINT", raw);
            return (raw & A733_SMHC_RINT_RESP_TIMEOUT) ? ProbeCommandTimeout : ProbeHostError;
        }
        if (raw & A733_SMHC_RINT_COMMAND_DONE) {
            if (out != 0) *out = HOST_READ(io, A733_SMHC_RESP0);
            HOST_WRITE(io, A733_SMHC_RINT, A733_SMHC_RINT_COMMAND_DONE);
            return ProbeOk;
        }
        WAIT(io, 10);
    }
    LOG(io, "stalled CMD", index);
    LOG(io, "stalled argument", arg);
    LOG(io, "stalled RINT", raw);
    return ProbeCommandTimeout;
}

static enum ProbeStatus ReadSdioByte(const struct ProbeIo *io, uint32_t addr, uint32_t *out)
{
    uint32_t r5;
    enum ProbeStatus rc = Send(io, 52, addr << 9, 1, 1, &r5); /* fn0, read */
    if (rc != ProbeOk) return rc;
    if (r5 & SDIO_R5_ERRORS) {
        LOG(io, "CMD52 bad R5", r5);
        LOG(io, "CMD52 address", addr);
        return ProbeBadR5;
    }
    *out = r5 & 0xFFU;
    return ProbeOk;
}

static enum ProbeStatus WriteSetupByte(const struct ProbeIo *io, uint32_t function,
                                       uint32_t address, uint32_t value)
{
    const uint32_t arg = (1U << 31) | (function << 28) | (address << 9) | value;
    uint32_t r5;
    enum ProbeStatus rc = Send(io, 52, arg, 1, 1, &r5);
    if (rc != ProbeOk) return rc;
    LOG(io, "setup CMD52 argument", arg);
    LOG(io, "setup CMD52 R5", r5);
    return (r5 & SDIO_R5_ERRORS) ? ProbeBadR5 : ProbeOk;
}

/* Fixed, volatile subset of the D80 BSP setup. Called only after matching
 * both D80 function IDs on a cold bus exclusively owned by this probe. */
static enum ProbeStatus TestD80Setup(const struct ProbeIo *io)
{
    uint32_t value, lo, i;
    enum ProbeStatus rc = ReadSdioByte(io, SDIO_CCCR_IOEX, &value);
    if (rc != ProbeOk) return rc;
    if (value != 0) return ProbeFunctionAlreadyEnabled;

    rc = WriteSetupByte(io, 0, SDIO_F1_BLKSZ_LO, 0);
    if (rc != ProbeOk) return rc;
    rc = WriteSetupByte(io, 0, SDIO_F1_BLKSZ_HI, 2);
    if (rc != ProbeOk) return rc;
    rc = ReadSdioByte(io, SDIO_F1_BLKSZ_LO, &lo);
    if (rc != ProbeOk) return rc;
    rc = ReadSdioByte(io, SDIO_F1_BLKSZ_HI, &value);
    if (rc != ProbeOk) return rc;
    LOG(io, "F1 block length readback", lo | (value << 8));
    if (lo != 0 || value != 2) return ProbeBlockSizeMismatch;

    rc = WriteSetupByte(io, 0, SDIO_CCCR_IOEX, SDIO_F1_BIT);
    if (rc != ProbeOk) return rc;
    for (i = 0; i < 100; ++i) {
        rc = ReadSdioByte(io, SDIO_CCCR_IORX, &value);
        if (rc != ProbeOk) return rc;
        if (value & SDIO_F1_BIT) break;
        WAIT(io, 1000);
    }
    LOG(io, "CCCR IORx after enabling F1", value);
    if (i == 100) return ProbeFunctionNotReady;
    rc = WriteSetupByte(io, 0, 0xF2, 0x7F);
    if (rc != ProbeOk) return rc;
    WAIT(io, 1000);
    return WriteSetupByte(io, 1, 0x07, 1);
}

struct CisReader {
    const struct ProbeIo *io;
    enum ProbeStatus status;
};

static int ReadCisByte(void *context, unsigned int address, unsigned char *value)
{
    struct CisReader *reader = context;
    uint32_t data;

    reader->status = ReadSdioByte(reader->io, address, &data);
    if (reader->status != ProbeOk) return 0;
    *value = (unsigned char)data;
    return 1;
}

static enum ProbeStatus WaitForCardSelect(const struct ProbeIo *io)
{
    const uint32_t busy = A733_SMHC_STATUS_CARD_BUSY | A733_SMHC_STATUS_DATA_BUSY;
    uint32_t status, raw, requestedDelay = 0;

    status = HOST_READ(io, A733_SMHC_STATUS);
    LOG(io, "CMD7 initial STATUS", status);
    while ((status & busy) != 0 && requestedDelay < CMD7_BUSY_LIMIT_US) {
        if (HOST_READ(io, A733_SMHC_RINT) & A733_SMHC_RINT_ERROR_MASK) break;
        WAIT(io, CMD7_POLL_US);
        requestedDelay += CMD7_POLL_US;
        status = HOST_READ(io, A733_SMHC_STATUS);
    }
    raw = HOST_READ(io, A733_SMHC_RINT);
    LOG(io, "CMD7 final STATUS", status);
    LOG(io, "CMD7 final RINT", raw);
    LOG(io, "CMD7 requested busy wait us", requestedDelay);
    if (raw & A733_SMHC_RINT_ERROR_MASK) return ProbeHostError;
    return (status & busy) == 0 ? ProbeOk : ProbeCardBusy;
}

static enum ProbeStatus Enumerate(const struct ProbeIo *io)
{
    static const unsigned char cccr[] = { 0, 2, 3, 7, 8 };
    uint32_t r, f, rca, i, j, ptr, v, functions, common = 0, id;
    int present, commonPresent = 0, matched = 0;
    enum ProbeStatus rc;
    struct CisReader reader = {io, ProbeOk};
    AIC_SDIO_CIS_STATUS cis;

    rc = Send(io, 0, 0, 0, 0, 0);
    if (rc != ProbeOk) return rc;
    rc = Send(io, 5, 0, 1, 0, &r); /* R4 is not CRC checked. */
    if (rc != ProbeOk) return rc;
    LOG(io, "CMD5 inquiry R4", r);
    functions = (r >> 28) & 7U;
    if (functions == 0 || (r & SDIO_OCR_VDD21) == 0) return ProbeBadR4;
    for (i = 0; i < 100; ++i) {
        rc = Send(io, 5, SDIO_OCR_VDD21, 1, 0, &r);
        if (rc != ProbeOk) return rc;
        if (r & SDIO_R4_READY) break;
        WAIT(io, 10000);
    }
    LOG(io, "CMD5 negotiate R4", r);
    if (i == 100) return ProbeCardNotReady;
    if (((r >> 28) & 7U) != functions || (r & SDIO_OCR_VDD21) == 0) return ProbeBadR4;

    rc = Send(io, 3, 0, 1, 1, &r);
    if (rc != ProbeOk) return rc;
    LOG(io, "CMD3 R6", r);
    rca = r & 0xFFFF0000U;
    if (rca == 0 || (r & 0xE000U)) return ProbeBadR6;
    rc = Send(io, 7, rca, 1, 1, &r);
    if (rc != ProbeOk) return rc;
    LOG(io, "CMD7 R1b", r);
    if (r & 0xFFF9A000U) return ProbeBadR1;
    rc = WaitForCardSelect(io);
    if (rc != ProbeOk) return rc;

    for (i = 0; i < sizeof(cccr); ++i) {
        rc = ReadSdioByte(io, cccr[i], &v);
        if (rc != ProbeOk) return rc;
        LOG(io, "CCCR (offset << 8 | value)", ((uint32_t)cccr[i] << 8) | v);
    }
    for (f = 0; f <= functions; ++f) {
        ptr = 0;
        for (j = 0; j < 3; ++j) {
            rc = ReadSdioByte(io, (f << 8) + 9 + j, &v);
            if (rc != ProbeOk) return rc;
            ptr |= v << (8 * j);
        }
        LOG(io, "CIS pointer (function << 24 | address)", (f << 24) | ptr);
        cis = AicSdioFindManfid(ReadCisByte, &reader, ptr, &id);
        if (cis == AicCisReadFailed) return reader.status;
        if (cis == AicCisInvalid) return ProbeBadCis;
        present = cis == AicCisFound;
        if (f == 0) {
            commonPresent = present;
            if (present) common = id;
        }
        if (!present) {
            if (!commonPresent) {
                LOG(io, "CIS has no available MANFID, function", f);
                continue;
            }
            id = common;
        }
        LOG(io, present ? "CIS MANFID VID:PID" : "CIS inherited common VID:PID", id);
        if ((f == 1 && id == AIC8800D80_FN1_ID) || (f == 2 && id == AIC8800D80_FN2_ID)) ++matched;
    }
    LOG(io, "SDIO I/O functions", functions);
    return functions == 2 && matched == 2 ? ProbeOk : ProbeWrongCard;
}

static int ControllerIdle(uint32_t clock, uint32_t bus)
{
    return !(clock & PROBE_MODULE_ENABLE) && !(bus & (PROBE_RESET_RELEASE | PROBE_BUS_ENABLE));
}

static enum ProbeStatus CheckRetainedPlatform(const struct ProbeIo *io)
{
    const uint32_t clock = READ(io, ProbeCcu, PROBE_CCU_CLOCK);
    const uint32_t bus = READ(io, ProbeCcu, PROBE_CCU_BUS);
    const uint32_t pg = READ(io, ProbePio, PROBE_PG_CFG0);
    const uint32_t pm = READ(io, ProbePio, PROBE_PM_CFG0);
    const uint32_t data = READ(io, ProbePio, PROBE_PM_DATA);
    const uint32_t drive = READ(io, ProbePio, PROBE_PG_DRV0);
    const uint32_t pull = READ(io, ProbePio, PROBE_PG_PULL0);

    if ((clock & (CCU_RATE_MASK | PROBE_MODULE_ENABLE)) != (CCU_400KHZ_FIELDS | PROBE_MODULE_ENABLE) ||
        (bus & (PROBE_RESET_RELEASE | PROBE_BUS_ENABLE)) != (PROBE_RESET_RELEASE | PROBE_BUS_ENABLE)) {
        LOG(io, "handoff CCU clock mismatch", clock);
        LOG(io, "handoff CCU gate/reset mismatch", bus);
        return ProbeClockReadbackFailed;
    }
    if (!A733SdioPinsReady(pg, pm, data) ||
        (drive & PG_SDIO_MUX_MASK) != PG_SDIO_DRIVE ||
        (pull & PG_SDIO_PULL_MASK) != PG_SDIO_PULL_UP) {
        LOG(io, "handoff PG CFG0 mismatch", pg);
        LOG(io, "handoff PM CFG0 mismatch", pm);
        LOG(io, "handoff PM DATA mismatch", data);
        LOG(io, "handoff PG DRV0 mismatch", drive);
        LOG(io, "handoff PG PULL0 mismatch", pull);
        return ProbeHandoffPinsChanged;
    }
    LOG(io, "probe result before restore", ProbeOk);
    LOG(io, "SMHC1 CCU clock retained for handoff", clock);
    LOG(io, "SMHC1 CCU gate/reset retained for handoff", bus);
    LOG(io, "PG CFG0 retained for handoff", pg);
    LOG(io, "PM CFG0 retained for handoff", pm);
    LOG(io, "PM DATA retained for handoff", data);
    LOG(io, "PG DRV0 retained for handoff", drive);
    LOG(io, "PG PULL0 retained for handoff", pull);
    return ProbeOk;
}

static enum ProbeStatus RunSdioProbe(const struct ProbeIo *io, int keepForHandoff, int testSetup)
{
    uint32_t oldClock = READ(io, ProbeCcu, PROBE_CCU_CLOCK);
    uint32_t oldBus = READ(io, ProbeCcu, PROBE_CCU_BUS);
    uint32_t newClock = (oldClock & ~CCU_RATE_MASK) | CCU_400KHZ_FIELDS | PROBE_MODULE_ENABLE;
    uint32_t newBus = oldBus | PROBE_BUS_ENABLE | PROBE_RESET_RELEASE;
    enum ProbeStatus rc;

    LOG(io, "SMHC1 CCU clock before", oldClock);
    LOG(io, "SMHC1 CCU gate/reset before", oldBus);
    if (!ControllerIdle(oldClock, oldBus))
        return ProbeControllerOwned;

    WRITE(io, ProbeCcu, PROBE_CCU_CLOCK, newClock & ~PROBE_MODULE_ENABLE);
    WRITE(io, ProbeCcu, PROBE_CCU_CLOCK, newClock);
    WRITE(io, ProbeCcu, PROBE_CCU_BUS, oldBus | PROBE_BUS_ENABLE);
    WRITE(io, ProbeCcu, PROBE_CCU_BUS, newBus);
    WAIT(io, 10);
    if ((READ(io, ProbeCcu, PROBE_CCU_CLOCK) & (CCU_RATE_MASK | PROBE_MODULE_ENABLE)) !=
        (newClock & (CCU_RATE_MASK | PROBE_MODULE_ENABLE)) ||
        (READ(io, ProbeCcu, PROBE_CCU_BUS) & (PROBE_BUS_ENABLE | PROBE_RESET_RELEASE)) !=
        (PROBE_BUS_ENABLE | PROBE_RESET_RELEASE)) {
        rc = ProbeClockReadbackFailed;
        goto restore;
    }

    LOG(io, "SMHC1 version register", HOST_READ(io, A733_SMHC_SMCV));
    HOST_WRITE(io, A733_SMHC_IMASK, 0); /* Polling only; no GIC routing assumptions. */
    HOST_WRITE(io, A733_SMHC_GCTRL, A733_SMHC_GCTRL_HW_RESET);
    if (!PollClear(io, A733_SMHC_GCTRL, A733_SMHC_GCTRL_HW_RESET, 1000)) {
        rc = ProbeResetTimeout;
        goto restore;
    }
    HOST_WRITE(io, A733_SMHC_IMASK, 0);
    HOST_WRITE(io, A733_SMHC_GCTRL, A733_SMHC_GCTRL_ACCESS_BY_AHB);
    HOST_WRITE(io, A733_SMHC_TMOUT, A733_SMHC_BOOT_TMOUT);
    HOST_WRITE(io, A733_SMHC_WIDTH, A733_SMHC_WIDTH_1_BIT);
    rc = SetCardClock(io, 1);
    if (rc == ProbeOk) rc = Enumerate(io);
    if (rc == ProbeOk && testSetup) rc = TestD80Setup(io);
    if (rc == ProbeOk && keepForHandoff) rc = QuiesceForHandoff(io);
    if (rc == ProbeOk && keepForHandoff) {
        rc = CheckRetainedPlatform(io);
        if (rc == ProbeOk) return rc;
    }

restore:
    /* Reset isolates the controller even if host MMIO timed out. Restore only
     * the two SDC1-specific registers. The external card is not power-cycled.
     */
    LOG(io, "probe result before restore", (uint32_t)rc);
    WRITE(io, ProbeCcu, PROBE_CCU_BUS, oldBus | PROBE_BUS_ENABLE);
    if (READ(io, ProbeCcu, PROBE_CCU_BUS) & PROBE_RESET_RELEASE) {
        LOG(io, "SMHC1 reset did not assert during restore", READ(io, ProbeCcu, PROBE_CCU_BUS));
        return ProbeRestoreFailed;
    }
    WRITE(io, ProbeCcu, PROBE_CCU_BUS, oldBus);
    WRITE(io, ProbeCcu, PROBE_CCU_CLOCK, oldClock);
    if (READ(io, ProbeCcu, PROBE_CCU_BUS) != oldBus ||
        READ(io, ProbeCcu, PROBE_CCU_CLOCK) != oldClock) return ProbeRestoreFailed;
    return rc;
}

enum ProbeStatus A733RunSdioProbe(const struct ProbeIo *io, int keepForHandoff)
{
    return RunSdioProbe(io, keepForHandoff, 0);
}

static int SetPins(const struct ProbeIo *io, uint32_t reg, uint32_t mask, uint32_t bits)
{
    uint32_t before = READ(io, ProbePio, reg);
    WRITE(io, ProbePio, reg, (before & ~mask) | (bits & mask));
    return (READ(io, ProbePio, reg) & mask) == (bits & mask);
}

static enum ProbeStatus RunPreparedSdioProbe(const struct ProbeIo *io, int keepForHandoff, int testSetup)
{
    const uint32_t clock = READ(io, ProbeCcu, PROBE_CCU_CLOCK);
    const uint32_t bus = READ(io, ProbeCcu, PROBE_CCU_BUS);
    uint32_t pg, drive, pull, pm, data;
    int pmTouched = 0;
    int restored = 1;
    enum ProbeStatus rc = ProbePinSetupFailed;

    LOG(io, "SMHC1 CCU clock at pin preflight", clock);
    LOG(io, "SMHC1 CCU gate/reset at pin preflight", bus);
    if (!ControllerIdle(clock, bus)) return ProbeControllerOwned;

    pg = READ(io, ProbePio, PROBE_PG_CFG0);
    pm = READ(io, ProbePio, PROBE_PM_CFG0);
    data = READ(io, ProbePio, PROBE_PM_DATA);
    LOG(io, "PG CFG0 before pin setup", pg);
    LOG(io, "PM CFG0 before pin setup", pm);
    LOG(io, "PM DATA before pin setup", data);
    if ((pg & PG_SDIO_MUX_MASK) != PG_SDIO_MUX_MASK ||
        (pm & PM1_MUX_MASK) != PM1_MUX_MASK || (data & PM1_DATA)) return ProbePinStateUnexpected;

    drive = READ(io, ProbePio, PROBE_PG_DRV0);
    pull = READ(io, ProbePio, PROBE_PG_PULL0);
    if (!SetPins(io, PROBE_PG_DRV0, PG_SDIO_MUX_MASK, PG_SDIO_DRIVE) ||
        !SetPins(io, PROBE_PG_PULL0, PG_SDIO_PULL_MASK, PG_SDIO_PULL_UP) ||
        !SetPins(io, PROBE_PG_CFG0, PG_SDIO_MUX_MASK, PG_SDIO_MUX)) goto restore;

    pmTouched = 1;
    /* Set the low latch before selecting output. Read the pad once it is driven. */
    SetPins(io, PROBE_PM_DATA, PM1_DATA, 0);
    if (!SetPins(io, PROBE_PM_CFG0, PM1_MUX_MASK, PM1_MUX_OUT) ||
        (READ(io, ProbePio, PROBE_PM_DATA) & PM1_DATA) ||
        !SetPins(io, PROBE_PM_DATA, PM1_DATA, PM1_DATA)) goto restore;

    WAIT(io, WLAN_SETTLE_US);
    data = READ(io, ProbePio, PROBE_PM_DATA);
    LOG(io, "PM DATA after WL-REG-ON settle", data);
    if (data & PM1_DATA) rc = RunSdioProbe(io, keepForHandoff, testSetup);

    if (keepForHandoff && rc == ProbeOk) return rc;
restore:
    LOG(io, "probe result before pin restore", (uint32_t)rc);
    /* If the controller is still running, leave the pins as they are and
     * require a cold power cycle instead of disconnecting an active bus. */
    {
        const uint32_t restoreClock = READ(io, ProbeCcu, PROBE_CCU_CLOCK);
        const uint32_t restoreBus = READ(io, ProbeCcu, PROBE_CCU_BUS);
        if (!ControllerIdle(restoreClock, restoreBus)) {
            LOG(io, "pin restore skipped: SMHC1 CCU clock", restoreClock);
            LOG(io, "pin restore skipped: SMHC1 CCU gate/reset", restoreBus);
            return ProbeRestoreFailed;
        }
    }
    /* Disconnect SDIO before restoring its pad settings and deasserting WLAN. */
    restored &= SetPins(io, PROBE_PG_CFG0, PG_SDIO_MUX_MASK, pg);
    restored &= SetPins(io, PROBE_PG_PULL0, PG_SDIO_PULL_MASK, pull);
    restored &= SetPins(io, PROBE_PG_DRV0, PG_SDIO_MUX_MASK, drive);
    if (pmTouched) {
        restored &= SetPins(io, PROBE_PM_DATA, PM1_DATA, 0);
        restored &= SetPins(io, PROBE_PM_CFG0, PM1_MUX_MASK, pm);
    }
    LOG(io, "PG CFG0 after pin restore", READ(io, ProbePio, PROBE_PG_CFG0));
    LOG(io, "PM CFG0 after pin restore", READ(io, ProbePio, PROBE_PM_CFG0));
    return restored ? rc : ProbeRestoreFailed;
}

enum ProbeStatus A733RunPreparedSdioProbe(const struct ProbeIo *io, int keepForHandoff)
{
    return RunPreparedSdioProbe(io, keepForHandoff, 0);
}

enum ProbeStatus A733RunD80SetupProbe(const struct ProbeIo *io)
{
    return RunPreparedSdioProbe(io, 0, 1);
}
