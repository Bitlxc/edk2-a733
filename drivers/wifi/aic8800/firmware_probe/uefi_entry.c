#include <Uefi.h>
#include "a733_sdio_probe.h"
#include "a733_wifi_power.h"
#include "../host/a733_smhc_regs.h"

static void Put(EFI_SYSTEM_TABLE *st, CHAR16 *text)
{
    st->ConOut->OutputString(st->ConOut, text);
}

static void Log(void *context, const char *label, uint32_t value)
{
    static const CHAR16 hex[] = L"0123456789ABCDEF";
    EFI_SYSTEM_TABLE *st = context;
    CHAR16 line[96];
    unsigned int n = 0, i;
    while (*label && n < 76) line[n++] = (unsigned char)*label++;
    line[n++] = ':';
    line[n++] = ' ';
    line[n++] = '0';
    line[n++] = 'x';
    for (i = 8; i > 0; --i) line[n++] = hex[(value >> ((i - 1) * 4)) & 15U];
    line[n++] = '\r';
    line[n++] = '\n';
    line[n] = 0;
    Put(st, line);
}

/* V and E temporarily use PL0/PL1 to read the PMIC. */
#define A733_PL_CFG0_ADDR  0x07025000U
#define A733_PL_DATA_ADDR  0x07025010U
#define A733_PL_TWI_MUX    0x22U

static uint32_t ReadMmio(UINTN address)
{
    uint32_t value;
    __asm__ volatile("dsb sy" ::: "memory");
    value = *(volatile uint32_t *)address;
    __asm__ volatile("dsb sy" ::: "memory");
    return value;
}

static int IsTargetFirmware(const CHAR16 *vendor)
{
    static const CHAR16 prefix[] = L"Orange Pi 4 Pro EDK2 Port";
    const CHAR16 *p = prefix;
    if (vendor == 0) return 0;
    while (*p) if (*p++ != *vendor++) return 0;
    return *vendor == 0 || *vendor == ' ';
}

static UINTN RegisterAddress(enum ProbeBlock block, uint32_t offset)
{
    if (block == ProbePio) return offset;
    return (block == ProbeCcu ? PROBE_CCU_BASE : A733_SMHC1_PHYS_BASE) + offset;
}

static uint32_t Read(void *context, enum ProbeBlock block, uint32_t offset)
{
    (void)context;
    return ReadMmio(RegisterAddress(block, offset));
}

static void WriteMmio(UINTN address, uint32_t value)
{
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint32_t *)address = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

static void Write(void *context, enum ProbeBlock block, uint32_t offset, uint32_t value)
{
    (void)context;
    WriteMmio(RegisterAddress(block, offset), value);
}

static void UpdateMmio(UINTN address, uint32_t mask, uint32_t bits)
{
    WriteMmio(address, (ReadMmio(address) & ~mask) | (bits & mask));
}

static void WaitUs(void *context, uint32_t us)
{
    EFI_SYSTEM_TABLE *st = context;
    st->BootServices->Stall(us);
}

static void WifiSetLow(void *context, unsigned int pin, int low)
{
    uint32_t shift = pin * 4U;
    (void)context;
    if (low) UpdateMmio(A733_PL_DATA_ADDR, 1U << pin, 0);
    UpdateMmio(A733_PL_CFG0_ADDR, 0xFU << shift, (low ? 1U : 0U) << shift);
}

static int WifiReadPin(void *context, unsigned int pin)
{
    (void)context;
    return (ReadMmio(A733_PL_DATA_ADDR) >> pin) & 1U;
}

static EFI_STATUS SnapshotWifiPower(EFI_SYSTEM_TABLE *st, int *railsReady)
{
    const struct WifiPowerBus bus = { st, WifiSetLow, WifiReadPin, WaitUs };
    uint32_t cfg = ReadMmio(A733_PL_CFG0_ADDR);
    uint32_t data = ReadMmio(A733_PL_DATA_ADDR);
    uint8_t enable, pg, pm;
    int ok;

    *railsReady = 0;
    Log(st, "PL CFG0 before", cfg);
    Log(st, "PL DATA before", data);
    /* Existing board firmware leaves the PMIC pins as inputs or muxed to TWI0.
     * An output, mixed/unknown mux or low line is an unexpected owner/state. */
    if (((cfg & 0xFFU) != A733_PL_TWI_MUX && (cfg & 0xFFU) != 0) || (data & 3U) != 3U) {
        Put(st, L"PMIC pins not idle or unexpected mux. No MMIO was written.\r\n");
        return EFI_NOT_READY;
    }
    ok = WifiPmicRead(&bus, WIFI_PMIC_ENABLE, &enable) &&
         WifiPmicRead(&bus, WIFI_PMIC_BLDO5, &pg) &&
         WifiPmicRead(&bus, WIFI_PMIC_CLDO1, &pm);
    UpdateMmio(A733_PL_DATA_ADDR, 3U, data);
    UpdateMmio(A733_PL_CFG0_ADDR, 0xFFU, cfg);
    Log(st, "PL CFG0 after", ReadMmio(A733_PL_CFG0_ADDR));
    if ((ReadMmio(A733_PL_CFG0_ADDR) & 0xFFU) != (cfg & 0xFFU)) {
        Put(st, L"PMIC pin mux restore failed. Cold power-cycle the board.\r\n");
        return EFI_DEVICE_ERROR;
    }
    if (!ok) {
        Put(st, L"PMIC register read failed.\r\n");
        return EFI_DEVICE_ERROR;
    }
    Log(st, "AXP8191 LDO enable (0x21)", enable);
    Log(st, "AXP8191 BLDO5 selector (0x2E)", pg);
    Log(st, "AXP8191 CLDO1 selector (0x2F)", pm);
    if ((enable & (WIFI_PMIC_BLDO5_ON | WIFI_PMIC_CLDO1_ON)) == (WIFI_PMIC_BLDO5_ON | WIFI_PMIC_CLDO1_ON) &&
        (pg & 0x1FU) == WIFI_PMIC_1V8 && (pm & 0x1FU) == WIFI_PMIC_1V8) {
        *railsReady = 1;
        Put(st, L"Both LDOs enabled and programmed for 1.8 V. Physical voltage not measured.\r\n");
    } else {
        Put(st, L"LDO enable or selector differs from the 1.8 V target.\r\n");
    }
    return EFI_SUCCESS;
}

static EFI_STATUS ReadOneKey(EFI_SYSTEM_TABLE *st, EFI_INPUT_KEY *key)
{
    EFI_STATUS status;
    UINTN index;
    do {
        status = st->BootServices->WaitForEvent(1, &st->ConIn->WaitForKey, &index);
        if (EFI_ERROR(status)) return status;
        status = st->ConIn->ReadKeyStroke(st->ConIn, key);
    } while (status == EFI_NOT_READY);
    return status;
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    struct ProbeIo io;
    EFI_INPUT_KEY key;
    EFI_STATUS status;
    enum ProbeStatus result;
    uint32_t pg, pm, pmData;
    int railsReady;
    int keepForHandoff;
    int testSetup;
    (void)image;
    if (st == 0 || st->ConOut == 0 || st->ConIn == 0) return EFI_UNSUPPORTED;
    Put(st, L"A733 / Orange Pi 4 Pro SDC1 SDIO probe (400 kHz, 1-bit)\r\n");
    if (!IsTargetFirmware(st->FirmwareVendor)) {
        Put(st, L"Unrecognized firmware vendor; no MMIO accessed.\r\n");
        return EFI_UNSUPPORTED;
    }
    Put(st, L"Press P for a read-only CCU/PIO snapshot.\r\n"
               L"V reads the Wi-Fi rail configuration from AXP8191 via PL0/PL1.\r\n"
               L"W enumerates with preconfigured PG0-PG5 and WL-REG-ON high.\r\n"
               L"E safely prepares, enumerates, then restores SDC1 and pins.\r\n"
               L"H tests enumeration, stops SDCLK and retains SDC1 platform state.\r\n"
               L"T tests volatile D80 SDIO setup and requires a cold power cycle afterward.\r\n"
               L"W/E/H/T require measured 1.8 V rails and exclusive SDC1.\r\n"
               L"H is an isolated experiment; capture logs and cold power cycle, no OS boot.\r\n"
               L"Any other key cancels.\r\n");
    status = ReadOneKey(st, &key);
    if (EFI_ERROR(status)) return status;
    keepForHandoff = key.UnicodeChar == L'H';
    testSetup = key.UnicodeChar == L'T';
    if (key.UnicodeChar == L'V') return SnapshotWifiPower(st, &railsReady);
    if (key.UnicodeChar != L'P' && key.UnicodeChar != L'W' && key.UnicodeChar != L'E' && !keepForHandoff && !testSetup) return EFI_ABORTED;
    pg = ReadMmio(PROBE_PG_CFG0);
    pm = ReadMmio(PROBE_PM_CFG0);
    pmData = ReadMmio(PROBE_PM_DATA);
    Log(st, "PG CFG0", pg);
    Log(st, "PM CFG0", pm);
    Log(st, "PM DATA", pmData);
    if (key.UnicodeChar == L'P') {
        Log(st, "SMHC1 CCU clock", Read(0, ProbeCcu, PROBE_CCU_CLOCK));
        Log(st, "SMHC1 CCU gate/reset", Read(0, ProbeCcu, PROBE_CCU_BUS));
        return EFI_SUCCESS;
    }

    io.Context = st;
    io.Read = Read;
    io.Write = Write;
    io.WaitUs = WaitUs;
    io.Log = Log;
    if (key.UnicodeChar == L'E' || keepForHandoff || testSetup) {
        if (testSetup) Put(st, L"T writes volatile SDIO registers; do not boot an OS afterward.\r\n");
        if (keepForHandoff) Put(st, L"H selected: isolated SDCLK stop and retention test.\r\n"
                                   L"H evidence: pad readback required.\r\n");
        Put(st, L"With both rails measured at 1.8 V and exclusive access confirmed, press Y.\r\n");
        status = ReadOneKey(st, &key);
        if (EFI_ERROR(status)) return status;
        if (key.UnicodeChar != L'Y') return EFI_ABORTED;
        status = SnapshotWifiPower(st, &railsReady);
        if (EFI_ERROR(status)) return status;
        if (!railsReady) return EFI_NOT_READY;
        result = testSetup ? A733RunD80SetupProbe(&io) : A733RunPreparedSdioProbe(&io, keepForHandoff);
    } else {
        if (!A733SdioPinsReady(pg, pm, pmData)) {
            Put(st, L"PG mux or PM1 is not ready; no MMIO was written.\r\n");
            return EFI_NOT_READY;
        }
        result = A733RunSdioProbe(&io, 0);
    }
    Log(st, "final result", (uint32_t)result);
    if (result == ProbeControllerOwned) {
        Put(st, L"SDC1 is not fully gated and held in reset. SDC1 and WLAN pins left alone.\r\n");
        return EFI_ACCESS_DENIED;
    }
    if (result == ProbePinStateUnexpected) {
        Put(st, L"PG0-PG5 or PM1 are not in the observed cold EDK2 state.\r\n");
        return EFI_NOT_READY;
    }
    if (result == ProbeRestoreFailed) {
        Put(st, L"SDC1 restore incomplete. Capture the log and cold power cycle. Do not boot an OS.\r\n");
        return EFI_DEVICE_ERROR;
    }
    if (keepForHandoff && result == ProbeOk) {
        Put(st, L"H retention: PG0-PG5, PM1 and 800 kHz SMHC1 retained; SD clock disabled.\r\n"
                   L"This does not validate Windows handoff or ACPI binding.\r\n"
                   L"Capture the logs and cold power cycle. Do not boot an OS.\r\n");
        return EFI_SUCCESS;
    }
    Put(st, L"Capture these logs, then cold power cycle before booting an OS or retrying.\r\n");
    return result == ProbeOk ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}
