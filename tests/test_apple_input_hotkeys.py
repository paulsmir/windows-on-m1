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

    def test_real_j313_descriptor_gives_a_valid_map(self):
        """EXP2494: the real descriptor (Fn = 7-bit field) must map, so build B
        is not inert; exit 3 there stopped KB3."""
        fixture = ROOT / "tests" / "fixtures" / "j313-keyboard-hid-descriptor.bin"
        import hashlib
        self.assertEqual(hashlib.sha256(fixture.read_bytes()).hexdigest(),
                         "5ad48fbaddbae4d5806c4dbc27c842e535e2954cd140e208494cf4f17fbc47c7")
        with tempfile.TemporaryDirectory() as directory:
            tool = Path(directory) / "map"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wconversion",
                "-I", str(PROTOCOL / "include"),
                str(PROTOCOL / "tools" / "apple_kbd_hotkeys_map.c"),
                str(PROTOCOL / "src" / "apple_kbd_hotkeys.c"),
                "-o", str(tool)], check=True, cwd=ROOT)
            result = subprocess.run([str(tool), str(fixture)], text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout)
            self.assertIn("fn=1 report_id=1 bit_offset=65", result.stdout)

    def test_activity_link_is_independent_of_hotkeys(self):
        """Item 5b must not depend on the Fn question (EXP2494)."""
        device = (WINDOWS / "src" / "device.c").read_text()
        self.assertIn('L"BacklightActivity"', device)
        link = (WINDOWS / "src" / "backlight_link.c").read_text()
        filt = link[link.index("const UCHAR *AiBacklightFilterKeyboard("):]
        filt = filt[:filt.index("\n}\n")]
        # Activity is sent before, and regardless of, the hotkey switch.
        self.assertLess(filt.index("IOCTL_KBDBL_KEYBOARD_ACTIVITY"),
                        filt.index("!Context->BacklightHotkeys"))
        self.assertIn("if (Context->BacklightActivity)", filt)
        self.assertIn("!Context->BacklightHotkeys && !Context->BacklightActivity", link)

    def test_inf_never_overwrites_publication_values(self):
        """EXP-144: an INF that overwrites TransportOnly/Publish* on update
        unpublishes the keyboard and trackpad; NOCLOBBER keeps them."""
        for name in ("AppleInput.inf", "AppleInputCapture.inf"):
            inf = (WINDOWS / name).read_text()
            for value in ("TransportOnly", "PublishKeyboard", "PublishTrackpad"):
                line = [l for l in inf.splitlines() if l.startswith(f"HKR,Parameters,{value},")]
                self.assertEqual(len(line), 1, (name, value))
                self.assertIn(",0x00010003,", line[0], (name, value))

    def test_descriptor_dump_tool_matches_driver_parser(self):
        """KB3 step A: the dumped keyboard descriptor is parsed offline with
        the parser the driver runs (protocol/tools/apple_kbd_hotkeys_map.c)."""
        apple_like = bytes([
            0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01,
            0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01,
            0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
            0x75, 0x08, 0x95, 0x01, 0x81, 0x01,
            0x05, 0x07, 0x19, 0x00, 0x29, 0xFF, 0x15, 0x00, 0x26, 0xFF, 0x00,
            0x75, 0x08, 0x95, 0x06, 0x81, 0x00,
            0x05, 0xFF, 0x09, 0x03, 0x15, 0x00, 0x25, 0x01,
            0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
            0x75, 0x07, 0x95, 0x01, 0x81, 0x01, 0xC0])
        with tempfile.TemporaryDirectory() as directory:
            tool = Path(directory) / "map"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wconversion",
                "-I", str(PROTOCOL / "include"),
                str(PROTOCOL / "tools" / "apple_kbd_hotkeys_map.c"),
                str(PROTOCOL / "src" / "apple_kbd_hotkeys.c"),
                "-o", str(tool)], check=True, cwd=ROOT)
            good = Path(directory) / "good.bin"
            good.write_bytes(apple_like)
            result = subprocess.run([str(tool), str(good)], text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("fn=1 report_id=1 bit_offset=64", result.stdout)
            self.assertIn("keys=array report_id=1 byte_offset=2 count=6", result.stdout)
            no_fn = bytearray(apple_like)
            no_fn[len(no_fn) - 21] = 0x04
            bad = Path(directory) / "nofn.bin"
            bad.write_bytes(bytes(no_fn))
            result = subprocess.run([str(tool), str(bad)], text=True, capture_output=True)
            self.assertEqual(result.returncode, 3)
            self.assertIn("status=1", result.stdout)

    def test_capture_build_dumps_the_keyboard_descriptor(self):
        header = (WINDOWS / "include" / "apple_input_capture.h").read_text()
        self.assertIn("IOCTL_AI_KEYBOARD_CAPTURE_READ_DESCRIPTOR", header)
        capture = (WINDOWS / "src" / "trackpad_capture.c").read_text()
        self.assertIn("&Context->Descriptors.keyboard", capture)
        self.assertIn("Context->Diagnostics.KeyboardDescriptorSha256", capture)
        tool = (WINDOWS / "tools" / "AppleInputCapture" / "main.c").read_text()
        self.assertIn('L"keyboard-descriptor"', tool)

if __name__ == "__main__":
    unittest.main()
