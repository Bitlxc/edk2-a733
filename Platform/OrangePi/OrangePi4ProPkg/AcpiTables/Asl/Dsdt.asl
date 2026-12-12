/*
 * Minimal DSDT for the Allwinner A733 / Orange Pi 4 Pro, ACPI 2.0.
 *
 * Scope of this revision (v0.2): the things Windows ARM64 wants from the
 * namespace -- one ACPI0007 device per CPU (UID must match the MADT GICC
 * UID), a 16550-compatible UART device, and the USB host controllers
 * (ACPI\PNP0D20 for EHCI, ACPI\PNP0D10 for xHCI).  Windows never reuses the
 * firmware's UEFI USB stack, so without those nodes the setup environment
 * has no keyboard, no mouse and no USB mass storage.  PCIe (MCFG/PCI0),
 * IORT and PPTT are added in later revisions; see research/acpi_min_design.md
 * for the plan.
 *
 * Copyright (c) 2026, carpi-os contributors.
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

DefinitionBlock ("Dsdt.aml", "DSDT", 2, "OPI4PR", "A733DSDT", 0x00000001)
{
    Scope (\_SB)
    {
        /*
         * Eight CPUs: 6x Cortex-A55 (MPIDR 0x000..0x500) + 2x Cortex-A76
         * (MPIDR 0x600, 0x700).  The device order is irrelevant to Windows;
         * what matters is that _UID equals the MADT GICC UID for the same
         * core, which the table generator guarantees by using the same
         * enumeration (0..7) for both tables.
         */
        Device (CPU0) { Name (_HID, "ACPI0007") Name (_UID, Zero) Name (_STA, 0x0F) }
        Device (CPU1) { Name (_HID, "ACPI0007") Name (_UID, One)  Name (_STA, 0x0F) }
        Device (CPU2) { Name (_HID, "ACPI0007") Name (_UID, 0x02) Name (_STA, 0x0F) }
        Device (CPU3) { Name (_HID, "ACPI0007") Name (_UID, 0x03) Name (_STA, 0x0F) }
        Device (CPU4) { Name (_HID, "ACPI0007") Name (_UID, 0x04) Name (_STA, 0x0F) }
        Device (CPU5) { Name (_HID, "ACPI0007") Name (_UID, 0x05) Name (_STA, 0x0F) }
        Device (CPU6) { Name (_HID, "ACPI0007") Name (_UID, 0x06) Name (_STA, 0x0F) }
        Device (CPU7) { Name (_HID, "ACPI0007") Name (_UID, 0x07) Name (_STA, 0x0F) }

        /*
         * UART7 at 0x07080000, 16550-compatible (allwinner,uart-v100 on the
         * Linux side).  GIC SPI 201 -> GSIV 233 in the ACPI interrupt model.
         * This is the same controller EDK2 uses for its own console, so it
         * is a useful smoke test for the ACPI path even before WinPE.
         */
        Device (URT7)
        {
            Name (_HID, "PNP0501")
            Name (_UID, 0x07)
            Name (_STA, 0x0F)

            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x07080000, 0x00000400)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 233 }
                })
                Return (RBUF)
            }
        }

        /*
         * USB host controllers.  Resources come from the board device tree:
         *   ehci0 @ 0x04101000, GIC SPI 157  -> GSIV 189
         *   ehci1 @ 0x04200000, GIC SPI 159  -> GSIV 191
         *   dwc3  @ 0x06A00000, GIC SPI 155  -> GSIV 187 (host-only xHCI)
         * ACPI maps GIC SPI n to GSIV n + 32, exactly as the MADT does.
         *
         * Windows inbox drivers bind to ACPI\PNP0D20 (usbport.inf,
         * EHCI_SOC.Dev) and ACPI\PNP0D10 (usbxhci.inf, Generic.Install);
         * the USB hub / HID / mass-storage stack is then enumerated by
         * Windows itself.  Only the first (register) range of each EHCI
         * node is exposed -- the extra ranges in the DT are PHY/SID bits
         * that firmware has already brought up.
         */
        Device (EHC0)
        {
            Name (_HID, "PNP0D20")
            Name (_UID, Zero)
            Name (_STA, 0x0F)
            // Build #63: bisect continued.  EHC0 keeps the default (coherent)
            // and only the xHCI node declares non-coherent DMA, so we can test
            // whether the USB keyboard on the xHCI port comes alive without
            // the WHEA crash seen when the EHCI hubs are involved.

            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x04101000, 0x00001000)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 189 }
                })
                Return (RBUF)
            }
        }

        Device (EHC1)
        {
            Name (_HID, "PNP0D20")
            Name (_UID, One)
            Name (_STA, 0x0F)
            // Build #61: _CCA removed from EHC1 for the bisect.  Only EHC0
            // (the controller with no downstream device attached) still
            // declares non-coherent DMA, so a crash here means Windows'
            // non-coherent USB init itself fails before any data transfer.

            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x04200000, 0x00001000)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 191 }
                })
                Return (RBUF)
            }
        }

        Device (XHC0)
        {
            Name (_HID, "PNP0D10")
            Name (_UID, Zero)
            Name (_STA, 0x0F)
            // Build #63: the xHCI controller is a non-coherent DMA master as
            // well (vendor DT has no dma-coherent), so every descriptor the
            // Windows xHCI driver posts would be read stale.  Declare it here
            // and keep the two EHCI controllers on the coherent default.
            Name (_CCA, Zero)

            Method (_CRS, 0, NotSerialized)
            {
                Name (RBUF, ResourceTemplate ()
                {
                    Memory32Fixed (ReadWrite, 0x06A00000, 0x00100000)
                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 187 }
                })
                Return (RBUF)
            }
        }
    }
}
