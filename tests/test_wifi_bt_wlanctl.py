"""wlanctl (bench helper for the connect sessions): privacy and safety contract, structural."""
import re
import unittest
from pathlib import Path

SRC = (Path(__file__).resolve().parents[1] / "drivers/wireless/windows/tools/wlanctl/wlanctl.c").read_text()


class WlanCtl(unittest.TestCase):
    def test_never_prints_names_or_addresses(self):
        # nothing that carries a profile name, SSID, BSSID or key reaches an output call
        calls = re.findall(r"printf\((.*?)\);", SRC, re.S)
        self.assertTrue(calls)
        for c in calls:
            for bad in ("strProfileName", "dot11Ssid", "ucSSID", "Bssid", "strProfile", "keyMaterial", "%s\\n\", pl", "%ls", "%S"):
                self.assertNotIn(bad, c, c)
        self.assertNotIn("WlanGetProfile(", SRC)          # never reads the profile XML (no key)
        self.assertNotIn("WlanSetProfile", SRC)           # never creates or changes a profile
        self.assertNotIn("WlanDeleteProfile", SRC)
        self.assertNotIn("fopen", SRC)
        self.assertNotIn("CreateFile", SRC)

    def test_connect_only_with_one_interface_one_profile(self):
        self.assertIn("if (n != 1) {", SRC)
        self.assertIn("if (pl->dwNumberOfItems != 1) {", SRC)
        self.assertIn("cp.wlanConnectionMode = wlan_connection_mode_profile;", SRC)
        self.assertIn("if (st != wlan_interface_state_disconnected) {", SRC)

    def test_scan_waits_for_its_interface(self):
        self.assertIn("WlanScan(h, &iface, NULL, NULL, NULL)", SRC)
        self.assertIn("memcmp(&d->InterfaceGuid, &c->Iface, sizeof(GUID)) != 0", SRC)
        self.assertIn("wlan_notification_acm_scan_complete", SRC)
        self.assertIn("wlan_notification_acm_scan_fail", SRC)


if __name__ == "__main__":
    unittest.main()
