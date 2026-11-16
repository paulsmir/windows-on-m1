#!/usr/bin/env python3
"""Generated APPL0007 ACPI: resource order contract with AppleTypeCPort, xHCI window
checked against the machine contract, and an iasl compile when iasl is available."""
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools' / 'usb'))
import gen_usb_acpi  # noqa: E402
import usb_contract  # noqa: E402

CONTRACT = json.loads((ROOT / 'tests/fixtures/j313-usb-contract.json').read_text())
IPA, GSIV = 0x6C0000000, 970  # test values only; the real ones come from the m1n1 contract


class UsbAcpiTest(unittest.TestCase):
    def asl(self, ports='1'):
        return gen_usb_acpi.generate(CONTRACT, ports.split(','), IPA, GSIV)

    def test_resource_order_is_the_driver_contract(self):
        crs = self.asl().split('_CRS')[1].split('})')[0]
        kinds = re.findall(r'(QWordMemory|Interrupt) \(', crs)
        self.assertEqual(kinds, ['QWordMemory', 'Interrupt', 'QWordMemory', 'Interrupt'])
        mins = [int(m, 16) for m in re.findall(r'0x([0-9A-F]{16}), 0x[0-9A-F]{16}, 0x0,', crs)]
        lens = [int(m, 16) for m in re.findall(r'\n\s+0x([0-9A-F]{16}), ,, ,', crs)]
        irqs = [int(m, 16) for m in re.findall(r'\{\s+0x([0-9A-F]{8})\s+\}', crs)]
        self.assertEqual(mins, [0x502280000, IPA + 0x100])
        self.assertEqual(lens, [0xC000, 0x100])
        self.assertEqual(irqs, [857, GSIV])
        # The xHCI window passes the contract check (no DWC3 globals, inside reg[0]).
        self.assertEqual(usb_contract.check_firmware_xhci(CONTRACT, '1', mins[0], lens[0], irqs[0]), [])

    def test_identity_and_ports(self):
        asl = self.asl()
        self.assertIn('Name (_HID, "APPL0007")', asl)
        self.assertIn('Name (_UID, 1)', asl)
        self.assertIn('Package (0x04) { 0x01, 0x09, Zero, Zero }', asl)  # Type-C _UPC
        self.assertNotIn('USB0', asl)  # the proxy port is never described
        with self.assertRaises(ValueError):
            gen_usb_acpi.generate(CONTRACT, ['5'], IPA, GSIV)
        with self.assertRaises(ValueError):
            gen_usb_acpi.generate(CONTRACT, ['1'], IPA + 0x100, GSIV)

    @unittest.skipUnless(shutil.which('iasl'), 'iasl not installed')
    def test_iasl_compiles(self):
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 't.asl'
            src.write_text('DefinitionBlock ("", "SSDT", 2, "TEST", "USBTC", 1)\n{\n'
                           '    Scope (\\_SB)\n    {\n' + self.asl() + '    }\n}\n')
            r = subprocess.run(['iasl', '-va', str(src)], capture_output=True, text=True, cwd=d)
            self.assertIn('0 Errors, 0 Warnings', r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
