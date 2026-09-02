import unittest
import xml.etree.ElementTree as ET
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
ANSWER = ROOT / "scripts/reinstall/unattend-arm64.xml"
UNATTEND_NS = "urn:schemas-microsoft-com:unattend"
WCM_NS = "http://schemas.microsoft.com/WMIConfig/2002/State"


def local_name(node):
    return node.tag.rsplit("}", 1)[-1]


def child_text(node, name):
    matches = [child.text for child in node if local_name(child) == name]
    if len(matches) != 1:
        raise AssertionError(f"expected one {name} child, found {len(matches)}")
    return matches[0]


class UnattendTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tree = ET.parse(ANSWER)
        cls.root = cls.tree.getroot()
        cls.settings = {
            node.attrib["pass"]: node
            for node in cls.root
            if local_name(node) == "settings"
        }

    def components(self, pass_name):
        return [
            node
            for node in self.settings[pass_name]
            if local_name(node) == "component"
        ]

    def component(self, pass_name, component_name):
        matches = [
            node
            for node in self.components(pass_name)
            if node.attrib.get("name") == component_name
        ]
        self.assertEqual(len(matches), 1)
        return matches[0]

    def descendants(self, node, name):
        return [item for item in node.iter() if local_name(item) == name]

    def test_answer_file_is_arm64_unattend_xml(self):
        self.assertEqual(self.root.tag, f"{{{UNATTEND_NS}}}unattend")
        self.assertEqual(set(self.settings), {"specialize", "oobeSystem"})
        components = self.components("specialize") + self.components("oobeSystem")
        self.assertGreater(len(components), 0)
        self.assertTrue(
            all(node.attrib.get("processorArchitecture") == "arm64" for node in components)
        )
        self.assertNotIn('processorArchitecture="amd64"', ANSWER.read_text(encoding="utf-8"))

    def test_only_approved_components_are_present_in_each_pass(self):
        approved = {
            "Microsoft-Windows-International-Core",
            "Microsoft-Windows-Shell-Setup",
        }
        settings_nodes = [node for node in self.root if local_name(node) == "settings"]
        self.assertEqual(len(settings_nodes), 2)
        for pass_name in ("specialize", "oobeSystem"):
            names = [node.attrib.get("name") for node in self.components(pass_name)]
            self.assertEqual(set(names), approved)
            self.assertEqual(len(names), len(approved))
        all_components = [
            node for node in self.root.iter() if local_name(node) == "component"
        ]
        all_names = [node.attrib.get("name") for node in all_components]
        self.assertEqual(set(all_names), approved)
        self.assertEqual(len(all_names), 4)
        self.assertNotIn(
            "Microsoft-Windows-Deployment",
            all_names,
        )

    def test_exact_locale_contract_is_present_in_both_passes(self):
        for pass_name in ("specialize", "oobeSystem"):
            component = self.component(pass_name, "Microsoft-Windows-International-Core")
            self.assertEqual(child_text(component, "InputLocale"), "040C:0000040C")
            self.assertEqual(child_text(component, "SystemLocale"), "en-GB")
            self.assertEqual(child_text(component, "UILanguage"), "en-GB")
            self.assertEqual(child_text(component, "UserLocale"), "en-GB")

    def test_machine_identity_and_time_zone_are_exact(self):
        component = self.component("specialize", "Microsoft-Windows-Shell-Setup")
        self.assertEqual(child_text(component, "ComputerName"), "J313-WIN")
        self.assertEqual(child_text(component, "TimeZone"), "Romance Standard Time")

    def test_creates_only_pavel_as_local_administrator(self):
        component = self.component("oobeSystem", "Microsoft-Windows-Shell-Setup")
        accounts = self.descendants(component, "LocalAccount")
        self.assertEqual(len(accounts), 1)
        account = accounts[0]
        self.assertEqual(account.attrib.get(f"{{{WCM_NS}}}action"), "add")
        self.assertEqual(child_text(account, "Name"), "pavel")
        self.assertEqual(child_text(account, "Group"), "Administrators")
        password = self.descendants(account, "Password")
        self.assertEqual(len(password), 1)
        self.assertEqual(child_text(password[0], "Value"), "a")
        self.assertEqual(child_text(password[0], "PlainText").lower(), "true")

    def test_one_time_autologon_uses_pavel(self):
        component = self.component("oobeSystem", "Microsoft-Windows-Shell-Setup")
        autologons = self.descendants(component, "AutoLogon")
        self.assertEqual(len(autologons), 1)
        autologon = autologons[0]
        self.assertEqual(child_text(autologon, "Enabled").lower(), "true")
        self.assertEqual(child_text(autologon, "LogonCount"), "1")
        self.assertEqual(child_text(autologon, "Username"), "pavel")
        password = self.descendants(autologon, "Password")
        self.assertEqual(len(password), 1)
        self.assertEqual(child_text(password[0], "Value"), "a")
        self.assertEqual(child_text(password[0], "PlainText").lower(), "true")

    def test_supported_oobe_pages_are_suppressed(self):
        component = self.component("oobeSystem", "Microsoft-Windows-Shell-Setup")
        oobes = self.descendants(component, "OOBE")
        self.assertEqual(len(oobes), 1)
        oobe = oobes[0]
        for name in (
            "HideOEMRegistrationScreen",
            "HideOnlineAccountScreens",
            "HideWirelessSetupInOOBE",
        ):
            self.assertEqual(child_text(oobe, name).lower(), "true")
        self.assertEqual(child_text(oobe, "ProtectYourPC"), "3")

    def test_contains_no_unsupported_oobe_or_synchronous_bypass(self):
        present = {local_name(node) for node in self.root.iter()}
        self.assertTrue(
            {
                "HideEULAPage",
                "HideLocalAccountScreen",
                "RunSynchronous",
                "RunSynchronousCommand",
            }.isdisjoint(present)
        )
        self.assertNotIn("oobe\\bypassnro", ANSWER.read_text(encoding="utf-8").lower())

    def test_first_logon_clears_autologon_count_exactly(self):
        component = self.component("oobeSystem", "Microsoft-Windows-Shell-Setup")
        commands = self.descendants(component, "SynchronousCommand")
        self.assertEqual(len(commands), 1)
        command = commands[0]
        self.assertEqual(command.attrib.get(f"{{{WCM_NS}}}action"), "add")
        self.assertEqual(child_text(command, "Order"), "1")
        self.assertEqual(
            child_text(command, "CommandLine"),
            'reg add "HKLM\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon" '
            "/v AutoLogonCount /t REG_DWORD /d 0 /f",
        )

    def test_contains_no_disk_or_image_selection(self):
        forbidden = {"DiskConfiguration", "ImageInstall", "InstallTo", "DiskID"}
        present = {local_name(node) for node in self.root.iter()}
        self.assertTrue(forbidden.isdisjoint(present))


if __name__ == "__main__":
    unittest.main()
