from pathlib import Path
import ctypes
import hashlib
import os
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts" / "reinstall-windows.cmd"
PAYLOAD_MANIFEST = ROOT / "scripts" / "reinstall" / "payload.sha256"
HASH_SOURCE = ROOT / "scripts" / "reinstall" / "hashfile-arm64.c"
HASH_BINARY = ROOT / "scripts" / "reinstall" / "hashfile-arm64.exe"
FIXTURES = ROOT / "tests" / "fixtures"

TRUSTED_PAYLOAD_HASHES = {
    "unattend-arm64.xml": "803d17ad667fcf8bad646351becc404aeb0f66572e6c7601d26807d5e54c3432",
    "SetupComplete.cmd": "57c90faf168cb9b40bd6cb8c754b213cf9a16472d0e5f5ad2e97fff7748d19cd",
    "configure-first-boot.ps1": "e6e4fc7b89b885f9a3065cb544945f223fabcc87e0a5c2e1c4ead88b14a92f72",
    "air.pub": "44cd215090d342a00b4d6e3338e50c263bc697f6c20437ec8139192549ae38d0",
    "AppleInput\\AppleInput.sys": "15fbb42e0b7a686282c7874495fb1ac0214096a81a20e879b1a2690c9c19c1ef",
    "AppleInput\\AppleInput.inf": "6d57e67faa703e0698027c587d7761bb0b3287fbc96575daeb6573159fec0a23",
    "AppleInput\\appleinput.cat": "325875ac2aacabfbb2ab008dcb31149bb7e9c7361143e7d16e31bac61cd8bd07",
    "AppleInput\\AppleInputTest.cer": "fea6b5b61a715ec47317abcfb77988d56023a218e7a373b8347237449d1269ed",
}


class ReinstallWindowsContractTests(unittest.TestCase):
    def setUp(self):
        self.assertTrue(SCRIPT.exists(), "production reinstall script is missing")
        self.text = SCRIPT.read_text(encoding="ascii")
        self.lower = self.text.lower()

    def test_discovers_source_and_exact_target_labels(self):
        self.assertIn(r"\sources\install.wim", self.lower)
        self.assertIn('"!volume_label!"=="windows"', self.lower)
        self.assertIn('"!volume_label!"=="winesp"', self.lower)
        self.assertIn('"volume in drive %%l is"', self.lower)
        self.assertIn("source_count", self.lower)
        self.assertIn("windows_count", self.lower)
        self.assertIn("winesp_count", self.lower)

    def test_exact_label_patterns_reject_lookalikes(self):
        windows = re.compile(r" is Windows$")
        winesp = re.compile(r" is WINESP$")
        self.assertTrue(windows.search("Volume in drive D is Windows"))
        self.assertTrue(winesp.search("Volume in drive S is WINESP"))
        self.assertFalse(windows.search("Volume in drive E is WindowsARM"))
        self.assertFalse(winesp.search("Volume in drive F is WINESP-backup"))

    def test_mounts_an_unlettered_winesp_by_exact_diskpart_label(self):
        self.assertIn("list volume", self.lower)
        self.assertIn('"%%a"=="volume"', self.lower)
        self.assertIn('"%%c"=="winesp"', self.lower)
        self.assertIn('"%%d"=="winesp"', self.lower)
        self.assertIn("winesp_volume", self.lower)
        self.assertIn("select volume !winesp_volume!", self.lower)
        self.assertIn("assign letter=!winesp_mount_letter!", self.lower)
        self.assertIn('if exist "%%l:\\nul"', self.lower)
        self.assertLess(
            self.lower.index("assign letter=!winesp_mount_letter!"),
            self.lower.index('set /p "confirm='),
        )

    def test_accepts_plain_numeric_image_index_without_mutating_it(self):
        self.assertIn('for /f "delims=0123456789"', self.lower)
        self.assertNotIn('!index_remainder:%%d=!', self.lower)
        self.assertIn('/index:!image_index!', self.lower)

    def test_requires_literal_confirmation_before_format(self):
        confirmation = self.lower.index("erase windows")
        first_format = self.lower.index("format fs=")
        self.assertLess(confirmation, first_format)

    def test_forbids_partition_table_mutation(self):
        for forbidden in (
            "clean",
            "delete partition",
            "create partition",
            "convert gpt",
            "select disk",
        ):
            self.assertNotRegex(self.lower, rf"(?m)^\s*{re.escape(forbidden)}\b")

    def test_has_no_hard_coded_drive_assignments(self):
        self.assertNotRegex(
            self.lower,
            r'(?im)^set "(?:source|windows|winesp)_drive=[a-z]:"',
        )

    def test_resolves_payload_from_normalized_batch_directory(self):
        """The manual WinPE launch must work from any USB drive letter."""
        self.assertIn(
            'for %%i in ("%~dp0.") do set "payload_root=%%~fi"',
            self.lower,
        )
        self.assertIn(
            'for %%i in ("!payload_root!") do set "payload_drive=%%~di"',
            self.lower,
        )
        self.assertNotIn('set "payload_root=x:\\j313-reinstall"', self.lower)

    def test_rejects_payload_on_different_volume_before_evidence_or_confirmation(self):
        """A copied launcher must not consume payloads from another volume."""
        gate = self.lower.index('if /i not "!payload_drive!"=="!source_drive!"')
        evidence = self.lower.index("phase: preserve pre-reinstall evidence")
        confirmation = self.lower.index('set /p "confirm=')
        self.assertLess(gate, evidence)
        self.assertLess(gate, confirmation)
        self.assertIn("payload root must be on the installer source volume", self.lower)

    def test_manifest_has_exactly_the_six_reviewed_payload_records(self):
        expected = {
            "configure-first-boot.ps1": TRUSTED_PAYLOAD_HASHES["configure-first-boot.ps1"],
            "air.pub": TRUSTED_PAYLOAD_HASHES["air.pub"],
            "AppleInput\\AppleInput.sys": TRUSTED_PAYLOAD_HASHES["AppleInput\\AppleInput.sys"],
            "AppleInput\\AppleInput.inf": TRUSTED_PAYLOAD_HASHES["AppleInput\\AppleInput.inf"],
            "AppleInput\\appleinput.cat": TRUSTED_PAYLOAD_HASHES["AppleInput\\appleinput.cat"],
            "AppleInput\\AppleInputTest.cer": TRUSTED_PAYLOAD_HASHES["AppleInput\\AppleInputTest.cer"],
        }
        self.assertTrue(PAYLOAD_MANIFEST.exists(), "payload manifest is missing")
        records = {}
        lines = PAYLOAD_MANIFEST.read_text(encoding="ascii").splitlines()
        self.assertEqual(len(lines), 6)
        for line in lines:
            match = re.fullmatch(r"([0-9a-fA-F]{64})  (.+)", line)
            self.assertIsNotNone(match, f"not a conventional SHA-256 record: {line!r}")
            digest, path = match.groups()
            self.assertNotIn(path, records, f"duplicate manifest path: {path}")
            records[path] = digest.lower()
        self.assertEqual(records, expected)
        self.assertNotIn("payload.sha256", records)
        self.assertNotIn("private", PAYLOAD_MANIFEST.read_text(encoding="ascii").lower())

    def test_manual_flow_does_not_mutate_wim_or_autostart_winpe(self):
        """Task 5 consumes the existing USB root and never edits boot media."""
        for forbidden in (
            "boot.wim",
            "install.wim /export",
            "dism /mount-image",
            "winpeshl.ini",
            "wimlib-imagex",
            "startnet.cmd",
            "autostart",
        ):
            self.assertNotIn(forbidden, self.lower)
        self.assertIn(r"sources\install.wim", self.lower)

    def test_verifies_required_boot_artifacts(self):
        self.assertIn(r"\windows\system32\winload.efi", self.lower)
        self.assertIn(r"\efi\microsoft\boot\bcd", self.lower)
        self.assertIn(r"\efi\boot\bootaa64.efi", self.lower)

    def test_deploys_image_and_rebuilds_arm64_boot_files(self):
        self.assertGreaterEqual(self.lower.count("select volume"), 2)
        self.assertIn("format fs=ntfs quick label=windows override", self.lower)
        self.assertIn("format fs=fat32 quick label=winesp override", self.lower)
        self.assertIn("dism /apply-image", self.lower)
        self.assertIn("bcdboot", self.lower)
        self.assertIn(r"bootmgfw.efi", self.lower)
        self.assertIn(r"bootaa64.efi", self.lower)

    def test_offline_configuration_follows_image_application_in_required_order(self):
        """Catches staging or boot configuration before a Windows tree exists."""
        apply_image = self.lower.index("dism /apply-image")
        locale = self.lower.index("/set-inputlocale:040c:0000040c")
        panther = self.lower.index(r"\windows\panther\unattend.xml")
        setupcomplete = self.lower.index(r"\windows\setup\scripts\setupcomplete.cmd")
        bcdboot = self.lower.index("bcdboot")
        testsigning = self.lower.index("testsigning on")
        self.assertEqual(
            [apply_image, locale, panther, setupcomplete, bcdboot, testsigning],
            sorted([apply_image, locale, panther, setupcomplete, bcdboot, testsigning]),
        )

    def test_validates_exact_payload_manifest_before_copying_and_after_staging(self):
        """Catches an unverified first-boot payload crossing the WinPE boundary."""
        required = (
            "configure-first-boot.ps1",
            "air.pub",
            "appleinput\\appleinput.sys",
            "appleinput\\appleinput.inf",
            "appleinput\\appleinput.cat",
            "appleinput\\appleinputtest.cer",
        )
        for relative in required:
            self.assertIn(relative, self.lower)
        self.assertIn('set /a payload_manifest_count=0', self.lower)
        self.assertIn('if not "!payload_manifest_count!"=="6"', self.lower)
        validate = self.lower.index('call :verify_payload_manifest')
        copy = self.lower.index('copy /y "!payload_root!\\configure-first-boot.ps1"')
        verify = self.lower.index('call :verify_installed_payload')
        self.assertEqual([validate, copy, verify], sorted([validate, copy, verify]))

    def test_pins_every_staged_source_and_retains_hashes_before_destination_writes(self):
        """Catches acceptance of modified answer, bridge, manifest, or first-boot input."""
        for name, digest in TRUSTED_PAYLOAD_HASHES.items():
            self.assertIn(name.lower(), self.lower)
            self.assertIn(digest, self.lower)
        payload_gate = self.lower.index('call :verify_payload_manifest')
        source_hashes = self.lower.index('call :verify_offline_configuration_sources')
        first_destination_write = self.lower.index('mkdir "!windows_drive!\\windows\\panther"')
        answer_copy = self.lower.index('copy /y "!payload_root!\\unattend-arm64.xml"')
        self.assertEqual(
            [payload_gate, source_hashes, first_destination_write, answer_copy],
            sorted([payload_gate, source_hashes, first_destination_write, answer_copy]),
        )
        for retained in (
            "source_hash_unattend",
            "source_hash_setupcomplete",
            "source_hash_manifest",
        ):
            self.assertIn(retained, self.lower)

    def test_manifest_gate_rejects_duplicate_unknown_malformed_and_extra_token_records(self):
        """Catches a malformed record reaching the trusted six-file payload set."""
        body = self.lower[
            self.lower.index("\n:verify_payload_manifest") : self.lower.index("\n:verify_installed_payload")
        ]
        representative_rejections = {
            "duplicate record": 'if defined payload_manifest_seen_configure exit /b 1',
            "unknown path": 'if /i not "!payload_manifest_path!"=="configure-first-boot.ps1"',
            "malformed SHA-256": 'call :validate_sha256_value "!payload_manifest_hash!"',
            "extra token": 'if defined payload_manifest_extra exit /b 1',
        }
        for record, guard in representative_rejections.items():
            with self.subTest(record=record):
                self.assertIn(guard, body)
        self.assertIn("payload_manifest_count", body)
        self.assertIn("payload_hash_configure", body)
        self.assertIn('if defined payload_manifest_extra exit /b 1', body)
        self.assertIn('if defined payload_manifest_seen_configure exit /b 1', body)
        self.assertIn('if /i not "!payload_hash_configure!"=="e6e4fc7b89b885f9a3065cb544945f223fabcc87e0a5c2e1c4ead88b14a92f72" exit /b 1', body)

    def test_hash_reader_uses_bundled_arm64_tool_and_staged_directories_are_idempotent(self):
        """Catches reliance on certutil, which is absent from stock Setup boot.wim."""
        reader = self.lower[
            self.lower.index("\n:get_sha256") : self.lower.index("\n:log")
        ]
        self.assertIn(
            '"!payload_root!\\hashfile-arm64.exe" <"!payload_hash_input!"',
            reader,
        )
        self.assertNotIn("certutil", self.lower)
        self.assertIn('if errorlevel 1', reader)
        self.assertIn('call :validate_sha256_value "!payload_hash_value!"', reader)
        for directory in (
            '!windows_drive!\\windows\\panther',
            '!windows_drive!\\windows\\setup\\scripts',
            '!payload_target!\\appleinput',
        ):
            self.assertIn(f'if not exist "{directory}\\" mkdir "{directory}"', self.lower)

    def test_all_source_hashes_are_validated_before_destructive_confirmation(self):
        """A corrupt payload must stop while both installed volumes are intact."""
        confirmation = self.lower.index('set /p "confirm=')
        self.assertLess(self.lower.index('call :verify_payload_manifest'), confirmation)
        self.assertLess(
            self.lower.index('call :verify_offline_configuration_sources'), confirmation
        )

    def test_bundled_hash_tool_is_reproducible_arm64_source_with_self_test(self):
        self.assertTrue(HASH_SOURCE.exists())
        self.assertTrue(HASH_BINARY.exists())
        source = HASH_SOURCE.read_text(encoding="ascii").lower()
        self.assertIn("sha256_self_test", source)
        self.assertIn("ba7816bf8f01cfea414140de5dae2223", source)
        binary = HASH_BINARY.read_bytes()
        self.assertEqual(binary[:2], b"MZ")
        pe_offset = int.from_bytes(binary[0x3C:0x40], "little")
        self.assertEqual(binary[pe_offset : pe_offset + 4], b"PE\0\0")
        self.assertEqual(int.from_bytes(binary[pe_offset + 4 : pe_offset + 6], "little"), 0xAA64)
        self.assertIn(hashlib.sha256(binary).hexdigest(), self.lower)

    def test_keeps_appleagx_out_of_the_reinstall_payload_and_boot_path(self):
        """Catches a GPU driver package or service entering the recovery reinstall."""
        self.assertNotIn("appleagx", self.lower)

    def test_destructive_operations_follow_confirmation_in_order(self):
        confirmation = self.lower.index('if not "!confirm!"=="erase windows"')
        format_windows = self.lower.index("format fs=ntfs")
        format_esp = self.lower.index("format fs=fat32")
        apply_image = self.lower.index("dism /apply-image")
        bcdboot = self.lower.index("bcdboot")
        verification = self.lower.index(":verify_artifacts")
        success = self.lower.index("result: success")
        positions = [
            confirmation,
            format_windows,
            format_esp,
            apply_image,
            bcdboot,
            verification,
            success,
        ]
        self.assertEqual(positions, sorted(positions))

    def test_checks_failures_and_logs_to_source_volume(self):
        self.assertGreaterEqual(self.lower.count("if errorlevel 1"), 7)
        self.assertIn(r"windows-reinstall.log", self.lower)
        self.assertIn(r"windows-reinstall-dism.log", self.lower)
        self.assertIn("phase:", self.lower)
        self.assertIn("exit code:", self.lower)

    def test_diskpart_files_are_created_only_after_confirmation(self):
        confirmation = self.lower.index('if not "!confirm!"=="erase windows"')
        first_diskpart_file = self.lower.index("reinstall-windows-os.txt")
        self.assertLess(confirmation, first_diskpart_file)

    def test_does_not_depend_on_findstr_in_minimal_winpe(self):
        self.assertNotIn("findstr", self.lower)

    def test_proves_both_targets_share_one_non_source_disk(self):
        for token in (
            "detail volume",
            "target_disk",
            "windows_target_disk",
            "winesp_target_disk",
            "source_target_disk",
        ):
            self.assertIn(token, self.lower)
        self.assertIn(
            'if not "!windows_target_disk!"=="!winesp_target_disk!"',
            self.lower,
        )
        self.assertIn(
            'if "!source_target_disk!"=="!target_disk!"',
            self.lower,
        )

    def test_preserves_forensic_set_before_confirmation_and_format(self):
        preserve = self.lower.index("phase: preserve pre-reinstall evidence")
        confirmation = self.lower.index('set /p "confirm=')
        first_format = self.lower.index("format fs=ntfs")
        self.assertLess(preserve, confirmation)
        self.assertLess(confirmation, first_format)
        for item in ("system", "software", "default", "sam", "security", "bcd"):
            self.assertIn(item, self.lower)

    def test_never_constructs_disk_destructive_commands(self):
        for forbidden in ("clean", "delete partition", "create partition", "convert gpt"):
            self.assertNotRegex(self.lower, rf"(?im)^\s*{forbidden}\b")

    def test_parses_only_the_pinned_selected_detail_volume_row(self):
        selected = (FIXTURES / "diskpart-detail-volume-selected.txt").read_text(
            encoding="ascii"
        )
        multiple = (FIXTURES / "diskpart-detail-volume-multiple.txt").read_text(
            encoding="ascii"
        )
        pattern = re.compile(r"(?im)^\*\s+disk\s+([0-9]+)\s+")
        self.assertEqual(pattern.findall(selected), ["0"])
        self.assertEqual(pattern.findall(multiple), ["0", "1"])
        self.assertIn('if /i "%%a"=="*"', self.lower)
        self.assertIn('if /i "%%b"=="disk"', self.lower)
        self.assertIn('set "windows_target_disk=%%c"', self.lower)

    def test_rejects_wrong_target_filesystems_from_pinned_list_volume_rows(self):
        good = (FIXTURES / "diskpart-list-volume.txt").read_text(encoding="ascii")
        wrong = (FIXTURES / "diskpart-list-volume-wrong-filesystem.txt").read_text(
            encoding="ascii"
        )
        records = {
            match.group("label").lower(): match.group("filesystem").lower()
            for match in re.finditer(
                r"(?im)^\s*volume\s+\d+\s+\S+\s+(?P<label>\S+)\s+(?P<filesystem>\S+)",
                good,
            )
        }
        wrong_records = {
            match.group("label").lower(): match.group("filesystem").lower()
            for match in re.finditer(
                r"(?im)^\s*volume\s+\d+\s+\S+\s+(?P<label>\S+)\s+(?P<filesystem>\S+)",
                wrong,
            )
        }
        self.assertEqual(records["windows"], "ntfs")
        self.assertEqual(records["winesp"], "fat32")
        self.assertNotEqual(wrong_records["windows"], "ntfs")
        self.assertNotEqual(wrong_records["winesp"], "fat32")
        self.assertIn('if /i not "!windows_filesystem!"=="ntfs"', self.lower)
        self.assertIn('if /i not "!winesp_filesystem!"=="fat32"', self.lower)

    def test_requires_exactly_one_internal_nvme_target_disk(self):
        nvme = (FIXTURES / "diskpart-detail-disk-nvme.txt").read_text(encoding="ascii")
        self.assertEqual(re.findall(r"(?im)^type\s+:\s+nvme$", nvme), ["Type   : NVMe"])
        self.assertEqual(nvme.splitlines()[0], "m1n1 Apple ANS NVMe bridge")
        self.assertEqual(self.lower.count("select disk"), 2)
        self.assertIn('echo select disk !target_disk!', self.lower)
        self.assertIn('>"!final_diskpart!" echo select disk !target_disk!', self.lower)
        self.assertIn('echo detail disk', self.lower)
        self.assertIn('if not "!target_disk_nvme_count!"=="1"', self.lower)
        self.assertIn('if not "!target_disk_model_count!"=="1"', self.lower)
        self.assertIn('for /f "usebackq delims=" %%a in', self.lower)
        self.assertIn('if /i "%%a"=="m1n1 apple ans nvme bridge"', self.lower)
        self.assertIn('"m1n1 apple ans nvme bridge"', self.lower)
        inventory = self.lower[
            self.lower.index('echo select disk !target_disk!') : self.lower.index(
                'diskpart /s "!detail_target_diskpart!"'
            )
        ]
        self.assertNotRegex(
            inventory, r"(?im)\b(clean|delete partition|create partition|convert gpt)\b"
        )

    def test_rejects_generic_nvme_detail_disk_fixture(self):
        generic = (FIXTURES / "diskpart-detail-disk-generic-nvme.txt").read_text(
            encoding="ascii"
        )
        self.assertEqual(
            re.findall(r"(?im)^type\s+:\s+nvme$", generic), ["Type   : NVMe"]
        )
        self.assertEqual(generic.splitlines()[0], "Generic NVMe SSD")
        self.assertNotEqual(generic.splitlines()[0].lower(), "m1n1 apple ans nvme bridge")
        self.assertIn('set /a target_disk_model_count=0', self.lower)

    def test_writes_hashes_outside_the_evidence_tree_before_publishing(self):
        self.assertIn('set "evidence_hashes=%temp%', self.lower)
        self.assertIn('move /y "!evidence_hashes!" "!evidence_root!\\sha256.txt"', self.lower)

    @unittest.skipUnless(os.name == "nt", "requires real Windows CMD expansion")
    def test_hash_inventory_reaches_nested_hidden_files_with_delayed_expansion(self):
        # Execute only the production inventory block, never discovery/format.
        # The hash transport is stubbed; enumeration and publication are real CMD.
        block = self.text.split('set "EVIDENCE_HASHES=', 1)[1]
        block = 'set "EVIDENCE_HASHES=' + block.split('\necho.\necho WARNING:', 1)[0]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "evidence with spaces"
            hives = root / "Hives"
            hives.mkdir(parents=True)
            files = [root / "manifest.txt", hives / "SYSTEM.LOG1"]
            for item in files:
                item.write_bytes(b"")
            subprocess.run(["attrib", "+h", "+s", str(files[1])], check=True)
            try:
                harness = Path(tmp) / "inventory.cmd"
                harness.write_text(
                    '@echo off\nsetlocal EnableDelayedExpansion\n'
                    f'set "TEMP={tmp}"\nset "EVIDENCE_ROOT={root}"\n'
                    + block + '\nexit /b 0\n:evidence_failed\nexit /b 33\n'
                    ':get_sha256\nset "PAYLOAD_HASH_VALUE=' + 'a' * 64
                    + '"\nexit /b 0\n', encoding="ascii"
                )
                result = subprocess.run(
                    ["cmd.exe", "/d", "/c", str(harness)],
                    capture_output=True, text=True, timeout=10,
                )
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                receipt = (root / "SHA256.txt").read_text()
                self.assertEqual(set(line[66:] for line in receipt.splitlines()),
                                 set(map(str, files)))
            finally:
                subprocess.run(["attrib", "-h", "-s", str(files[1])], check=True)

    @unittest.skipUnless(os.name == "nt", "requires Windows argv parser")
    def test_dism_root_does_not_consume_timezone_quotes(self):
        line = next(line for line in self.text.splitlines()
                    if line.lower().startswith("dism /image:"))
        line = line.replace("!WINDOWS_DRIVE!", "C:")
        line = line.replace("!DISM_LOG!", r"D:\resume.log")
        shell = ctypes.WinDLL("shell32", use_last_error=True)
        parse = shell.CommandLineToArgvW
        parse.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_int)]
        parse.restype = ctypes.POINTER(ctypes.c_wchar_p)
        count = ctypes.c_int()
        argv = parse(line, ctypes.byref(count))
        self.assertTrue(argv)
        try:
            args = [argv[i] for i in range(count.value)]
            self.assertIn("/Image:C:\\", args)
            self.assertIn("/Set-TimeZone:Romance Standard Time", args)
            self.assertNotIn("Standard", args)
        finally:
            free = ctypes.WinDLL("kernel32").LocalFree
            free.argtypes = [ctypes.c_void_p]
            free.restype = ctypes.c_void_p
            free(ctypes.cast(argv, ctypes.c_void_p))


if __name__ == "__main__":
    unittest.main()
