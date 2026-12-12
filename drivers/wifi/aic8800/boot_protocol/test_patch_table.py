"""Validate the staged U02 AIC Bluetooth patch-table asset independently."""
import struct
import sys
from pathlib import Path


def require(condition, message):
    if not condition:
        raise SystemExit(message)


path = Path(sys.argv[1])
data = path.read_bytes()
require(len(data) == 23272, f"unexpected table length: {len(data)}")
require(data[:16] == b"AICBT_PT_TAG\0\0\0\0", "bad AIC patch-table tag")

records = []
offset = 16
while offset < len(data):
    require(len(data) - offset >= 24, f"truncated record header at {offset:#x}")
    raw_name = data[offset : offset + 16]
    name = raw_name.split(b"\0", 1)[0].decode("ascii")
    kind, pair_count = struct.unpack_from("<II", data, offset + 16)
    payload_offset = offset + 24
    payload_bytes = pair_count * 8
    require(pair_count > 0, f"empty record: {name}")
    require(payload_bytes <= len(data) - payload_offset, f"truncated payload: {name}")
    records.append((name, kind, pair_count, payload_offset))
    offset = payload_offset + payload_bytes

require(offset == len(data), "trailing bytes after final patch-table record")
require([(name, kind, pairs) for name, kind, pairs, _ in records] == [
    ("AICBT_PINF_T", 0, 4),
    ("AICBT_TRAP_T", 1, 2790),
    ("AICBT_PATCH_TB4", 2, 49),
    ("AICBT_MODE_T", 3, 9),
    ("AICBT_POWER_ON", 4, 3),
    ("AICBT_PATCH_TAF", 5, 23),
    ("AICBT_VER_INFO", 6, 8),
], "unexpected U02 patch-table record sequence")

info = records[0]
words = struct.unpack_from("<8I", data, info[3])
require(words == (
    0x001E6DBC, 0x00201940, 0x001E6DC0, 0x001E0000,
    0x40500150, 1, 0x40500150, 1,
), f"unexpected U02 patch info: {words!r}")
print("U02 patch-table asset passed: 7 bounded records, INF metadata, exact end-of-file")
