#!/usr/bin/env python3
"""USB/Type-C contract checks; J313 is the first machine table (live ADT capture).

Fixture tests/fixtures/j313-usb-contract.json was produced by
``tools/usb/usb_contract.py extract`` from the J313 ADT captured for
ANSDART001-R3 (SHA-256 recorded inside the fixture).  The current firmware
xHCI description (Mu DSDT XHC1 at 4ffc4744: 0x502280000 + 1 MiB, AIC 857) is
the regression case for audit defect USB-D3 in docs/drivers/usb/DESIGN.md.
"""
import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools' / 'usb'))
import usb_contract as usb  # noqa: E402

FIXTURE = ROOT / 'tests' / 'fixtures' / 'j313-usb-contract.json'
ADT_SHA256 = 'd1d057561a1add9b27471994541cf244b531540671bcbcaacbd31741eedfa733'


def overlaps(spans, base, size):
    return any(b < base + size and b + s > base for b, s in spans)


class UsbContractTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.c = json.loads(FIXTURE.read_text())

    def test_fixture_provenance(self):
        self.assertEqual(self.c['format'], 'apple-usb-contract/2')
        self.assertEqual(self.c['machine'], 'J313AP')
        self.assertEqual(self.c['adt_sha256'], ADT_SHA256)

    def test_port_topology_from_adt(self):
        p0, p1 = self.c['ports']['0'], self.c['ports']['1']
        self.assertEqual((p0['location'], p0['port_number']), ('left-back', 1))
        self.assertEqual((p1['location'], p1['port_number']), ('left-front', 2))
        self.assertEqual(p1['drd']['regs'][0], [0x502280000, 0x11800])
        self.assertEqual(p1['drd']['aic_irqs'][0], 857)
        self.assertEqual(p1['dart']['aic_irq'], 861)
        self.assertEqual([r[0] for r in p1['dart']['regs']], [0x502F00000, 0x502F80000])
        self.assertEqual(p1['dart']['compatible'], 'dart,t8020')
        self.assertEqual(p1['dart']['page_size'], 0x4000)
        self.assertEqual(p0['hpm']['i2c_addr'], 0x38)
        self.assertEqual(p1['hpm']['i2c_addr'], 0x3F)
        self.assertEqual(p1['hpm']['compatible'], 'usbc,cd3217')
        # Both CD3217s share one level interrupt on AP GPIO 106 (Asahi
        # t8103-jxxx.dtsi agrees: pinctrl_ap 106 IRQ_TYPE_LEVEL_LOW).
        self.assertEqual(self.c['pc_transport'], 'i2c')
        self.assertEqual(self.c['pc_irq']['gpio_pin'], 106)
        self.assertEqual(self.c['pc_irq']['gpio_controller_regs'][0][0], 0x23C100000)
        self.assertEqual(self.c['pc_bus']['path'], 'i2c0')
        self.assertEqual(self.c['pc_bus']['regs'][0][0], 0x235010000)
        self.assertEqual(sorted(self.c['ports']), ['0', '1'])

    def test_current_dsdt_window_is_overexposed(self):
        findings = usb.check_firmware_xhci(self.c, '1', 0x502280000, 0x100000, 857)
        text = '\n'.join(findings)
        self.assertIn('exposes DWC3 global registers', text)
        self.assertIn('beyond ADT usb-drd1 reg[0]', text)
        self.assertIn('usb-drd1.reg2', text)

    def test_minimal_xhci_window_is_consistent(self):
        base, length = usb.guest_xhci_window(self.c, '1')
        self.assertEqual((base, length), (0x502280000, 0xC000))
        self.assertEqual(usb.check_firmware_xhci(self.c, '1', base, length, 857), [])

    def test_wrong_irq_or_base_is_reported(self):
        self.assertTrue(usb.check_firmware_xhci(self.c, '1', 0x502280000, 0xC000, 858))
        self.assertTrue(usb.check_firmware_xhci(self.c, '1', 0x382280000, 0xC000, 857))

    def test_deny_list_keeps_guest_window_and_takes_controls(self):
        deny = usb.deny_pages(self.c, '1')
        gbase, glen = usb.guest_xhci_window(self.c, '1')
        self.assertFalse(overlaps(deny, gbase, glen))
        # DART register pages of both ports: guest must not reprogram TCR/TTBR.
        for base in (0x502F00000, 0x502F80000, 0x382F00000, 0x382F80000):
            self.assertTrue(overlaps(deny, base, 0x4000), hex(base))
        # DWC3 globals + Apple vendor block of the guest port.
        self.assertTrue(overlaps(deny, 0x50228C000, 0x4000))
        # The whole m1n1 proxy controller (port 0) stays with EL2.
        self.assertTrue(overlaps(deny, 0x382280000, 0x11800))
        # CD3217 bus.
        self.assertTrue(overlaps(deny, 0x235010000, 0x4000))
        # Shared PMGR/APCIE windows listed by atc-phy are not USB-exclusive.
        self.assertFalse(overlaps(deny, 0x500000000, 0x1000000))
        self.assertFalse(overlaps(deny, 0x23D2BC000, 0x2000))
        for b, s in deny:
            self.assertEqual(b % 0x4000, 0)
            self.assertEqual(s % 0x4000, 0)

    def test_deny_list_sorted_and_disjoint(self):
        deny = usb.deny_pages(self.c, '1')
        for (b0, s0), (b1, _) in zip(deny, deny[1:]):
            self.assertLess(b0 + s0, b1 + 1)


if __name__ == '__main__':
    unittest.main()
