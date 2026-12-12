import unittest

from check_t_log import T_MARKER, check, decode


# Synthetic transcript using the staged probe's labels, not board evidence.
TRANSCRIPT = T_MARKER + """
PL CFG0 before: 0x00000022
PL CFG0 after: 0x00000022
AXP8191 LDO enable (0x21): 0x0000000C
AXP8191 BLDO5 selector (0x2E): 0x0000000D
AXP8191 CLDO1 selector (0x2F): 0x0000000D
PG CFG0 before pin setup: 0xFFFFFFFF
PM CFG0 before pin setup: 0x00FFFFFF
CIS pointer (function << 24 | address): 0x00001000
CIS MANFID VID:PID: 0xC8A10082
CIS pointer (function << 24 | address): 0x01001011
CIS inherited common VID:PID: 0xC8A10082
CIS pointer (function << 24 | address): 0x02001042
CIS MANFID VID:PID: 0xC8A10182
SDIO I/O functions: 0x00000002
setup CMD52 argument: 0x80022000
setup CMD52 R5: 0x00001000
setup CMD52 argument: 0x80022202
setup CMD52 R5: 0x00001000
F1 block length readback: 0x00000200
setup CMD52 argument: 0x80000402
setup CMD52 R5: 0x00001000
CCCR IORx after enabling F1: 0x00000002
setup CMD52 argument: 0x8001E47F
setup CMD52 R5: 0x00001000
setup CMD52 argument: 0x90000E01
setup CMD52 R5: 0x00001000
probe result before restore: 0x00000000
probe result before pin restore: 0x00000000
PG CFG0 after pin restore: 0xFFFFFFFF
PM CFG0 after pin restore: 0x00FFFFFF
final result: 0x00000000
"""


class TLogTests(unittest.TestCase):
    def test_pass_in_shell_encodings(self):
        for encoding in ("ascii", "utf-8-sig", "utf-16", "utf-16-le"):
            with self.subTest(encoding=encoding):
                text = TRANSCRIPT.replace("\n", "\r\n")
                self.assertEqual(check(decode(text.encode(encoding)))[0], 0)

    def test_explicit_failure_reports_status(self):
        text = f"{T_MARKER}\nfailed CMD: 0x00000034\nfinal result: 0x00000005"
        code, details = check(text)
        self.assertEqual(code, 1)
        self.assertIn("command timeout", details)
        self.assertIn("failed CMD=0x00000034", details)

    def test_absent_or_multiple_runs(self):
        for text in ("", TRANSCRIPT[TRANSCRIPT.index("\n"):], TRANSCRIPT + TRANSCRIPT,
                     TRANSCRIPT.split("final result:")[0], T_MARKER):
            with self.subTest(text=text[-45:]):
                self.assertEqual(check(text)[0], 2)

    def test_inconsistent_success_is_not_pass(self):
        for before, after in (("0x8001E47F", "0x8001E46F"),
                              ("setup CMD52 R5: 0x00001000", "setup CMD52 R5: 0x00001800"),
                              ("0x00000200", "0x00000100"), ("0xC8A10182", "0xC8A10082"),
                              ("CCCR IORx after enabling F1: 0x00000002",
                               "CCCR IORx after enabling F1: 0x00000001"),
                              ("PM CFG0 after pin restore: 0x00FFFFFF",
                               "PM CFG0 after pin restore: 0x00FFFF0F"),
                              ("AXP8191 LDO enable (0x21): 0x0000000C",
                               "AXP8191 LDO enable (0x21): 0x00000008"),
                              ("probe result before pin restore: 0x00000000", "")):
            with self.subTest(field=before):
                self.assertEqual(check(TRANSCRIPT.replace(before, after, 1))[0], 2)

    def test_out_of_order_readiness(self):
        ready = "CCCR IORx after enabling F1: 0x00000002\n"
        text = TRANSCRIPT.replace(ready, "").replace("setup CMD52 argument: 0x90000E01", ready +
                                                                 "setup CMD52 argument: 0x90000E01")
        self.assertEqual(check(text)[0], 2)


if __name__ == "__main__":
    unittest.main()
