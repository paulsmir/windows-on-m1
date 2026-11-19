"""Static checks of tools/wifi_bt/wcm_facts.ps1 (L1-c: the Connection Manager inputs that gate
Wi-Fi auto-connect).  The script runs only on Windows; here it is checked to be read-only and to
print no name, alias, address, SSID or profile."""
import re
import unittest
from pathlib import Path

SRC = Path(__file__).resolve().parents[1] / "tools/wifi_bt/wcm_facts.ps1"


class WcmFacts(unittest.TestCase):
    def setUp(self):
        self.src = SRC.read_text()
        self.code = "\n".join(l for l in self.src.splitlines() if not l.lstrip().startswith("#"))

    def test_read_only(self):
        for verb in ("Set-", "New-", "Remove-", "Disable-", "Enable-", "Restart-", "netsh", "reg add",
                     "reg delete", "Rename-", "Clear-"):
            self.assertNotIn(verb, self.code, verb)

    def test_no_identifying_field_reaches_output(self):
        for field in (".Name", "InterfaceAlias", "InterfaceDescription", "IPAddress", "NextHop",
                      "MacAddress", "Ssid", "SSID", "ProfileName"):
            self.assertNotIn(field, self.code, field)

    def test_every_output_line_is_tagged(self):
        # output statements are bare string expressions at the start of a line
        lines = self.code.splitlines()
        outs = [l.strip() for i, l in enumerate(lines)
                if re.match(r"\s*'", l) and not (i and lines[i - 1].rstrip().endswith("+"))]
        self.assertGreaterEqual(len(outs), 3)
        for o in outs:
            self.assertRegex(o, r"^'WCM_(POLICY|IF|DONE) ")

    def test_policy_values_read(self):
        for v in ("fMinimizeConnections", "fSoftDisconnectConnections", "fBlockNonDomain"):
            self.assertIn(v, self.code)
        self.assertIn(r"Policies\Microsoft\Windows\WcmSvc\GroupPolicy", self.code)


if __name__ == "__main__":
    unittest.main()
