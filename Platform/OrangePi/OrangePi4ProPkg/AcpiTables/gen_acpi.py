#!/usr/bin/env python3
"""Generate the minimal A733 ACPI table set consumed by A733AcpiDxe.

What this builds
----------------
* FADT (rev 6)   -- hardware-reduced ACPI + PSCI/SMC, no PM registers.
* MADT (rev 4)   -- GICD 0x03400000, 8x GICC (one per CPU), GICR 0x03460000.
* GTDT (rev 3)   -- ARMv8 generic timer, PPI 13/14/11/10 -> GSIV 29/30/27/26.
* SPCR (rev 2)   -- UART7 as the Windows EMS / early console serial port.
* DBG2 (rev 0)   -- UART7 as the Windows kernel-debug (KD) serial port.
* DSDT           -- compiled with iasl from Asl/Dsdt.asl.

It does NOT build RSDP/RSDT/XSDT: those are produced and published by EDK2's
AcpiTableDxe, which also patches FADT.Dsdt/X_Dsdt and recomputes every
checksum when the tables are installed.  FADT/DSDT install order therefore
does not matter.

Output
------
The C header/source pair is written into the driver directory so EDK2 builds
it as an ordinary module source (see Drivers/A733AcpiDxe/A733AcpiDxe.inf).

Copyright (c) 2026, carpi-os contributors.
SPDX-License-Identifier: BSD-2-Clause-Patent
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
PKG_DIR = os.path.dirname(SCRIPT_DIR)
DEFAULT_OUT = os.path.join(PKG_DIR, "Drivers", "A733AcpiDxe")

OEM_ID = b"OPI4PR"
OEM_REVISION = 1
CREATOR_ID = b"OPI4"
CREATOR_REVISION = 0x00000001

# CPU enumeration: MPIDR values as reported by /proc/device-tree/cpus/cpu@*/reg
# (6x A55 at 0x000..0x500, 2x A76 at 0x600/0x700).  UID == index for both the
# MADT GICC entries and the DSDT ACPI0007 devices.
MPIDRS = [0x000, 0x100, 0x200, 0x300, 0x400, 0x500, 0x600, 0x700]

GICD_BASE = 0x03400000
GICD_SIZE = 0x00010000
GICR_BASE = 0x03460000
GICR_SIZE = 0x00100000          # 8 redistributors x 0x20000
GIC_VERSION = 3

# ARMv8 generic timer: PPI 13 (secure EL1), 14 (non-secure EL1), 11 (virtual),
# 10 (hypervisor).  ACPI/GIC SPI+PPI base is 16 for PPIs, so GSIV = 16 + PPI.
GSIV_SECURE_EL1 = 16 + 13       # 29
GSIV_NS_EL1 = 16 + 14           # 30
GSIV_VIRTUAL = 16 + 11          # 27
GSIV_NS_EL2 = 16 + 10           # 26
GTDT_NS_EL1_ALWAYS_ON = 1 << 2   # ACPI: BIT2 = timer has always-on capability

FADT_LENGTH = 276               # ACPI 6.x FADT (incl. hypervisor vendor id)
MADT_REVISION = 4
GTDT_REVISION = 3

# ---------------------------------------------------------------------------
# UART7 -- the debug/console UART (40-pin header pin 8/10, 3.3V, no VCC).
# Allwinner's UART is 16550-compatible but its registers are 32-bit wide on a
# 4-byte stride (Linux: reg-shift=2), so ACPI describes it as "16550 with GAS
# parameters" (interface type 0x12) instead of the legacy byte-wide 16550.
# GIC SPI 201 -> ACPI GSIV 233 (GSI = 32 + SPI for SPIs).
# ---------------------------------------------------------------------------
UART7_BASE = 0x07080000
UART7_SIZE = 0x00000400
UART7_GSIV = 233
UART7_BAUD_115200 = 7           # ACPI SPCR baud-rate encoding for 115200
SPCR_LENGTH = 80
SPCR_REVISION = 2
DBG2_REVISION = 0


def acpi_header(signature, length, revision, oem_table_id):
    """Build a 36-byte ACPI description header inside a zeroed table buffer."""
    table = bytearray(length)
    table[0:4] = signature
    struct.pack_into("<I", table, 4, length)
    table[8] = revision
    table[10:16] = OEM_ID
    table[16:24] = oem_table_id.ljust(8, b" ")[:8]
    struct.pack_into("<I", table, 24, OEM_REVISION)
    table[28:32] = CREATOR_ID
    struct.pack_into("<I", table, 32, CREATOR_REVISION)
    return table


def fix_checksum(table):
    """ACPI checksum byte is offset 9; recomputed after every edit."""
    table[9] = 0
    table[9] = (0x100 - (sum(table) & 0xFF)) & 0xFF
    return table


def build_fadt():
    table = acpi_header(b"FACP", FADT_LENGTH, 6, b"A733FADT")
    # All PM/SMI/GPE addresses, lengths and values stay zero: with
    # HW_REDUCED_ACPI the OS gets no PM register interface from us.
    struct.pack_into("<I", table, 112, 1 << 20)   # FLAGS: HW_REDUCED_ACPI
    struct.pack_into("<H", table, 129, 0x0001)    # ARM_BOOT_ARCH: PSCI, SMC conduit
    table[131] = 3                                # FADT minor version
    return fix_checksum(table)


def build_madt():
    # GICD: type(1) length(1) reserved(2) GIC ID(4) base(8) reserved(4)
    #       version(1) reserved(3) = 24 bytes.
    gicd = bytearray(struct.pack(
        "<BBHIQI",
        0x0C, 24, 0,             # type, length, reserved
        0,                       # GIC ID
        GICD_BASE,               # physical base
        0,                       # reserved
    ))
    gicd.append(GIC_VERSION)
    gicd += b"\x00\x00\x00"
    assert len(gicd) == 24

    giccs = bytearray()
    for index, mpidr in enumerate(MPIDRS):
        gicc = bytearray(80)
        gicc[0] = 0x0B           # type: GICC
        gicc[1] = 80             # length
        struct.pack_into("<I", gicc, 4, index)          # CPU interface number
        struct.pack_into("<I", gicc, 8, index)          # ACPI processor UID
        struct.pack_into("<I", gicc, 12, 1)             # flags: enabled
        struct.pack_into("<I", gicc, 16, 0)             # parking protocol version
        struct.pack_into("<I", gicc, 20, 0)             # performance GSIV
        struct.pack_into("<Q", gicc, 24, 0)             # parked address
        struct.pack_into("<Q", gicc, 32, 0)             # physical base (GICv3: 0)
        struct.pack_into("<Q", gicc, 40, 0)             # GICV (GICv3: 0)
        struct.pack_into("<Q", gicc, 48, 0)             # GICH (GICv3: 0)
        struct.pack_into("<I", gicc, 56, 0)             # VGIC maintenance GSIV
        struct.pack_into("<Q", gicc, 60, 0)             # GICR base (separate struct)
        struct.pack_into("<Q", gicc, 68, mpidr)         # MPIDR
        gicc[76] = 0                                    # power efficiency class
        giccs += gicc

    # GICR: type(1) length(1) reserved(2) discovery base(8) discovery
    #       length(4) = 16 bytes.
    gicr = bytearray(struct.pack("<BBH", 0x0E, 16, 0))
    gicr += struct.pack("<Q", GICR_BASE)
    gicr += struct.pack("<I", GICR_SIZE)
    assert len(gicr) == 16

    length = 36 + 8 + len(gicd) + len(giccs) + len(gicr)
    table = acpi_header(b"APIC", length, MADT_REVISION, b"A733MADT")
    struct.pack_into("<I", table, 36, 0)   # local interrupt controller address
    struct.pack_into("<I", table, 40, 0)   # flags (no 8259 legacy)
    offset = 44
    table[offset:offset + len(gicd)] = gicd
    offset += len(gicd)
    table[offset:offset + len(giccs)] = giccs
    offset += len(giccs)
    table[offset:offset + len(gicr)] = gicr
    return fix_checksum(table)


def build_gtdt():
    table = acpi_header(b"GTDT", 104, GTDT_REVISION, b"A733GTDT")
    struct.pack_into("<Q", table, 36, 0)                    # counter control base: none
    struct.pack_into("<I", table, 48, GSIV_SECURE_EL1)
    struct.pack_into("<I", table, 52, 0)
    struct.pack_into("<I", table, 56, GSIV_NS_EL1)
    struct.pack_into("<I", table, 60, GTDT_NS_EL1_ALWAYS_ON)
    struct.pack_into("<I", table, 64, GSIV_VIRTUAL)
    struct.pack_into("<I", table, 68, 0)
    struct.pack_into("<I", table, 72, GSIV_NS_EL2)
    struct.pack_into("<I", table, 76, 0)
    struct.pack_into("<Q", table, 80, 0)                    # counter read base: none
    struct.pack_into("<I", table, 88, 0)                    # platform timer count
    struct.pack_into("<I", table, 92, 0)                    # platform timer offset
    struct.pack_into("<I", table, 96, 0)                    # virtual EL2 GSIV
    struct.pack_into("<I", table, 100, 0)                   # virtual EL2 flags
    return fix_checksum(table)


def gas_memory32(base):
    """12-byte Generic Address Structure for the UART registers.

    SpaceId=SystemMemory, RegisterBitWidth=32, RegisterBitOffset=0,
    AccessSize=3 (DWORD): safe for the allwinner 4-byte-stride UART.
    """
    return struct.pack("<BBBBQ", 0, 32, 0, 3, base)


def build_spcr():
    """SPCR (rev 2): point Windows EMS / early console at UART7."""
    table = acpi_header(b"SPCR", SPCR_LENGTH, SPCR_REVISION, b"A733SPCR")
    table[36] = 0x12                                   # 16550 compatible + GAS
    table[40:52] = gas_memory32(UART7_BASE)            # base address
    table[52] = 0x08                                   # interrupt type: GIC
    table[53] = 0                                      # legacy IRQ (unused)
    struct.pack_into("<I", table, 54, UART7_GSIV)      # global system interrupt
    table[58] = UART7_BAUD_115200                      # 115200
    table[59] = 0                                      # no parity
    table[60] = 1                                      # one stop bit
    table[61] = 0                                      # no flow control
    table[62] = 0                                      # VT100 terminal
    return fix_checksum(table)


def build_dbg2():
    """DBG2 (rev 0): same UART7 as the Windows kernel-debug serial port."""
    name = b"\\_SB.URT7\x00"                           # ACPI namespace path
    device_length = 22 + 12 + 4 + len(name)            # header + GAS + size + name
    total = 44 + device_length
    table = acpi_header(b"DBG2", total, DBG2_REVISION, b"A733DBG2")
    struct.pack_into("<I", table, 36, 44)              # offset of device info
    struct.pack_into("<I", table, 40, 1)               # number of devices
    base = 44
    table[base + 0] = 0                                # revision
    struct.pack_into("<H", table, base + 1, device_length)
    table[base + 3] = 1                                # one address register
    struct.pack_into("<H", table, base + 4, len(name)) # namespace string length
    struct.pack_into("<H", table, base + 6, 38)        # namespace string offset
    struct.pack_into("<H", table, base + 8, 0)         # OEM data length
    struct.pack_into("<H", table, base + 10, 0)        # OEM data offset
    struct.pack_into("<H", table, base + 12, 0x8000)   # port type: serial
    struct.pack_into("<H", table, base + 14, 0x0012)   # 16550 with GAS params
    struct.pack_into("<H", table, base + 16, 0)        # reserved
    struct.pack_into("<H", table, base + 18, 22)       # base address offset
    struct.pack_into("<H", table, base + 20, 34)       # address size offset
    table[base + 22:base + 34] = gas_memory32(UART7_BASE)
    struct.pack_into("<I", table, base + 34, UART7_SIZE)
    table[base + 38:base + 38 + len(name)] = name
    return fix_checksum(table)


def compile_dsdt(iasl, asl_path, out_aml):
    prefix = os.path.splitext(out_aml)[0]
    cmd = [iasl, "-tc", "-p", prefix, asl_path]
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0 or not os.path.exists(out_aml):
        sys.stderr.write(result.stdout)
        sys.stderr.write(result.stderr)
        raise SystemExit("iasl failed to compile %s" % asl_path)
    data = bytearray(open(out_aml, "rb").read())
    if data[0:4] != b"DSDT":
        raise SystemExit("iasl output is not a DSDT: %r" % bytes(data[0:4]))
    length = struct.unpack_from("<I", data, 4)[0]
    if length != len(data):
        raise SystemExit("DSDT length mismatch: header %u, file %u" % (length, len(data)))
    if (sum(data) & 0xFF) != 0:
        raise SystemExit("DSDT checksum is not zero")
    return data


def emit_c(name, data):
    lines = ["STATIC CONST UINT8 %s[] = {" % name]
    for index in range(0, len(data), 12):
        chunk = ", ".join("0x%02X" % byte for byte in data[index:index + 12])
        lines.append("  " + chunk + ",")
    lines.append("};")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", default=DEFAULT_OUT,
                        help="output directory for AcpiTableBlobs.h/.c")
    parser.add_argument("--iasl", default=shutil.which("iasl") or "/usr/bin/iasl",
                        help="path to the ACPI ASL compiler")
    parser.add_argument("--asl", default=os.path.join(SCRIPT_DIR, "Asl", "Dsdt.asl"),
                        help="DSDT source")
    args = parser.parse_args()

    if not os.path.exists(args.iasl):
        raise SystemExit("iasl not found at %s (apt-get install acpica-tools)" % args.iasl)
    os.makedirs(args.out, exist_ok=True)

    build_dir = os.path.join(SCRIPT_DIR, "Generated")
    os.makedirs(build_dir, exist_ok=True)
    dsdt = compile_dsdt(args.iasl, args.asl, os.path.join(build_dir, "Dsdt.aml"))

    tables = [
        ("mFadtTable", build_fadt()),
        ("mDsdtTable", dsdt),
        ("mMadtTable", build_madt()),
        ("mGtdtTable", build_gtdt()),
        ("mSpcrTable", build_spcr()),
        ("mDbg2Table", build_dbg2()),
    ]

    # Self-checks that catch the "silently wrong table" class of bug.
    for name, data in tables:
        if (sum(data) & 0xFF) != 0:
            raise SystemExit("%s checksum is not zero" % name)
        signature = bytes(data[0:4]).decode("ascii")
        declared = struct.unpack_from("<I", data, 4)[0]
        if declared != len(data):
            raise SystemExit("%s length mismatch" % name)
        print("  %-10s sig=%s rev=%u len=%u oem=%.8s" % (
            name, signature, data[8], len(data),
            bytes(data[16:24]).decode("ascii", "replace")))

    header_path = os.path.join(args.out, "AcpiTableBlobs.h")
    source_path = os.path.join(args.out, "AcpiTableBlobs.c")

    with open(header_path, "w", newline="\n") as header:
        header.write(
            "/* Auto-generated by AcpiTables/gen_acpi.py -- do not edit. */\n"
            "#ifndef A733_ACPI_TABLE_BLOBS_H_\n"
            "#define A733_ACPI_TABLE_BLOBS_H_\n\n"
            "#include <Uefi.h>\n\n"
            "typedef struct {\n"
            "  UINT32          Size;\n"
            "  CONST UINT8     *Data;\n"
            "} A733_ACPI_BLOB;\n\n"
            "extern CONST A733_ACPI_BLOB  mAcpiTableBlobs[];\n"
            "extern CONST UINTN           mAcpiTableBlobCount;\n\n"
            "#endif\n")

    with open(source_path, "w", newline="\n") as source:
        source.write("/* Auto-generated by AcpiTables/gen_acpi.py -- do not edit. */\n")
        source.write("#include \"AcpiTableBlobs.h\"\n\n")
        for name, data in tables:
            source.write(emit_c(name, data) + "\n\n")
        source.write("CONST A733_ACPI_BLOB mAcpiTableBlobs[] = {\n")
        for name, data in tables:
            source.write("  { (UINT32)sizeof (%s), %s },\n" % (name, name))
        source.write("};\n\n")
        source.write("CONST UINTN mAcpiTableBlobCount = "
                     "sizeof (mAcpiTableBlobs) / sizeof (mAcpiTableBlobs[0]);\n")

    print("wrote %s and %s" % (header_path, source_path))


if __name__ == "__main__":
    main()
