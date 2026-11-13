"""WBT000 proxy probe: sequence, restores and verdicts on a simulated APCIE (offline).

Catches: the probe leaving the root-port bus numbers changed or the port up
(pcie_shutdown skipped) after a fault; a fault reported as success; personal ADT
values (MACs, calibration) leaking into the committable receipt; an unexpected chip
reported as the expected one.
"""
import json
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/wifi_bt"))
import wbt000_apcie_probe as w  # noqa: E402

ROW = json.loads((ROOT / "config/wireless-machines.json").read_text())["machines"]["j313"]
ECAM = int(ROW["pcie"]["ecam_base"], 16)
PORT = int(ROW["pcie"]["port_base"], 16)
EXPECTED = {"wlan": 0x4425, "bt": 0x5F69}


class FakeProxy:
    """Root port at 00:00.0; behind it, when bus numbers are set, fn0/fn1 on bus 1."""

    def __init__(self, link=True, bt_msi_only=True, fault_at=None, wlan_dev=0x4425,
                 init_rc=0):
        self.exc = 0
        self.writes = []
        self.busno = 0x00000000
        self.up = False
        self.link = link
        self.fault_at = fault_at
        self.init_rc = init_rc
        self.calls = []
        self.fn = {
            0: {0x00: (wlan_dev << 16) | 0x14E4, 0x08: 0x02800001, 0x34: 0x48, 0x3C: 0x0100,
                0x48: 0x00005001, 0x50: 0x00006005, 0x60: 0x00000010},
            1: {0x00: 0x5F6914E4, 0x08: 0x02800001, 0x34: 0x48,
                0x3C: 0x0000 if bt_msi_only else 0x0200, 0x48: 0x00005001,
                0x50: 0x00000005},
        }

    def get_exc_count(self):
        return self.exc

    def pcie_init(self):
        self.calls.append("init")
        self.up = self.link
        return self.init_rc

    def pcie_shutdown(self):
        self.calls.append("shutdown")
        self.up = False
        return 0

    def write32(self, addr, val):
        self.writes.append((addr, val))
        if addr == w.ecam_addr(ECAM, 0, 0, 0, w.CFG_BUSNO):
            self.busno = val

    def read32(self, addr):
        if self.fault_at is not None and addr == self.fault_at:
            self.exc += 1
            return 0xFFFFFFFF
        if addr == PORT + w.PORT_LINKSTS:
            return 1 if self.up else 0
        if addr in (PORT + w.PORT_STATUS, PORT + w.PORT_INTSTAT):
            return 1 if self.up else 0
        off = addr - ECAM
        if 0 <= off < 0x10000000:
            bus, dev, fn, reg = off >> 20, (off >> 15) & 31, (off >> 12) & 7, off & 0xFFF
            if bus == 0 and dev == 0 and fn == 0:
                return {0x00: 0x100106B, 0x08: 0x06040001, 0x34: 0, 0x18: self.busno,
                        0x3C: 0}.get(reg, 0)
            if bus == 1 and dev == 0 and self.up and ((self.busno >> 8) & 0xFF) == 1:
                return self.fn.get(fn, {}).get(reg, 0xFFFFFFFF if reg == 0 else 0)
            return 0xFFFFFFFF
        return 0


ADT = {"/arm-io/wlan": {"wifi-antenna-sku-info": b"\0" * 8 + b"X3\0\0\0\0\0\0",
                        "wifi-calibration-msf": b"\x11" * 64,
                        "compatible": b"wlan-pcie,bcm4378\0"},
       "/chosen-like": {"mac-address-wifi0": b"\x02\x00\x00\x00\x00\x01"}}


class Wbt000(unittest.TestCase):
    def test_both_functions_and_msi_finding(self):
        p = FakeProxy()
        r = w.run_probe(p, ROW, ADT, expected=EXPECTED)
        self.assertEqual(r["verdict"], "BOTH_FUNCTIONS")
        self.assertEqual(r["functions"]["wlan"]["device"], "0x4425")
        self.assertEqual(r["functions"]["wlan"]["interrupt_pin"], 1)
        self.assertEqual(r["functions"]["bt"]["interrupt_pin"], 0)
        self.assertTrue(r["functions"]["bt"]["has_msi"])
        self.assertEqual([c["name"] for c in r["functions"]["wlan"]["capabilities"]],
                         ["PM", "MSI", "PCIe"])
        self.assertEqual(p.calls, ["init", "shutdown"])
        self.assertEqual(p.busno, 0, "root-port bus numbers must be restored")

    def test_link_down_still_shuts_down_and_touches_no_bus_numbers(self):
        p = FakeProxy(link=False)
        r = w.run_probe(p, ROW, ADT, expected=EXPECTED)
        self.assertEqual(r["verdict"], "LINK_DOWN")
        self.assertEqual(p.calls, ["init", "shutdown"])
        self.assertEqual(p.writes, [])

    def test_fault_ends_probe_restores_and_shuts_down(self):
        p = FakeProxy(fault_at=w.ecam_addr(ECAM, 1, 0, 1, 0x08))
        r = w.run_probe(p, ROW, ADT, expected=EXPECTED)
        self.assertEqual(r["verdict"], "FAULT")
        self.assertEqual(p.calls, ["init", "shutdown"])
        self.assertEqual(p.busno, 0)

    def test_init_failure_and_unexpected_device(self):
        self.assertEqual(w.run_probe(FakeProxy(init_rc=-1), ROW, ADT, expected=EXPECTED)["verdict"],
                         "PCIE_INIT_FAILED")
        self.assertEqual(w.run_probe(FakeProxy(wlan_dev=0x4433), ROW, ADT,
                                     expected=EXPECTED)["verdict"], "UNEXPECTED_DEVICE")

    def test_personal_adt_values_never_in_receipt(self):
        r = w.run_probe(FakeProxy(), ROW, ADT, expected=EXPECTED)
        text = json.dumps(r)
        self.assertNotIn((b"\x11" * 8).hex(), text)
        self.assertNotIn("020000000001", text)
        cal = r["adt"]["/arm-io/wlan"]["wifi-calibration-msf"]
        self.assertEqual(set(cal), {"length", "sha256"})
        self.assertIn("value", r["adt"]["/arm-io/wlan"]["wifi-antenna-sku-info"])

    def test_cap_walk_is_loop_safe(self):
        cfg = {0x34: 0x40, 0x40: 0x00004001}  # points to itself
        caps = w.walk_caps(lambda off: cfg.get(off, 0))
        self.assertEqual(len(caps), 1)

    def test_expected_devices_come_from_the_c_chip_table(self):
        self.assertEqual(w._expected_devices(ROW), EXPECTED)


if __name__ == "__main__":
    unittest.main()
