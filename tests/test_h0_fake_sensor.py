"""The H0 fake fingerprint sensor (docs/drivers/sep/H0_TEST_SHEET.md): portable logic and the rules that
keep it away from real machines."""
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
H0 = ROOT / "drivers/biometric/h0-fake-sensor"


def read(name):
    return (H0 / name).read_text()


class H0FakeSensorTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("cc"), "no C compiler")
    def test_portable_logic(self):
        with tempfile.TemporaryDirectory() as folder:
            program = Path(folder) / "h0core_test"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-format-extra-args",
                            "-fsanitize=address,undefined", str(H0 / "core/h0core.c"),
                            str(H0 / "core/h0core_test.c"), "-o", str(program)], check=True)
            result = subprocess.run([str(program)], capture_output=True, text=True)
            self.assertEqual((0, "h0core: ok\n"), (result.returncode, result.stdout))

    def test_nothing_starts_outside_a_known_virtual_machine(self):
        sensor = read("sensor/sensor.c")
        add = sensor[sensor.index("static NTSTATUS H0DeviceAdd(WDFDRIVER"):]
        self.assertLess(add.index("H0InKnownVm()"), add.index("WdfDeviceCreate("))
        tool = read("tool/h0ctl.c")
        main = tool[tool.index("int wmain("):]
        self.assertLess(main.index("H0InKnownVm()"), main.index("cmd_add("))

    def test_it_opens_no_hardware_and_no_other_device(self):
        for name in ("sensor/sensor.c", "engine/engine.c"):
            for word in ("CreateFile", "WdfIoTarget", "DeviceIoControl(", "READ_REGISTER", "LoadLibrary"):
                self.assertNotIn(word, read(name), f"{word} in {name}")

    def test_it_makes_no_false_claim(self):
        inf = re.sub(r";.*", "", read("package/H0FakeSensor.inf"))
        self.assertNotIn("SignatureAttributes", inf)
        for name in ("sensor/sensor.c", "engine/engine.c"):
            code = re.sub(r"/\*.*?\*/", "", read(name), flags=re.S)
            self.assertNotRegex(code, r"SECURE_SENSOR|SCP_V1")

    def test_the_build_never_uses_a_certificate_the_test_macbook_trusts(self):
        build = read("scripts/build.ps1")
        self.assertNotRegex(build, r"(?i)35F48BAE|E9BE15BD|AppleAns|WDKTestCert")
        self.assertIn("NonExportable", build)
        self.assertIn("-DeleteKey", build)

    def test_names_agree_between_files(self):
        inf = read("package/H0FakeSensor.inf")
        self.assertIn('L"Root\\\\H0FakeSensor"', read("core/h0names.h"))
        self.assertEqual(2, len(re.findall(r"=H0_Install,Root\\H0FakeSensor$", inf, re.M)))
        database = re.search(r'DatabaseId,,"([0-9A-F-]{36})"', inf).group(1)
        self.assertIn(f"Databases\\{{{database}}}", inf)
        self.assertIn(f"{database}.DAT", read("scripts/guest/h0-remove.ps1"))


if __name__ == "__main__":
    unittest.main()
