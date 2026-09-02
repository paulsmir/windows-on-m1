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

    @classmethod
    def function_body(cls, name):
        match = re.search(
            rf"(?ims)^function\s+{re.escape(name)}\b(.*?)(?=^function\s+|^invoke-provisioning\s*$|\Z)",
            cls.ps1,
        )
        if match is None:
            raise AssertionError(f"PowerShell function {name} is missing")
        return match.group(1).lower()

    @classmethod
    def literal_array(cls, name):
        match = re.search(
            rf"(?is)\${re.escape(name)}\s*=\s*@\((.*?)\)", cls.ps1
        )
        if match is None:
            raise AssertionError(f"PowerShell array ${name} is missing")
        return {value.lower() for value in re.findall(r"'([^']+)'", match.group(1))}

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

    def test_payload_allowlist_accepts_only_initial_and_generated_rerun_files(self):
        """Catches any extra file, including renamed binary/DER private keys."""
        initial = {
            "configure-first-boot.ps1",
            "payload.sha256",
            "air.pub",
            "appleinput\\appleinput.sys",
            "appleinput\\appleinput.inf",
            "appleinput\\appleinput.cat",
            "appleinput\\appleinputtest.cer",
        }
        rerun = initial | {"first-boot-result.json", "setupcomplete-exit.txt"}
        allowed = self.literal_array("AllowedPayloadFiles")
        self.assertEqual(allowed, rerun)
        self.assertTrue(initial <= allowed)
        self.assertTrue(rerun <= allowed)
        for forbidden in (
            {"id_ed25519_sk"},
            {"keys\\id_ecdsa_sk"},
            {"private"},
            {"appleinput\\opaque.der"},
        ):
            self.assertFalse((rerun | forbidden) <= allowed)
        gate = self.function_body("Assert-NoPrivateKeyPayload")
        main = self.function_body("Invoke-Provisioning")
        self.assertIn("$allowedpayloadfiles -notcontains $relative", gate)
        self.assertLess(
            main.find("assert-noprivatekeypayload"),
            main.find("assert-payloadmanifest"),
        )

    def test_manifest_allowlist_rejects_unknown_and_nested_paths(self):
        """Catches private material named or encoded outside the fixed contract."""
        allowed = self.literal_array("AllowedManifestPaths")
        expected = {
            "configure-first-boot.ps1",
            "air.pub",
            "appleinput\\appleinput.sys",
            "appleinput\\appleinput.inf",
            "appleinput\\appleinput.cat",
            "appleinput\\appleinputtest.cer",
        }
        self.assertEqual(allowed, expected)
        body = self.function_body("Assert-PayloadManifest")
        self.assertIn("$allowedmanifestpaths -notcontains $relative", body)
        self.assertIn("unexpected payload manifest path", body)

    def test_never_references_host_private_key(self):
        """Catches an explicit source path for the host's private key."""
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
        health = self.function_body("Wait-AppleInputHealthy")
        children = self.function_body("Get-VhfChildren")
        ancestry = self.function_body("Test-DeviceDescendsFrom")
        self.assertIn("problemcode -eq 0", health)
        self.assertIn("appleinput') -eq 'running'", health)
        self.assertRegex(health, r"vhfchildren\.count\s+-ge\s+2")
        self.assertIn("test-devicedescendsfrom $_.instanceid $appleinputinstance", children)
        self.assertIn("devpkey_device_parent", ancestry)
        self.assertIn("$current -ieq $ancestorinstanceid", ancestry)

    def test_partial_appleinput_receipt_is_initialized_before_mutation(self):
        """Catches loss of INF/hash diagnostics when a later AppleInput step fails."""
        body = self.function_body("Install-AppleInput")
        initialized = body.find("$script:appleinputresult = [ordered]@{")
        certificate = body.find("install-pinnedcertificate")
        published = body.find("$script:appleinputresult.publishedinf")
        bound_hash = body.find("$script:appleinputresult.publishedinfhash")
        self.assertGreaterEqual(initialized, 0)
        self.assertGreater(certificate, initialized)
        self.assertGreater(published, certificate)
        self.assertGreater(bound_hash, published)

    def test_ssh_uses_exact_capability_key_acl_and_firewall(self):
        """Catches broad SSH/firewall provisioning or localized ACL names."""
        self.assertIn("openssh.server~~~~0.0.1.0", self.lower)
        self.assertIn("administrators_authorized_keys", self.lower)
        self.assertIn("sha256:pzt35zyddvvfzt6yc9rgt3wpatapwth2yoemlh2rbmg", self.lower)
        self.assertIn("*s-1-5-18:f", self.lower)
        self.assertIn("*s-1-5-32-544:f", self.lower)
        self.assertIn("openssh-server-in-tcp", self.lower)
        self.assertNotIn("new-netfirewallrule", self.lower)

    def test_authorized_key_acl_is_reset_and_verified_exactly(self):
        """Catches retained explicit third-party ACEs on the administrator key."""
        body = self.function_body("Set-AuthorizedKeyAcl")
        reset = body.find("/reset")
        remove_inheritance = body.find("/inheritance:r")
        grant = body.find("/grant:r")
        verify = body.find("get-acl")
        self.assertGreaterEqual(reset, 0)
        self.assertEqual([reset, remove_inheritance, grant, verify], sorted(
            [reset, remove_inheritance, grant, verify]
        ))
        self.assertIn("unexpected authorized-key acl", body)

    def test_sshd_is_hardened_before_start_and_firewall_is_enabled_last(self):
        """Catches a password-authentication exposure window during reruns."""
        body = self.function_body("Install-OpenSsh")
        stop = body.find("stop-service -name sshd")
        key = body.find("writealltext($authorizedkeys")
        acl = body.find("set-authorizedkeyacl")
        config = body.find("set-sshdpasswordauthentication")
        validate = body.find("sshd.exe")
        start = body.find("start-service -name sshd")
        restart = body.find("restart-service -name sshd")
        firewall = body.find("set-netfirewallrule")
        self.assertTrue(all(position >= 0 for position in (
            stop, key, acl, config, validate, start, restart, firewall
        )))
        self.assertEqual(
            [stop, key, acl, config, validate, start, restart, firewall],
            sorted([stop, key, acl, config, validate, start, restart, firewall]),
        )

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

    def test_snapshot_failures_still_produce_a_minimal_json_receipt(self):
        """Catches a telemetry exception that suppresses the entire receipt."""
        snapshot = self.function_body("Get-BaselineSnapshot")
        write = self.function_body("Write-Receipt")
        main = self.function_body("Invoke-Provisioning")
        self.assertGreaterEqual(snapshot.count("invoke-snapshotprobe"), 5)
        self.assertIn("snapshoterrors", write)
        self.assertIn("write-minimalreceipt", main)

    def test_scope_never_contains_gpu_driver_actions(self):
        """Catches accidental GPU package installation during baseline recovery."""
        self.assertNotIn("appleagx", self.lower)


if __name__ == "__main__":
    unittest.main()
