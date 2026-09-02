import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SETUP_COMPLETE = ROOT / "scripts/reinstall/SetupComplete.cmd"
FIRST_BOOT = ROOT / "scripts/reinstall/configure-first-boot.ps1"

EXPECTED_HASHES = {
    "AppleInput.sys": "15fbb42e0b7a686282c7874495fb1ac0214096a81a20e879b1a2690c9c19c1ef",
    "AppleInput.inf": "6d57e67faa703e0698027c587d7761bb0b3287fbc96575daeb6573159fec0a23",
    "appleinput.cat": "325875ac2aacabfbb2ab008dcb31149bb7e9c7361143e7d16e31bac61cd8bd07",
    "AppleInputTest.cer": "fea6b5b61a715ec47317abcfb77988d56023a218e7a373b8347237449d1269ed",
    "air.pub": "44cd215090d342a00b4d6e3338e50c263bc697f6c20437ec8139192549ae38d0",
}


class FirstBootTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.setup = SETUP_COMPLETE.read_text() if SETUP_COMPLETE.exists() else ""
        cls.ps1 = FIRST_BOOT.read_text() if FIRST_BOOT.exists() else ""
        cls.setup_lower = cls.setup.lower()
        cls.lower = cls.ps1.lower()

    def test_provisioning_entrypoints_exist(self):
        """Catches a deployment that omits either first-boot entrypoint."""
        self.assertTrue(self.setup, "SetupComplete.cmd is missing")
        self.assertTrue(self.ps1, "configure-first-boot.ps1 is missing")

    def test_setupcomplete_preserves_real_result_but_never_blocks_setup(self):
        """Catches propagation of a provisioning failure into Windows Setup."""
        invoke = self.setup_lower.find("configure-first-boot.ps1")
        capture = self.setup_lower.find("setupcomplete-exit.txt")
        return_zero = self.setup_lower.rfind("exit /b 0")
        self.assertGreaterEqual(invoke, 0)
        self.assertGreater(capture, invoke)
        self.assertGreater(return_zero, capture)
        self.assertNotRegex(self.setup_lower, r"\b(?:shutdown|restart-computer|reboot)\b")

    def test_all_payload_identities_are_pinned_before_mutation(self):
        """Catches a changed or unmanifested AppleInput/key payload."""
        for name, digest in EXPECTED_HASHES.items():
            self.assertIn(name.lower(), self.lower)
            self.assertIn(digest, self.lower)
        main = self.lower[self.lower.find("function invoke-provisioning") :]
        manifest_gate = main.find("assert-payloadmanifest")
        first_mutation = min(
            main.find("install-appleinput"),
            main.find("install-openssh"),
            main.find("set-baselinesettings"),
        )
        self.assertGreaterEqual(manifest_gate, 0)
        self.assertGreater(first_mutation, manifest_gate)

    def test_rejects_private_key_payloads(self):
        """Catches copying or accepting a private SSH key on media/Windows."""
        self.assertIn("assert-noprivatekeypayload", self.lower)
        self.assertIn("begin (openssh |rsa |ec |dsa )?private key", self.lower)
        self.assertNotRegex(self.lower, r"[/\\]users[/\\]pavel[/\\]\.ssh[/\\]air(?:['\"\s]|$)")
        self.assertNotRegex(self.lower, r"join-path[^\n]+['\"]air['\"]")

    def test_appleinput_install_is_narrow_and_discovers_published_inf(self):
        """Catches guessed OEM INF identity or a broad input-device restart."""
        self.assertIn('"/add-driver", $appleinputinf, "/install"', self.lower)
        self.assertIn("devpkey_device_driverinfpath", self.lower)
        self.assertNotRegex(self.lower, r"['\"]oem\d+\.inf['\"]")
        restart_calls = re.findall(
            r"invoke-pnputil\s+@\(\s*['\"]/restart-device['\"]\s*,\s*([^\)]+)\)",
            self.lower,
        )
        self.assertEqual(restart_calls, ["$appleinputinstance"])
        self.assertNotRegex(self.lower, r"(?i)usbxhci|usb\\|hid\\.*restart-device")

    def test_appleinput_vhf_contract_is_exact(self):
        """Catches reversion to the INF's transport-only 1/0/0 defaults."""
        for name, value in (
            ("TransportOnly", 0),
            ("PublishKeyboard", 1),
            ("PublishTrackpad", 1),
        ):
            pattern = rf"-name\s+['\"]?{name}['\"]?.*?-propertytype\s+dword.*?-value\s+{value}\b"
            self.assertRegex(self.ps1, re.compile(pattern, re.IGNORECASE | re.DOTALL))

    def test_appleinput_completion_requires_healthy_parent_service_and_children(self):
        """Catches a false success before the VHF devices actually enumerate."""
        self.assertIn("wait-appleinputhealthy", self.lower)
        self.assertIn("problemcode -eq 0", self.lower)
        self.assertIn("appleinput') -eq 'running'", self.lower)
        self.assertRegex(self.lower, r"vhfchildren\.count\s+-ge\s+2")

    def test_ssh_uses_exact_capability_key_acl_and_firewall(self):
        """Catches broad SSH/firewall provisioning or localized ACL names."""
        self.assertIn("openssh.server~~~~0.0.1.0", self.lower)
        self.assertIn("administrators_authorized_keys", self.lower)
        self.assertIn("sha256:pzt35zyddvvfzt6yc9rgt3wpatapwth2yoemlh2rbmg", self.lower)
        self.assertIn("*s-1-5-18:f", self.lower)
        self.assertIn("*s-1-5-32-544:f", self.lower)
        self.assertIn("openssh-server-in-tcp", self.lower)
        self.assertNotIn("new-netfirewallrule", self.lower)

    def test_ssh_password_auth_is_idempotently_disabled(self):
        """Catches an effective password-auth yes or duplicate appended directives."""
        self.assertIn("set-sshdpasswordauthentication", self.lower)
        self.assertIn("passwordauthentication no", self.lower)
        self.assertNotRegex(self.lower, r"passwordauthentication\s+yes")
        self.assertIn("restart-service -name sshd", self.lower)

    def test_retry_task_is_idempotent_system_and_five_minute(self):
        """Catches retry storms, user-context retries, or duplicate task creation."""
        self.assertIn("j313-finishprovisioning", self.lower)
        self.assertIn("register-scheduledtask", self.lower)
        self.assertIn("-user 'system'", self.lower)
        self.assertIn("fromminutes(5)", self.lower)
        self.assertIn("-force", self.lower)
        self.assertIn("unregister-scheduledtask", self.lower)

    def test_baseline_settings_and_durable_receipt_are_present(self):
        """Catches stale fast-start state or a result that cannot be diagnosed."""
        self.assertIn("powercfg.exe", self.lower)
        self.assertRegex(self.lower, r"/hibernate['\"]?\s*,?\s*['\"]?off")
        self.assertIn("hiberbootenabled", self.lower)
        for token in (
            "autoadminlogon",
            "defaultpassword",
            "first-boot-result.json",
            "numberoflogicalprocessors",
            "acpi\\appl0001\\0",
            "acpi\\appl0002\\0",
            "hid_device_system_vhf",
            "event129count",
            "bugcheckcount",
            "kernelevent41count",
            "convertto-json -depth 8",
        ):
            self.assertIn(token, self.lower)

    def test_scope_never_contains_gpu_driver_actions(self):
        """Catches accidental GPU package installation during baseline recovery."""
        self.assertNotIn("appleagx", self.lower)


if __name__ == "__main__":
    unittest.main()
