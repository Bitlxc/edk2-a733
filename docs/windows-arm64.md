# Orange Pi 4 Pro Windows ARM64 development

This branch is based on `by-ai-for-ai/edk2-a733` commit `d56afa97`. It ports the
Windows ACPI table publisher from `Bitlxc/win11-arm64-orangepi4pro` commit
`e49658c` and imports the current AIC8800D80 SDPORT/WLAN prototype. The old
repository remains the reference for the earlier Windows boot image, USB
bring-up, and the U-Boot one-shot `/boot/edk2_stamp` recovery path. Do not
substitute a stock upstream SPI release for that recovery path.

## Firmware

The Orange Pi 4 Pro package retains upstream USB, display, and boot code.
The Windows ACPI publisher is opt-in (`A733_WINDOWS_ACPI=TRUE`), imports the
previous FADT, DSDT, MADT, GTDT, SPCR, and DBG2 generator, and uses upstream
debug logging. The DSDT describes the existing UART and USB resources. The
separate SDC1 lab SSDT is **never** included in the firmware: all three of
its nodes remain disabled. No SPI, boot, or board modification is required
to run the tests below.

Clone this branch as the overlay:

```bash
git clone --branch windows-arm64 https://github.com/Bitlxc/edk2-a733.git ~/edk2-a733
```

Follow the [upstream build prerequisites at this branch's base revision](https://github.com/by-ai-for-ai/edk2-a733/blob/d56afa97afb5d884baaa2270c2daf3d461cc46e2/README.md#build--deploy), steps 1–6, to prepare the pinned TianoCore workspace (`b03a21a63e`), BaseTools, platform source links, and EDK2 patches. For the overlay in step 5, use the checkout above instead of cloning upstream. From the TianoCore workspace, generate the tables and compile the opt-in firmware:

```bash
python3 Platform/OrangePi/OrangePi4ProPkg/AcpiTables/gen_acpi.py
export GCC_AARCH64_PREFIX=aarch64-linux-gnu-
. edksetup.sh BaseTools
build -p Platform/OrangePi/OrangePi4ProPkg/OrangePi4Pro.dsc -a AARCH64 -t GCC -b DEBUG -D A733_WINDOWS_ACPI=TRUE
```

This build command does not package or deploy an image. The combined port
has not booted on a board. In particular, the older Windows USB handoff
behavior and U-Boot packaging have not been revalidated on this upstream
revision. Do not flash the generated FD or replace any known-good image.

## Wi-Fi validation

- `bash drivers/wifi/aic8800/acpi/verify.sh` checks the merged namespace and
  resource conflicts, and produces the DSDT fingerprint used by the Windows
  collector.
- On Windows, `drivers/wifi/aic8800/acpi/test-sdc1-acpi.ps1` tests fingerprint
  handling using the generated `Platform.aml`; `test-sdc1-evidence.ps1` tests
  PnP classification. `collect-sdc1.cmd` captures read-only evidence.
- `drivers/wifi/aic8800/host/build.ps1 -ValidatePackage` uses Visual Studio
  and the WDK for the SDPORT mocks and ARM64 validation package. To include
  checks against separately obtained vendor BSP sources, set
  `A733_VENDOR_MMC_HEADER` to `bsp/drivers/mmc/sunxi-mmc.h` and
  `A733_VENDOR_CCU_SOURCE` to `bsp/drivers/clk/sunxi-ng/ccu-sun60iw2.c` in
  the vendor checkout. The rest of the tests run without those sources.
- The function-driver build needs four external U02 firmware assets. Follow
  the [asset manifest](../drivers/wifi/aic8800/firmware/u02/README.md) and
  run its verifier; the binaries themselves are not tracked.

Local build and mock results do not prove Windows has enumerated the two
SDIO functions or that Wi-Fi can connect. The host validation INF matches
only a synthetic ROOT ID; the WLAN platform remains disabled. Raw board
logs, deployable binaries, and suspended display experiments are not part
of this migration.
