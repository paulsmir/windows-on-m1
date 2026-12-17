# SPDX-License-Identifier: MIT
"""Offline AML type gate for the PWR11 thermal zones (tools/check_thermal_aml.py).

Compiles each checked-in fragment inside a minimal DSDT (processor devices only), evaluates it
with ACPICA acpiexec and asserts every zone object's type. The EXP2947 fragment (zone _DSM fn 2
returning a Device object) must FAIL: the class of defect that reached hardware twice.
Skipped when iasl/acpiexec are not installed.
"""
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import check_thermal_aml as gate  # noqa: E402

ACPI = ROOT / "drivers/power/applesmc/acpi"
CFG = json.loads((ROOT / "config/j313-thermal.json").read_text())

WRAPPER = """DefinitionBlock ("", "DSDT", 2, "TEST", "THERMAL", 1)
{
    Scope (\\_SB)
    {
        Device (SOC) { Name (_HID, "ACPI0010") Name (_UID, 0)
%CLUSTERS%
        }
        Include ("frag.asl.inc")
    }
}
"""

# EXP2947 (TZ0001) zone _DSM fn 2, exactly as it reached hardware
EXP2947_FN2 = "If (LEqual (Arg2, 2)) {{ Return (\\_SB.{s}) }}"


def have_tools():
    return shutil.which("iasl") and shutil.which("acpiexec")


@unittest.skipUnless(have_tools(), "iasl/acpiexec not installed")
class ThermalAmlGate(unittest.TestCase):
    def build(self, fragment):
        d = Path(tempfile.mkdtemp())
        by_cluster, uid = {}, 0
        for p in (x for g in CFG["processor_groups"].values() for x in g):
            by_cluster.setdefault(p.split(".")[-2], []).append(
                f'                Device ({p.split(".")[-1]}) {{ Name (_HID, "ACPI0007") Name (_UID, {uid}) }}')
            uid += 1
        clusters = "\n".join(
            f'            Device ({cl}) {{ Name (_HID, "ACPI0010") Name (_UID, {i + 1})\n' + "\n".join(devs) + "\n            }"
            for i, (cl, devs) in enumerate(by_cluster.items()))
        (d / "frag.asl.inc").write_text(fragment)
        (d / "t.asl").write_text(WRAPPER.replace("%CLUSTERS%", clusters))
        r = subprocess.run(["iasl", "-p", str(d / "t"), str(d / "t.asl")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return d / "t.aml"

    def run_gate(self, aml, profile):
        with unittest.mock.patch("builtins.print"):
            return gate.check(CFG, profile, [aml])

    def test_checked_in_fragments_pass(self):
        for name, profile in (("J313AppleSmcThermalT0.asl.inc", "t0-unreachable"),
                              ("J313AppleSmcThermalT1.asl.inc", "t1"),
                              ("J313AppleSmcThermalT2.asl.inc", "t2"),
                              ("J313AppleSmcThermalT1B.asl.inc", "t1b"),
                              ("J313AppleSmcThermalT1C.asl.inc", "t1c"),
                              ("J313AppleSmcThermalT1E.asl.inc", "t1e"),
                              ("J313AppleSmcThermalT1P.asl.inc", "t1p")):
            self.assertEqual(self.run_gate(self.build((ACPI / name).read_text()), profile), 0, name)

    def test_exp2947_device_return_fails(self):
        frag = (ACPI / "J313AppleSmcThermalT0.asl.inc").read_text()
        for z in CFG["zones"]:
            new = f'If (LEqual (Arg2, 2)) {{ Return ("\\\\_SB.{z["sensor"]}") }}'
            self.assertIn(new, frag)
            frag = frag.replace(new, EXP2947_FN2.format(s=z["sensor"]))
        self.assertEqual(self.run_gate(self.build(frag), "t0-unreachable"), 1)

    def test_psl_membership_is_checked(self):
        # T1E AML (TZCE _PSL = E cluster) checked against the T1 row (P cluster) must fail, and back
        self.assertEqual(self.run_gate(self.build((ACPI / "J313AppleSmcThermalT1E.asl.inc").read_text()), "t1"), 1)
        self.assertEqual(self.run_gate(self.build((ACPI / "J313AppleSmcThermalT1.asl.inc").read_text()), "t1e"), 1)

    def test_t1p_passive_objects_must_be_absent(self):
        # T1 AML (TZCP with _PSV) checked against t1p must fail, and T1P AML against t1 must fail
        self.assertEqual(self.run_gate(self.build((ACPI / "J313AppleSmcThermalT1.asl.inc").read_text()), "t1p"), 1)
        self.assertEqual(self.run_gate(self.build((ACPI / "J313AppleSmcThermalT1P.asl.inc").read_text()), "t1"), 1)

    def test_wrong_profile_numbers_fail(self):
        # T0 AML checked against the T1 profile: every _PSV differs
        aml = self.build((ACPI / "J313AppleSmcThermalT0.asl.inc").read_text())
        self.assertEqual(self.run_gate(aml, "t1"), 1)


import unittest.mock  # noqa: E402

if __name__ == "__main__":
    unittest.main()
