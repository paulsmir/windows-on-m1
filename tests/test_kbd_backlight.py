"""Offline tests for the J313 keyboard backlight (AppleKbdBacklight).

Covers the portable C core (register values, state machine, LampArray
codec), the hardware contract against the live-J313 ADT extract, the
generated ACPI/header outputs and the Windows package text.
"""

from pathlib import Path
import copy
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / "drivers" / "apple-kbd-backlight"
sys.path.insert(0, str(ROOT / "tools"))

import kbd_backlight_contract as kc  # noqa: E402


class CoreTests(unittest.TestCase):
    def test_portable_core(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / "kbdbl_core_test"
            subprocess.run([
                "cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wconversion",
                "-I", str(DRIVER / "core" / "include"),
                str(DRIVER / "core" / "tests" / "kbdbl_core_test.c"),
                str(DRIVER / "core" / "src" / "kbdbl_core.c"),
                "-o", str(output),
            ], check=True, cwd=ROOT)
            result = subprocess.run([str(output)], check=True, text=True,
                                    capture_output=True)
            self.assertIn("kbdbl_core_test: ok", result.stdout)


class ContractTests(unittest.TestCase):
    def setUp(self):
        self.contract = kc.load()

    def test_matches_live_adt(self):
        kc.check_against_adt(self.contract)
        self.assertEqual(self.contract.fpwm_base, 0x235044000)
        self.assertEqual(self.contract.ps_register, 0x23B7001E0)
        self.assertEqual(self.contract.pwm_hz, 25000)
        self.assertEqual(self.contract.period_cycles, 960)

    def test_adt_mismatch_is_rejected(self):
        fixture = json.loads(kc.ADT_FIXTURE.read_text())
        cases = [
            ("fpwm", "reg", ["0x35048000", "0x4000"]),
            ("kbd_backlight", "default_hz", 20000),
            ("fpwm", "clock_gates", [38]),
        ]
        for section, key, value in cases:
            broken = copy.deepcopy(fixture)
            broken[section][key] = value
            with tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / "adt.json"
                path.write_text(json.dumps(broken))
                with self.assertRaises(kc.ContractError, msg=key):
                    kc.check_against_adt(self.contract, path)
        broken = copy.deepcopy(fixture)
        for device in broken["pmgr"]["devices"]:
            if device["name"] == "FPWM1":
                device["addr_offset"] += 1
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "adt.json"
            path.write_text(json.dumps(broken))
            with self.assertRaises(kc.ContractError):
                kc.check_against_adt(self.contract, path)

    def test_invalid_config_is_rejected(self):
        raw = json.loads(kc.CONFIG.read_text())
        mutations = [
            ("fpwm", "size", "0x8000"),
            ("fpwm", "pwm_hz", 5_000_000),
            ("policy", "max_duty_permille", 0),
            ("policy", "default_level", 256),
            ("pmgr", "active_state", 4),
        ]
        for section, key, value in mutations:
            broken = copy.deepcopy(raw)
            broken[section][key] = value
            with tempfile.TemporaryDirectory() as directory:
                path = Path(directory) / "config.json"
                path.write_text(json.dumps(broken))
                with self.assertRaises(kc.ContractError, msg=key):
                    kc.load(path)

    def test_generated_outputs_are_current(self):
        self.assertEqual(kc.ASL_OUT.read_text(), kc.render_asl(self.contract))
        self.assertEqual(kc.HEADER_OUT.read_text(), kc.render_header(self.contract))

    def test_asl_contract(self):
        asl = kc.ASL_OUT.read_text()
        self.assertIn('Name (_HID, "APPL0005")', asl)
        self.assertIn("0x0000000235044000, 0x0000000235047FFF", asl)
        self.assertIn("OperationRegion (FPPS, SystemMemory, 0x23B7001E0, 0x4)", asl)
        for method in ("_PS0", "_PS3", "_PSC", "PSTA", "PSET"):
            self.assertIn(f"Method ({method},", asl)
        # Only one MMIO window and no interrupt: the driver needs none.
        self.assertEqual(asl.count("QWordMemory"), 1)
        self.assertNotIn("Interrupt (", asl)

    def test_asl_compiles(self):
        iasl = shutil.which("iasl")
        if not iasl:
            self.skipTest("iasl not installed")
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "kbdl.asl"
            source.write_text(
                'DefinitionBlock ("", "SSDT", 2, "WOM1", "KBDL", 1)\n{\n'
                " Scope (\\_SB)\n {\n" + kc.ASL_OUT.read_text() + " }\n}\n")
            result = subprocess.run([iasl, "-we", str(source)], cwd=directory,
                                    text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


class ProxyProbePlanTests(unittest.TestCase):
    def setUp(self):
        import kbd_backlight_proxy_probe as probe
        self.probe = probe
        self.contract = kc.load()

    def test_default_plan_is_read_only(self):
        ops = self.probe.plan(self.contract, None)
        self.assertFalse([op for op in ops if op[0] in ("w", "ps", "restore_ps")])
        self.assertEqual(ops[0], ("r", 0x23B7001E0))
        self.assertEqual(ops[1][0], "guard_active_or_skip_fpwm_reads")

    def test_light_plan_is_bounded_and_restores(self):
        ops = self.probe.plan(self.contract, 128)
        allowed = {0x235044000, 0x235044018, 0x23504401C, 0x23B7001E0}
        self.assertLessEqual(self.probe.touched_addresses(self.contract, ops), allowed)
        kinds = [op[0] for op in ops]
        self.assertLess(kinds.index("ps"), kinds.index("w"))
        writes = [op for op in ops if op[0] == "w"]
        self.assertEqual(writes[0], ("w", 0x23504401C, 337))
        self.assertEqual(writes[1], ("w", 0x235044018, 623))
        self.assertEqual(writes[2], ("w", 0x235044000, 0x4021))
        self.assertEqual(writes[-1], ("w", 0x235044000, 0))
        self.assertEqual(ops[-1], ("restore_ps",))

    def test_cycles_follow_the_70_percent_cap(self):
        # macOS never exceeds the ADT nits-to-pwm table maximum (70.0 % on J313).
        self.assertEqual(self.contract.max_duty_permille, 700)
        self.assertEqual(self.probe.cycles(self.contract, 0), (0, 960))
        self.assertEqual(self.probe.cycles(self.contract, 1), (3, 957))
        self.assertEqual(self.probe.cycles(self.contract, 128), (337, 623))
        self.assertEqual(self.probe.cycles(self.contract, 255), (672, 288))
        with self.assertRaises(ValueError):
            self.probe.cycles(self.contract, 256)

    def test_cap_matches_adt_table_maximum(self):
        adt = json.loads(kc.ADT_FIXTURE.read_text())
        kbd = adt["kbd_backlight"]
        table_max = max(kbd["nits_to_pwm_percentage_part1_q16"] +
                        kbd["nits_to_pwm_percentage_part2_q16"])
        self.assertEqual(round(table_max / 65536 * 10), self.contract.max_duty_permille)


class WindowsPackageTests(unittest.TestCase):
    def test_inf_binds_only_appl0005(self):
        inf = (DRIVER / "windows" / "AppleKbdBacklight.inf").read_text()
        ids = re.findall(r"ACPI\\APPL\d{4}", inf)
        self.assertEqual(ids, ["ACPI\\APPL0005"])
        self.assertIn('HKR,,LowerFilters,0x00010000,"Vhf"', inf)
        self.assertIn("NTarm64", inf)

    def test_project_lists_all_sources(self):
        project = (DRIVER / "windows" / "AppleKbdBacklight.vcxproj").read_text()
        for source in sorted((DRIVER / "windows" / "src").glob("*.c")):
            self.assertIn(f"src\\{source.name}", project)
        self.assertIn("..\\core\\src\\kbdbl_core.c", project)
        self.assertIn("vhfkm.lib", project)

    def test_hid_registry_claim_is_unique(self):
        claims = []
        for path in sorted((ROOT / "config").glob("*.json")):
            text = path.read_text()
            if re.search(r'"acpi_hid"\s*:\s*"APPL0005"', text):
                claims.append(path.name)
        self.assertEqual(claims, ["j313-kbd-backlight.json"])
        others = [p for p in (ROOT / "drivers").glob("*/**/*.inf")
                  if "apple-kbd-backlight" not in p.parts]
        for inf in others:
            self.assertNotIn("APPL0005", inf.read_text(errors="replace"), inf)

    def test_driver_never_touches_pmgr(self):
        for source in (DRIVER / "windows" / "src").glob("*.c"):
            text = source.read_text()
            self.assertNotRegex(text, r"(?i)0x23b7", source.name)


if __name__ == "__main__":
    unittest.main()
