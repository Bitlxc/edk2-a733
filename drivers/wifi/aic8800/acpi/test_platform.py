"""Mutate the freshly evaluated ACPICA transcript, never a firmware source."""

import struct
import sys
from pathlib import Path

from verify import verify


def run(log):
    resources = verify(log, platform=True)
    start, length, irq = resources["_SB.SDC1._CRS"]
    other, size, line = resources["_SB.EHC0._CRS"]
    cases = 0

    def check(before, after, error):
        nonlocal cases
        if before not in log:
            raise AssertionError(f"Mutation target not found: {before}")
        modified = log.replace(before, after, 1)
        try:
            verify(modified, platform=True)
        except SystemExit as exc:
            if not error or error not in str(exc):
                raise AssertionError(f"Expected {error}, got {exc}") from exc
        else:
            if error:
                raise AssertionError(f"Accepted mutation: {error}")
        cases += 1

    def span(base, count):
        return struct.pack("<II", base, count).hex(" ").upper()

    for base in (start - size, start + length):
        check(span(other, size), span(base, size), None)
    for base, count in ((start - size + 1, size), (start + length - 1, size),
                        (start, length), (start - 1, length + 2), (start + 1, 1)):
        check(span(other, size), span(base, count), "MMIO overlap")
    check(span(other, size), span(other, 0), "Invalid fixed memory")
    check(span(other, size), span(0xffffffff, 2), "Invalid fixed memory")
    check(f"01 {line:02X} 00 00 00 79", f"01 {irq:02X} 00 00 00 79", "GSIV 194 collision")
    check("Table [DSDT: A733DSDT", "Table [DSDT: Local   ", "Wrong AML table set")
    check("_SB.XHC0._CRS", "_SB.XHC0.XCRS", "missing _CRS paths")
    check("_SB.URT7._CRS", "_SB.URT7._CRS\n 3 Method _SB.NEW0._CRS", "Unreviewed")
    check("_SB.SDC1._STA", "_SB.SDC1._STA\n 3 String _SB.SDC1._HID", "Unexpected SDC1 namespace")
    check("[Integer] = 0000000000000000", "[Integer] = 000000000000000F", "Unexpected integer")
    check("[Buffer] Length 17", "[Buffer] Length 18", "Unexpected _CRS layout")
    check("0010: 01", "0011: 01", "Non-contiguous")
    check("89 06 00 01", "89 06 00 11", "Unexpected IRQ")
    check("Evaluating \\_SB.EHC0._CRS", "Evaluating \\_SB.EHC0.BAD0", "Evaluation failed")
    check("ACPI Namespace", "ACPI Error: AE_ALREADY_EXISTS\nACPI Namespace", "ACPICA diagnostics")
    print(f"ACPICA: {cases} transcript regressions passed")


if __name__ == "__main__":
    run(Path(sys.argv[1]).read_text(encoding="utf-8"))
