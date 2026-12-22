"""scripts/esp-switch.sh: the recoveryOS way back never loses or half-writes boot.bin."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "scripts/esp-switch.sh"
IMAGES = {"boot.bin.bench": b"bench" * 999, "boot-std.bin": b"std" * 999, "boot-gpuoff.bin": b"off" * 999}


class EspSwitchTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.esp = Path(temporary.name)
        for name, data in IMAGES.items():
            (self.esp / name).write_bytes(data)
        self.boot = self.esp / "boot.bin"
        self.boot.write_bytes(IMAGES["boot.bin.bench"])

    def run_script(self, *args, path="/usr/bin:/bin"):
        env = {"PATH": path, "ESP_M1N1_DIR": str(self.esp)}
        return subprocess.run(["/bin/sh", str(SCRIPT), *args], env=env, capture_output=True, text=True, check=False)

    def test_switches_and_returns(self):
        for action, name in (("std", "boot-std.bin"), ("gpuoff", "boot-gpuoff.bin"), ("bench", "boot.bin.bench"),
                             ("bench", "boot.bin.bench")):
            result = self.run_script(action)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn(f"boot.bin = {name}", result.stdout)
            self.assertEqual(self.boot.read_bytes(), IMAGES[name])
            self.assertFalse((self.esp / "boot.new").exists())

    def test_status_changes_nothing_and_names_an_unknown_image(self):
        self.assertIn("boot.bin = boot.bin.bench", self.run_script().stdout)
        self.boot.write_bytes(b"other")
        self.assertIn("UNKNOWN", self.run_script("status").stdout)
        self.assertEqual(self.boot.read_bytes(), b"other")

    def test_refuses_without_touching_boot_bin(self):
        before = self.boot.read_bytes()
        self.assertEqual(self.run_script("nonsense").returncode, 2)
        (self.esp / "boot-std.bin").write_bytes(b"")
        self.assertEqual(self.run_script("std").returncode, 1)
        (self.esp / "boot.bin.bench").unlink()  # no stored original: nothing may be selected
        self.assertEqual(self.run_script("gpuoff").returncode, 1)
        self.assertEqual(self.boot.read_bytes(), before)

    def test_a_short_copy_never_reaches_boot_bin(self):
        tools = self.esp / "tools"
        tools.mkdir()
        fake = tools / "cp"
        fake.write_text('#!/bin/sh\nprintf short > "$2"\n')
        os.chmod(fake, 0o755)
        result = self.run_script("std", path=f"{tools}:/usr/bin:/bin")
        self.assertEqual(result.returncode, 1)
        self.assertEqual(self.boot.read_bytes(), IMAGES["boot.bin.bench"])
        self.assertFalse((self.esp / "boot.new").exists())

    def test_works_without_cmp_and_stops_without_any_checker(self):
        tools = self.esp / "tools"
        tools.mkdir()
        for name in ("cp", "mv", "ls", "rm", "sync", "dirname", "cksum"):
            os.symlink(shutil.which(name), tools / name)
        self.assertEqual(self.run_script("std", path=str(tools)).returncode, 0)
        self.assertEqual(self.boot.read_bytes(), IMAGES["boot-std.bin"])
        (tools / "cksum").unlink()
        result = self.run_script("bench", path=str(tools))
        self.assertEqual(result.returncode, 1)
        self.assertIn("By hand", result.stderr)
        self.assertEqual(self.boot.read_bytes(), IMAGES["boot-std.bin"])


if __name__ == "__main__":
    unittest.main()
