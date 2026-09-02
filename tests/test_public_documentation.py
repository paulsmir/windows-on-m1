import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
DOCS = (
    "INSTALL.md",
    "BUILD.md",
    "RUN.md",
    "ARCHITECTURE.md",
    "DEBUGGING.md",
    "DEVELOPMENT_HISTORY.md",
    "LIMITATIONS.md",
)
CYRILLIC = re.compile(r"[\u0400-\u04ff]")


class PublicDocumentationTests(unittest.TestCase):
    def test_root_license_and_upstream_attribution_exist(self):
        license_text = (ROOT / "LICENSE").read_text(encoding="utf-8")
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        self.assertIn("MIT License", license_text)
        for project in ("Asahi Linux", "m1n1", "Project Mu", "NT-for-ASi"):
            self.assertIn(project, readme)

    def test_changelog_does_not_promote_unvalidated_standalone_boot(self):
        text = (ROOT / "CHANGELOG.md").read_text(encoding="utf-8")
        self.assertIn("Windows desktop", text)
        self.assertIn("standalone hardware validation pending", text.lower())

    def test_current_document_set_exists_and_readme_links_resolve(self):
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        for name in DOCS:
            path = ROOT / "documentation" / name
            self.assertTrue(path.is_file(), name)
            self.assertIn(f"documentation/{name}", readme)
        for target in re.findall(r"\[[^]]+\]\(([^)]+)\)", readme):
            if "://" not in target and not target.startswith("#"):
                self.assertTrue((ROOT / target).exists(), target)

    def test_public_documents_are_english_and_have_no_private_paths(self):
        paths = [
            ROOT / "README.md",
            *(ROOT / "documentation" / name for name in DOCS),
        ]
        offenders = []
        for path in paths:
            text = path.read_text(encoding="utf-8")
            if CYRILLIC.search(text) or "/Users/pavel" in text:
                offenders.append(str(path.relative_to(ROOT)))
        self.assertEqual([], offenders)

    def test_install_guide_captures_manual_deployment(self):
        text = (ROOT / "documentation/INSTALL.md").read_text(encoding="utf-8")
        required = (
            "Windows 11 ARM64",
            "exFAT",
            r"\EFI\BOOT\BOOTAA64.EFI",
            "Shift+F10",
            "create partition msr size=16",
            "dism /Get-WimInfo",
            "dism /Apply-Image",
            "bcdboot W:\\Windows /s S: /f UEFI /v",
            "start ms-cxh:localonly",
            "map -r",
            "scripts/install-esp.sh restore",
        )
        for token in required:
            self.assertIn(token, text)
        self.assertNotIn("/Index:3", text)
        self.assertNotIn("\nFS3:\\", text)
        self.assertNotIn("clean\n", text.lower())

    def test_install_guide_documents_guarded_manual_reinstall_launch(self):
        """Catches a non-actionable USB search or unsupported validation claim."""
        text = (ROOT / "documentation/INSTALL.md").read_text(encoding="utf-8")
        manual_start = text.index("## Guarded redeployment of an existing Windows layout")
        manual_end = text.index("## Recovery", manual_start)
        manual = text[manual_start:manual_end]
        validation = text[text.index("## Validation status"):]
        required = (
            "J313-Reinstall",
            r"J313-Reinstall\reinstall-windows.cmd",
            r"J313-Reinstall\hashfile-arm64.exe",
            r"sources\boot.wim",
            r"sources\install.wim",
            "Do not rewrite",
            "WinPE autostart",
            "same source volume",
            "m1n1 Apple ANS NVMe bridge",
            r"J313-Reinstall-Evidence\<timestamp>",
            "Windows 11 Pro, index 3",
            "pavel",
            "password `a`",
            "en-GB UI",
            "French AZERTY",
            "AppleInput",
            "SSH password authentication",
            "Fast Startup",
            "AppleAgx",
            "ERASE WINDOWS",
            "self-tests the bundled SHA-256 implementation",
            "Windows/WINESP",
            r"windows-reinstall-dism.log",
            r"J313-Reinstall-Logs",
            "rerunning the same exact",
            "software-reviewed and pending operator validation",
        )
        for token in required:
            self.assertIn(token, text)
        self.assertIn("Do not treat this\nmanual reinstall path as hardware-validated", validation)
        self.assertNotRegex(
            validation,
            r"(?i)manual WinPE.*?(?:was|is)\s+(?:hardware-)?validated",
        )

        discovery = (
            "setlocal EnableDelayedExpansion",
            'set "USB_MATCH="',
            "set /a USB_MATCH_COUNT=0",
            "for %L in (C D E F G H I J K L M N O P Q R S T U V W X Y Z)",
            r"if exist %L:\sources\install.wim if exist %L:\J313-Reinstall\reinstall-windows.cmd",
            "set /a USB_MATCH_COUNT+=1",
            'set "USB_MATCH=%L:"',
            "if !USB_MATCH_COUNT! equ 1",
            "Installer USB: !USB_MATCH!",
            "Substitute the printed `Installer USB` letter",
        )
        for token in discovery:
            self.assertIn(token, manual)
        positions = tuple(manual.index(token) for token in discovery)
        self.assertEqual(positions, tuple(sorted(positions)))
        self.assertLess(
            manual.index("Substitute the printed `Installer USB` letter"),
            manual.index("After verifying both paths are on `D:`"),
        )

    def test_asahi_installer_owns_the_initial_disk_resize(self):
        text = (ROOT / "documentation/INSTALL.md").read_text(encoding="utf-8")
        normalized = " ".join(text.split())
        required = (
            "curl https://alx.sh | sh",
            "Resize an existing partition to make space for a new OS",
            "Install an OS into free space",
            "UEFI environment only (m1n1 + U-Boot + ESP)",
            "Do not enable Expert Mode",
            "The Asahi installer performs the APFS shrink",
            "Do not shrink the APFS container manually",
            "Loading startup options",
            "Finish Installation",
            "machine-owner credentials",
            "stock Asahi UEFI environment",
            "Macintosh HD",
            "sudo scripts/install-esp.sh inspect --disk diskXsY",
            "sudo scripts/install-esp.sh install --disk diskXsY --image dist/j313/release/boot.bin",
            "sudo scripts/install-esp.sh restore --disk diskXsY",
        )
        for token in required:
            self.assertIn(token, normalized)
        self.assertNotIn("Use macOS tools to shrink", text)
        order = tuple(normalized.index(token) for token in (
            "curl https://alx.sh | sh",
            "Resize an existing partition to make space for a new OS",
            "Install an OS into free space",
            "UEFI environment only (m1n1 + U-Boot + ESP)",
            "Loading startup options",
            "Finish Installation",
            "stock Asahi UEFI environment",
            "Select `Macintosh HD` and let macOS boot normally",
            "sudo scripts/install-esp.sh install --disk diskXsY --image dist/j313/release/boot.bin",
            "create partition msr size=16",
        ))
        self.assertEqual(order, tuple(sorted(order)))

    def test_run_guide_preserves_both_modes_and_truthful_status(self):
        text = (ROOT / "documentation/RUN.md").read_text(encoding="utf-8")
        standalone = text.index("## Standalone mode")
        assisted = text.index("## Assisted development mode")
        self.assertLess(standalone, assisted)
        for token in (
            "second Mac is optional",
            "scripts/run-assisted.sh",
            "scripts/log-assisted.sh",
            "scripts/display-assisted.sh",
            "chainload.py",
            "reader-before-guest",
        ):
            self.assertIn(token, text)
        for token in (
            "cold-booted",
            "20-second whole-system pause",
            "stability is not complete",
        ):
            self.assertIn(token, text.lower())

    def test_debugging_guide_indexes_kd_and_framebuffer_tools(self):
        text = (ROOT / "documentation/DEBUGGING.md").read_text(encoding="utf-8")
        for token in (
            "virtual UART",
            "virtual framebuffer",
            "KD",
            "kd_devnodes.py",
            "kd_reboot.py",
            "frame rate",
            "Bad Command",
            "one proxy owner",
        ):
            self.assertIn(token, text)

    def test_native_apple_input_guide_is_installable_and_hardware_validated(self):
        guide = (ROOT / "documentation/APPLE_INPUT.md").read_text(encoding="utf-8")
        readme = (ROOT / "README.md").read_text(encoding="utf-8")
        limitations = (ROOT / "documentation/LIMITATIONS.md").read_text(encoding="utf-8")

        for token in (
            "EXP-20260824-054",
            "32754271477",
            "7b75873de00a392b6e906edf5776f69c274e86814fb02389414ef557d2b7bdb5",
            "LocalMachine\\TrustedPublisher",
            "bcdedit /set testsigning on",
            "PublishTrackpad",
            "HID_DEVICE_SYSTEM_VHF",
            "AppleInputDiag.exe status --json",
            "pnputil /delete-driver",
            "7185",
        ):
            self.assertIn(token, guide)

        self.assertIn("built-in Apple keyboard and Precision Touchpad", readme)
        self.assertNotIn("built-in Apple keyboard/trackpad, and GPU acceleration remain", readme)
        self.assertNotIn("internal keyboard/trackpad driver", limitations)

    def test_native_input_checkpoint_is_permanently_reproducible(self):
        guide = (ROOT / "documentation/APPLE_INPUT.md").read_text(encoding="utf-8")
        checkpoint_path = ROOT / "documentation/verification/J313_NATIVE_INPUT_V1.md"
        self.assertTrue(checkpoint_path.is_file())
        checkpoint = checkpoint_path.read_text(encoding="utf-8")

        for token in (
            "j313-native-input-v1",
            "f6a90f6acabb8e057f93d44cb07cfb2113fc007c",
            "2fe790beebed32658eae753dee3e6d581df97197",
            "9501de460353b902dbbd3b7de42c703af811f037",
            "32754271477",
            "multitouch",
            "left click",
            "right click",
            "git switch --detach j313-native-input-v1",
        ):
            self.assertIn(token, checkpoint)

        self.assertIn("multitouch", guide)
        self.assertIn("left and right click", guide)
        self.assertNotIn("Multi-finger gesture qualification", guide)

    def test_standalone_monitor_workflow_is_explicit_and_abi_safe(self):
        paths = (
            ROOT / "documentation/CONFIGURATION.md",
            ROOT / "documentation/RUN.md",
            ROOT / "documentation/DEBUGGING.md",
            ROOT / "documentation/BUILD.md",
        )
        text = "\n".join(path.read_text(encoding="utf-8") for path in paths)
        for token in (
            "debug=monitor",
            "scripts/build-standalone.sh --debug-build --display physical --debug monitor",
            "scripts/log-standalone.sh --output standalone-monitor-logs",
            "generation-001",
            "manifest ABI",
            "dist/j313/debug/boot.bin",
            "dist/j313/release/boot.bin",
            "attach after Windows has started",
            "verbose synchronous USB logging",
            "USB backpressure",
            "production profile",
            "tools/kd/kd_liveness.py",
            "sudo scripts/install-esp.sh restore --disk",
        ):
            self.assertIn(token, text)
        self.assertIn("always starts Windows", text)
        self.assertIn("never enters the proxy loop", text)
        self.assertIn("diagnostic profile", text)
        self.assertIn("does not prove that Windows crashed", text)

    def test_kd_tools_have_one_canonical_directory(self):
        names = {
            "kd_acpi.py",
            "kd_apple_input.py",
            "kd_continue.py",
            "kd_devnodes.py",
            "kd_diag.py",
            "kd_liveness.py",
            "kd_modules.py",
            "kd_peek.py",
            "kd_proclist.py",
            "kd_reboot.py",
            "kd_stack.py",
            "kd_threads.py",
            "kd_wait_bugcheck.py",
            "kd_watchdog.py",
        }
        self.assertEqual(names, {path.name for path in (ROOT / "tools/kd").glob("kd_*.py")})
        self.assertEqual([], list(ROOT.glob("kd_*.py")))

        public_text = "\n".join(
            path.read_text(encoding="utf-8")
            for path in (
                ROOT / "README.md",
                ROOT / "documentation/RUN.md",
                ROOT / "documentation/DEBUGGING.md",
                ROOT / "scripts/run-assisted.sh",
            )
        )
        self.assertNotIn("M" + "4", public_text)

    def test_clone_commands_use_the_public_repository(self):
        text = "\n".join(
            (ROOT / "documentation" / name).read_text(encoding="utf-8")
            for name in DOCS
        )
        self.assertIn(
            "git clone --recurse-submodules https://github.com/paulsmir/windows-on-m1.git",
            text,
        )
        self.assertIn("cd windows-on-m1", text)
        self.assertNotIn("windows" + "_m1", text)


if __name__ == "__main__":
    unittest.main()
