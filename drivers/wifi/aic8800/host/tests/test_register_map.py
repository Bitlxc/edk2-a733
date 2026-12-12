import os
import re
import unittest
from pathlib import Path

HEADER = Path(__file__).resolve().parents[1] / "a733_smhc_regs.h"
REPO_ROOT = Path(__file__).resolve().parents[5]
VENDOR_MMC_HEADER = Path(os.environ.get("A733_VENDOR_MMC_HEADER", "sunxi-mmc.h"))
VENDOR_CCU_SOURCE = Path(os.environ.get("A733_VENDOR_CCU_SOURCE", "ccu-sun60iw2.c"))


def vendor_source(path, setting):
    if not path.is_file():
        if setting in os.environ:
            raise FileNotFoundError(path)
        raise unittest.SkipTest(f"Set {setting} to a local vendor source file")
    return path.read_text(encoding="utf-8", errors="replace")


class RegisterMapTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        text = HEADER.read_text(encoding="ascii")
        cls.defines = {
            name: int(value.rstrip("UL"), 0)
            for name, value in re.findall(
                r"^#define\s+(A733_SMHC1?_[A-Z0-9_]+)\s+(0x[0-9A-Fa-f]+|[0-9]+)(?:UL|U|L)?",
                text,
                flags=re.MULTILINE,
            )
        }

    def test_sdc1_resources(self):
        self.assertEqual(self.defines["A733_SMHC1_PHYS_BASE"], 0x04021000)
        self.assertEqual(self.defines["A733_SMHC1_REG_LENGTH"], 0x1000)
        self.assertEqual(self.defines["A733_SMHC1_DT_SPI_CELL"], 162)

    def test_core_registers(self):
        expected = {
            "A733_SMHC_GCTRL": 0x00,
            "A733_SMHC_CMDR": 0x18,
            "A733_SMHC_RINT": 0x38,
            "A733_SMHC_FUNS": 0x44,
            "A733_SMHC_DBGC": 0x50,
            "A733_SMHC_CSDC": 0x54,
            "A733_SMHC_FIFO": 0x200,
        }
        for name, offset in expected.items():
            with self.subTest(register=name):
                self.assertEqual(self.defines[name], offset)

    def test_boot_clock_formula_is_grounded_in_a733_sources(self):
        ccu = vendor_source(VENDOR_CCU_SOURCE, "A733_VENDOR_CCU_SOURCE")
        host = (REPO_ROOT / "drivers/wifi/aic8800/firmware_probe/a733_sdio_probe.c").read_text(encoding="utf-8")
        self.assertRegex(ccu, r"(?s)smhc1_clk, \"smhc1\",\s*smhc_parents, 0x0D10,\s*0, 5.*?8, 5.*?24, 3")
        self.assertIn("{ \"sys24M\", \"pll-peri0-400m\"", ccu)
        self.assertIn("#define CCU_400KHZ_FIELDS  29U", host)
        self.assertIn("NTSR_2X", host)
        self.assertEqual(24_000_000 // (29 + 1), 800_000)
        self.assertEqual(800_000 // 2, 400_000)

    def test_v5p3x_extensions(self):
        self.assertEqual(self.defines["A733_SMHC_SMCV"], 0x300)
        self.assertEqual(self.defines["A733_SMHC_DRV_DL"], 0x140)
        self.assertEqual(self.defines["A733_SMHC_SAMP_DL"], 0x144)

    def test_identification_clock_bits_match_vendor(self):
        vendor = vendor_source(VENDOR_MMC_HEADER, "A733_VENDOR_MMC_HEADER")
        registers = HEADER.read_text(encoding="ascii")
        protocol = (HEADER.parent / "a733_smhc_protocol.h").read_text(encoding="ascii")
        self.assertEqual(self.defines["A733_SMHC_NTSR"], 0x5C)
        self.assertRegex(vendor, r"(?m)^#define\s+SDXC_REG_SD_NTSR\s+\(0x005C\)")
        for linux_bit, driver_bit, value in (
            ("CARD_CLOCK_ON", "CARD_ON", 16),
            ("LOW_POWER_ON", "LOW_POWER", 17),
            ("MASK_DATA0", "MASK_DAT0", 31),
        ):
            with self.subTest(bit=linux_bit):
                self.assertRegex(vendor, rf"(?m)^#define\s+SDXC_{linux_bit}\s+BIT\({value}\)")
                self.assertRegex(registers, rf"(?m)^#define\s+A733_SMHC_CLKCR_{driver_bit}\s+\(1UL << {value}\)")
        self.assertRegex(vendor, r"(?m)^#define\s+SDXC_UPCLK_ONLY\s+BIT\(21\)")
        self.assertRegex(protocol, r"(?m)^#define\s+A733_SMHC_CMD_UPDATE_CLOCK\s+\(1UL << 21\)")

    def test_sdio_irq_bit_matches_vendor_smhc_header(self):
        vendor = vendor_source(VENDOR_MMC_HEADER, "A733_VENDOR_MMC_HEADER")
        self.assertRegex(vendor, r"(?m)^#define\s+SDXC_SDIO_INTERRUPT\s+BIT\(16\)")
        protocol = (HEADER.parent / "a733_smhc_protocol.h").read_text(encoding="ascii")
        self.assertRegex(protocol, r"(?m)^#define\s+A733_SMHC_RINT_SDIO_INTERRUPT\s+\(1UL << 16\)")

    def test_global_interrupt_and_dma_gates_match_vendor_smhc_header(self):
        vendor = vendor_source(VENDOR_MMC_HEADER, "A733_VENDOR_MMC_HEADER")
        registers = HEADER.read_text(encoding="ascii")
        for linux_name, driver_name, bit in (
            ("INTERRUPT_ENABLE_BIT", "INTERRUPT_ENABLE", 4),
            ("DMA_ENABLE_BIT", "DMA_ENABLE", 5),
        ):
            with self.subTest(bit=driver_name):
                self.assertRegex(vendor, rf"(?m)^#define\s+SDXC_{linux_name}\s+BIT\({bit}\)")
                self.assertRegex(registers, rf"(?m)^#define\s+A733_SMHC_GCTRL_{driver_name}\s+\(1UL << {bit}\)")

    def test_init_sequence_bit_matches_vendor_smhc_header(self):
        vendor = vendor_source(VENDOR_MMC_HEADER, "A733_VENDOR_MMC_HEADER")
        protocol = (HEADER.parent / "a733_smhc_protocol.h").read_text(encoding="ascii")
        self.assertRegex(vendor, r"(?m)^#define\s+SDXC_SEND_INIT_SEQUENCE\s+BIT\(15\)")
        self.assertRegex(protocol, r"(?m)^#define\s+A733_SMHC_CMD_SEND_INIT\s+\(1UL << 15\)")

    def test_bus_width_encoding_matches_vendor_smhc_header(self):
        vendor = vendor_source(VENDOR_MMC_HEADER, "A733_VENDOR_MMC_HEADER")
        vendor_widths = {
            name: int(value, 0)
            for name, value in re.findall(
                r"^#define\s+(SDXC_WIDTH[148])\s+(0x[0-9A-Fa-f]+|[0-9]+)",
                vendor,
                flags=re.MULTILINE,
            )
        }
        self.assertEqual(vendor_widths, {"SDXC_WIDTH1": 0, "SDXC_WIDTH4": 1, "SDXC_WIDTH8": 2})
        self.assertEqual(self.defines["A733_SMHC_WIDTH_1_BIT"], vendor_widths["SDXC_WIDTH1"])
        self.assertEqual(self.defines["A733_SMHC_WIDTH_4_BIT"], vendor_widths["SDXC_WIDTH4"])


if __name__ == "__main__":
    unittest.main()
