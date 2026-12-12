"""Check one saved T-mode transcript, without communicating with the board."""

import argparse
from pathlib import Path
import re


T_MARKER = "T writes volatile SDIO registers; do not boot an OS afterward."
FIELD = re.compile(r"(.+): 0x([0-9A-Fa-f]{8})")
ARG = "setup CMD52 argument"
R5 = "setup CMD52 R5"
RESULT = "final result"
WRITES = (0x80022000, 0x80022202, 0x80000402, 0x8001E47F, 0x90000E01)
STATUS = (
    "ok", "controller owned", "clock readback failed", "reset timeout",
    "clock update timeout", "command timeout", "host error", "bad R4",
    "card not ready", "bad R6", "bad R1", "card busy", "bad R5",
    "restore failed", "bad CIS", "wrong card", "unexpected pin state",
    "pin setup failed", "function already enabled", "block size mismatch",
    "function not ready", "handoff pin readback changed",
)


def decode(data):
    if data.startswith((b"\xff\xfe", b"\xfe\xff")):
        return data.decode("utf-16")
    if b"\x00" in data:
        return data.decode("utf-16-le")
    return data.decode("utf-8-sig")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check(text):
    """Return (exit code, explanation); 2 means insufficient evidence."""
    lines = [line.strip() for line in text.splitlines()]
    fields = [(m[1], int(m[2], 16), i) for i, line in enumerate(lines)
              if (m := FIELD.fullmatch(line))]

    def field(name):
        matches = [(value, index) for key, value, index in fields if key == name]
        require(len(matches) == 1, f"expected one {name!r}, found {len(matches)}")
        return matches[0]

    try:
        require(lines.count(T_MARKER) == 1, "expected exactly one T-mode selection marker")
        marker = lines.index(T_MARKER)
        final, end = field(RESULT)
        require(marker < end, "final result precedes T-mode selection")
        if final:
            reason = STATUS[final] if final < len(STATUS) else "unrecognized result"
            details = [f"{key}=0x{value:08X}" for key, value, index in fields
                       if marker < index < end and (key in (ARG, R5, "CMD52 bad R5", "CMD52 address")
                           or key.startswith(("failed ", "stalled ", "probe result before")))]
            return 1, "; ".join([f"probe reported {final} ({reason})", *details])

        def value(name):
            result, index = field(name)
            require(marker < index < end, f"out-of-order field: {name}")
            return result

        pairs = [(key, num, idx) for key, num, idx in fields if key in (ARG, R5)]
        require(len(pairs) == 2 * len(WRITES), "missing or duplicate CMD52 argument/R5 fields")
        block = field("F1 block length readback")
        ready = field("CCCR IORx after enabling F1")
        require(block[0] == 512 and ready[0] <= 0xFF and ready[0] & 2,
                "missing 512-byte block readback or F1 readiness")
        count, count_index = field("SDIO I/O functions")
        require(count == 2 and marker < count_index < pairs[0][2], "expected two SDIO functions")
        cis = [(key, num) for key, num, idx in fields if marker < idx < count_index and key.startswith("CIS ")]
        require(len(cis) == 6, "incomplete CIS evidence")
        common = cis[1][1]
        for fn, (pointer, ident) in enumerate(zip(cis[::2], cis[1::2])):
            expected = (common, 0xC8A10082, 0xC8A10182)[fn]
            require(pointer[0] == "CIS pointer (function << 24 | address)" and pointer[1] >> 24 == fn
                    and 0x1000 <= (pointer[1] & 0xFFFFFF) < 0x18000
                    and (ident[0] == "CIS MANFID VID:PID" or
                         (fn != 0 and ident == ("CIS inherited common VID:PID", common)))
                    and ident[1] == expected, f"unexpected CIS identity for function {fn}")
        for i, arg in enumerate(WRITES):
            a, r = pairs[2*i:2*i+2]
            require(a[:2] == (ARG, arg) and r[0] == R5 and marker < a[2] < r[2] < end,
                    f"CMD52 write {i + 1} missing or out of order")
            require(not r[1] & 0xCB00, f"CMD52 write {i + 1} returned R5 error 0x{r[1]:08X}")
        require(pairs[3][2] < block[1] < pairs[4][2] < pairs[5][2] < ready[1] < pairs[6][2],
                "block or readiness fields out of order")
        stages = tuple(field(k) for k in ("probe result before restore", "probe result before pin restore"))
        require(stages[0][0] == stages[1][0] == 0 and pairs[-1][2] < stages[0][1] < stages[1][1] < end,
                "missing successful restore-stage prerequisites")
        for before, after, mask in (("PG CFG0 before pin setup", "PG CFG0 after pin restore", 0xFFFFFF),
                                    ("PM CFG0 before pin setup", "PM CFG0 after pin restore", 0xF0),
                                    ("PL CFG0 before", "PL CFG0 after", 0xFF)):
            first, first_index = field(before)
            last, last_index = field(after)
            require(marker < first_index < last_index < end and ((first ^ last) & mask) == 0,
                    f"missing or mismatched mux restoration: {after}")
        require(not any("retained for handoff" in line for line in lines), "unexpected H-mode evidence")
        require(value("AXP8191 LDO enable (0x21)") & 0xC == 0xC and
                value("AXP8191 BLDO5 selector (0x2E)") & 0x1F == 0x0D and
                value("AXP8191 CLDO1 selector (0x2F)") & 0x1F == 0x0D,
                "PMIC programming fields do not report the intended 1.8 V settings")
    except ValueError as exc:
        return 2, str(exc)
    return 0, "consistent T log: dual IDs, 512-byte F1 block, F1 ready, 5 CMD52/R5 pairs, restoration"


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
    print(f"{('T_LOG_PASS', 'T_PROBE_FAILED', 'T_LOG_UNVERIFIED')[code]}: {detail}")
    print("Log check only: not proof of physical voltage, a cold power cycle, or Windows behavior.")
    return code


if __name__ == "__main__":
    raise SystemExit(main())
