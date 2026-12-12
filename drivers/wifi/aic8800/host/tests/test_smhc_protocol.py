import re
import unittest
from pathlib import Path

HEADER = Path(__file__).resolve().parents[1] / "a733_smhc_protocol.h"


class SmhcProtocolTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        text = HEADER.read_text(encoding="ascii")
        cls.defines = {}
        for name, value in re.findall(
            r"^#define\s+(A733_SMHC_[A-Z0-9_]+)\s+(.+?)\s*$",
            text,
            flags=re.MULTILINE,
        ):
            bit = re.fullmatch(r"\(1UL\s*<<\s*(\d+)\)", value)
            integer = re.fullmatch(r"(0x[0-9A-Fa-f]+|[0-9]+)UL?", value)
            if bit:
                cls.defines[name] = 1 << int(bit.group(1))
            elif integer:
                cls.defines[name] = int(integer.group(1), 0)

    def test_command_bits_match_a733_firmware_driver(self):
        expected = {
            "A733_SMHC_CMD_RESP_EXPIRE": 1 << 6,
            "A733_SMHC_CMD_LONG_RESPONSE": 1 << 7,
            "A733_SMHC_CMD_CHECK_CRC": 1 << 8,
            "A733_SMHC_CMD_DATA_EXPIRE": 1 << 9,
            "A733_SMHC_CMD_WRITE": 1 << 10,
            "A733_SMHC_CMD_AUTO_STOP": 1 << 12,
            "A733_SMHC_CMD_WAIT_PRE_OVER": 1 << 13,
            "A733_SMHC_CMD_START": 1 << 31,
        }
        for name, value in expected.items():
            with self.subTest(name=name):
                self.assertEqual(self.defines[name], value)

    def test_sdio_command_semantics_are_documented(self):
        text = HEADER.read_text(encoding="ascii")
        self.assertIn("SDIO CMD5 (R4)", text)
        self.assertIn("CMD52/CMD53 (R5)", text)
        self.assertIn("AutoStop && !DataPresent", text)


if __name__ == "__main__":
    unittest.main()
