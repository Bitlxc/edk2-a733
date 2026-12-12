import unittest

from check_h_log import MARKER, PAD_MARKER, SUMMARY, check, decode
from test_check_t_log import TRANSCRIPT as T_TRANSCRIPT


# Synthetic transcript, ordered like SnapshotWifiPower and the H probe.
TRANSCRIPT = MARKER + """
PL CFG0 before: 0x33FF1F00
PL CFG0 after: 0x33FF1F00
AXP8191 LDO enable (0x21): 0x000000BC
AXP8191 BLDO5 selector (0x2E): 0x0000000D
AXP8191 CLDO1 selector (0x2F): 0x0000000D
SMHC1 CCU clock at pin preflight: 0x00000000
SMHC1 CCU gate/reset at pin preflight: 0x00000000
PG CFG0 before pin setup: 0xFFFFFFFF
PM CFG0 before pin setup: 0x00FFFFFF
PM DATA before pin setup: 0x00000000
CMD5 inquiry R4: 0x20FFFF00
CMD5 negotiate R4: 0xA0FFFF00
CMD3 R6: 0x390B0000
CMD7 R1b: 0x00001E00
CMD7 initial STATUS: 0x00003906
CMD7 final STATUS: 0x00003906
CMD7 final RINT: 0x00010000
CMD7 requested busy wait us: 0x00000000
CCCR (offset << 8 | value): 0x00000043
CCCR (offset << 8 | value): 0x00000200
CCCR (offset << 8 | value): 0x00000300
CCCR (offset << 8 | value): 0x00000740
CCCR (offset << 8 | value): 0x0000081F
CIS pointer (function << 24 | address): 0x00001000
CIS MANFID VID:PID: 0xC8A10082
CIS pointer (function << 24 | address): 0x01001011
CIS inherited common VID:PID: 0xC8A10082
CIS pointer (function << 24 | address): 0x02001042
CIS MANFID VID:PID: 0xC8A10182
SDIO I/O functions: 0x00000002
handoff CLKCR: 0x00000000
handoff STATUS: 0x00000004
handoff CMDR: 0x00202000
handoff IMASK: 0x00000000
handoff GCTRL: 0x80000000
handoff RINT: 0x00010000
probe result before restore: 0x00000000
SMHC1 CCU clock retained for handoff: 0x8000001D
SMHC1 CCU gate/reset retained for handoff: 0x00010001
PG CFG0 retained for handoff: 0xFF222222
PM CFG0 retained for handoff: 0x00FFFF1F
PM DATA retained for handoff: 0x00000002
final result: 0x00000000
""" + SUMMARY + "\n"


class HLogTests(unittest.TestCase):
    def test_pad_readback_is_required_and_ordered_in_new_transcripts(self):
        drive = "PG DRV0 retained for handoff: 0xA5000001\n"
        pull = "PG PULL0 retained for handoff: 0xA5000555\n"
        modern = TRANSCRIPT.replace(MARKER, MARKER + "\n" + PAD_MARKER)
        good = modern.replace("final result:", drive + pull + "final result:")
        self.assertEqual(check(good)[0], 0)
        for bad in (modern, good.replace(drive, ""), good.replace(pull, ""),
                    good.replace(drive + pull, pull + drive), good.replace(drive, drive * 2),
                    good.replace("A5000555", "A5000554"), good.replace("A5000001", "A5000000"),
                    good.replace(PAD_MARKER + "\n", "")):
            with self.subTest(tail=bad[-220:]):
                self.assertEqual(check(bad)[0], 2)
        self.assertIn("legacy log", check(TRANSCRIPT)[1])

    def test_supported_shell_encodings(self):
        for encoding in ("ascii", "utf-8-sig", "utf-16", "utf-16-le"):
            with self.subTest(encoding=encoding):
                self.assertEqual(check(decode(TRANSCRIPT.replace("\n", "\r\n").encode(encoding)))[0], 0)

    def test_failure_requires_no_retained_summary(self):
        failed = MARKER + "\nprobe result before restore: 0x00000004\nfinal result: 0x00000004\n"
        code, detail = check(failed)
        self.assertEqual(code, 1)
        self.assertIn("clock update timeout", detail)
        self.assertEqual(check(failed + SUMMARY)[0], 2)

    def test_bad_or_incomplete_transcripts(self):
        for text in ("", TRANSCRIPT + TRANSCRIPT, T_TRANSCRIPT, TRANSCRIPT.replace(MARKER, ""),
                     TRANSCRIPT.replace(SUMMARY, ""), TRANSCRIPT.split("final result:")[0],
                     TRANSCRIPT.replace("handoff RINT: 0x00010000\n", ""),
                     TRANSCRIPT + "probe result before pin restore: 0x00000000\n"):
            with self.subTest(tail=text[-70:]):
                self.assertEqual(check(text)[0], 2)

    def test_reject_unsafe_or_inconsistent_readbacks(self):
        for field, original, changed in (
            ("PL CFG0 after", "33FF1F00", "33FF1F10"),
            ("AXP8191 LDO enable (0x21)", "000000BC", "000000B8"),
            ("SMHC1 CCU gate/reset at pin preflight", "00000000", "00010000"),
            ("CIS MANFID VID:PID", "C8A10182", "C8A10082"),
            ("handoff CLKCR", "00000000", "00010000"),
            ("handoff STATUS", "00000004", "00000404"),
            ("handoff CMDR", "00202000", "80202000"),
            ("handoff IMASK", "00000000", "00010000"),
            ("handoff GCTRL", "80000000", "80000020"),
            ("handoff RINT", "00010000", "00010100"),
            ("SMHC1 CCU clock retained for handoff", "8000001D", "8000001C"),
            ("PM DATA retained for handoff", "00000002", "00000000"),
        ):
            with self.subTest(field=field):
                self.assertEqual(check(TRANSCRIPT.replace(f"{field}: 0x{original}", f"{field}: 0x{changed}"))[0], 2)

    def test_retention_must_follow_quiescence(self):
        retained = "PM DATA retained for handoff: 0x00000002\n"
        text = TRANSCRIPT.replace(retained, "").replace("handoff CLKCR:", retained + "handoff CLKCR:")
        self.assertEqual(check(text)[0], 2)


    def test_reject_contradictory_enumeration(self):
        for old, new in (
            ("CMD5 inquiry R4: 0x20FFFF00", "CMD5 inquiry R4: 0x10FFFF00"),
            ("CMD5 negotiate R4: 0xA0FFFF00", "CMD5 negotiate R4: 0x20FFFF00"),
            ("CMD5 negotiate R4: 0xA0FFFF00", "CMD5 negotiate R4: 0xA0DFFF00"),
            ("CMD3 R6: 0x390B0000", "CMD3 R6: 0x00000000"),
            ("CMD3 R6: 0x390B0000", "CMD3 R6: 0x390B8000"),
            ("CMD7 R1b: 0x00001E00", "CMD7 R1b: 0x80001E00"),
            ("CMD7 final STATUS: 0x00003906", "CMD7 final STATUS: 0x00003D06"),
            ("CMD7 final RINT: 0x00010000", "CMD7 final RINT: 0x00010100"),
            ("CMD7 requested busy wait us: 0x00000000", "CMD7 requested busy wait us: 0x0000000A"),
        ):
            with self.subTest(field=old):
                self.assertEqual(check(TRANSCRIPT.replace(old, new))[0], 2)

    def test_reject_missing_or_mixed_enumeration_fields(self):
        for needle in ("CMD5 negotiate R4: 0xA0FFFF00\n", "CMD7 initial STATUS: 0x00003906\n",
                       "CCCR (offset << 8 | value): 0x00000300\n"):
            with self.subTest(field=needle):
                self.assertEqual(check(TRANSCRIPT.replace(needle, ""))[0], 2)
                self.assertEqual(check(TRANSCRIPT.replace(needle, needle * 2))[0], 2)
        self.assertEqual(check(TRANSCRIPT + "CMD52 bad R5: 0x00000800\n")[0], 2)

    def test_card_select_may_wait_within_budget(self):
        text = TRANSCRIPT.replace("CMD7 initial STATUS: 0x00003906", "CMD7 initial STATUS: 0x00003D06")
        field = "CMD7 requested busy wait us: 0x"
        self.assertEqual(check(text.replace(field + "00000000", field + "000186A0"))[0], 0)
        self.assertEqual(check(text.replace(field + "00000000", field + "000186AA"))[0], 2)


if __name__ == "__main__":
    unittest.main()
