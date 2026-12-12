"""Verify actual ACPICA evaluation and decode the SDC1 resource descriptors."""

import argparse
import re
import struct
from pathlib import Path


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def resource(name, body):
    # Both the published DSDT and this lab use exactly one Memory32Fixed
    # followed by one Extended IRQ. Reject unfamiliar layouts for review.
    raw = bytearray()
    for offset, row in re.findall(r"^\s+([0-9A-Fa-f]{4}): ([ 0-9A-Fa-f]+)//", body, re.M):
        require(int(offset, 16) == len(raw), f"Non-contiguous _CRS: {name}")
        raw.extend(bytes.fromhex(row))
    lengths = re.findall(r"\[Buffer\] Length ([0-9A-Fa-f]+) =", body)
    require(len(lengths) == 1 and int(lengths[0], 16) == len(raw) == 23 and raw[-2:] == b"\x79\x00",
            f"Unexpected _CRS layout: {name}")
    tag, size, flags, base, length = struct.unpack_from("<BH B II", raw)
    require((tag, size, flags) == (0x86, 9, 1) and length and base + length <= 2**32,
            f"Invalid fixed memory resource: {name}")
    tag, size, flags, count, irq = struct.unpack_from("<BH BBI", raw, 12)
    require((tag, size, flags, count) == (0x89, 6, 1, 1), f"Unexpected IRQ resource: {name}")
    return base, length, irq


def check_platform(text, resources):
    tables = re.findall(r"^Table \[(DSDT|SSDT):\s*(\w+)\s*\]", text, re.M)
    require(tables == [("DSDT", "A733DSDT"), ("SSDT", "SDC1LAB")],
            f"Wrong AML table set: {tables}")
    # 'paths' lists the merged namespace, including objects not explicitly evaluated.
    paths = re.findall(r"^[ \t]*\d+[ \t]+\w+[ \t]+([\w.]+)[ \t]*$", text, re.M)
    require(len(paths) == len(set(paths)), "Duplicate namespace paths")
    expected = {"_SB." + name + "._CRS" for name in ("URT7", "EHC0", "EHC1", "XHC0", "SDC1")}
    actual = {path for path in paths if path.endswith("._CRS")}
    require(actual == expected, f"Unreviewed or missing _CRS paths: {sorted(actual ^ expected)}")
    require(set(resources) == expected, "Missing or unexpected _CRS evaluations")
    lab = {"_SB.SDC1", "_SB.SDC1._STA", "_SB.SDC1._CRS"}
    for child in ("SDF1", "SDF2"):
        lab.update("_SB.SDC1." + child + suffix for suffix in ("", "._STA", "._ADR", "._RMV"))
    require({p for p in paths if p == "_SB.SDC1" or p.startswith("_SB.SDC1.")} == lab,
            "Unexpected SDC1 namespace; check for IDs, side effects or extra children")
    base, length, irq = resources["_SB.SDC1._CRS"]
    for path, (other, size, line) in sorted(resources.items()):
        if path == "_SB.SDC1._CRS":
            continue
        require(other + size <= base or base + length <= other, f"SDC1 MMIO overlap: {path}")
        require(irq != line, f"SDC1 GSIV {irq} collision: {path}")


def verify(text, platform=False):
    require(not re.search(r"ACPI (?:BIOS )?(?:Error|Exception|Warning)|\bAE_[A-Z_]+", text),
            "ACPICA diagnostics in evaluation log")
    evaluations = {}
    for match in re.finditer(r"^Evaluating (\\[\w.]+)\n(.*?)(?=^Evaluating |\Z)", text, re.M | re.S):
        name, body = match.groups()
        require(name not in evaluations and body.count(f"Evaluation of {name} returned object") == 1,
                f"Evaluation failed: {name}")
        evaluations[name] = body

    for path, expected in {
        "_STA": 0,
        "SDF1._STA": 0,
        "SDF1._ADR": 1,
        "SDF1._RMV": 0,
        "SDF2._STA": 0,
        "SDF2._ADR": 2,
        "SDF2._RMV": 0,
    }.items():
        name = "\\_SB.SDC1." + path
        result = re.findall(r"\[Integer\] = ([0-9A-Fa-f]+)", evaluations.get(name, ""))
        require(len(result) == 1 and int(result[0], 16) == expected, f"Unexpected integer: {name}")

    resources = {name[1:]: resource(name, body) for name, body in evaluations.items() if name.endswith("._CRS")}
    require(resources.get("_SB.SDC1._CRS") == (0x04021000, 0x1000, 194), "Bad SDC1 resources")
    if platform:
        check_platform(text, resources)
    return resources


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--platform", action="store_true")
    args = parser.parse_args()
    resources = verify(args.log.read_text(encoding="utf-8"), args.platform)
    if args.platform:
        for path, (base, length, irq) in sorted(resources.items()):
            print(f"  {path}: {base:#010x}/{length:#x}, GSIV {irq}")
        print("ACPICA: A733DSDT + SDC1LAB: no SDC1 MMIO/GSIV conflict in the evaluated _CRS set")
    print("ACPICA: SDC1 MMIO 0x04021000/0x1000, GSIV 194 level-high exclusive; SDC1 and both children _STA=0; child _ADR=1/2, _RMV=0")
