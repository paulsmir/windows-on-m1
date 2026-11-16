# SPDX-License-Identifier: MIT
"""AppleSmc (PWR1) contracts: generated ACPI, read-only policy, portability, host core tests."""
import copy
import json
import os
import re
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import generate_smc_contract as gen  # noqa: E402
import smc_census  # noqa: E402

DRV = ROOT / "drivers/power/applesmc"
CONFIG = ROOT / "config/j313-smc.json"
ASL = DRV / "acpi/J313AppleSmc.asl.inc"


class GeneratedAcpi(unittest.TestCase):
    def setUp(self):
        self.c = json.loads(CONFIG.read_text())

    def test_asl_is_current(self):
        self.assertEqual(ASL.read_text(), gen.render(self.c, "config/j313-smc.json"))

    def test_crs_has_mailbox_and_sram_only(self):
        text = ASL.read_text()
        self.assertEqual(text.count("QWordMemory"), 2)
        self.assertIn("0x000000023E408000, 0x000000023E40BFFF", text)
        self.assertIn("ReadOnly, 0, 0x000000023FE00000", text)
        self.assertNotIn("0x000000023E400000", text)  # ASC CPU control stays out
        self.assertNotIn("Interrupt", text)          # no GSIV registered yet (v1 polled)
        self.assertIn('"APPL0008"', text)

    def test_validation_refuses_unsafe_configs(self):
        bad = copy.deepcopy(self.c)
        bad["mailbox"]["base"] = bad["asc_cpu_control"]["base"]
        with self.assertRaises(ValueError):
            gen.validate(bad)
        bad = copy.deepcopy(self.c)
        bad["write_policy"] = ["NTAP"]
        with self.assertRaises(ValueError):
            gen.validate(bad)
        bad = copy.deepcopy(self.c)
        bad["guest_gsiv"] = 7
        with self.assertRaises(ValueError):
            gen.validate(bad)
        bad = copy.deepcopy(self.c)
        bad["acpi"]["hid"] = "APPL0007"
        with self.assertRaises(ValueError):
            gen.validate(bad)

    def test_hid_is_registered_once(self):
        notes = os.environ.get("AGX_SIDE_NOTES")  # shared notes folder (untracked path)
        registry = Path(notes) / "acpi-hid-registry.md" if notes else None
        if not registry or not registry.exists():
            self.skipTest("set AGX_SIDE_NOTES to check the shared HID registry")
        rows = [l for l in registry.read_text().splitlines() if l.startswith("| APPL0008")]
        self.assertEqual(len(rows), 1)
        self.assertIn("SMC", rows[0])


class Portability(unittest.TestCase):
    MACHINE = re.compile(r"\b(J\d{3}|T8\d{3}|T60\d\d|M[1-5] (Pro|Max|Ultra))\b|\b0x2[0-9a-fA-F]{8}\b")

    def test_no_machine_constants_in_driver(self):
        for sub in ("common", "windows"):
            for p in (DRV / sub).rglob("*"):
                if p.suffix not in (".c", ".h", ".inf", ".vcxproj") or "tests" in p.parts:
                    continue
                for n, line in enumerate(p.read_text().splitlines(), 1):
                    self.assertIsNone(self.MACHINE.search(line), f"{p.relative_to(ROOT)}:{n}: {line}")


class ReadOnlyPolicy(unittest.TestCase):
    def test_no_write_builders_outside_policy(self):
        """Only smc_proto.c may encode WRITE_KEY/RW_KEY, and only behind the policy."""
        for p in DRV.rglob("*.c"):
            if "tests" in p.parts or p.name == "smc_proto.c":
                continue
            text = p.read_text()
            self.assertNotIn("SMC_MSG_WRITE_KEY", text, p)
            self.assertNotIn("SMC_MSG_RW_KEY", text, p)
            self.assertNotIn("smc_msg_write(", text, p)
            self.assertNotIn("smc_msg_rw(", text, p)
        self.assertIn("&smc_policy_read_only", (DRV / "common/smc_client.c").read_text())

    def test_census_never_writes(self):
        self.assertFalse(smc_census.value_allowed("MBSE", 4, 0xd0))
        self.assertFalse(smc_census.value_allowed("NTAP", 1, 0x40))
        self.assertTrue(smc_census.value_allowed("NTAP", 1, 0xc0))
        self.assertNotIn("MBSE", smc_census.VALUE_KEYS)
        ro = smc_census.ReadOnlySMC(object())
        for m in smc_census.ReadOnlySMC.WRITE_METHODS:
            with self.assertRaises(PermissionError):
                getattr(ro, m)

    def test_inf_binds_only_appl0008_as_battery(self):
        inf = (DRV / "windows/AppleSmc.inf").read_text()
        self.assertIn("Class=Battery", inf)
        self.assertIn("{72631E54-78A4-11D0-BCF7-00AA00B7B32A}", inf)
        self.assertEqual(re.findall(r"ACPI\\\\?APPL\d{4}", inf), ["ACPI\\APPL0008"])


class HostCore(unittest.TestCase):
    def test_common_core(self):
        r = subprocess.run(["sh", str(DRV / "common/tests/run.sh")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("test_smc: OK", r.stdout)

    def test_census_selftest(self):
        r = subprocess.run([sys.executable, str(ROOT / "tools/smc_census.py"), "--selftest"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
