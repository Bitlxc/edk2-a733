#ifndef A733_SDIO_PROBE_H
#define A733_SDIO_PROBE_H

#include <stdint.h>

/* SDC1 has its own clock and reset fields. */
#define PROBE_CCU_BASE       0x02002000U
#define PROBE_CCU_CLOCK      0x0D10U
#define PROBE_CCU_BUS        0x0D1CU
#define PROBE_MODULE_ENABLE (1U << 31)
#define PROBE_BUS_ENABLE    (1U << 0)
#define PROBE_RESET_RELEASE (1U << 16)

/* Main PIO types 4/10 share the PG layout. R_PIO type 1 contains PM1. */
#define PROBE_PG_CFG0  0x02000380U
#define PROBE_PG_DRV0  0x020003A0U
#define PROBE_PG_PULL0 0x020003B0U
#define PROBE_PM_CFG0  0x07025030U
#define PROBE_PM_DATA  0x07025040U

enum ProbeBlock { ProbeCcu, ProbeSmhc1, ProbePio };
enum ProbeStatus {
    ProbeOk, ProbeControllerOwned, ProbeClockReadbackFailed, ProbeResetTimeout,
    ProbeClockTimeout, ProbeCommandTimeout, ProbeHostError, ProbeBadR4,
    ProbeCardNotReady, ProbeBadR6, ProbeBadR1, ProbeCardBusy, ProbeBadR5,
    ProbeRestoreFailed, ProbeBadCis, ProbeWrongCard, ProbePinStateUnexpected, ProbePinSetupFailed,
    ProbeFunctionAlreadyEnabled, ProbeBlockSizeMismatch, ProbeFunctionNotReady,
    ProbeHandoffPinsChanged
};

struct ProbeIo {
    void *Context;
    uint32_t (*Read)(void *, enum ProbeBlock, uint32_t);
    void (*Write)(void *, enum ProbeBlock, uint32_t, uint32_t);
    void (*WaitUs)(void *, uint32_t);
    void (*Log)(void *, const char *, uint32_t);
};

int A733SdioPinsReady(uint32_t pgCfg0, uint32_t pmCfg0, uint32_t pmData);

/* Caller must verify board identity, pinmux, supply and WL-REG-ON before calling.
 * Does not initialize power or pins; only takes a cold, unowned SDC1 instance.
 */
enum ProbeStatus A733RunSdioProbe(const struct ProbeIo *io, int keepForHandoff);

/* Caller must verify board identity, both physical 1.8 V rails, and idle SDC1.
 * Temporarily configures PG0..5 and PM1 if they are disabled at entry.
 */
enum ProbeStatus A733RunPreparedSdioProbe(const struct ProbeIo *io, int keepForHandoff);

/* Isolated D80 setup test. Same prerequisites as the prepared probe. Always
 * restores the host/pins; cold power cycle before booting an OS or retrying. */
enum ProbeStatus A733RunD80SetupProbe(const struct ProbeIo *io);

#endif
