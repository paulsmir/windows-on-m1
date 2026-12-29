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
                str(PROTOCOL / "src" / "apple_hid_contract.c"),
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

    def test_capture_build_records_raw_keyboard_reports(self):
        """KB3 v2 fallback: if Fn+F6 gives no step on hardware, capture the raw
        keyboard reports (before the Fn filter) and decode them on the host."""
        header = (WINDOWS / "include" / "apple_input_capture.h").read_text()
        self.assertIn("#define AI_TRACKPAD_CAPTURE_TRIGGER_KEYBOARD 2u", header)
        capture = (WINDOWS / "src" / "trackpad_capture.c").read_text()
        self.assertIn("AI_TRACKPAD_CAPTURE_TRIGGER_KEYBOARD ? 1u : 2u", capture)
        transport = (WINDOWS / "src" / "transport.c").read_text()
        kb = transport[transport.index("wire.device == 1u) {"):]
        kb = kb[:kb.index("wire.device == 2u")]
        self.assertIn("AiTrackpadCaptureRecord(Context, 1u,", kb)
        self.assertLess(kb.index("AiTrackpadCaptureRecord(Context, 1u,"),
                        kb.index("AiBacklightFilterKeyboard("))
        tool = (WINDOWS / "tools" / "AppleInputCapture" / "main.c").read_text()
        self.assertIn('L"capture-keyboard"', tool)

    def test_host_tool_decodes_a_keyboard_capture_with_the_driver_parser(self):
        import struct
        fixture = ROOT / "tests" / "fixtures" / "j313-keyboard-hid-descriptor.bin"
        # Synthetic report-1 frames in the descriptor's layout: id, modifiers,
        # reserved, 6 key slots, then Eject (bit 0) + Fn field (bits 1..7).
        reports = [bytes([1, 0, 0, 0x3F, 0, 0, 0, 0, 0, 0x02]),   # Fn + F6
                   bytes([1, 0, 0, 0, 0, 0, 0, 0, 0, 0x00]),      # release
                   bytes([1, 0, 0, 0x3F, 0, 0, 0, 0, 0, 0x01])]   # Eject + F6
        blob = struct.pack("<9I", 2, 68 + 16 * 516, 0, 1, 16, 512, len(reports), 0, 2)
        blob += bytes(32)
        for index in range(16):
            data = reports[index] if index < len(reports) else b""
            blob += struct.pack("<I", len(data)) + data.ljust(512, b"\0")
        with tempfile.TemporaryDirectory() as directory:
            tool = Path(directory) / "map"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wconversion",
                "-I", str(PROTOCOL / "include"),
                str(PROTOCOL / "tools" / "apple_kbd_hotkeys_map.c"),
                str(PROTOCOL / "src" / "apple_kbd_hotkeys.c"),
                "-o", str(tool)], check=True, cwd=ROOT)
            path = Path(directory) / "capture.bin"
            path.write_bytes(blob)
            result = subprocess.run([str(tool), str(fixture), "--capture", str(path)],
                                    text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            lines = [l for l in result.stdout.splitlines() if l.startswith("report ")]
            self.assertEqual(len(lines), 3, result.stdout)
            self.assertIn("fn_field=0x01 fn=1 f5=0 f6=1 step=+1", lines[0])
            self.assertIn("fn_field=0x00 fn=0 f5=0 f6=0 step=0", lines[1])
            self.assertIn("fn_field=0x00 fn=0 f5=0 f6=1 step=0", lines[2])
            self.assertIn("fn_seen=1", result.stdout)
            path.write_bytes(blob[:100])
            result = subprocess.run([str(tool), str(fixture), "--capture", str(path)],
                                    text=True, capture_output=True)
            self.assertEqual(result.returncode, 4)

    def test_backlight_request_is_not_a_child_of_the_io_target(self):
        """IRQL/lock audit F10: a request parented to the I/O target is deleted
        with it when the backlight device is removed while the worker is still
        formatting/sending it.  Parent it to the device instead."""
        link = (WINDOWS / "src" / "backlight_link.c").read_text()
        send = link[link.index("static VOID AiBacklightSend("):]
        send = send[:send.index("\n}\n")]
        self.assertNotIn("attributes.ParentObject = target;", send)
        self.assertIn("attributes.ParentObject = Context->Device;", send)

    def test_diagnostic_queue_runs_at_passive(self):
        """IRQL/lock audit F2: capture IOCTLs take wait locks with a NULL timeout
        (PASSIVE only); the queue must not be dispatched above PASSIVE."""
        diag = (WINDOWS / "src" / "diagnostics.c").read_text()
        init = diag[diag.index("NTSTATUS AiDiagnosticsInitialize("):]
        init = init[:init.index("\n}\n")]
        self.assertIn("ExecutionLevel = WdfExecutionLevelPassive", init)
        self.assertNotIn("WDF_NO_OBJECT_ATTRIBUTES,\n                              &Context->DiagnosticQueue", init)

    def test_paged_code_only_in_paged_functions(self):
        """Code Analysis C28172 (audit F3): PAGED_CODE() in a function that is
        not in alloc_text(PAGE) is a false contract.  Applies to both drivers."""
        import re
        roots = [WINDOWS / "src",
                 ROOT / "drivers" / "apple-kbd-backlight" / "windows" / "src"]
        for root in roots:
            for path in sorted(root.glob("*.c")):
                text = path.read_text()
                paged = set(re.findall(r"alloc_text\(PAGE,\s*(\w+)\)", text))
                for match in re.finditer(r"^(?:NTSTATUS|VOID|static\s+\w+|\w+)\s+\**(\w+)\([^;{]*\)\s*\{", text, re.M):
                    name = match.group(1)
                    body = text[match.end():]
                    end = body.find("\n}\n")
                    if "PAGED_CODE()" in body[:end]:
                        self.assertIn(name, paged, f"{path.name}: {name} has PAGED_CODE but is not paged")

    def test_snapshot_copy_is_bounded_by_the_output_length(self):
        """Code Analysis C6386 at the snapshot copy: an explicit bound."""
        diag = (WINDOWS / "src" / "diagnostics.c").read_text()
        copy = diag.index("RtlCopyMemory(output, &context->Diagnostics, snapshot_size);")
        self.assertIn("if (snapshot_size > output_length)", diag[copy - 400:copy])

    def test_backlight_link_lives_between_self_managed_io_init_and_cleanup(self):
        """Review F11 (CONFIRMED): the WDFDEVICE EvtCleanupCallback runs after the
        framework cleaned up the device's children (lock, work item, target), so
        the link must be registered in EvtDeviceSelfManagedIoInit and torn down
        in EvtDeviceSelfManagedIoCleanup, never from a cleanup callback."""
        device = (WINDOWS / "src" / "device.c").read_text()
        link = (WINDOWS / "src" / "backlight_link.c").read_text()
        self.assertNotIn("EvtCleanupCallback", device)
        self.assertIn("callbacks.EvtDeviceSelfManagedIoInit = AppleInputEvtDeviceSelfManagedIoInit;", device)
        self.assertIn("callbacks.EvtDeviceSelfManagedIoCleanup = AppleInputEvtDeviceSelfManagedIoCleanup;", device)
        init = self.body(device, "AppleInputEvtDeviceSelfManagedIoInit")
        cleanup = self.body(device, "AppleInputEvtDeviceSelfManagedIoCleanup")
        self.assertIn("AiBacklightLinkStart(", init)
        self.assertIn("AiBacklightLinkStop(", cleanup)
        create = self.body(device, "AppleInputCreateDevice")
        self.assertNotIn("AiBacklightLinkStart(", create)
        self.assertIn("AiBacklightLinkCreate(", create)
        self.assertNotIn("IoRegisterPlugPlayNotification", self.body(link, "AiBacklightLinkCreate"))
        # A callback or work item that races the stop never opens a new target.
        stop = self.body(link, "AiBacklightLinkStop")
        self.assertLess(stop.index("BacklightLinkStopped = TRUE"),
                        stop.index("IoUnregisterPlugPlayNotificationEx"))
        work = self.body(link, "AiBacklightOpenWork")
        self.assertGreaterEqual(work.count("BacklightLinkStopped"), 2)
        self.assertIn("BacklightLinkStopped", self.body(link, "AiBacklightInterfaceChange"))

    def test_media_keys_reach_windows_through_the_keyboard_vhf(self):
        """F1/F2/F10/F11/F12: the keyboard has no Consumer usages for these, so
        the descriptor given to VHF is the extended one, a key is only taken
        when that descriptor was published, and both switches are read."""
        device = (WINDOWS / "src" / "device.c").read_text()
        self.assertIn('L"MediaKeys"', device)
        self.assertIn('L"MediaKeysFirst"', device)
        vhf = (WINDOWS / "src" / "vhf_keyboard.c").read_text()
        start = self.body(vhf, "AiKeyboardVhfStart")
        self.assertLess(start.index("ai_media_descriptor_build("), start.index("AiKeyboardVhfPublish("))
        self.assertIn("Context->MediaKeys", start)
        media = self.body(vhf, "AiKeyboardFilterMedia")
        self.assertIn("ai_media_process(", media)
        self.assertIn("AiVhfFrontendSubmitMedia(", media)
        transport = (WINDOWS / "src" / "transport.c").read_text()
        self.assertLess(transport.index("AiBacklightFilterKeyboard("),
                        transport.index("AiKeyboardFilterMedia("))
        self.assertLess(transport.index("AiKeyboardFilterMedia("),
                        transport.index("AiVhfFrontendSubmitKeyboard("))
        # The hardware's own descriptor stays the validation contract.
        self.assertIn("&Context->KeyboardInputContract", self.body(vhf, "AiKeyboardVhfSubmit"))

    def test_media_vhf_front_end_on_the_host(self):
        """Runs vhf_keyboard.c and vhf_frontend.c against a scripted VHF: a
        refused descriptor falls back to the hardware one, a refused press or
        release is sent later, a stop with a key held releases it first."""
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "media_vhf_test"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
                "-I", str(WINDOWS / "tests" / "host_wdk"),
                "-I", str(WINDOWS / "include"),
                "-I", str(PROTOCOL / "include"),
                str(WINDOWS / "tests" / "media_vhf_test.c"),
                str(WINDOWS / "src" / "vhf_keyboard.c"),
                str(WINDOWS / "src" / "vhf_frontend.c"),
                *[str(p) for p in sorted((PROTOCOL / "src").glob("*.c"))],
                "-o", str(output)], check=True, cwd=ROOT)
            fixture = ROOT / "tests" / "fixtures" / "j313-keyboard-hid-descriptor.bin"
            result = subprocess.run([str(output), str(fixture)], text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_media_settings_are_defaults_only_and_version_rises(self):
        for name in ("AppleInput.inf", "AppleInputCapture.inf"):
            inf = (WINDOWS / name).read_text()
            self.assertIn("HKR,Parameters,MediaKeys,0x00010003,1\n", inf, name)
            self.assertIn("HKR,Parameters,MediaKeysFirst,0x00010003,0\n", inf, name)
        inf = (WINDOWS / "AppleInput.inf").read_text()
        month, day, year = inf.split("DriverVer=")[1].split(",")[0].split("/")
        # The package in use (068bbbfa) was stamped 11/17/2026.
        self.assertGreater((year, month, day), ("2026", "11", "17"))
        install = (WINDOWS / "scripts" / "install-driver.ps1").read_text()
        self.assertIn('ContainsKey("MediaKeysFirst")', install)
        # New-Item -Force empties an existing key and with it the owner's choice.
        self.assertIn("if (!(Test-Path $parameters)) { New-Item -Path $parameters -Force", install)

    @staticmethod
    def body(text, name):
        import re
        m = re.search(r"^[A-Za-z][^;{}]*\b" + name + r"\([^;{]*\)\s*\{", text, re.M)
        assert m, name
        rest = text[m.end():]
        return rest[:rest.index("\n}\n")]

if __name__ == "__main__":
    unittest.main()
