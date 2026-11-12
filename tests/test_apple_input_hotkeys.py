"""Keyboard backlight hotkeys in AppleInput (Fn+F5 / Fn+F6)."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROTOCOL = ROOT / "drivers" / "apple-input" / "protocol"
WINDOWS = ROOT / "drivers" / "apple-input" / "windows"


class AppleInputHotkeyTests(unittest.TestCase):
    def test_portable_hotkey_logic(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "apple_kbd_hotkeys_test"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wconversion",
                "-I", str(PROTOCOL / "include"),
                str(PROTOCOL / "tests" / "apple_kbd_hotkeys_test.c"),
                str(PROTOCOL / "src" / "apple_kbd_hotkeys.c"),
                "-o", str(output),
            ], check=True, cwd=ROOT)
            result = subprocess.run([str(output)], check=True, text=True,
                                    capture_output=True)
            self.assertIn("apple_kbd_hotkeys_test: ok", result.stdout)

    def test_both_projects_build_the_link(self):
        for name in ("AppleInput.vcxproj", "AppleInputCapture.vcxproj"):
            project = (WINDOWS / name).read_text()
            self.assertIn("src\\backlight_link.c", project, name)
            self.assertIn("..\\protocol\\src\\apple_kbd_hotkeys.c", project, name)
            self.assertIn("..\\..\\apple-kbd-backlight\\windows\\include", project, name)

    def test_keyboard_path_filters_before_submit(self):
        transport = (WINDOWS / "src" / "transport.c").read_text()
        filt = transport.index("AiBacklightFilterKeyboard(")
        submit = transport.index("AiVhfFrontendSubmitKeyboard(", filt)
        self.assertLess(filt, submit)
        self.assertIn("Context, report, message.payload_length", transport)

    def test_link_is_optional_and_can_be_disabled(self):
        device = (WINDOWS / "src" / "device.c").read_text()
        self.assertIn('L"BacklightHotkeys"', device)
        link = (WINDOWS / "src" / "backlight_link.c").read_text()
        self.assertIn("PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES", link)
        self.assertIn("WdfWorkItemEnqueue(context->BacklightOpenWork)", link)
        self.assertNotIn("WdfRequestSendSynchronously", link)


if __name__ == "__main__":
    unittest.main()
