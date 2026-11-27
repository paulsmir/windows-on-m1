#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""PWR11 thermal-zone ACPI contract: config/<machine>-thermal.json -> ASL fragment."""
import copy
import importlib.util
import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CFG = ROOT / "config" / "j313-thermal.json"
GEN = ROOT / "tools" / "generate_thermal_contract.py"
ACPI = ROOT / "drivers" / "power" / "applesmc" / "acpi"

spec = importlib.util.spec_from_file_location("gen", GEN)
gen = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gen)

DSDT_FIXTURE = """
DefinitionBlock ("DSDT.aml", "DSDT", 2, "X", "Y", 1) {
    Scope(\\_SB) {
        Device (SMC0) { Name (_HID, "APPL0008") }
        Device(SOC) {
            Device(CLU0) { Device(CPU0) { } Device(CPU1) { } Device(CPU2) { } Device(CPU3) { } }
            Device(CLU1) { Device(CPU4) { } Device(CPU5) { } Device(CPU6) { } Device(CPU7) { } }
        }
    }
}
"""


def cfg():
    return json.loads(CFG.read_text())


class ThermalContract(unittest.TestCase):
    def test_units_tenths_kelvin(self):
        self.assertEqual(gen.dk(110.0), 3832)
        self.assertEqual(gen.dk(108.0), 3812)
        self.assertEqual(gen.dk(45.0), 3182)
        self.assertEqual(gen.dk(150.0), 4232)
        self.assertEqual(gen.dk(0.0), 2732)

    def test_render_t1(self):
        asl = gen.render(cfg(), "t1")
        self.assertIn('Name (_HID, "APPL0009")', asl)
        for name, key, psv in (("TZCP", "TCMz", 3832), ("TZCE", "Te3z", 3812), ("TZBT", "TB0T", 3182)):
            self.assertRegex(asl, rf"ThermalZone \({name}\)")
            self.assertIn(f'"apple,sensor-key", "{key}"', asl)
            zone = asl[asl.index(f"ThermalZone ({name})"):]
            zone = zone[:zone.index("\n}\n") + 3]
            self.assertIn(f"Name (_PSV, {psv})", zone)
            self.assertIn("Name (_TSP, 10)", zone)
            self.assertNotIn("_CRT", zone)          # no critical trip in T0/T1 (architect ruling)
            self.assertNotIn("_HOT", zone)
            self.assertNotIn("_TMP", zone)          # the sensor driver is the source
            self.assertIn('ToUUID ("14d399cd-7a27-4b18-8fb4-7cb7b9f4e500")', zone)
            self.assertIn("_DEP", zone)
            psl = zone[zone.index("_PSL"):]
            psl = psl[:psl.index("})")]
            self.assertEqual(re.findall(r"CPU\d", psl), ["CPU4", "CPU5", "CPU6", "CPU7"])
        # each sensor's fail-safe = its zone's _PSV + 2 K
        self.assertIn('"apple,sensor-failsafe-dk", 3852', asl)
        self.assertIn('"apple,sensor-failsafe-dk", 3832', asl)
        self.assertIn('"apple,sensor-failsafe-dk", 3202', asl)
        self.assertIn('"apple,sensor-crt-dk", 0', asl)
        self.assertNotIn("\\_SB.SMC0", asl)  # the sensor needs no ACPI dependency on the SMC

    def test_dsm_fn2_returns_path_string(self):
        # EXP2947: every zone Code 10, ProblemStatus 0xC0140009 STATUS_ACPI_INVALID_OBJTYPE with
        # fn 2 written as Return (\\_SB.TSN0) (a Device object). Microsoft's design-guide sample
        # returns the sensor's path as a String: Case (2) { Return ("\\_SB.TSEN") }.
        for profile in ("t0-unreachable", "t1"):
            asl = gen.render(cfg(), profile)
            for z in cfg()["zones"]:
                zone = asl[asl.index(f"ThermalZone ({z['name']})"):]
                zone = zone[:zone.index("\n}\n")]
                fn2 = re.search(r"If \(LEqual \(Arg2, 2\)\) \{ Return \((.*)\) \}", zone).group(1)
                self.assertEqual(fn2, '"\\\\_SB.%s"' % z["sensor"])   # ASL "\\_SB.X" = AML \_SB.X
                self.assertIn("Name (_DEP, Package () { \\_SB.%s })" % z["sensor"], zone)

    def test_render_t0_unreachable(self):
        asl = gen.render(cfg(), "t0-unreachable")
        self.assertEqual(asl.count("Name (_PSV, 4232)"), 3)
        self.assertNotIn("_CRT", asl)
        # fail-safe follows the profile's _PSV: still unreachable-side (+2 K)
        self.assertEqual(asl.count('"apple,sensor-failsafe-dk", 4252'), 3)
        # T0 and T1 differ only in trip/fail-safe numbers
        t1 = gen.render(cfg(), "t1")
        strip = lambda s: re.sub(r"\b(3832|3812|3182|3852|3202|4232|4252)\b", "N", s)
        strip_profile = lambda s: re.sub(r"// profile: .*\n", "", s)
        self.assertEqual(strip(strip_profile(asl)), strip(strip_profile(t1)))

    def test_dsdt_paths(self):
        gen.check_dsdt(cfg(), DSDT_FIXTURE)
        bad = DSDT_FIXTURE.replace("Device(CPU7) { }", "")
        with self.assertRaises(ValueError):
            gen.check_dsdt(cfg(), bad)
        with self.assertRaises(ValueError):
            gen.check_dsdt(cfg(), DSDT_FIXTURE.replace("SMC0", "SMC9"))

    def test_refusals(self):
        def refuses(mut):
            c = cfg()
            mut(c)
            with self.assertRaises(ValueError):
                gen.validate(c)
        refuses(lambda c: c["zones"][0].__setitem__("tsp_ds", 0))
        refuses(lambda c: c["zones"][1].__setitem__("sensor", "TSN0"))   # one sensor, one zone
        refuses(lambda c: c["zones"][0].__setitem__("sensor", "TSN9"))
        refuses(lambda c: c["zones"][0].__setitem__("mtl_pct", 101))
        refuses(lambda c: c["zones"][0].__setitem__("hot_c", 100.0))      # no S4 on this platform
        refuses(lambda c: c["zones"][0].__setitem__("crt_c", 121.0))      # crt must clear observed + 10
        refuses(lambda c: c["sensors"][0].__setitem__("margin_mc", -1))
        refuses(lambda c: c["sensors"][0].__setitem__("key", "TCM"))
        refuses(lambda c: c["sensors"][0].__setitem__("type", "flt"))
        refuses(lambda c: c["sensors"][0].__setitem__("failsafe_after", 0))
        refuses(lambda c: c.__setitem__("processor_groups", {}))
        refuses(lambda c: c["processor_groups"].__setitem__("p_cluster", []))
        refuses(lambda c: c["processor_groups"]["e_cluster"].append("\\_SB.SOC.CLU1.CPU4"))  # one CPU, two groups
        refuses(lambda c: c["zones"][0].__setitem__("psl", "g_cluster"))                       # unknown group
        refuses(lambda c: c["profiles"]["t1e"]["zones"]["TZCE"].__setitem__("psl", "x"))    # profile override too
        refuses(lambda c: c["sensors"][1].__setitem__("uid", 0))
        refuses(lambda c: c["zones"][0].__setitem__("psv_c", 150.5))     # never reportable by the sensor
        # per-profile zone rows: only the documented constants, inside their ranges
        refuses(lambda c: c["profiles"]["t2"]["zones"]["TZCP"].__setitem__("tsp_ds", 0))
        refuses(lambda c: c["profiles"]["t2"]["zones"]["TZCP"].__setitem__("mtl_pct", 101))
        refuses(lambda c: c["profiles"]["t2"]["zones"]["TZCP"].__setitem__("tc2", 0.5))   # integers only
        refuses(lambda c: c["profiles"]["t2"]["zones"]["TZCP"].__setitem__("sensor", "TSN1"))
        refuses(lambda c: c["profiles"]["t2"]["zones"].__setitem__("TZXX", {"tc1": 0}))
        gen.validate(cfg())

    def test_crt_when_allowed(self):
        c = cfg()
        c["zones"][0]["crt_c"] = 135.0
        c["zones"][0]["crt_why"] = "test"
        gen.validate(c)
        asl = gen.render(c, "t1")
        self.assertIn("Name (_CRT, 4082)", asl)
        self.assertIn('"apple,sensor-crt-dk", 4082', asl)
        self.assertIn('"apple,sensor-crt-debounce", 3', asl)

    def test_checked_in_fragments_current(self):
        for profile, name in (("t0-unreachable", "J313AppleSmcThermalT0.asl.inc"),
                              ("t1", "J313AppleSmcThermalT1.asl.inc"),
                              ("t2", "J313AppleSmcThermalT2.asl.inc"),
                              ("t1b", "J313AppleSmcThermalT1B.asl.inc"),
                              ("t1c", "J313AppleSmcThermalT1C.asl.inc"),
                              ("t1e", "J313AppleSmcThermalT1E.asl.inc"),
                              ("t1p", "J313AppleSmcThermalT1P.asl.inc")):
            self.assertEqual((ACPI / name).read_text(), gen.render(cfg(), profile), name)

    def aml_lines_vs_t1(self, profile):
        """Lines that differ from T1, comments and the profile header excluded."""
        code = lambda a: [l for l in a.splitlines() if not l.lstrip().startswith("//")]
        t1, other = code(gen.render(cfg(), "t1")), code(gen.render(cfg(), profile))
        self.assertEqual(len(t1), len(other))
        return [(a.strip(), b.strip()) for a, b in zip(t1, other) if a != b]

    def test_t1b_is_t1_with_one_change(self):
        # architect order 2026-11-26: TZ1002 with exactly one change, TZCE _PSV 108 -> 106;
        # the TSN1 fail-safe is derived from that _PSV (+2 K) by contract
        self.assertEqual(self.aml_lines_vs_t1("t1b"), [
            ('Package () { "apple,sensor-failsafe-dk", 3832 },', 'Package () { "apple,sensor-failsafe-dk", 3812 },'),
            ("Name (_PSV, 3812)", "Name (_PSV, 3792)")])

    def test_t1e_is_t1_with_tzce_psl_on_the_e_cluster(self):
        # architect order 2026-11-26: TZ1002 with exactly one change, TZCE _PSL = CLU0.CPU0-3
        self.assertEqual(self.aml_lines_vs_t1("t1e"), [
            (f"Name (_PSL, Package () {{ \\_SB.SOC.CLU1.CPU4,", f"Name (_PSL, Package () {{ \\_SB.SOC.CLU0.CPU0,"),
            ("\\_SB.SOC.CLU1.CPU5,", "\\_SB.SOC.CLU0.CPU1,"),
            ("\\_SB.SOC.CLU1.CPU6,", "\\_SB.SOC.CLU0.CPU2,"),
            ("\\_SB.SOC.CLU1.CPU7 })", "\\_SB.SOC.CLU0.CPU3 })")])
        asl = gen.render(cfg(), "t1e")
        zone = lambda n: asl[asl.index(f"ThermalZone ({n})"):].split("\n}\n")[0]
        self.assertIn("CLU0.CPU0", zone("TZCE"))
        self.assertNotIn("CLU0", zone("TZCP") + zone("TZBT"))

    def test_t1p_is_t1_without_tzcp_passive_objects(self):
        # architect go 2026-11-27 (TZ1P01): MACOS_NO_THROTTLE on the P-only twin -> TZCP carries no passive
        # trip; one variable against T1. Every other line, the TSN0 fail-safe and TZCE/TZBT included, is T1's.
        code = lambda a: [l.strip() for l in a.splitlines() if not l.lstrip().startswith("//")]
        t1, t1p = code(gen.render(cfg(), "t1")), code(gen.render(cfg(), "t1p"))
        from collections import Counter
        removed = list((Counter(t1) - Counter(t1p)).elements())
        self.assertEqual(list((Counter(t1p) - Counter(t1)).elements()), [])  # nothing added
        asl, ref = gen.render(cfg(), "t1p"), gen.render(cfg(), "t1")
        tz = lambda a, n: a[a.index(f"ThermalZone ({n})"):].split("\n}\n")[0]
        for o in ("_PSV", "_TC1", "_TC2", "_TSP", "_PSL", "_CRT", "_HOT"):
            self.assertNotIn(f"Name ({o},", tz(asl, "TZCP"), o)
        self.assertIn("Name (_DEP, Package () { \\_SB.TSN0 })", tz(asl, "TZCP"))
        self.assertEqual(tz(asl, "TZCE"), tz(ref, "TZCE"))
        self.assertEqual(tz(asl, "TZBT"), tz(ref, "TZBT"))
        head = lambda a: code(a[:a.index("ThermalZone")])
        self.assertEqual(head(asl), head(ref))  # sensor devices and their fail-safe values unchanged
        self.assertEqual(sorted(removed), sorted(["Name (_PSV, 3832)", "Name (_TC1, 1)", "Name (_TC2, 1)",
                                                  "Name (_TSP, 10)", "Name (_PSL, Package () { \\_SB.SOC.CLU1.CPU4,",
                                                  "\\_SB.SOC.CLU1.CPU5,", "\\_SB.SOC.CLU1.CPU6,", "\\_SB.SOC.CLU1.CPU7 })"]))
        self.assertEqual(len(t1) - len(t1p), 8)

    def test_passive_false_refusals(self):
        def refuses(mut):
            c = cfg()
            mut(c)
            with self.assertRaises(ValueError):
                gen.validate(c)
        refuses(lambda c: c["profiles"]["t1p"]["zones"]["TZCP"].__setitem__("passive", "no"))     # boolean only
        refuses(lambda c: c["profiles"]["t1p"]["zones"]["TZCP"].__setitem__("tc2", 3))           # no passive constants beside passive false
        gen.validate(cfg())

    def test_t1c_constants(self):
        self.assertEqual(self.aml_lines_vs_t1("t1c"), [
            ("Name (_TC1, 1)", "Name (_TC1, 0)"), ("Name (_TC2, 1)", "Name (_TC2, 3)"),   # TZCP
            ("Name (_TC1, 1)", "Name (_TC1, 0)"), ("Name (_TC2, 1)", "Name (_TC2, 3)")])  # TZCE

    def test_render_t2(self):
        asl = gen.render(cfg(), "t2")
        zone = lambda n: asl[asl.index(f"ThermalZone ({n})"):].split("\n}\n")[0]
        cp, ce, bt = zone("TZCP"), zone("TZCE"), zone("TZBT")
        for z in (cp, ce):
            self.assertIn("Return (73) }", z)                 # MTL 73 (EXP2853 cap)
            self.assertIn("Name (_TC1, 0)", z)
            self.assertIn("Name (_TC2, 1)", z)
            self.assertIn("Name (_TSP, 50)", z)
        self.assertIn("Name (_PSV, 3732)", cp)                # 100.0 C
        self.assertIn("Name (_PSV, 3812)", ce)                # T1 108.0 C kept
        t1 = gen.render(cfg(), "t1")
        self.assertEqual(bt, t1[t1.index("ThermalZone (TZBT)"):].split("\n}\n")[0])  # battery zone = T1
        self.assertIn('"apple,sensor-failsafe-dk", 3752', asl)  # fail-safe follows the T2 _PSV (+2 K)
        self.assertNotIn("_CRT", asl)

    def test_no_machine_keys_in_generator(self):
        src = GEN.read_text()
        self.assertIsNone(re.search(r'"T[A-Za-z0-9]{3}"', src))
        self.assertNotIn("CLU1", src)


if __name__ == "__main__":
    unittest.main()
