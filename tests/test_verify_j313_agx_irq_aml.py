"""AGX0 must list both interrupt lines (889 edge, 887 level); GMCPU 2026-11-26 defect class."""
import pathlib
import subprocess
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

from tools.verify_j313_agx_irq_aml import (MAILBOX, SCANOUT, AgxIrqContractError, descriptor,
                                           expand_image, verify_aml)

ROOT = pathlib.Path(__file__).resolve().parents[1]
FIX = ROOT / "tests/fixtures/agx_irq_aml"
TOOL = ROOT / "tools/verify_j313_agx_irq_aml.py"


class AgxIrqAmlTests(unittest.TestCase):
    def test_real_standing_mucpcwifismc001_ssdt_lacks_887(self):
        # the standing Mu of 2026-11-26 (40a8d7fd): the defect this gate exists for
        with self.assertRaisesRegex(AgxIrqContractError, "887"):
            verify_aml((FIX / "mucpcwifismc001-ssdt.aml").read_bytes())

    def test_real_muirq001_ssdt_carries_both_lines_in_both_templates(self):
        self.assertEqual(verify_aml((FIX / "muirq001-ssdt.aml").read_bytes()),
                         {"scanout_889": 2, "mailbox_887": 2})

    def test_descriptor_encoding_matches_acpi_extended_interrupt(self):
        self.assertEqual(SCANOUT, bytes.fromhex("8906000301") + (889).to_bytes(4, "little"))
        self.assertEqual(MAILBOX, bytes.fromhex("8906000101") + (887).to_bytes(4, "little"))

    def test_wrong_trigger_or_partial_listing_is_refused(self):
        base = b"APPL0002" + SCANOUT * 2
        with self.assertRaisesRegex(AgxIrqContractError, "wrong trigger"):
            verify_aml(base + descriptor(887, 0x03) * 2)   # edge instead of level
        with self.assertRaisesRegex(AgxIrqContractError, "every AGX0 resource template"):
            verify_aml(base + MAILBOX)                       # only one of the two templates
        with self.assertRaisesRegex(AgxIrqContractError, "APPL0002"):
            verify_aml(SCANOUT + MAILBOX)

    def test_expand_image_passes_plain_aml_through(self):
        aml = (FIX / "muirq001-ssdt.aml").read_bytes()
        self.assertEqual(expand_image(aml), aml)

    def test_cli_exit_codes(self):
        bad = subprocess.run([sys.executable, str(TOOL), str(FIX / "mucpcwifismc001-ssdt.aml")],
                             capture_output=True, text=True)
        good = subprocess.run([sys.executable, str(TOOL), str(FIX / "muirq001-ssdt.aml")],
                              capture_output=True, text=True)
        self.assertEqual(bad.returncode, 1)
        self.assertIn("AGX_IRQ_AML FAIL", bad.stdout)
        self.assertEqual(good.returncode, 0)
        self.assertIn("AGX_IRQ_AML PASS", good.stdout)


if __name__ == "__main__":
    unittest.main()
