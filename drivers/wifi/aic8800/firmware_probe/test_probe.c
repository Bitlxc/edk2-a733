#include "a733_sdio_probe.h"
#include "../host/a733_smhc_regs.h"
#include "../host/a733_smhc_protocol.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define CLOCK_UPDATE (1U << 21)
#define CLOCK_FIELDS ((7U << 24) | (31U << 8) | 31U)
#define CLOCK_ON (1U << 16)
#define CLOCK_DAT0 (1U << 31)
#define EXPECT_OCR 0x00200000U

enum Fault { NoFault, ActiveOwner, CcuReject, ResetStuck, ClockStuck, Cmd5TimeOut, BadOcr,
             NotReady, NoRca, BadSelect, Busy, BusyThenReady, BusyWithError, R5Error, RestoreBreak, CisRange, CisLength,
             EndlessCis, ExplicitFn1, WrongId, PinWriteRejected, WlanHighRejected, PinRestoreRejected,
             FunctionOwned, BlockSizeRejected, FunctionNotReady, F0WriteRejected,
             HandoffBusy, StopClockStuck, StopClockError, StopClockReadback,
             HandoffClockMismatch, HandoffGateMismatch, HandoffPgMismatch, HandoffRegOnLow,
             HandoffResetAssertRejected, HandoffDriveMismatch, HandoffPullMismatch };
struct Mock {
    enum Fault fault;
    uint32_t clock, bus, regs[0x304 / 4], writes, hostReads, hostWrites, argcnt;
    uint32_t commands[160], arguments[160], foundCccr, foundCis, foundFunctions, readyPolls;
    uint32_t ids[3], idsFound, busyReads, busyWait, selectRint;
    uint32_t pgCfg, pgDrive, pgPull, pmCfg, pmData;
    uint32_t setupWrites, setupReadyPolls, blockLo, blockHi, ioEnable;
    uint32_t stopUpdates, retainedFields;
    uint64_t f0WrittenAt;
    int testSetup;
    int preparePins;
    uint64_t elapsed;
};

static uint32_t *PioRegister(struct Mock *m, uint32_t address)
{
    switch (address) {
    case PROBE_PG_CFG0: return &m->pgCfg;
    case PROBE_PG_DRV0: return &m->pgDrive;
    case PROBE_PG_PULL0: return &m->pgPull;
    case PROBE_PM_CFG0: return &m->pmCfg;
    case PROBE_PM_DATA: return &m->pmData;
    default: assert(0 && "unexpected PIO register"); return NULL;
    }
}

static uint32_t Read(void *ctx, enum ProbeBlock block, uint32_t offset)
{
    struct Mock *m = ctx;
    int afterStop = m->stopUpdates != 0 && (m->bus & PROBE_RESET_RELEASE) != 0;
    if (block == ProbeCcu) {
        if (offset == PROBE_CCU_CLOCK) return m->clock ^ (afterStop && m->fault == HandoffClockMismatch ? 1U : 0);
        assert(offset == PROBE_CCU_BUS);
        return m->bus ^ (afterStop && m->fault == HandoffGateMismatch ? PROBE_BUS_ENABLE : 0);
    }
    if (block == ProbePio) {
        uint32_t value = *PioRegister(m, offset);
        if (afterStop && m->fault == HandoffPgMismatch && offset == PROBE_PG_CFG0) value ^= 1U;
        if (afterStop && m->fault == HandoffRegOnLow && offset == PROBE_PM_DATA) value &= ~2U;
        if (afterStop && m->fault == HandoffDriveMismatch && offset == PROBE_PG_DRV0) value ^= 1U;
        if (afterStop && m->fault == HandoffPullMismatch && offset == PROBE_PG_PULL0) value ^= 1U;
        return value;
    }
    assert(block == ProbeSmhc1);
    assert((m->bus & (PROBE_BUS_ENABLE | PROBE_RESET_RELEASE)) == (PROBE_BUS_ENABLE | PROBE_RESET_RELEASE));
    assert(m->clock & PROBE_MODULE_ENABLE);
    assert(offset < sizeof(m->regs) && !(offset & 3));
    ++m->hostReads;
    if (offset == A733_SMHC_STATUS && m->fault == HandoffBusy && m->argcnt == 36)
        return A733_SMHC_STATUS_DATA_BUSY;
    if (offset == A733_SMHC_STATUS && m->argcnt == 6) {
        if (m->fault == Busy) return A733_SMHC_STATUS_CARD_BUSY;
        if (m->fault == BusyThenReady && ++m->busyReads <= 3) return A733_SMHC_STATUS_DATA_BUSY;
        if (m->fault == BusyWithError) {
            m->regs[A733_SMHC_RINT / 4] |= A733_SMHC_RINT_DATA_TIMEOUT;
            return A733_SMHC_STATUS_CARD_BUSY;
        }
    }
    return m->regs[offset / 4];
}

static uint32_t CardByte(enum Fault fault, uint32_t addr)
{
    static const uint8_t common[] = { 0x00, 0x99, 2, 1, 2, 0x20, 4, 0xA1, 0xC8, 0x82, 0x00 };
    static const uint8_t fn2[] = { 0x20, 4, 0xA1, 0xC8, 0x82, 0x01 };
    static const uint8_t fn1[] = { 0x20, 4, 0xA1, 0xC8, 0x82, 0x00 };
    /* FBR CIS pointers are 0x1000, 0x1100, 0x1200. */
    if (addr < 0x300U && (addr & 0xFFU) >= 9U && (addr & 0xFFU) <= 11U) {
        if ((addr & 0xFFU) == 9U) return 0;
        if ((addr & 0xFFU) == 10U) return fault == CisRange ? 0 : 0x10U + (addr >> 8);
        return 0;
    }
    if (addr < 0x1000U) return addr & 0xFFU;
    if (fault == EndlessCis) return 0U; /* no END before the budget */
    if (addr >= 0x1000U && addr < 0x1000U + sizeof(common)) {
        if (addr == 0x1006U && fault == CisLength) return 3;
        if (fault == ExplicitFn1) return 0xFF;
        return common[addr - 0x1000U];
    }
    if (fault == ExplicitFn1 && addr >= 0x1100U && addr < 0x1100U + sizeof(fn1))
        return fn1[addr - 0x1100U];
    if (addr >= 0x1200U && addr < 0x1200U + sizeof(fn2)) {
        if (addr == 0x1205U && fault == WrongId) return 0x02U;
        return fn2[addr - 0x1200U];
    }
    return 0xFF;
}

static void Write(void *ctx, enum ProbeBlock block, uint32_t offset, uint32_t value)
{
    struct Mock *m = ctx;
    uint32_t cmd, arg, resp = 0;
    ++m->writes;
    if (block == ProbePio) {
        uint32_t *reg = PioRegister(m, offset);
        /* Pin transitions must happen with the controller held in reset. */
        assert(!(m->bus & (PROBE_RESET_RELEASE | PROBE_BUS_ENABLE)));
        if (offset == PROBE_PG_CFG0 && m->fault == PinWriteRejected && (value & 0xFFFFFFU) == 0x222222U) return;
        if (offset == PROBE_PG_CFG0 && m->fault == PinRestoreRejected && m->argcnt > 0) return;
        if (offset == PROBE_PM_CFG0 && (value & 0xF0U) == 0x10U) assert(!(m->pmData & 2U));
        if (offset == PROBE_PM_DATA && (value & 2U)) {
            assert((m->pmCfg & 0xF0U) == 0x10U);
            if (m->fault == WlanHighRejected) return;
        }
        *reg = value;
        return;
    }
    if (block == ProbeCcu) {
        if (offset == PROBE_CCU_CLOCK) {
            if ((value & PROBE_MODULE_ENABLE) && m->fault == CcuReject) return;
            if (!(value & PROBE_MODULE_ENABLE) && m->hostWrites && m->fault == RestoreBreak) return;
            m->clock = value;
        } else {
            assert(offset == PROBE_CCU_BUS);
            if (m->fault == HandoffResetAssertRejected && m->stopUpdates &&
                (m->bus & PROBE_RESET_RELEASE) && !(value & PROBE_RESET_RELEASE)) return;
            m->bus = value;
        }
        return;
    }
    assert(block == ProbeSmhc1);
    assert((m->bus & (PROBE_BUS_ENABLE | PROBE_RESET_RELEASE)) == (PROBE_BUS_ENABLE | PROBE_RESET_RELEASE));
    assert((m->clock & (PROBE_MODULE_ENABLE | CLOCK_FIELDS)) == (PROBE_MODULE_ENABLE | 29U));
    assert(offset < sizeof(m->regs) && !(offset & 3));
    if (m->preparePins) {
        assert(m->pgCfg == 0xAB222222U);
        assert(m->pgDrive == 0xEF000001U);
        assert(m->pgPull == 0x89ABC555U);
        assert(m->pmCfg == 0x00FFFF1FU);
        assert(m->pmData == 0x05U + 2U);
        assert(m->elapsed >= 100000U);
    }
    ++m->hostWrites;
    switch (offset) {
    case A733_SMHC_RINT:
        m->regs[offset / 4] &= ~value;
        return;
    case A733_SMHC_GCTRL:
        if (m->fault != ResetStuck) value &= ~A733_SMHC_GCTRL_HW_RESET;
        break;
    case A733_SMHC_IMASK:
        assert(value == 0);
        break;
    case A733_SMHC_CLKCR:
        if (m->fault == StopClockReadback && m->stopUpdates) value |= CLOCK_ON;
        break;
    case A733_SMHC_CARG:
    case A733_SMHC_TMOUT:
    case A733_SMHC_WIDTH:
    case 0x5C:
        break;
    case A733_SMHC_CMDR:
        if (value & CLOCK_UPDATE) {
            assert((value & (A733_SMHC_CMD_START | A733_SMHC_CMD_WAIT_PRE_OVER | 0x3FU)) ==
                   (A733_SMHC_CMD_START | A733_SMHC_CMD_WAIT_PRE_OVER));
            assert(m->regs[0x5C / 4] & (1U << 31));
            if (m->regs[A733_SMHC_CLKCR / 4] & CLOCK_ON) {
                assert(m->argcnt == 0);
                assert((m->regs[A733_SMHC_CLKCR / 4] & (CLOCK_DAT0 | 0xff)) == CLOCK_DAT0);
                if (m->fault != ClockStuck) value &= ~A733_SMHC_CMD_START;
            } else {
                ++m->stopUpdates;
                assert(m->argcnt == 36 && m->regs[A733_SMHC_IMASK / 4] == 0);
                assert((m->regs[A733_SMHC_CLKCR / 4] & (CLOCK_DAT0 | 0xff)) == CLOCK_DAT0);
                if (m->fault != StopClockStuck) value &= ~A733_SMHC_CMD_START;
                m->regs[A733_SMHC_RINT / 4] |= A733_SMHC_RINT_SDIO_INTERRUPT;
                if (m->fault == StopClockError || m->fault == HandoffResetAssertRejected)
                    m->regs[A733_SMHC_RINT / 4] |= A733_SMHC_RINT_RESP_TIMEOUT;
            }
            break;
        }
        assert((value & A733_SMHC_CMD_START) != 0);
        assert((m->regs[A733_SMHC_CLKCR / 4] & (CLOCK_ON | CLOCK_DAT0 | 0xff)) == CLOCK_ON);
        assert(m->argcnt < sizeof(m->arguments) / sizeof(m->arguments[0]));
        cmd = value & 0x3fU;
        arg = m->regs[A733_SMHC_CARG / 4];
        m->commands[m->argcnt] = cmd;
        m->arguments[m->argcnt++] = arg;
        switch (cmd) {
        case 0:
            assert(value == (A733_SMHC_CMD_SEND_INIT | A733_SMHC_CMD_START));
            assert(arg == 0);
            break;
        case 5:
            assert(value & A733_SMHC_CMD_RESP_EXPIRE);
            assert(!(value & A733_SMHC_CMD_CHECK_CRC));
            if (m->fault == Cmd5TimeOut) {
                m->regs[A733_SMHC_RINT / 4] |= A733_SMHC_RINT_RESP_TIMEOUT;
                return;
            }
            assert(arg == 0 || arg == EXPECT_OCR);
            resp = 0x20000000 | (m->fault == BadOcr ? 0 : EXPECT_OCR);
            if (arg && ++m->readyPolls > 1 && m->fault != NotReady) resp |= 1U << 31;
            break;
        case 3:
            assert(value & A733_SMHC_CMD_CHECK_CRC);
            resp = m->fault == NoRca ? 0 : 0x12340000;
            break;
        case 7:
            assert(arg == 0x12340000);
            resp = m->fault == BadSelect ? 0x40000000 : 0x900;
            break;
        case 52:
            assert(value & A733_SMHC_CMD_CHECK_CRC);
            if (arg & (1U << 31)) {
                static const uint32_t setupArgs[] = {
                    0x80022000U, 0x80022202U, 0x80000402U, 0x8001E47FU, 0x90000E01U
                };
                assert(m->testSetup && m->foundFunctions == 2 && m->idsFound == 3);
                assert(m->setupWrites < sizeof(setupArgs) / sizeof(setupArgs[0]));
                assert(arg == setupArgs[m->setupWrites]);
                switch (m->setupWrites++) {
                case 0: m->blockLo = 0; break;
                case 1: m->blockHi = m->fault == BlockSizeRejected ? 1 : 2; break;
                case 2: m->ioEnable = 2; break;
                case 3:
                    assert(m->setupReadyPolls == 2);
                    m->f0WrittenAt = m->elapsed;
                    if (m->fault == F0WriteRejected) resp = 0x200;
                    break;
                case 4: assert(m->elapsed - m->f0WrittenAt >= 1000); break;
                }
            } else {
                const uint32_t address = arg >> 9;
                assert(!(arg & ~0x03FFFE00U)); /* fn0 read. */
                resp = m->fault == R5Error ? 0x800U : CardByte(m->fault, address);
                if (m->testSetup) {
                    if (address == 0x02) resp = m->ioEnable;
                    if (address == 0x03) {
                        resp = 0;
                        if (m->ioEnable == 2 && ++m->setupReadyPolls >= 2 && m->fault != FunctionNotReady)
                            resp = 2;
                    }
                    if (address == 0x110) resp = m->blockLo;
                    if (address == 0x111) resp = m->blockHi;
                }
            }
            break;
        default:
            assert(0 && "unexpected card command");
        }
        m->regs[A733_SMHC_RESP0 / 4] = resp;
        m->regs[A733_SMHC_RINT / 4] |= A733_SMHC_RINT_COMMAND_DONE;
        value &= ~A733_SMHC_CMD_START;
        break;
    default:
        assert(0 && "unexpected host write");
    }
    m->regs[offset / 4] = value;
}

static void Wait(void *ctx, uint32_t usec)
{
    struct Mock *m = ctx;
    m->elapsed += usec;
}

static void Log(void *ctx, const char *label, uint32_t value)
{
    struct Mock *m = ctx;
    if (strstr(label, "retained for handoff") != NULL) ++m->retainedFields;
    if (strncmp(label, "CCCR ", 5) == 0) ++m->foundCccr;
    if (strncmp(label, "CIS pointer ", 12) == 0) ++m->foundCis;
    if (strcmp(label, "SDIO I/O functions") == 0) m->foundFunctions = value;
    if (strcmp(label, "CMD7 requested busy wait us") == 0) m->busyWait = value;
    if (strcmp(label, "CMD7 final RINT") == 0) m->selectRint = value;
    if (strcmp(label, "CIS MANFID VID:PID") == 0 || strcmp(label, "CIS inherited common VID:PID") == 0) {
        assert(m->idsFound < 3);
        m->ids[m->idsFound++] = value;
    }
}

static void Run(enum Fault fault, enum ProbeStatus expected)
{
    struct Mock m = { 0 };
    const struct ProbeIo io = { &m, Read, Write, Wait, Log };
    const uint32_t clock = (1U << 20) | (fault == ActiveOwner ? PROBE_MODULE_ENABLE : 0);
    const uint32_t bus = 1U << 12;
    m.fault = fault;
    m.clock = clock;
    m.bus = bus;
    assert(A733RunSdioProbe(&io, 0) == expected);
    if (fault != RestoreBreak) assert(m.clock == clock && m.bus == bus);
    if (fault == ActiveOwner) assert(m.writes == 0 && m.hostReads == 0);
    if (fault == CcuReject) assert(m.hostReads == 0 && m.hostWrites == 0);
    if (fault == ResetStuck || fault == ClockStuck) assert(m.argcnt == 0);
    if (fault == Cmd5TimeOut || fault == BadOcr) assert(m.argcnt == 2);
    if (fault == NotReady) assert(m.readyPolls == 100 && m.argcnt == 102);
    if (fault == NoRca) assert(m.argcnt == 5 && m.commands[4] == 3);
    if (fault == BadSelect || fault == Busy || fault == BusyWithError) {
        assert(m.argcnt == 6 && m.commands[5] == 7);
    }
    if (fault == Busy) assert(m.busyWait == 100000);
    if (fault == BusyThenReady) assert(m.busyReads == 4 && m.busyWait == 30);
    if (fault == BusyWithError) assert(m.busyWait == 0 && (m.selectRint & A733_SMHC_RINT_DATA_TIMEOUT));
    if (fault == R5Error) assert(m.argcnt == 7 && m.foundCccr == 0);
    if (fault == NoFault) {
        static const uint32_t first[] = {0, 5, 5, 5, 3, 7};
        assert(memcmp(m.commands, first, sizeof(first)) == 0);
        assert(m.argcnt == 36 && m.foundCccr == 5 && m.foundCis == 3 && m.foundFunctions == 2);
        assert(m.arguments[6] == (0 << 9) && m.arguments[10] == (8 << 9));
        assert(m.arguments[23] == (0x109 << 9) && m.arguments[27] == (0x209 << 9));
        assert(m.idsFound == 3 && m.ids[0] == 0xC8A10082 && m.ids[1] == 0xC8A10082 && m.ids[2] == 0xC8A10182);
    }
    if (fault == CisRange) assert(m.argcnt == 14 && m.foundCis == 1);
    if (fault == CisLength) assert(m.argcnt == 19 && m.idsFound == 0);
    if (fault == EndlessCis) assert(m.argcnt == 110 && m.idsFound == 0);
    if (fault == ExplicitFn1) assert(m.idsFound == 2 && m.ids[0] == 0xC8A10082 && m.ids[1] == 0xC8A10182);
    if (fault == WrongId) assert(m.idsFound == 3 && m.ids[2] == 0xC8A10282);
    assert(m.elapsed <= 1250000);
}

static void RunPrepared(enum Fault fault, int unexpectedPin, enum ProbeStatus expected, int keepForHandoff)
{
    struct Mock m = { 0 };
    const struct ProbeIo io = { &m, Read, Write, Wait, Log };
    const uint32_t initialPg = unexpectedPin ? 0xABFFFFF0U : 0xABFFFFFFU;
    m.fault = fault;
    m.preparePins = 1;
    m.pgCfg = initialPg;
    m.pgDrive = 0xEF734628U;
    m.pgPull = 0x89ABC235U;
    m.pmCfg = 0x00FFFFFFU;
    m.pmData = 0x05U;
    m.clock = fault == ActiveOwner ? PROBE_MODULE_ENABLE : 0;
    assert(A733RunPreparedSdioProbe(&io, keepForHandoff) == expected);
    if (keepForHandoff && expected == ProbeOk) {
        assert(m.pgCfg == 0xAB222222U && m.pmCfg == 0x00FFFF1FU && m.pmData == 0x07U);
        assert(m.pgDrive == 0xEF000001U && m.pgPull == 0x89ABC555U);
        assert(m.clock == (29U | PROBE_MODULE_ENABLE));
        assert(m.bus == (PROBE_BUS_ENABLE | PROBE_RESET_RELEASE));
        assert(m.regs[A733_SMHC_CLKCR / 4] == 0 && m.regs[A733_SMHC_IMASK / 4] == 0);
        assert(m.regs[A733_SMHC_GCTRL / 4] == A733_SMHC_GCTRL_ACCESS_BY_AHB);
        assert(m.regs[A733_SMHC_RINT / 4] == A733_SMHC_RINT_SDIO_INTERRUPT);
    } else if (fault == HandoffResetAssertRejected) {
        assert(m.pgCfg == 0xAB222222U && m.pmCfg == 0x00FFFF1FU && m.pmData == 0x07U);
        assert(m.pgDrive == 0xEF000001U && m.pgPull == 0x89ABC555U);
        assert(m.clock == (29U | PROBE_MODULE_ENABLE));
        assert(m.bus == (PROBE_BUS_ENABLE | PROBE_RESET_RELEASE));
    } else {
        assert(m.pgCfg == (fault == PinRestoreRejected ? 0xAB222222U : initialPg));
        assert(m.pgDrive == 0xEF734628U && m.pgPull == 0x89ABC235U);
        assert(m.pmCfg == 0x00FFFFFFU && m.pmData == 0x05U);
        assert(m.clock == (fault == ActiveOwner ? PROBE_MODULE_ENABLE : 0) && m.bus == 0);
    }
    if (expected == ProbeControllerOwned || expected == ProbePinStateUnexpected) assert(m.writes == 0);
    if (expected == ProbePinSetupFailed) assert(m.hostWrites == 0 && m.hostReads == 0 && m.argcnt == 0);
    if (fault == Cmd5TimeOut) assert(m.argcnt == 2);
    assert(m.stopUpdates == (uint32_t)(keepForHandoff && (expected == ProbeOk || fault >= StopClockStuck)));
    assert(m.retainedFields == (keepForHandoff && expected == ProbeOk ? 7U : 0U));
    if (fault >= HandoffBusy) assert(m.foundFunctions == 2 && m.argcnt == 36);
    if (expected == ProbeOk || fault == PinRestoreRejected) assert(m.foundFunctions == 2 && m.argcnt == 36);
}

static void RunSetup(enum Fault fault, enum ProbeStatus expected, uint32_t writes)
{
    struct Mock m = { 0 };
    const struct ProbeIo io = { &m, Read, Write, Wait, Log };
    m.fault = fault;
    m.preparePins = 1;
    m.testSetup = 1;
    m.pgCfg = 0xABFFFFFFU;
    m.pgDrive = 0xEF734628U;
    m.pgPull = 0x89ABC235U;
    m.pmCfg = 0x00FFFFFFU;
    m.pmData = 0x05U;
    m.ioEnable = fault == FunctionOwned ? 4 : 0;
    assert(A733RunD80SetupProbe(&io) == expected);
    assert(m.setupWrites == writes && m.clock == 0 && m.bus == 0);
    assert(m.pgCfg == 0xABFFFFFFU && m.pgDrive == 0xEF734628U && m.pgPull == 0x89ABC235U);
    assert(m.pmCfg == 0x00FFFFFFU && m.pmData == 0x05U);
    if (fault == FunctionNotReady) assert(m.setupReadyPolls == 100);
}

int main(void)
{
    assert(A733SdioPinsReady(0x11222222U, 0x1EU, 2U));
    assert(!A733SdioPinsReady(0x11232222U, 0x1EU, 2U));
    assert(!A733SdioPinsReady(0x11222222U, 0x0EU, 2U));
    assert(!A733SdioPinsReady(0x11222222U, 0x1EU, 1U));
    Run(NoFault, ProbeOk);
    Run(ActiveOwner, ProbeControllerOwned);
    Run(CcuReject, ProbeClockReadbackFailed);
    Run(ResetStuck, ProbeResetTimeout);
    Run(ClockStuck, ProbeClockTimeout);
    Run(Cmd5TimeOut, ProbeCommandTimeout);
    Run(BadOcr, ProbeBadR4);
    Run(NotReady, ProbeCardNotReady);
    Run(NoRca, ProbeBadR6);
    Run(BadSelect, ProbeBadR1);
    Run(Busy, ProbeCardBusy);
    Run(BusyThenReady, ProbeOk);
    Run(BusyWithError, ProbeHostError);
    Run(R5Error, ProbeBadR5);
    Run(RestoreBreak, ProbeRestoreFailed);
    Run(CisRange, ProbeBadCis);
    Run(CisLength, ProbeBadCis);
    Run(EndlessCis, ProbeBadCis);
    Run(ExplicitFn1, ProbeOk);
    Run(WrongId, ProbeWrongCard);
    puts("SDC1 probe mock: 20 cases plus pin checks passed (CCU, SDIO commands, CIS/MANFID validation, failure/restore)");
    RunPrepared(NoFault, 0, ProbeOk, 0);
    RunPrepared(ActiveOwner, 0, ProbeControllerOwned, 0);
    RunPrepared(NoFault, 1, ProbePinStateUnexpected, 0);
    RunPrepared(PinWriteRejected, 0, ProbePinSetupFailed, 0);
    RunPrepared(WlanHighRejected, 0, ProbePinSetupFailed, 0);
    RunPrepared(Cmd5TimeOut, 0, ProbeCommandTimeout, 0);
    RunPrepared(PinRestoreRejected, 0, ProbeRestoreFailed, 0);
    RunPrepared(NoFault, 0, ProbeOk, 1);
    RunPrepared(Cmd5TimeOut, 0, ProbeCommandTimeout, 1);
    RunPrepared(HandoffBusy, 0, ProbeCardBusy, 1);
    RunPrepared(StopClockStuck, 0, ProbeClockTimeout, 1);
    RunPrepared(StopClockError, 0, ProbeHostError, 1);
    RunPrepared(StopClockReadback, 0, ProbeClockReadbackFailed, 1);
    RunPrepared(HandoffClockMismatch, 0, ProbeClockReadbackFailed, 1);
    RunPrepared(HandoffGateMismatch, 0, ProbeClockReadbackFailed, 1);
    RunPrepared(HandoffPgMismatch, 0, ProbeHandoffPinsChanged, 1);
    RunPrepared(HandoffRegOnLow, 0, ProbeHandoffPinsChanged, 1);
    RunPrepared(HandoffResetAssertRejected, 0, ProbeRestoreFailed, 1);
    RunPrepared(HandoffDriveMismatch, 0, ProbeHandoffPinsChanged, 1);
    RunPrepared(HandoffPullMismatch, 0, ProbeHandoffPinsChanged, 1);
    puts("SDC1 prepared probe mock: 20 cases passed (retention checks and no pin rollback if the controller is not isolated)");
    RunSetup(NoFault, ProbeOk, 5);
    RunSetup(WrongId, ProbeWrongCard, 0);
    RunSetup(FunctionOwned, ProbeFunctionAlreadyEnabled, 0);
    RunSetup(BlockSizeRejected, ProbeBlockSizeMismatch, 2);
    RunSetup(FunctionNotReady, ProbeFunctionNotReady, 3);
    RunSetup(F0WriteRejected, ProbeBadR5, 4);
    puts("D80 isolated setup mock: exact CMD52 order, 1 ms wait, bounded F1 readiness, and host/pin restore passed");
    return 0;
}
