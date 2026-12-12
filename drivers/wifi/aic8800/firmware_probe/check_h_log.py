"""Check one isolated H-mode log; do not communicate with the board."""

import argparse
from pathlib import Path

from check_t_log import FIELD, STATUS, T_MARKER, decode, require


MARKER = "H selected: isolated SDCLK stop and retention test."
PAD_MARKER = "H evidence: pad readback required."
SUMMARY = "H retention: PG0-PG5, PM1 and 800 kHz SMHC1 retained; SD clock disabled."
POINTER = "CIS pointer (function << 24 | address)"
MANFID = "CIS MANFID VID:PID"
INHERITED = "CIS inherited common VID:PID"
CCCR = "CCCR (offset << 8 | value)"
# Match the SDIO negotiation and card-select checks in Enumerate().
OCR_VDD21 = 1 << 21
R4_READY = 1 << 31
R4_FUNCTIONS = 7 << 28
R4_REQUIRED = OCR_VDD21 | (2 << 28)
# Masks match the firmware probe and a733_smhc_{regs,protocol}.h.
CHECKS = (
    ("handoff CLKCR", 0x800300FF, 0),
    ("handoff STATUS", 0x600, 0),
    ("handoff CMDR", 0x80000000, 0),
    ("handoff IMASK", 0xFFFFFFFF, 0),
    ("handoff GCTRL", 0x80000037, 0x80000000),
    ("handoff RINT", 0xBBC2, 0),
    ("probe result before restore", 0xFFFFFFFF, 0),
    ("SMHC1 CCU clock retained for handoff", 0x87001F1F, 0x8000001D),
    ("SMHC1 CCU gate/reset retained for handoff", 0x10001, 0x10001),
    ("PG CFG0 retained for handoff", 0xFFFFFF, 0x222222),
    ("PM CFG0 retained for handoff", 0xF0, 0x10),
    ("PM DATA retained for handoff", 2, 2),
)
PAD_CHECKS = (
    ("PG DRV0 retained for handoff", 0xFFFFFF, 1),
    ("PG PULL0 retained for handoff", 0xFFF, 0x555),
)


def check(text):
    lines = [line.strip() for line in text.splitlines()]
    fields = [(m[1], int(m[2], 16), i) for i, line in enumerate(lines)
              if (m := FIELD.fullmatch(line))]

    def field(name):
        matches = [(value, index) for key, value, index in fields if key == name]
        require(len(matches) == 1, f"expected one {name!r}, found {len(matches)}")
        return matches[0]

    try:
        require(lines.count(MARKER) == 1 and T_MARKER not in lines,
                "expected exactly one H-mode selection and no T-mode selection")
        start = lines.index(MARKER)
        final, end = field("final result")
        require(start < end, "final result precedes H-mode selection")
        if final:
            require(SUMMARY not in lines, "failure conflicts with retention summary")
            reason = STATUS[final] if final < len(STATUS) else "unrecognized result"
            return 1, f"probe reported {final} ({reason})"

        require(lines.count(SUMMARY) == 1 and end < lines.index(SUMMARY),
                "missing or misplaced retention summary")
        require(not any(key.startswith(("setup CMD52", "failed ", "stalled ", "CMD52 ")) or
                        key.endswith("after pin restore") or key == "probe result before pin restore"
                        for key, _, _ in fields), "conflicting setup, host error, or restoration fields")

        pl_before, before_i = field("PL CFG0 before")
        pl_after, after_i = field("PL CFG0 after")
        require(start < before_i < after_i < end and (pl_before ^ pl_after) & 0xFF == 0,
                "missing or mismatched PMIC pin restoration")

        def ordered_checks(checks, cursor, limit):
            for name, mask, expected in checks:
                value, index = field(name)
                require(cursor < index < limit, f"out-of-order field: {name}")
                require(value & mask == expected, f"{name}: unexpected value 0x{value:08X}")
                cursor = index
            return cursor

        pmic = ordered_checks((("AXP8191 LDO enable (0x21)", 0xC, 0xC),
                               ("AXP8191 BLDO5 selector (0x2E)", 0x1F, 0xD),
                               ("AXP8191 CLDO1 selector (0x2F)", 0x1F, 0xD)), after_i, end)
        cold = ordered_checks((("SMHC1 CCU clock at pin preflight", 0x80000000, 0),
                               ("SMHC1 CCU gate/reset at pin preflight", 0x10001, 0),
                               ("PG CFG0 before pin setup", 0xFFFFFF, 0xFFFFFF),
                               ("PM CFG0 before pin setup", 0xF0, 0xF0),
                               ("PM DATA before pin setup", 2, 0)), pmic, end)
        inquiry, inquiry_i = field("CMD5 inquiry R4")
        ready, ready_i = field("CMD5 negotiate R4")
        r6, r6_i = field("CMD3 R6")
        r1, r1_i = field("CMD7 R1b")
        initial, initial_i = field("CMD7 initial STATUS")
        require(cold < inquiry_i < ready_i < r6_i < r1_i < initial_i < end,
                "out-of-order SDIO negotiation")
        require(inquiry & (R4_FUNCTIONS | OCR_VDD21) == R4_REQUIRED and
                ready & (R4_READY | R4_FUNCTIONS | OCR_VDD21) == (R4_READY | R4_REQUIRED),
                "CMD5 does not confirm two ready I/O functions at the requested OCR bit")
        require(r6 >> 16 != 0 and r6 & 0xE000 == 0, "CMD3 R6 has no usable RCA or reports an error")
        require(r1 & 0xFFF9A000 == 0, "CMD7 R1b reports a card error")
        selected = ordered_checks((("CMD7 final STATUS", 0x600, 0),
                                   ("CMD7 final RINT", 0xBBC2, 0)), initial_i, end)
        elapsed, elapsed_i = field("CMD7 requested busy wait us")
        require(selected < elapsed_i < end and elapsed <= 100000 and elapsed % 10 == 0 and
                bool(initial & 0x600) == bool(elapsed),
                "CMD7 busy-wait evidence conflicts with the initial state or probe budget")

        count, count_i = field("SDIO I/O functions")
        require(count == 2 and elapsed_i < count_i < end, "expected two SDIO functions after card select")
        cccr = [(value, i) for key, value, i in fields if key == CCCR]
        require(tuple(value >> 8 for value, _ in cccr) == (0, 2, 3, 7, 8) and
                elapsed_i < cccr[0][1] < cccr[-1][1] < count_i,
                "missing or out-of-order CCCR reads")
        cis = [(key, value, i) for key, value, i in fields if key.startswith("CIS ")]
        require(len(cis) == 6 and all(cccr[-1][1] < i < count_i for _, _, i in cis),
                "missing or misplaced CIS evidence")
        common = cis[1][1]
        for fn, (ptr, ident) in enumerate(zip(cis[::2], cis[1::2])):
            require(ptr[0] == POINTER and ptr[1] >> 24 == fn and 0x1000 <= (ptr[1] & 0xFFFFFF) < 0x18000,
                    f"invalid CIS pointer for function {fn}")
            expected = (common, 0xC8A10082, 0xC8A10182)[fn]
            require(ident[1] == expected and (ident[0] == MANFID or
                    (fn != 0 and ident[:2] == (INHERITED, common))), f"incorrect identity for function {fn}")
        retained = ordered_checks(CHECKS, count_i, end)
        pads = PAD_MARKER in lines or any(key in {item[0] for item in PAD_CHECKS} for key, _, _ in fields)
        if pads:
            require(lines.count(PAD_MARKER) == 1 and lines.index(PAD_MARKER) == start + 1,
                    "missing or misplaced pad-readback marker")
            ordered_checks(PAD_CHECKS, retained, end)
    except ValueError as exc:
        return 2, str(exc)
    scope = "including pad drive and pull" if pads else "legacy log: no post-stop pad drive/pull evidence"
    return 0, f"consistent H log: dual IDs, idle controller with SDCLK off, retained CCU and pins ({scope})"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    args = parser.parse_args()
    try:
        with args.log.open("rb") as stream:
            data = stream.read(1024 * 1024 + 1)
        require(len(data) <= 1024 * 1024, "expected one transcript of at most 1 MiB")
        code, detail = check(decode(data))
    except (OSError, ValueError) as exc:
        code, detail = 2, str(exc)
    print(f"{('H_LOG_PASS', 'H_PROBE_FAILED', 'H_LOG_UNVERIFIED')[code]}: {detail}")
    print("Log check only: not proof of board voltage, physical SDCLK, cold power cycle or Windows behavior.")
    return code


if __name__ == "__main__":
    raise SystemExit(main())
