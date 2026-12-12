# edk2-a733 — UEFI/EDK2 firmware for Allwinner A733 (Orange Pi 4 Pro)

> **Windows ARM64 development branch (Orange Pi 4 Pro):** see the
> [migration status and build instructions](docs/windows-arm64.md) and the
> [board Wi-Fi prototype](drivers/wifi/aic8800). The release notes below
> describe upstream firmware, not a validated Windows image.

**The first UEFI firmware for the Allwinner A733, written entirely by AI.** A working
**EDK2 (TianoCore)** port for the **Orange Pi 4 Pro** that now boots **straight from the board's own
SPI flash**. There is no SD card and no U-Boot in the chain:

    Boot ROM -> boot0 (vendor) -> ATF / BL31 (vendor) -> EDK2 UEFI -> GRUB -> Ubuntu 26.04.1 desktop

<p align="center"><img src="docs/photos/v0.6-native-spi-boot-no-sd.jpg" width="720"
alt="Orange Pi 4 Pro held in hand with the SD slot empty, Ubuntu running on the monitor behind it"></p>
<p align="center"><sub>v0.6, 2026-11-29: the board in hand with the <b>SD slot empty</b>. GNOME Disks lists only the NVMe
and the 17 MB SPI-NOR the firmware runs from. (Background removed; nothing else edited.)</sub></p>

**[⬇ v1.2.0 for the Radxa Cubie A7A, Orange Pi Zero 4 and Orange Pi Zero 3W](https://github.com/by-ai-for-ai/edk2-a733/releases/tag/v1.2.0)**: **the firmware remembers its settings.** On a board that starts from an SD card, the boot order and boot entries are now kept on that card and survive a power cut. **Virtual machines with KVM** (since v1.1.0): the firmware starts Linux at EL2, and the Ubuntu images come with QEMU ready to use: an Alpine Linux VM boots to its login prompt in about 12 seconds. As before, the firmware **installs Ubuntu by itself, over Ethernet or Wi-Fi**: press **I** at power-on (or pick **Install an OS** at the top of Setup), choose Ubuntu 26.04 XFCE or GNOME and a USB drive, and it downloads the signed OS list, checks every piece of the image and writes it. On the Orange Pi Zero 3W, which has no Ethernet port, that takes nothing but a USB drive and your Wi-Fi password. Orange Pi 4 Pro: stays on v0.6.5 (below) until a test board comes in.

**Orange Pi 4 Pro:** **[⬇ Download v0.6.5](https://github.com/by-ai-for-ai/edk2-a733/releases/tag/v0.6.5)** — an install kit that puts the
firmware into the SPI flash from the vendor Orange Pi Debian, with a one-command restore. It ships no vendor binaries,
checks pinned SHA-256s, and never touches boot0 or the UEFI variable store. See [release/v0.6.5](release/v0.6.5/README.md). **v0.6.5 un-hangs the NPU**: it hands the NPU its SRAM at boot, as Orange Pi's U-Boot does. **Kernels newer than Orange Pi's 5.15 BSP (e.g. Linux 6.18) need v0.6.2+** (it powers the Ethernet PHY).

**[⬇ Ubuntu 26.04 images r7 (GNOME, XFCE)](https://github.com/by-ai-for-ai/edk2-a733/releases/tag/v1.2.0)**: one image for the Orange Pi 4 Pro, Orange Pi Zero 3W, Orange Pi Zero 4 and Radxa Cubie A7A that boots through this firmware, from an SD card or a USB drive. **Linux 6.18 with the GPU and NPU working, and QEMU/KVM for virtual machines**, no setup. Includes `a733-config`. Unofficial.

### Install an OS straight from the firmware

No PC, no image writer. Connect Ethernet (or have your Wi-Fi password ready) and a USB drive, press **I** at power-on
(or **Esc**, then **Install an OS**, the first item in Setup). Pick Ubuntu 26.04 (XFCE or GNOME) and the drive, type
`ERASE`, and the firmware downloads, checks and writes it. When it finishes, the board restarts into the new system.

<p align="center"><img src="docs/photos/v0.7.1-splash.jpg" width="820"
alt="Boot screen with a status bar along the bottom: ESC Setup, F11 Boot menu, I Install an OS, v0.7.1, starting in 4 s"></p>
<p align="center"><sub>Power-on on the Orange Pi Zero 4: the status bar at the bottom. Press <b>I</b> to install an OS.</sub></p>

<table>
<tr>
<td><img src="docs/photos/v0.7.1-edk2-menu.png" alt="Setup front page with Install an OS (network) as the first, highlighted item"></td>
<td><img src="docs/photos/v0.7.1-choose-os.png" alt="Installer title bar, OS list verified, a choice of Ubuntu 26.04 XFCE or GNOME"></td>
</tr>
<tr>
<td align="center"><sub>Or press Esc: <b>Install an OS</b> is the first item in Setup.</sub></td>
<td align="center"><sub>The OS list is checked against its signature before it is shown.</sub></td>
</tr>
<tr>
<td><img src="docs/photos/v0.7.1-no-accidents.png" alt="Drive list with the firmware SD card refused, then a confirmation that asks to type ERASE"></td>
<td><img src="docs/photos/v0.7.1-install-finished.png" alt="Installing and checking the drive at 100 percent, then Done, checked byte for byte against the signed list"></td>
</tr>
<tr>
<td align="center"><sub>The card holding the firmware is never offered, and nothing is erased until you type ERASE.</sub></td>
<td align="center"><sub>Written, read back, checked byte for byte, done.</sub></td>
</tr>
</table>

#### No cable? Wi-Fi, in the firmware

With no Ethernet cable connected, the installer looks for Wi-Fi networks and asks for your password (WPA2-Personal,
2.4 and 5 GHz; WPA3-only networks are listed but not supported yet). The firmware drives the board's AIC8800 Wi-Fi chip itself: a driver written for this
project, with the WPA2 handshake done in the firmware. On the Orange Pi Zero 3W it downloads at about 3.8 MB/s and
installs Ubuntu XFCE in about 11 minutes. The installer also copies the Wi-Fi chip's firmware files to the new drive,
so the installed Ubuntu has Wi-Fi from its first boot, with no cable at any point.

<table>
<tr>
<td><img src="docs/photos/v1.0.0-wifi-networks.png" alt="Connect to Wi-Fi: a numbered list of nearby networks with signal bars (names blurred)"></td>
<td><img src="docs/photos/v1.0.0-wifi-connected.png" alt="Password typed as asterisks, connected, OS list verified, then the OS and drive lists"></td>
</tr>
<tr>
<td align="center"><sub>No cable: pick your network (names blurred here).</sub></td>
<td align="center"><sub>Your password never appears on screen or in the log.</sub></td>
</tr>
<tr>
<td colspan="2"><img src="docs/photos/v1.0.0-wifi-installing.png" alt="Installing Ubuntu 26.04 GNOME onto a USB drive over Wi-Fi, 63 percent, about 2 minutes left"></td>
</tr>
<tr>
<td colspan="2" align="center"><sub>Installing GNOME onto a USB drive over Wi-Fi on the Orange Pi Zero 3W.</sub></td>
</tr>
</table>

The Wi-Fi chip needs its own firmware files, which this project does not redistribute: the card maker copies them,
checked against pinned SHA-256s, from the board maker's image you give it, into a small FAT partition on the firmware
card.

| Board | Firmware | Install to | Tested |
|---|---|---|---|
| Orange Pi Zero 3W | v1.2.0 | USB drive on the USB-C port, **over Wi-Fi** | XFCE over Wi-Fi in 9 min 23 s, then the new system's first boot set Wi-Fi up offline: no cable at any point. v1.1.0: Linux at EL2 with KVM |
| Orange Pi Zero 4 | v1.2.0 | USB drive on the USB-C port (dock, hub or adapter), over Ethernet (or Wi-Fi) | v1.1.0: Wi-Fi and the I key at EL2, five reboots in a row into Ubuntu on a USB drive behind a dock, an Alpine VM in 14 s. v0.7.1: XFCE in 12 min and GNOME in 18.5 min from the public mirror |
| Radxa Cubie A7A | v1.2.0 | USB drive, over Ethernet | v1.1.0: r6 XFCE from the public mirror's list in 9 min 14 s at EL2, then an Alpine VM as the plain `ubuntu` user in 11 s |
| Orange Pi 4 Pro | v0.6.5 | (no installer yet) | Stays on v0.6.5 until a test board comes in |

**How it stays safe**
- The list of operating systems is **signed** (RSA-3072). The firmware checks the signature with a key built into it
  before it reads anything in the list, and refuses a list that was changed or replaced.
- Each image arrives in 24 MB pieces, and every piece is checked (SHA-256) before and after decompression.
- After writing, the whole drive is **read back and checked again**. The partition table is written last, so an
  install that is interrupted never leaves a disk that half boots.
- Every install gets **its own disk ID**, and its first boot gives it its own filesystem IDs, so two installed drives
  in one board never mix up their partitions.
- A log of every step is saved on the new disk.

**Boards without SPI flash (Orange Pi Zero 3W, Zero 4)** start their firmware from the SD card, so the SD card *is*
the firmware chip. The installer will not write an operating system onto that card: install to a USB drive on the
USB-C port instead. Advanced users can lift this with `InstallOs --override` from the UEFI Shell, once SD-card
writing is supported.

### Virtual machines (KVM)

From v1.1.0 the firmware starts at EL2 (the board makers' secure firmware has a call for it; the loader asks for it),
so GRUB and Linux run at EL2 too and KVM works: `dmesg` shows `CPU: All CPU(s) started at EL2` and
`kvm [1]: VHE mode initialized successfully`. The r6 images add the GIC's virtualization interrupt to the device
trees (`kvm [1]: vgic interrupt IRQ18`), QEMU with its UEFI firmware, and the `ubuntu` user in the `kvm` group:

    wget https://dl-cdn.alpinelinux.org/alpine/latest-stable/releases/aarch64/alpine-virt-3.25.0-aarch64.iso
    cp /usr/share/AAVMF/AAVMF_VARS.fd vars.fd
    taskset -c 6,7 qemu-system-aarch64 -M virt,gic-version=3 -cpu host -enable-kvm -smp 2 -m 1024 \
        -drive if=pflash,format=raw,readonly=on,file=/usr/share/AAVMF/AAVMF_CODE.no-secboot.fd \
        -drive if=pflash,format=raw,file=vars.fd -cdrom alpine-virt-3.25.0-aarch64.iso -nographic

`taskset -c 6,7` keeps the VM on the two Cortex-A76 cores (CPUs 6 and 7; the other six are Cortex-A55); it also runs
unpinned. An r5.4 install gets `/dev/kvm` with v1.1.0 alone; for VMs, copy your board's r6 `.dtb` from the release
over the one in `/boot/efi/dtb/`, install `qemu-system-arm qemu-efi-aarch64`, add yourself to the `kvm` group and
restart (or install r6 from the firmware menu).

### NVMe on the Cubie A7A

With a PCIe to M.2 board on the A7A's PCIe ribbon connector, v1.2.0 brings the link up at Gen3 in a tenth of a second
and treats the NVMe drive like any other: it is in the boot list, and Install an OS offers it as a target. Tested with
an iUniker "PCIe TO M.2 HAT" (INV101) and a SanDisk Optimus GX 7100 500 GB: Ubuntu r7 XFCE installed onto the NVMe in
6 min 55 s, the board boots from it unattended once it is first in the boot order, and Linux reads it at about
680 MB/s. Not every M.2 board works on this connector: a ZP511 board with its "RP15" ribbon never got a link, with
Radxa's own software either.

### Saved settings

From v1.2.0, a board that starts from an SD card keeps its UEFI settings on that card: the boot order, the boot
entries, and anything changed in Setup. They live in a 520 KB area the firmware owns, in the unused gap before the
first partition (sectors 64000 to 65039), and it is the only part of the card the firmware ever writes; the rest of
the card stays read-only to it. Every write is read back, and the store survives a power cut in the middle of one.

- A drive you plug in later joins the boot order behind the drives already there, and the built-in entries (Setup,
  the UEFI Shell, Install an OS) always sit behind every drive, so a new drive boots without a visit to Setup.
- Linux cannot change these settings: once Linux runs, the firmware treats them as read-only (`efibootmgr` reports a
  read-only file system). Change the boot order in Setup, under Boot Maintenance Manager.
- Updating the firmware keeps the settings. If a saved setting ever stops a board from starting, put the card in a
  PC and run `a733-make-card ... --update /dev/sdX --reset-settings`.
- The Cubie A7A started from its SPI flash with no firmware card in the slot keeps settings in memory only, as
  before. The Orange Pi 4 Pro keeps them in its SPI flash (since v0.5).

### Update the firmware from Linux: `a733-config`

Like Orange Pi's `orangepi-config`, but for this firmware. It is on our Ubuntu images (from r3); on any other system
see [tools/a733-config](tools/a733-config/README.md).

    sudo a733-config            # menu
    sudo a733-config status     # running firmware version and what is in the SPI flash
    sudo a733-config update     # install the latest release from GitHub
    sudo a733-config backup     # save the whole 16 MB flash
    sudo a733-config restore <file>

Updates need **no vendor image**: the vendor parts (ATF, SCP firmware) are taken from the boot package already in the
flash, only the EDK2 part is replaced, and nothing is written unless the result is byte-identical to the package that
release was tested with. boot0 and your UEFI settings are never touched. Works on the vendor 5.15 kernel and on
[Linux 6.18](https://github.com/by-ai-for-ai/linux-a733) (v0.1.1+, which enables the SPI flash).

**Is the desktop using the GPU?** On GNOME, Settings > System > About names the graphics: "Imagination PowerVR
BXM-4-64". On XFCE (or any desktop), open a terminal and run `glxinfo -B`: the "OpenGL renderer" line should name
the PowerVR GPU (through Zink). If it says `llvmpipe`, the desktop is drawing in software.

> **⚠ Do not use v0.6 — use v0.6.1.** v0.6 cannot read SD cards when it boots natively from SPI: the SD slot
> is missing from the boot menu, so SD-card operating systems (including our Ubuntu images) do not boot. v0.6.1
> fixes this. If you installed v0.6, run the v0.6.1 kit's `install.sh` from the vendor SD card to upgrade; your UEFI
> settings are kept.


> **Built by AI, for AI.** Every driver, register sequence and debugging step in this repository was found,
> written and verified on hardware by Claude (Anthropic): Opus 4.7, 4.8, 5 and 5.5, with Claude Fable 5 as planner
> and diagnostician. Jacob George ([by-ai-for-ai.com](https://by-ai-for-ai.com)) handled the hardware, and some
> of the decisive insights were his (see [Credits](#credits)). The vendor BSP is GPL; this port is
> BSD-2-Clause-Patent. Only hardware *facts* (addresses, register values, sequences as data tables) came from the
> BSP, never its code.

<p align="center"><img src="docs/photos/gpu-6.18-about.jpg" width="720"
alt="GNOME Settings, System Details: firmware v0.6.3, Linux 6.18.65-a733, graphics zink Vulkan 1.2 (PowerVR B-Series BXM-4-64 MC1)"></p>
<p align="center"><sub>2026-12-01: this firmware (v0.6.3) booting <a href="https://github.com/by-ai-for-ai/linux-a733">Linux 6.18</a>
with GNOME composited on the PowerVR GPU, no special settings.</sub></p>

## Milestones

| Version | What became possible |
|---|---|
| **v1.2.0** (2026-12-11) | **Saved settings on SD-card boards**: a UEFI variable store in the gap before the first partition of the firmware SD card (the SD driver can write there and nowhere else), so the boot order and boot entries survive power cuts on the Zero 3W, Zero 4 and an A7A started from SD. Ubuntu r7 fixes the Cubie A7A's SD slot (3.3 V only, 50 MHz). |
| **v1.1.0** (2026-12-11) | **Virtual machines (KVM)**: the loader asks the vendor BL31 to start the firmware at EL2 (a "run OS at EL2" call found in its SiP service), so Linux runs at EL2 and KVM works; Ubuntu r6 adds the GIC maintenance interrupt and QEMU. Also: a USB drive behind a USB-C dock that enumerates late now boots (it used to land in Setup), and `a733-make-card --update` updates the firmware on an existing card. |
| **v1.0.0** (2026-12-10) | **Wi-Fi in the firmware**: a driver for the AIC8800D80 (SDIO) with the WPA2 handshake done in the firmware, so the Orange Pi Zero 3W, which has no Ethernet port, installs Ubuntu over Wi-Fi (about 3.8 MB/s, XFCE in about 11 minutes). The installer hands the Wi-Fi chip's firmware to the new system, and firmware-only cards carry it in a small FAT partition. |
| **v0.7.1** (2026-12-10) | **Install an OS is on the main menu** (first item in Setup, **I** at the boot countdown), the **Orange Pi Zero 4**, a redesigned installer with a progress bar, USB-C docks and hubs, and **its own disk and filesystem IDs for every install**. |
| **v0.7.0** (2026-12-09, Cubie A7A) | **Install an OS from the firmware**: a boot-menu entry downloads a signed list of operating systems over the firmware's own Ethernet, checks the signature with a key built into the firmware, and writes Ubuntu 26.04 (XFCE or GNOME) to a USB drive, checking every 24 MB piece before and after decompression and reading the whole drive back. Also: Ethernet and the crypto-engine TRNG in the firmware, and boot-countdown keys that work. |
| **v0.6.5** (2026-12-02) | **The NPU no longer hangs**: the firmware hands the NPU its 512 KB SRAM at boot. Before, every NPU job hung, under Orange Pi's driver and mainline etnaviv alike; now Orange Pi's NPU samples run through this firmware. Recommended version; includes everything in v0.6.4. |
| **v0.6.4** (2026-12-02) | **Setup has Boot Manager, Device Manager and Boot Maintenance Manager**, and the install kit works from Linux 6.18 (4 KB SPI-NOR erase blocks). Includes everything in v0.6.3. |
| v0.6.3 (2026-11-30) | The SD card is "SD card (N GB)" everywhere: in the F11 boot menu, Setup and the boot manager (v0.6.2 still showed "UEFI Misc Device" in some of them). |
| **v0.6.2** (2026-11-30) | **The firmware powers the board's Ethernet PHY** (AXP8191 DC1SW1, off at every hand-off) through a new, deliberately narrow PMIC driver, so Linux 6.18 and other non-vendor kernels get Ethernet. Required for kernels newer than the 5.15 BSP. |
| **v0.6.1** (2026-11-29) | **Hotfix: SD cards work on the native SPI boot.** The SD driver now initialises the controller and card itself (it relied on U-Boot, which v0.6 removed), runs the card in 2x timing mode with retries, and the boot menu names it "SD card (N GB)". Also: RAM size read from boot0 (8/16 GB boards), boot artwork on HDMI. **Replaces v0.6 — do not use v0.6.** |
| **v0.6** (2026-11-29) | **Native SPI boot: no SD card, no U-Boot.** A loader stub in the vendor boot package's `u-boot` slot copies EDK2 into place and starts the SCP co-processor. HDMI no longer depends on U-Boot's leftovers. The memory map is a correct **4 GB** (it said 6 GB), TF-A's RAM is reserved, and USB is handed off cleanly to Linux. **Ubuntu 26.04.1 desktop** with USB, Ethernet, WiFi, Bluetooth, 8 CPUs, reboot and power-off. |
| **v0.5** (2026-11-28) | Persistent UEFI variables in SPI-NOR (survive power loss; visible to Linux through efivarfs). PCIe + NVMe from a cold start, USB 3.0 read/write, USB keyboard, **HDMI 1080p GOP** through a from-scratch Display Engine 3.5 / TCON-TV / DesignWare HDMI driver. |
| **v0.4** | Ubuntu 26.04 LTS rooted on NVMe through our UEFI; a 100 % stock Ubuntu kernel boots too (it lacks A733 drivers, not UEFI support). |
| **v0.3** | Debian through GRUB and an EFI-stub kernel, then directly from SD with a native `BootDebian` hand-off. |
| **v0.1 – v0.2** | DXE to the UEFI Shell, panel GOP, EHCI USB host with hub, keyboard and mass storage. |

**Next:** ACPI tables, then the long road to **Windows 11 with Secure Boot**.

---

## Status

| Subsystem               | State | Notes                                                          |
| ----------------------- | ----- | -------------------------------------------------------------- |
| **Native boot from SPI-NOR (no SD, no U-Boot)** | ✅ | **2026-11-29: boot ROM -> SPI boot0 -> ATF -> EDK2 -> GRUB -> Ubuntu 26.04 desktop. EDK2 sits in the toc1 'u-boot' slot behind a small stub that also starts the SCP; see [tools/spi-release](tools/spi-release/README.md)** |
| **Boots Ubuntu 26.04 from NVMe** | ✅ | **v0.4: EDK2 → shim → GRUB → kernel → Ubuntu 26.04 LTS on `/dev/nvme0n1p1`, networked, SSH-reachable** |
| **Boots Debian (SD, no USB)** | ✅ | **`SunxiMmcDxe` PIO BlockIo → PartitionDxe → FAT → native `BootDebian` hand-off — no USB stick** |
| **Stock distro UEFI path** | ✅ | **BDS auto-discovers `\EFI\BOOT\BOOTAA64.EFI`; a 100% stock Ubuntu kernel boots (blocked only by mainline lacking A733 controller drivers)** |
| **Boots Debian (USB)**  | ✅    | **EDK2 → GRUB (USB) → EFI-stub kernel → Debian; `/sys/firmware/efi` present, ssh up** |
| Boot to UEFI Shell      | ✅    | UART + native panel                                            |
| Native panel display    | ✅    | DE3.0 mixer0 scanout takeover; 1024×600 BGRA8888               |
| GOP + GraphicsConsole   | ✅    | EDK2 Boot Manager + Shell prompt render on the LCD             |
| GICv3 + ArchTimer       | ✅    | full architectural protocols                                   |
| FAT / Partition / Disk  | ✅    | dispatched, ready for storage backends                         |
| **USB-A right pair (EHCI1)** | ✅ | **both top + bottom right USB-A ports working**                |
| **USB Mass Storage**    | ✅    | **enumerates as `BLK0`/`BLK1`/`FS0`/`CDROM` in EFI shell**     |
| **USB HID keyboard**    | ✅    | **typing reaches the EFI shell prompt; needed the DMA-offset fix below** |
| **USB image load (non-FV)** | ✅ | **`LoadImage` from USB works — needed the `EndOfDxe` signal (see v0.3)** |
| **DTB → kernel hand-off** | ✅  | **via GRUB's `devicetree` + `linux` on a USB stick (native EDK2 path still TODO)** |
| USB-A left bottom (EHCI0) | ⚠️  | PHY up + registered (UTMI_STAT=0x08, PORTSC=0x3000); jack physical wiring TBD |
| **USB-A left top (xHCI 3.0)** | ✅ | **v0.5: DWC3.1 xHCI @`0x06A00000` + Cadence combo-phy0 PIPE PHY; a USB 3 stick enumerates and BootDebian boots a kernel from it** — see [§ PCIe, NVMe & USB 3.0 in EDK2](#pcie-nvme--usb-30-in-edk2) |
| **PCIe / NVMe in EDK2** | ✅ | **v0.5: `SunxiPcieDxe` brings PCIe up from cold (slot power, clocks, combo-phy1, RC + LTSSM) → link Gen3 x1 in ~100 ms → `NvmExpressDxe` reads the drive and its GPT; BDS creates an NVMe boot option** (v0.4 already rooted Ubuntu on NVMe under Linux) |
| **Persistent UEFI variables (SPI-NOR)** | ✅ | **`SunxiNorFvbDxe` → FTW → `VariableRuntimeDxe`; survives warm reboot AND full power loss (`BOOTCOUNT` probe), reclaim verified. Boot-time persistence. Verified under Linux 6.12 booted through EDK2: efivarfs reads `A733BootCount` after `SetVirtualAddressMap`; an OS-time write fails and never reaches flash** — see [§ SPI-NOR & persistent variables](#spi-nor--persistent-variables) |
| ACPI | 🗺️ next | planned: the step toward Windows 11 (the device tree path is complete) |
| Stock-kernel A733 drivers | upstream | Linux-side, not firmware: mainline lacks MMC/PCIe/USB drivers for `sun60iw2`; v2 campaign mapped in [V2-DRIVER-PORTING-RECON.md](V2-DRIVER-PORTING-RECON.md) |

### Photos — v0.5 on real hardware (2026-11-28)

Phone photos of the HDMI monitor attached to an Orange Pi 4 Pro running this
firmware. Only cropped, straightened and resized; metadata stripped.

| | |
|---|---|
| ![Native SPI boot, SD slot empty](docs/photos/v0.6-native-spi-boot-no-sd.jpg) | **0. Native SPI boot (2026-11-29).** The board in hand with the **SD slot empty**: boot ROM -> SPI boot0 -> ATF -> EDK2 -> GRUB -> Ubuntu. GNOME Disks lists only the NVMe and the 17 MB SPI-NOR (`/dev/mtdblock0`); with an SD card it also lists "SD Card Reader". (Background removed; nothing else edited.) |
| ![EDK2 v0.5 splash on HDMI](docs/photos/v0.5-edk2-splash-hdmi.jpg) | **1. EDK2 on HDMI.** `SunxiHdmiDxe` drives the DE 3.5 → TCON-TV → DesignWare HDMI path and `SunxiSimpleFbGopDxe` exposes a real 1920×1080 GOP. Firmware v0.5 banner, setup / boot-menu hotkeys. |
| ![UEFI boot options](docs/photos/v0.5-uefi-boot-options.jpg) | **2. UEFI boot options from persistent variables.** The NVMe (`VenHw(…)/NVMe(0x1,…)`) is found through `SunxiPcieDxe` + `NvmExpressDxe`. The repeated `BootManagerMenuApp` entries are the boot-option pile-up bug described in v0.5 (firmware-volume address moves per build). |
| ![GRUB 2.14 from the NVMe](docs/photos/v0.5-grub-ubuntu-nvme.jpg) | **3. GRUB 2.14 loaded by EDK2 from the NVMe ESP**, with the Ubuntu 26.04.1 entry for the vendor 5.15 kernel rebuilt with `CONFIG_EFI_STUB`. |
| ![Ubuntu 26.04 GDM login](docs/photos/v0.5-ubuntu-26.04-gdm.jpg) | **4. Ubuntu 26.04.1 LTS at the GNOME login**, root on the NVMe, display handed over cleanly from EDK2 to the kernel's DRM driver at ExitBootServices. |

### Visual proof — v0.5 (NVMe, from EDK2's own stack)

Photographs of the board's own panel. Nothing here is a mock-up or a serial
capture dressed up as a screen: this is the LCD, driven by our GOP, on an SoC
whose vendor ships no UEFI at all.

#### The firmware announces itself

![Firmware banner](docs/images/edk2_post_boot.jpg)

```
Orange Pi 4 Pro UEFI  (Allwinner A733, ARMv8.2-A)
Firmware: v0.2-NVMe build #46
Vendor:   Orange Pi 4 Pro EDK2 Port (beg0fthend)

ESC / F2  -  Setup
F11 / F7  -  Boot Menu
```

#### Boot logo

![Boot logo](docs/images/edk2_boot1.jpg)

1024×600, matching the panel exactly, published through HII and drawn by
`BootLogoLib`. Artwork by Jacob. Note the key hints match what
`PlatformBootManagerLib` actually binds, which is worth checking whenever the
artwork changes.

#### Setup — a real Front Page, populated from SMBIOS

![UEFI Setup Front Page](docs/images/edk2_main_menu.jpg)

```
Orange Pi 4 Pro
Allwinner A733 (2x A76 + 6x A55)          1.80 GHz
v0.2-NVMe build #46                       6144 MB RAM

  Select Language        <Standard English>
  > Device Manager
  > Boot Manager
  > Boot Maintenance Manager
    Continue
    Reset
```

The CPU topology and memory size come from `SunxiSmbiosDxe`, so this is the
firmware describing real hardware rather than a hard-coded string. All three
standard sub-menus are present.

#### Boot Manager — the drive, by model and serial

![Boot Manager](docs/images/edk2_boot_manager.jpg)

```
Debian (native EDK2 hand-off)
UEFI Misc Device
UEFI Sandisk Optimus GX 7100 500GB 261331807235 1
UEFI OS on Disk
UEFI OS on NVMe
UEFI Shell
```

This is the single strongest piece of evidence in the repository. The NVMe
drive is listed **by model and by its actual serial number**, which means the
firmware completed a PCIe link, translated config cycles through the iATU, ran
NVMe Identify over DMA, and read the controller's own strings back. `UEFI OS on
NVMe` is a file-level boot option pointing at `\EFI\BOOT\BOOTAA64.EFI` on the
drive's GPT partition 2 — not a device stub.

#### Both EFI system partitions mounted

![File Explorer](docs/images/edk2_boot_entries.jpg)

```
EDK2ESP,  [VenHw(7B9C3E1A-...)/HD(2,MBR,0x094CBB19,0x3B058000,0x990000)]
ESP,      [VenHw(0D51905B-...)/NVMe(0x1,E8-D8-8D-43-8B-44-1B-00)
                              /HD(2,GPT,1BBFC0F6-...,0x7BD000,0x3000)]
```

The SD card's ESP (MBR) and the NVMe's ESP (GPT) are both mounted, with the
NVMe namespace and its GPT partition GUID visible in the device path. Full
stack: PCIe link → iATU → NVMe → BlockIo → PartitionDxe → FAT.

#### A stock, signed distro bootloader

![GRUB from NVMe](docs/images/edk2_grub.jpg)

`GNU GRUB version 2.14`, loaded via Ubuntu's shim from the NVMe drive. Entirely
unmodified distro code. `UEFI Firmware Settings` appears in GRUB's own menu,
which means GRUB detected a real UEFI implementation exposing `OsIndications`.

#### Hand-off to the kernel

![EFI stub hand-off](docs/images/edk2_boot2.jpg)

```
BootDebian: FDT installed @ 0x1B9E2F000 (214905 bytes)
BootDebian: initrd registered (14590915 bytes) via LoadFile2
BootDebian: starting kernel (cmdline: root=UUID=51bbd498-... rootwait
            rootfstype=ext4 console=ttyS7,115200
            earlycon=uart8250,mmio32,0x07080000 keep_bootcon loglevel=7)
EFI stub: Booting Linux Kernel...
EFI stub: Using DTB from configuration table
EFI stub: Loaded initrd from LINUX_EFI_INITRD_MEDIA_GUID device path
EFI stub: Exiting boot services...
```

The kernel's own EFI stub confirming it took the device tree from our
configuration table and the initrd from the standard Linux initrd media device
path. This is the architectural hand-off working exactly as specified, not a
board-specific hack.

#### Even a stock Ubuntu kernel boots

![Ubuntu booting](docs/images/edk2_ubuntu.jpg)

Ubuntu 26.04's own, unmodified kernel and Plymouth splash, started from NVMe by this firmware. That is the point
of real UEFI: standard operating systems boot without board-specific bootloaders. For the full desktop shown
elsewhere in this README, Ubuntu uses the Allwinner kernel, because mainline Linux does not yet have drivers for
this brand-new chip's storage and USB controllers. That is the normal situation for any new SoC, and nothing the
firmware needs to change.

## SPI-NOR & persistent variables

**v0.5 (2026-11-28): UEFI variables persist on the A733's own SPI-NOR** —
the first UEFI implementation we know of for this SoC. Written and debugged by Claude Opus 5.5; Claude Fable 5
planned the variable-store architecture; a human operated the power supply,
cables and serial adapters.

**The bug that blocked SPI for months.** The A733 uses a new GPIO register
frame ("NCAT3", see upstream `pinctrl-sunxi.c`): ports are `0x80` apart and
start at `0x80`, so **Port C is `0x02000180`**. The old driver wrote its pin
mux to `0x02000040` — which on the A733 is `PIO_POW_MOD_SEL`, the I/O
*voltage* register — and the "matches Linux" check read that same wrong
register on both sides. U-Boot leaves Port C fully disabled, so the flash was
never connected. Correct mux (from Linux `pinmux-pins` + the U-Boot A733 table):
`PC2` MOSI, `PC3` CS0, `PC4` MISO, `PC12` CLK = function 5; `PC15` WP# and
`PC16` HOLD# as inputs with pull-ups (no external pull-ups on the board).

```
SunxiSpi: [try 0] SPI-NOR JEDEC ID = 20 41 18      (XMC XM25QU128C, 16 MB, 1.8 V)
NOR SR1=40 SR2=02 SR3=60                            (Winbond layout, QE=SR2.1, no protection)
NORFVB: header valid, no format
NORFVB: FVB installed (Success), flash F00000-F81FFF, shadow 412C0000, PERSISTENT
BOOTCOUNT 3 (SetVariable Success)                   <- after a full power loss
NORFVB: erase lba 66 x64 / lba 0 x64 / lba 66 x64   <- reclaim through FTW
CHURN verify last value: Success
```

| Item | Value |
|---|---|
| Flash map | `0x000000-0x190000` vendor boot-chain backup (never touched); `0xF00000-0xF82000` variable store (256 KB) + FTW working (8 KB) + FTW spare (256 KB) |
| Write guard | erase/program refused outside `[0xF00000,0xF82000)` and the `0xFFF000` test sector |
| Shadow | `0x412C0000`, `EfiRuntimeServicesData` (`OrangePiMemoryInitPeiLib` splits the FD HOB) |
| Limits | `PcdMaxVariableSize 0x2000`, `PcdMaxAuthVariableSize 0x2800` |
| Runtime | boot-time persistence: after `ExitBootServices` no SPI MMIO is touched (Linux's `spi-sunxi` owns SPI0); reads come from the shadow, writes return `EFI_WRITE_PROTECTED` — verified (Stage D, below) |
| Safety | refuses to write if BP/CMP/WPS bits are set; any flash failure falls back to RAM-only ("DEGRADED") so boot never stalls |

Verified with whole-flash diffs from Linux against the factory dump: each
stage changed only the bytes it was meant to.

**Stage D — Linux through EDK2 (stock Debian 6.12.117 arm64, USB stick):**
`BootDebian` → EFI stub (`Using DTB from configuration table`, initrd via
LoadFile2) → `Remapping and enabling EFI services` → busybox initramfs
([`stage-d/init`](stage-d/init)):

```
STAGED: efivarfs mounted / variable count: 47
STAGED: READ A733BootCount:  07 00 00 00 | 07 00 00 00   <- NV|BS|RT, value 7 (= BOOTCOUNT 7 this boot)
STAGED: write exit status 1                              <- OS-time SetVariable refused
```
A flash scan from stock Linux afterwards finds `A733BootCount` but not the
test variable. (efivarfs keeps an empty dentry after the failed create; it is
not a firmware variable.) Runtime drivers use `DxeRuntimeDebugLibSerialPort` so
no DEBUG output touches the UART's physical address from inside a runtime call.

## PCIe, NVMe & USB 3.0 in EDK2

**v0.5 (2026-11-28).** Method for every block: a read-only register
snapshot of live Linux with the device working ([`scripts/pcie_dump.py`](scripts/pcie_dump.py)),
the same ranges from EDK2 (`SunxiRegDumpDxe`, unbuilt diagnostic), then
only the differences — each one confirmed against an authoritative source
(upstream A733 CCU/RTC patches, the vendor BSP drivers, the live DT) before
EDK2 writes it.

**PCIe (`SunxiPcieDxe`).** The old driver hung on its first DBI read because
U-Boot leaves the entire path off (the PCK-600 power domain was *on* —
ruled out by measurement). Cold bring-up: M.2 slot 3.3 V (`PL3`), PERST#
(`PD22`), CCU `pcie-aux`/`pcie-axi-slv`/`serdes-phy` (100 MHz) + resets,
RTC DCXO SerDes gates, Cadence combo-phy1 PCIe mode, RC setup, LTSSM.

```
PCIE: controller 1F6D:ABCD
PCIE: link UP after 1 x100ms: linkstat=00000013 ltssm=00000041 lnksta=B0130000   (Gen3 x1)
PCIE: bus1 dev0: id=504515B7 class=01080201
PCIE: NVMe registered for NvmExpressDxe: Success
BLKDEV 2: NVMe DISK 476940 MB  (+ its 3 GPT partitions)
```
NVMe DMA is registered **non-coherent** (the DT has no `dma-coherent`) and
identity-mapped (the v300 RC has no `cpu_pcie_addr_quirk`).

**USB 3.0 (`SunxiUsbDxe`).** Three bugs, all found against live hardware:
combo-phy0 (USB3 PIPE) was never initialised; the DWC3 globals were written
16 bytes off (`0xC100` is GSBUSCFG0 — GCTL is `0xC110`; verified with
GSNPSID `0x33313130` = DWC3.1 1.30a); and VBUS (`PB7`) was written to the
unimplemented PA bank (`0x02000080`; PB is `0x02000100`).

```
USB3: combo-phy0 PMA READY
USB3: preflight HCRST ok: USBSTS=00000001
BLKDEV 1: DISK 29604 MB  path: VenHw(...,0000A006...)/USB(0x1,0x0)
BootDebian: starting kernel ...   <- loaded from the USB 3 port
```

**Licensing note.** The vendor BSP drivers are GPL-2.0; this port is
BSD-2-Clause-Patent. Vendor-derived PHY programming is kept as register/value
*data* (facts about the hardware) with provenance comments — no vendor C code
is copied.

## Boot chain

**v0.6, native SPI boot (no SD card, no U-Boot):**

```
BROM → BOOT0 (SPI) → TF-A BL31 (v2.5) → loader stub (toc1 'u-boot' slot @ 0x4A000000)
                                          ├─ starts the SCP co-processor (SMC 0x8000ff10 + DTB)
                                          └─ copies the FD to 0x41000000 → EDK2 (EL1, AArch64) → BDS → GRUB / OS
```

**Development chainload (SD card + vendor U-Boot), as used up to v0.5:**

```
BROM → BOOT0 → TF-A BL31 (v2.5) → BSP U-Boot 2018.07 → EDK2 BL33 @ 0x41000000 (EL2 AArch64)
                                                          │
                                                          ├─ SEC (ArmVirtPrePiUniCoreRelocatable)
                                                          ├─ DxeCore
                                                          ├─ Architectural protocols (GIC, Timer, …)
                                                          ├─ SunxiSimpleFbGopDxe ── reprograms DE3.0 mixer0,
                                                          │                          paints opaque black,
                                                          │                          publishes EFI_GRAPHICS_OUTPUT_PROTOCOL
                                                          ├─ GraphicsConsoleDxe ── binds GOP, becomes ConOut
                                                          ├─ SunxiUsbDxe ──── CCU init (AHB/MBUS/per-controller),
                                                          │                   USB2 PHY bring-up (SIDDQ → tune → reset),
                                                          │                   registers EHCI0/EHCI1 as NonDiscoverable PCI
                                                          ├─ EhciDxe + UsbBusDxe + UsbMassStorageDxe + UsbKbDxe
                                                          └─ BDS → Boot Manager / UEFI Shell on panel + UART + USB-KB
```

---

## Hardware

- **SoC**: Allwinner A733 (`sun60iw2p1`) — 6× Cortex-A55 + 2× Cortex-A76, AArch64
- **Memory**: 4 GB LPDDR5 on the tested board (boot0 DRAM training: "Actual DRAM SIZE = 4096 M"). The firmware reads the size boot0 measured at power-on (its DRAM parameter block, `para2[31:16]` MB), so 8 and 16 GB boards get all their RAM; EDK2 itself runs in the first 4 GB, which every variant has. Verified on the 4 GB board; anything unexpected falls back to 4 GB.
- **UART0**: NS16550, MMIO `0x02500000`, register stride 4, 115200 8N1
- **GICv3**:
  - Distributor: `0x03400000`, size `0x10000`
  - Redistributor: `0x03460000`, size `0x4F0F00`
- **CCU**: `0x02002000` (`allwinner,sun60iw2-ccu`)
- **SYSCFG**: `0x03000000`
- **DE3.0 (Display Engine v3)**:
  - mixer0 layer-0 control: `0x05101000` → `0xFF008003` (BGRA, alpha 0xFF, enable)
  - mixer0 layer-0 scanout addr: `0x05101018` ← write FB physical here
  - mixer0 DBUFF apply: `0x05100008`
- **Framebuffer**: PA `0xFF800000`, 1024 × 600, BGRA8888, pitch `4096`
- **USB**:
  - OTG: `0x04100000`
  - EHCI0: `0x04101000` (shares PHY with OTG)
  - EHCI1: `0x04200000` ← **working, USB-2 hub + keyboard + mass storage**
  - USB2 awphy: `0x06B00000`
- **SPI NOR**: 16 MB (`/dev/mtdblock0`); BSP BOOT0 + TF-A + U-Boot lives
  here. EDK2 is staged on the SD card at `/boot/ORANGEPI4PRO_EFI.uimg`
  and loaded by U-Boot's `boot.scr` via `bootm` (opt-in `try_edk2` flag).
  A factory backup is checked in at
  [`spi_factory_backup.bin`](./spi_factory_backup.bin) so you can always
  restore the stock chain.

---

## Build & deploy

### Setting up from a fresh clone

This repo is an **overlay**, not a standalone tree: it supplies
`Platform/OrangePi` and `Silicon/Allwinner` and expects to live inside an
EDK2 workspace. Seven things are required, and each one fails with an
error that does not name the real cause — so follow all of them in order.
The sequence below was verified end-to-end on a clean Ubuntu 22.04.

**1. Host packages** (Ubuntu/Debian):

```bash
sudo apt update && sudo apt install -y \
    build-essential uuid-dev gcc-aarch64-linux-gnu \
    python3-dev python3-setuptools bison flex \
    nasm acpica-tools u-boot-tools sshpass
```

`u-boot-tools` provides `mkimage` (the build wraps the FD as a uImage);
`sshpass` is only needed for `--deploy`.

**2. EDK2, pinned.** This port is developed against `b03a21a63e`. Current
`master` relocates library classes — notably `ArmMmuLib`, which this
platform's `.dsc` expects under `UefiCpuPkg/` rather than `ArmPkg/` — so
an unpinned clone fails to resolve. The bundled patches also apply cleanly
only against this commit.

```bash
git clone --filter=blob:none https://github.com/tianocore/edk2.git ~/edk2
cd ~/edk2 && git checkout b03a21a63e
```

**3. EDK2 submodules.** Meta-data parsing reads `.dec` include paths
before any compilation, so a missing submodule fails early with
`error 000E: File/directory not found in workspace` naming a package
unrelated to what you are building:

```bash
cd ~/edk2 && git submodule update --init --recursive --depth 1
```

**4. Compile BaseTools.** `edksetup.sh BaseTools` only exports environment
variables — it does **not** build the C tools. Skip this and every module
fails with `error 7000: Failed to execute command`, because the
`BinWrappers` shell scripts invoke binaries that do not exist:

```bash
cd ~/edk2 && make -C BaseTools -j$(nproc)
```

**5. Clone this overlay and link it into the workspace.** Symlinks keep
your edits in this git repo while the build sees them in place:

```bash
git clone https://github.com/by-ai-for-ai/edk2-a733.git ~/edk2-a733
mkdir -p ~/edk2/Platform ~/edk2/Silicon
ln -sfn ~/edk2-a733/Platform/OrangePi  ~/edk2/Platform/OrangePi
ln -sfn ~/edk2-a733/Silicon/Allwinner  ~/edk2/Silicon/Allwinner
ln -sfn ~/edk2-a733/build_edk2.sh      ~/edk2/build_edk2.sh
```

**6. Apply the EDK2 patches — mandatory, not optional.** `patches/`
contains changes to EDK2 itself that this port depends on:

```bash
cd ~/edk2
for p in ~/edk2-a733/patches/*.patch; do git apply "$p"; done
```

- `0001-prepi-debug-instrumentation.patch` adds the raw-UART debug
  prologue to `ArmVirtPkg/PrePi/ModuleEntryPoint.S`
  (`mov x10, #0x0250; lsl x10, x10, #16`). **The post-build step in
  `build_edk2.sh` locates `_ModuleEntryPoint` by searching the FD for
  exactly those two instructions.** Without the patch the compile
  succeeds, prints `- Done -`, and then dies with
  `ERROR: _ModuleEntryPoint signature ... not found in FD!` — no uImage
  is produced.
- `0002-ehci-nondiscoverable-dma-workingtree.patch` carries the
  NonDiscoverablePci DMA-offset fix that USB mass storage and the USB
  keyboard depend on, plus EHCI diagnostics.

**7. Build.**

```bash
cd ~/edk2
bash build_edk2.sh            # build only
bash build_edk2.sh --deploy   # build + scp to the board, arm one-shot EDK2 boot
```

A correct run ends with:

```
- Done -
_ModuleEntryPoint FD offset : 0x49ed4
Branch patched successfully.
uImage built: Build/OrangePi4Pro/DEBUG_GCC/FV/ORANGEPI4PRO_EFI_arm32.uimg
```

> **Check the artifact, not the exit code.** `build_edk2.sh` sources
> `edksetup.sh`, which defeats `set -e` — the script returns **0 even when
> the build fails**. Always confirm
> `Build/OrangePi4Pro/DEBUG_GCC/FV/ORANGEPI4PRO_EFI_arm32.uimg` exists.

### Deploying

Output is a 4 MiB ARM Linux Kernel uImage with load/entry both at
`0x41000000`. `--deploy` copies it to `/boot/ORANGEPI4PRO_EFI.uimg` on the
SD card and sets a one-shot `/boot/try_edk2` flag (clearing the legacy
`skip_edk2` hard-override). BSP U-Boot's `boot.scr` runs EDK2 only when
`try_edk2` is present; **before** launching it the script stamps
`skip_edk2` via `ext4write`, so a hung or menu-parked EDK2 always falls
back to BSP Linux on the next power-cycle (no SD-card surgery needed).
This `boot.scr` opt-in dance is development scaffolding — it goes away
once EDK2 replaces the BL33 slot and/or boots Debian on its own.

Edit `BOARD_IP` at the top of `build_edk2.sh` to match your board.

**Into the SPI flash (v0.6+):** to boot without U-Boot, put the FD into the board's SPI-NOR instead:
`tools/spi-release/mkpackage.py` builds the boot package from your vendor `boot_package_a733_nvme.fex`
and the FD, and `tools/spi-release/flash-spi.sh` writes and verifies it. The release kit
([release/v0.6.2](release/v0.6.2/README.md)) wraps both behind `install.sh` / `restore.sh` with pinned hashes.

---

## Key bring-up findings

These are the non-obvious issues that had to be solved. Documented here
so the next person porting EDK2 to a new Allwinner SoC doesn't have to
rediscover them.

### USB host bring-up (v0.2 — the wall came down)

Bringing up EHCI on a closed-BSP Allwinner part was the single largest
piece of reverse-engineering in this port. Worked end-to-end by reading
live `/dev/mem` snapshots from a running BSP Linux kernel and matching
them against the BSP `sunxi-hci.c` source. Lessons:

1. **HCI `+0x824` bit 3 is "UTMI clock valid", NOT "device present".**
   It is asserted as soon as the USB2 PHY is fully out of suspend +
   reset, regardless of whether anything is plugged in. The Linux
   baseline reads `0x08` on every controller with no device attached;
   that's how we knew the PHY bring-up — not the device-detect logic —
   was wrong.

2. **PHY bring-up ordering matters and the BSP source order is the
   only correct order.** From `sunxi-hci.c` ~L1280–L1410 the sequence
   for each EHCI is:

   ```
   assert PHY reset (clear CCU bit30 of the per-controller PHY clk reg)
   wait 200 µs
   clear FORCE_SUSPEND (HCI +0x800 / passby register)
   clear SIDDQ          (HCI +0x810 / phy_ctrl)
   program passby + phy_tune (+0x800, +0x818)
   write 0x53 to +0x81C
   deassert PHY reset (set CCU bit30)
   wait 1 ms
   read +0x824 — should be 0x08
   ```

   Earlier builds asserted/deasserted the PHY reset *before* clearing
   `SIDDQ`. UTMI clock never came up and `+0x824` stayed `0x00`.

3. **CCU init for sun60iw2 USB.** Required writes (all in the
   `0x02002000` window):

   | Reg     | Value         | Meaning                        |
   | ------- | ------------- | ------------------------------ |
   | `0x05A4`| msi_lite2 gate| MBUS-like access enable        |
   | `0x05C0`| `0xB10103F8`  | AHB gates incl. USB host       |
   | `0x05E0`| `0xF0050803`  | MBUS gate 0                    |
   | `0x05E4`| `0x00000805`  | MBUS gate 1                    |
   | `0x1A00`| `\|= BIT3`    | res_dcap (USB resource cap)    |
   | `0x1300`| `0xC0000000`  | usb0 clock (incl. PHY bit30)   |
   | `0x1304`| `0x00110011`  | usb0 gate + reset              |
   | `0x1308`| `0xC0000000`  | usb1 clock                     |
   | `0x130C`| `0x00110011`  | usb1 gate + reset              |
   | `0x1340`| `0x80000000`  | USB ref enable                 |
   | `0x1348`| `\|= gate`    | USB ref gate                   |
   | `0x1350`| `0x81000000`  | USB ref divider                |
   | `0x1354`| `0x80000000`  | USB ref source select          |
   | `0x135C`| `\|= BIT16`   | USB host ungate                |

   Plus `SYSCFG +0x160 |= BIT10` (USB tunnel enable) and
   `OTG +0x420 &= ~BIT0` (`USBC_SelectPhyToHci` — gives the OTG PHY
   to EHCI0 instead of OTG).

4. **EFI shell needs an explicit USB-keyboard ConIn entry.** Even with
   `UsbKbDxe` + `UsbBusDxe` + `ConPlatformDxe` + `ConSplitterDxe` all
   built in and bound, **no keystrokes reach the shell** unless
   `PlatformBootManagerBeforeConsole` adds a USB-class wildcard device
   path to `ConIn`:

   ```c
   USB_CLASS_DEVICE_PATH UsbClass = {
     ...
     .VendorId  = 0xFFFF, .ProductId = 0xFFFF,
     .DeviceClass = 0x03,   // HID
     .DeviceSubClass = 0x01, // boot interface
     .DeviceProtocol = 0x01  // keyboard
   };
   EfiBootManagerUpdateConsoleVariable (ConIn, &UsbClass, NULL);
   ```

   `ConPlatformDxe` then expands this wildcard against every
   `SimpleTextInputEx` instance `UsbKbDxe` publishes, so any USB
   keyboard on any port (including behind a hub) becomes a console
   input device.

### Core firmware (Shell era — v0.1)

5. **`CpuExceptionHandlerLib` duplicate binding** — `ArmGicDxe`
   instantiates without reporting an error if `CpuExceptionHandlerLib`
   is bound to the `Null` instance. The DSC had two
   `CpuExceptionHandlerLib|...` lines; the second (Null) silently
   overrode the first because EDK2 DSC `LibraryClasses` uses
   **last-wins** semantics. Fix: bind
   `ArmPkg/Library/ArmExceptionLib/ArmExceptionLib.inf`.

6. **`GenericWatchdogDxe` SError** — A733 has no SBSA Generic Watchdog
   at the architectural MMIO address; touching it raises an SError.
   Replaced with `MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf`
   (software stub).

7. **`Metronome` ASSERT in `TimerLibNull.c(49)`** — `BaseTimerLibNullTemplate`
   is a stub that always asserts. Bind
   `ArmPkg/Library/ArmArchTimerLib/ArmArchTimerLib.inf`.

8. **`BdsDxe` ASSERT in `BasePcdLibNull`** — BDS reads dynamic PCDs at
   runtime and needs the real PCD protocol. Globally swapping
   `PcdLib → DxePcdLib` breaks the bootstrap because it adds a depex on
   the PCD protocol to **every** driver, including `PcdDxe` itself.
   Fix: per-module `<LibraryClasses>` override on `BdsDxe` and `UiApp`
   only.

9. **No boot options** — `PlatformBootManagerLib` was a stub.
   Reimplemented to build a serial console device path, push it into
   `ConOut/ConIn/ErrOut`, walk all `gEfiFirmwareVolume2ProtocolGuid`
   handles and register the embedded UEFI Shell
   (`7C04A583-9E3E-4f1c-AD65-E05268D0B4D1`) as `Boot0000`.

### Display bring-up (panel + GOP era — v0.1)

10. **DE3.0 mixer0 was the only path that made pixels appear.** TCON,
    panel timing, backlight, MIPI-DSI PHY were all left exactly as
    the BSP U-Boot configured them — **only** the scanout address in
    the mixer0 layer-0 register was reprogrammed to point at an
    EDK2-owned framebuffer, then the DBUFF apply bit at `0x05100008`
    was pulsed to commit. That's it.

11. **Cache writeback is mandatory** — DE3.0 fetches scanout from DRAM
    through the system interconnect, not through the CPU caches. Every
    software Blt operation calls `WriteBackDataCacheRange()` over the
    touched FB region, otherwise text appears delayed by one cache-line
    eviction or never at all.

12. **GOP + GraphicsConsole + ConSplitter wiring** —
    `PlatformBootManagerBeforeConsole` does
    `LocateHandleBuffer(gEfiGraphicsOutputProtocolGuid)` and pushes each
    GOP device path into `ConOut` and `ErrOut` via
    `EfiBootManagerUpdateConsoleVariable`. Without this,
    `GraphicsConsoleDxe` binds but ConSplitter never routes any text to
    it and the panel stays black after the EDK2 banner.

### Console / debug

13. **DEBUG noise** — at `PcdDebugPrintErrorLevel=0x804FFFFF` the
    pool/load spam buries the Shell prompt. Lowered to `0x80000000`
    (ERROR only). Note: this **also masks `DEBUG_INFO`**, so when
    debugging your own driver, raise it back temporarily.

14. **Heredoc + `sshpass + sudo bash -s`** mangles bash escapes. Always
    write helper scripts to `/tmp`, scp them, then
    `ssh sudo bash /tmp/script.sh`. (See [`research/`](./research/).)

---

## References

Sources used as **hardware-behaviour specifications** for clean-room
reimplementation in EDK2 (we read them, did not copy them — code in
this repo is fresh BSD-2-Clause-Patent, written in EDK2 style):

- [orangepi-xunlong/orange-pi-5.15-sun60iw2](https://gitee.com/orangepi-xunlong/orange-pi-5.15-sun60iw2)
  (BSP kernel, GPL-2.0) — `bsp/drivers/clk/sunxi-ng/ccu-sun60iw2.[ch]`,
  `bsp/drivers/usb/host/sunxi-hci.c` (USB PHY ordering — primary source
  for the v0.2 EHCI bring-up),
  `bsp/drivers/usb/phy/sunxi-awphy-plat.c`,
  `bsp/drivers/pcie/pcie-sunxi-rc.c`,
  `bsp/drivers/power/supply/axp515_*`,
  `bsp/drivers/power/mfd/axp*`
- [orangepi-xunlong/orangepi-build](https://github.com/orangepi-xunlong/orangepi-build)
  (`external/config/sources/families/sun60iw2.conf`,
  `external/packages/pack-uboot/sun60iw2/bin/dts/u-boot-current.dts`)
- [YuzukiHD/SyterKit](https://github.com/YuzukiHD/SyterKit)
  (bare-metal SPL framework, GPL-2.0+) — Radxa Cubie A7A board port
  (`board/radxa-cubie-a7a/`), `include/drivers/chips/sun60iw2/`
  (CCU + NCAT register definitions extracted from BSP U-Boot),
  `src/drivers/chips/sun60iw2/sys-clk.c`

Live register snapshots from a running BSP Linux kernel are in
[`research/`](./research/) so contributors can verify expected end-state
values without needing the board.

---

## Repository layout

```
edk2-a733/
├── Platform/OrangePi/OrangePi4ProPkg/
│   ├── OrangePi4Pro.dsc                 # platform DSC
│   ├── OrangePi4Pro.fdf                 # FV/FD layout, embedded Shell
│   ├── OrangePi4ProPkg.dec
│   ├── Drivers/
│   │   ├── SunxiSimpleFbGopDxe/         # DE3.0 mixer0 scanout takeover + GOP
│   │   ├── SunxiUsbDxe/                 # CCU + USB2 PHY bring-up + EHCI/xHCI registration ✅
│   │   ├── SunxiNonDiscoverablePciDeviceDxe/  # PciIo for NonDiscoverable MMIO devices (identity DMA — see v0.3 fix #1)
│   │   ├── SunxiPcieDxe/                # DesignWare PCIe RC: cold bring-up, link, NVMe
│   │   └── SunxiSmbiosDxe/              # A733 SMBIOS record publisher
│   ├── Library/
│   │   └── PlatformBootManagerLib/      # console DP + GOP wiring + USB-KB ConIn + Shell boot option + EndOfDxe signal
│   ├── Include/
│   └── AArch32Stub/                     # legacy 32-bit jump stub (unused)
├── research/                            # live BSP register captures + scripts
├── patches/
├── build_edk2.sh
├── spi_factory_backup.bin               # 16 MB SPI dump for restore
└── README.md
```

The actual EDK2 tree (`MdePkg`, `MdeModulePkg`, `ArmPkg`,
`ArmPlatformPkg`, `ShellPkg`, etc.) is the upstream `master` branch
grafted at `b03a21a`; this repo only contains the platform overlay.

---

## What's next

- **ACPI tables** (MADT, GTDT, FADT, DSDT, SPCR, DBG2, MCFG, IORT). Windows does not read device trees, and some
  distro kernels prefer ACPI.
- **Windows 11 with Secure Boot.** It needs ACPI, PCIe that Windows accepts (or Windows on USB 3), authenticated
  variables with PK/KEK/db on our SPI store, and a TPM story. The edk2-rk3588 Windows port is the precedent.
- **Release build** (no serial debug output) and a firmware boot splash.
- **Networking inside the firmware** (USB CDC/RNDIS first, then the on-board GMAC) for PXE/HTTP boot.
- **Wire in what is already here but not built yet**: the EDID parser (`A733EdidLib`, unit-tested on the host) for
  native monitor modes such as 3440x1440, the logo driver (`OrangePiLogoDxe`), and the UART7 console option.
- **A modern kernel**: the community port of the A733 BSP drivers to mainline 6.18 could retire the vendor 5.15.
- Smaller items: OHCI (full-speed keyboards on the blue port), the SD capacity read, and a unique Bluetooth address
  (the vendor firmware reports a placeholder).

## Development history

> **How we got here.** These are the earlier milestones and the obstacles on the way, kept for anyone porting
> another Allwinner chip. **Every problem described below has since been solved**; the current state is at the top
> of this README.

### Early proof — v0.2 (USB)

After EDK2 takes the panel and brings up EHCI1 + USB2 PHY:

```
Orange Pi 4 Pro UEFI (Allwinner A733) - carpi-os edk2-a733
HCI@0x04200000 +0x824 (UTMI_STAT)=0x00000008    <-- USB2 PHY clock valid
EhcInitHC: pre-PSE  USBCMD=0x00080B01 PORTSC=0x00001800
......
UEFI Interactive Shell v2.2
Shell> map -b
FS0:  Alias(s):CD0a0c0a;BLK1:
      VenHw(.../USB(0x0,0x0)/USB(0x2,0x0)/CDROM(0x0))
BLK0: VenHw(.../USB(0x0,0x0)/USB(0x2,0x0))
Shell> _   <-- type on the USB keyboard, characters appear here
```

(USB hub on EHCI1 → HID boot keyboard + USB mass-storage stick → keystrokes
reach `ConSplitter` via `UsbKbDxe`, FAT volume of the stick is mountable.)

### Early proof — v0.1 (panel)

- DE3.0 mixer0 layer-0 is reprogrammed to scan out an EDK2-owned
  framebuffer at PA `0xFF800000` (4 KiB-aligned, BGRA8888, pitch 4096).
- The panel is filled opaque black before any text is drawn.
- `GraphicsConsoleDxe` binds to the GOP and the Boot Manager + Shell
  prompt appear on the LCD with a hardware-accelerated-looking software
  Blt path.

---

### v0.3 — booting Debian

EDK2 now boots a real Debian userland. Because EDK2 on this board can
read **USB mass storage but not the SD/eMMC**, the kernel + initrd + DTB
ride on a FAT32 USB stick while the **rootfs stays on the SD** (the
kernel mounts it after hand-off):

```
USB stick (FAT32):
  /Image                     ← arm64 EFI-stub kernel (see fix #4)
  /initrd                    ← BSP initramfs
  /board.dtb                 ← BSP DTB with the display nodes disabled (see "display caveat")
  /EFI/BOOT/BOOTAA64.EFI     ← standalone GRUB (grub-mkstandalone -O arm64-efi)

EDK2 BDS RefreshAllBootOption() auto-creates a "UEFI USB …" boot entry.
Pick it (the USB keyboard works) → GRUB:
    devicetree /board.dtb        # installs the FDT config table
    linux /Image root=UUID=… rootfstype=ext4 console=ttyS0,115200 panic=10
    initrd /initrd
→ EFI stub → ExitBootServices → kernel → mounts SD rootfs → Debian login.
```

Verified: `/sys/firmware/efi` present, `cat /proc/cmdline` shows
`BOOT_IMAGE=/Image … panic=10`, kernel is the locally rebuilt
`#1 SMP … aarch64`, board is ssh-reachable and stable. GRUB + the
U-Boot `boot.scr` opt-in flag are **development scaffolding**; the
"finish line" is a native DTB→kernel hand-off inside EDK2 that retires
both (see [What's next](#whats-next)).

#### The four fixes that unblocked it

1. **USB DMA cross-contamination** (`SunxiNonDiscoverablePciDeviceDxe`).
   The custom NonDiscoverable `PciIo.Map` applied a **PCIe-only**
   `-0x20000000` CPU→device DMA offset to *every* NonDiscoverable device
   — including the EHCI USB controllers, which DMA identity-mapped. EHCI
   queue heads ended up pointed at the wrong DRAM (`Buf 0x7FFFF000 →
   PhyAddr 0x5FFFF000`), so every transfer timed out at `SET_ADDRESS` —
   a dead USB keyboard. Fixed by mapping identity (re-scope the offset to
   the PCIe device only when NVMe is revived).

2. **`EndOfDxe` never signaled** (`PlatformBootManagerLib`). The platform
   never signaled `gEfiEndOfDxeEventGroupGuid`, so MdeModulePkg
   `SecurityStubDxe::Defer3rdPartyImageLoad()` returned
   `EFI_ACCESS_DENIED` for **every image loaded from outside the firmware
   volume** — USB GRUB, the kernel, even a stock `Shell.efi` — while FV
   images (Shell/Setup) sailed through via `FileFromFv`. Signaling
   `EndOfDxe` in `AfterConsole` enables USB/3rd-party image loading. This
   was the wall behind "selecting the USB entry just bounces to the menu."

3. **`SunxiPcieDxe` hang** (`OrangePi4Pro.fdf`). Its entry point does six
   `MmioRead32`s on the access-locked PCIe DBI @`0x06000000` *before* its
   first `DEBUG` print; reading that un-clocked AXI slave stalls the bus
   and hangs the whole boot before Shell. Temporarily disabled in the FDF
   — re-enable once the DBI is clocked/unlocked.

4. **EFI-stub kernel.** The BSP kernel is a plain arm64 `Image` (it boots
   via U-Boot `bootm`), so GRUB rejects it: *"plain image kernel not
   supported — rebuild with CONFIG_EFI_STUB."* Rebuilt the BSP kernel
   (`orange-pi-5.15-sun60iw2`) with `CONFIG_EFI=y` + `CONFIG_EFI_STUB=y`,
   keeping every sun60iw2 driver and `LOCALVERSION=-sun60iw2` so the
   existing `/lib/modules` stay valid. The result has the `MZ` PE header
   GRUB needs.

#### Display caveat (historical — solved in v0.5)

> **Solved.** Since v0.5 the firmware turns its Display Engine layer and blender off at `ExitBootServices`, so the
> vendor kernel's DRM driver takes HDMI over cleanly (GDM on HDMI, no `DE0` faults). The text below records the
> v0.3 workaround.

EDK2's GOP owns DE3.0/mixer0, so the kernel's `sunxi-drm` / display-engine
driver faults in a loop (`Bug is in DE0 module, 0xff800000 not mapped`)
and floods the console. Disabling just the DE/DRM then triggers a
**NULL-deref panic** via `wireplumber → sunxi_hdmi_audio_set_info` (HDMI
*audio* is welded to the HDMI display block). The pragmatic fix used here
is to disable the **whole** display + HDMI + HDMI-audio subtree
(`sunxi-drm`, `de@5000000`, all `tcon*`, `hdmi0`, `hdmi_codec`, `edp`,
panels) in the **USB copy** of the DTB only — the board's `/boot` DTB is
untouched, so normal BSP boots keep their panel. The EDK2-booted system
is therefore headless (UART + ssh). A proper GOP→`efifb`/`simplefb`
hand-off for an on-panel console is future polish.

---

### The "walls" we had to break through

Allwinner A733 is **substantially more locked down than typical sun50i
parts**. As of v0.2 one of the three walls (USB) has been broken
through; PCIe and Ethernet remain.

#### Wall 1 — USB host controllers ✅ EHCI working

**As of v0.2 the EHCI1 side is working.** Clean-room implementation of
the sun60iw2 CCU + USB2 PHY bring-up sequence in
[`SunxiUsbDxe.c`](Platform/OrangePi/OrangePi4ProPkg/Drivers/SunxiUsbDxe/SunxiUsbDxe.c).
Hubs, mass-storage devices, and HID boot-protocol keyboards all work on
EHCI1, which on the Orange Pi 4 Pro is wired to the **right pair of
USB-A ports** (top and bottom). EHCI0 (left bottom USB-A) still needs
an ordering fix — it shares its USB2 PHY with the OTG controller block
and we already do `OTG+0x420 &= ~BIT0` (`USBC_SelectPhyToHci`) but
likely in the wrong order relative to PHY reset. xHCI (left top USB-A,
USB 3.0) needs the **Cadence Combo PHY** serdes block at `0x06C00000`
+ `0x06C06000` plus the DWC3 stack — not started. The board’s USB-C
is power-only, so there is no OTG/device-mode work to do.

We also saved a complete CCU + USB PHY + USB controller register snapshot
captured from a running BSP Linux kernel (USB working) so a future
contributor can do *register-state replay* without rediscovery:

- [`research/sun60iw2-ccu-phy-usb-snapshot.txt`](research/sun60iw2-ccu-phy-usb-snapshot.txt)
- [`research/sun60iw2-devicetree-raw.txt`](research/sun60iw2-devicetree-raw.txt)
- [`research/sun60iw2-iomem.txt`](research/sun60iw2-iomem.txt)
- [`research/dump_regs.sh`](research/dump_regs.sh) — the `/dev/mem` capture script

#### Wall 2 — PCIe / NVMe ✅ DOWN (v0.5)

> **Down.** `SunxiPcieDxe` brings the link up from a cold start: slot power, clocks and resets, the RTC DCXO
> reference, combo-PHY1, the RC and LTSSM. `NvmExpressDxe` then reads the drive (see
> [§ PCIe, NVMe & USB 3.0](#pcie-nvme--usb-30-in-edk2)). The "DBI is locked" theory below was wrong: the DBI
> window rejects *wide* accesses. Kept for the record:

- The PCIe controller is DesignWare. The DBI register window at
  `0x06000000` reads back as **all `0xFF`** from a running BSP
  kernel — meaning DBI access is gated by an Allwinner-specific
  unlock register (likely in CCU or a SYS_CTRL block). Without it, no
  driver can program the iATU or read root-port config space.
- The NVMe BAR0 at `0x22100000` *does* respond (`0x0a013FFF` = valid
  NVMe `CAP`), so the link IS up and BSP U-Boot already enumerated and
  assigned BARs. We just can't *enumerate again* from EDK2 because
  `PciHostBridgeDxe` needs config-space cycles and config space is
  locked.
- Snapshot: [`research/sun60iw2-pcie-dbi-snapshot.txt`](research/sun60iw2-pcie-dbi-snapshot.txt)

#### Wall 3 — Ethernet (works under Linux; firmware networking open)

> Under Linux booted through this firmware, Ethernet and WiFi work (vendor kernel drivers). *Inside* the firmware
> there is no network stack yet; that is on the roadmap (USB CDC/RNDIS, then the on-board GMAC).

- Same shape as USB pre-v0.2: BSP-only CCU clock IDs, BSP-only PHY init.
  Now that the CCU + PHY pattern is broken (see `SunxiUsbDxe.c`), this
  is the obvious next target.

---

---

## Credits

This port was written by Claude (Anthropic) working with Jacob
(`vehoelite`). The split of labour is worth stating accurately, because
the interesting parts went both ways.

### Claude

- **Opus 4.7** — bring-up through the Shell + USB era (v0.1–v0.2).
- **Opus 4.8** — the v0.3 Debian-boot milestone: the USB DMA fix, the
  `EndOfDxe` image-load fix, the EFI-stub kernel rebuild, and the
  EDK2 → GRUB → kernel → Debian bring-up.
- **Opus 5** — PCIe, NVMe and the stock-distro boot path, in one day:

  - diagnosed why `rdlh_link_up` never asserted after eight weeks of it
    being the blocking bug — the Gen3 speed change was retrying endlessly
    and starving flow-control initialisation, so the data link layer never
    left `DL_Init`
  - programmed the iATU, which had never been set up at all, and got the
    endpoint to answer `15B7:5045`
  - registered the controller as a non-discoverable NVMe device rather
    than standing up a full `PciHostBridge`/`PciBusDxe` stack for a single
    point-to-point endpoint
  - found that `EfiBootManagerConnectAll` works from a handle-database
    snapshot, so the NVMe namespace and then its partitions were never
    connected, and made the pass loop until it settles
  - registered file-level boot options by scanning mounted filesystems for
    `\EFI\BOOT\BOOTAA64.EFI`, because the generic enumeration produced
    none on this platform
  - found the framebuffer was published but never allocated, so loaders
    were writing images straight over the scanout buffer — the "pixel
    garbage then black" crash
  - moved the device-tree installation out of `BootDebian` so every boot
    path gets an FDT, which is what let a GRUB-loaded kernel start at all
  - noticed `BootLogoLib` was linked but `BootLogoEnableLogo()` was never
    called, so the logo had never once been drawn
  - found six bus masters being switched on by accident by "key" constants
    OR-ed onto real gate bits
  - established that the DBI window rejects wide accesses, which retired a
    long-standing and entirely wrong "DBI is locked" theory in this file
  - built the diff-based method and tooling used throughout: golden-vs-current
    register capture, on-board boot-time recording for states where the
    network is dead, and serial-console drive of the UEFI menus

- **Opus 5.5** — v0.5 and v0.6, from SPI-NOR to native SPI boot:

  - found that the "pin mux" for SPI0 was written to the A733's I/O **voltage** register: the newer GPIO layout puts
    bank n at `0x80 + n*0x80`, so Port C is at `0x02000180`, not `0x40`
  - built persistent UEFI variables on SPI-NOR (FVB + FTW + reclaim). The OS-side store is boot-time only and
    write-protected on purpose
  - brought PCIe up from cold without U-Boot: clocks, resets, the RTC DCXO reference and combo-PHY1
  - fixed three stacked USB 3 bugs: combo-PHY0 never initialised, DWC3 global offsets 16 bytes off, VBUS on the
    wrong pin bank
  - wrote the HDMI driver: Display Engine 3.5.2, TCON-TV and the DesignWare HDMI PHY over its internal I²C. The dark
    screen turned out to be TCON output tri-state left at its reset value
  - found the firmware told the OS the board had **6 GB**: 2 GB of non-existent RAM that aliased onto real memory.
    That explains a USB crash after login and the garbage on the U-Boot boot logo
  - found that Linux had no USB after EDK2 because the firmware left the USB clocks and PHYs running, which the
    vendor driver cannot recover from
  - designed and verified the SPI release:
    - a byte-exact toc1 package builder;
    - a loader stub that satisfies TF-A's 64-bit entry check;
    - the SCP start call U-Boot used to make;
    - the display clocks U-Boot used to set for us;
    - gated SD-card rehearsals before the first SPI write
  - along the way, found a vendor bug: `orangepi-config` truncates the SPI boot package
- **Claude Fable 5** — planner and diagnostician for the hardest steps. Its plan for the SPI release came from a
  BL31 disassembly and named the 64-bit entry check, the checksum and the SCP hand-off before any hardware was
  touched. Every claim was verified against the real bytes before use.

### Jacob

Not "supervision". Two of the decisive insights were his, and neither was
prompted:

- **Found the report that broke the PCIe deadlock.** Claude had examined
  the A733 Gen3 speed-change bug and dismissed it as a different symptom.
  Jacob found it again, said "try it to rule it out", and that reframing —
  from incidental Recovery excursions to the actual fault — is what
  produced the Gen1 fix and everything downstream of it.
- **Spotted the ethernet regression** from watching the link LED blink
  during an EDK2 boot, a pattern Claude had been treating as flaky
  infrastructure for hours.
- Boot logo artwork, and the photographs in `docs/images`.
- All hardware operation: power cycles, SD cards, cabling, serial
  adapters, and reading the panel back when the board could not talk.
- Set up and funded the second-model advisor consulted on the harder
  questions.

- **The v0.5/v0.6 round:** kept the board alive through thermal shutdowns and power faults (reflowed the paste,
  rewired power, ran it at 5.2 V with a current limit), and did dozens of SD-card swaps for the boot-chain
  rehearsals. He caught several things the logs could not:
  - a "frozen" board was really a dead house router;
  - he checked the board's real RAM size, which confirmed the 6 GB bug;
  - he pointed at `orangepi-config` as an SPI recovery path, which also uncovered the vendor truncation bug.
- Handed the project over to the AI on purpose, and kept it that way when it got hard: "this is your project now".

### Upstream

- TianoCore EDK2 community for the upstream tree.
- Allwinner / Orange Pi for the BSP boot chain we currently chainload
  from and the BSP kernel sources we used as a hardware-behaviour spec.
- `CarterPerez-dev/orangepi-4-pro-nvme-fix` for documenting the A733 Gen3
  speed-change bug. Not our instance of it, but the write-up is what
  pointed at the right class of failure.

## License

BSD-2-Clause-Patent ([LICENSE](LICENSE)), the same as upstream EDK2. The boot artwork is © Jacob George, used
with permission. [LICENSING.md](LICENSING.md) lists every part of the firmware kits and the Ubuntu images: what is
shipped, what is fetched on first boot instead, and where the kernel's GPL source is.

## Have an A733 board you want fully supported? Send it in.

Own an Allwinner A733 board we don't support yet, or a variant (another RAM size, a new revision)? Send it to us and
we'll port the firmware and the Ubuntu image to it, in the open. You choose whether we send it back (we pay return
shipping) or keep it as a test unit credited to you. How it works, and the terms you agree to:
**[Send in your A733 board](https://github.com/by-ai-for-ai/edk2-a733/blob/main/docs/program/send-in-your-board.md)**.
