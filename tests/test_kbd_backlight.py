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
        self.contract = kc.load("j313")

    def test_matches_live_adt(self):
        kc.check_against_adt(self.contract)
        self.assertEqual(self.contract.fpwm_base, 0x235044000)
        self.assertEqual(self.contract.ps_register, 0x23B7001E0)
        self.assertEqual(self.contract.pwm_hz, 25000)
        self.assertEqual(self.contract.period_cycles, 960)

    def test_adt_mismatch_is_rejected(self):
        fixture = json.loads(kc.fixture_path("j313").read_text())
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
        raw = json.loads(kc.config_path("j313").read_text())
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
        for machine in kc.machines():
            contract = kc.load(machine)
            self.assertEqual(kc.asl_path(contract).read_text(), kc.render_asl(contract))

    def test_asl_contract(self):
        asl = kc.asl_path(self.contract).read_text()
        self.assertIn('Name (_HID, "APPL0005")', asl)
        self.assertIn("0x0000000235044000, 0x0000000235047FFF", asl)
        self.assertIn("OperationRegion (FPPS, SystemMemory, 0x23B7001E0, 0x4)", asl)
        for method in ("_PS0", "_PS3", "_PSC", "PSTA", "PSET", "PSTH", "KCFG"):
            self.assertIn(f"Method ({method},", asl)
        # Only one MMIO window and no interrupt: the driver needs none.
        self.assertEqual(asl.count("QWordMemory"), 1)
        self.assertNotIn("Interrupt (", asl)
        # Power-up receipt: _PS0 records the raw PS register before and after.
        ps0 = asl[asl.index("Method (_PS0"):asl.index("Method (PSTH")]
        self.assertLess(ps0.index("PSB0 = PSRW"), ps0.index("PSET (0xF)"))
        self.assertLess(ps0.index("PSET (0xF)"), ps0.index("PSA0 = PSRW"))

    def test_asl_compiles(self):
        iasl = shutil.which("iasl")
        if not iasl:
            self.skipTest("iasl not installed")
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "kbdl.asl"
            source.write_text(
                'DefinitionBlock ("", "SSDT", 2, "WOM1", "KBDL", 1)\n{\n'
                " Scope (\\_SB)\n {\n" + kc.asl_path(self.contract).read_text() + " }\n}\n")
            result = subprocess.run([iasl, "-we", str(source)], cwd=directory,
                                    text=True, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


class ProxyProbePlanTests(unittest.TestCase):
    def setUp(self):
        import kbd_backlight_proxy_probe as probe
        self.probe = probe
        self.contract = kc.load("j313")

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
        adt = json.loads(kc.fixture_path("j313").read_text())
        kbd = adt["kbd_backlight"]
        table_max = max(kbd["nits_to_pwm_percentage_part1_q16"] +
                        kbd["nits_to_pwm_percentage_part2_q16"])
        self.assertEqual(round(table_max / 65536 * 10), self.contract.max_duty_permille)


class PortabilityTests(unittest.TestCase):
    """Machine data lives only in per-machine tables (DESIGN.md PORTABILITY)."""

    MACHINE_WORDS = re.compile(r"(?i)\b(j\d{3}|t\d{4}|m[1-5])\b|J313|T8103|0x23[0-9a-f]{7}")

    def test_driver_logic_has_no_machine_or_soc_constants(self):
        sources = list((DRIVER / "core").rglob("*.[ch]")) + \
            list((DRIVER / "windows").rglob("*.[ch]")) + \
            [ROOT / "drivers/apple-input/windows/src/backlight_link.c",
             ROOT / "drivers/apple-input/protocol/src/apple_kbd_hotkeys.c",
             ROOT / "drivers/apple-input/protocol/include/apple_kbd_hotkeys.h",
             DRIVER / "windows/AppleKbdBacklight.inf",
             DRIVER / "windows/AppleKbdBacklight.vcxproj"]
        for path in sources:
            if path.name == "kbdbl_core_test.c":
                continue       # test vectors may quote a machine's numbers
            # The INF provider string is the project name, not a machine.
            text = "\n".join(line for line in path.read_text().splitlines()
                              if not line.startswith("ProviderName="))
            self.assertIsNone(self.MACHINE_WORDS.search(text),
                              f"{path.relative_to(ROOT)}: machine constant")

    def test_kcfg_order_matches_core_enum(self):
        header = (DRIVER / "core/include/kbdbl_core.h").read_text()
        body = header[header.index("enum kbdbl_kcfg_word {"):]
        body = body[:body.index("};")]
        names = re.findall(r"KBDBL_KCFG_(\w+)", body)
        self.assertEqual(names[-1], "WORDS")
        for machine in kc.machines():
            self.assertEqual(len(kc.load(machine).kcfg_words()), len(names) - 1)
        self.assertEqual(names[:4], ["VERSION", "PWM_IP", "CHANNEL", "MMIO_SIZE"])

    def test_every_machine_has_a_table_and_adt(self):
        self.assertIn("j313", kc.machines())
        for machine in kc.machines():
            contract = kc.load(machine)
            kc.check_against_adt(contract)
            self.assertTrue(kc.fixture_path(machine).exists())
            self.assertIn(f"Device ({contract.device})", kc.render_asl(contract))

    def test_pwm_ip_kinds_match_core(self):
        header = (DRIVER / "core/include/kbdbl_core.h").read_text()
        for name, ip in kc.PWM_IPS.items():
            macro = "KBDBL_PWM_IP_" + name.upper().replace("-", "_")
            self.assertRegex(header, rf"#define {macro} {ip['kind']}u")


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

    def test_power_fault_is_sticky_and_receipted(self):
        device = (DRIVER / "windows" / "src" / "device.c").read_text()
        entry = device[device.index("NTSTATUS KbdblEvtD0Entry("):]
        entry = entry[:entry.index("\n}\n")]
        self.assertIn('"PSTH"', entry)
        self.assertIn("context->HardwareFault = TRUE;", entry)
        self.assertNotIn("HardwareFault = FALSE", entry)   # only a new start clears it
        self.assertLess(entry.index("KbdblEvaluatePsta"), entry.index("KbdblRead32"))

    def test_untrusted_ps_reads_are_refused_in_asl_and_core(self):
        """EXP2429: the guest read 0xffffffff; ASL and driver must agree it is invalid."""
        header = (DRIVER / "core/include/kbdbl_core.h").read_text()
        self.assertIn(f"KBDBL_PMGR_PS_UNDOCUMENTED_MASK 0x{kc.PS_UNDOCUMENTED_MASK:08X}u", header)
        self.assertIn(f"KBDBL_PMGR_PS_FORBIDDEN_MASK    0x{kc.PS_FORBIDDEN_MASK:08X}u", header)
        asl = kc.render_asl(kc.load("j313"))
        pset = asl[asl.index("Method (PSET"):asl.index("Method (KCFG")]
        # The only write is the TARGET merge, and it comes after the validity check.
        self.assertEqual(pset.count("PSRW ="), 1)
        self.assertLess(pset.index("If (LNot (PSVL (Local0)))"), pset.index("PSRW ="))
        self.assertNotIn("PSTG", asl)
        self.assertIn("Return (0xFF)", asl[asl.index("Method (PSTA"):])
        device = (DRIVER / "windows/src/device.c").read_text()
        self.assertIn("kbdbl_power_ok(psta, receipt_count == 4, receipt[3])", device)

    def test_driver_power_variant(self):
        """Fix branch (ii): PS word as a 4-byte _CRS resource, no ACPI power methods."""
        drv = kc.load("j313").with_power_owner("driver")
        asl = kc.render_asl(drv)
        self.assertEqual(asl.count("QWordMemory"), 2)
        self.assertIn("0x00000002350440000"[:0] + "0x000000023B7001E0, 0x000000023B7001E3", asl)
        for absent in ("OperationRegion", "_PS0", "_PS3", "_PSC", "PSTA", "PSTH"):
            self.assertNotIn(absent, asl)
        self.assertEqual(drv.kcfg_words()[-2:], [1, drv.poll_limit_ms])
        self.assertEqual(kc.asl_path(drv).parent.name, "driver-power")
        self.assertEqual(kc.asl_path(drv).read_text(), asl)
        device = (DRIVER / "windows/src/device.c").read_text()
        power = device[device.index("static BOOLEAN KbdblDriverPowerSet("):]
        power = power[:power.index("\n}\n")]
        # Exactly one write, and only after the trusted-read computation.
        self.assertEqual(power.count("WRITE_REGISTER_ULONG"), 1)
        self.assertLess(power.index("kbdbl_pmgr_ps_target_write"), power.index("WRITE_REGISTER_ULONG"))
        entry = device[device.index("NTSTATUS KbdblEvtD0Entry("):]
        self.assertIn("if (!context->HardwareFault && context->PsReg)", entry)

    def test_psth_returns_evaluated_integers(self):
        """EXP2432: a Package of names returns references; build it with stores."""
        asl = kc.render_asl(kc.load("j313"))
        psth = asl[asl.index("Method (PSTH"):]
        psth = psth[:psth.index("Method (", 10)]
        self.assertNotIn("{ PSB0", psth)
        for name in ("PSB0", "PSA0", "PS0N", "PSRW"):
            self.assertIn(f"Store ({name}, Index (Local0,", psth)

    def test_every_exit_stops_then_gates_and_final_exit_is_receipted(self):
        """Item 3: shutdown/restart/disable reach D0Exit with D3Final; the lamp
        must be stopped before the gate, and only D3Final writes the registry."""
        device = (DRIVER / "windows/src/device.c").read_text()
        exit_ = device[device.index("NTSTATUS KbdblEvtD0Exit("):]
        exit_ = exit_[:exit_.index("\n}\n")]
        self.assertLess(exit_.index("KbdblStopLocked"), exit_.index("KBDBL_PMGR_PS_PWRGATE"))
        self.assertLess(exit_.index("KBDBL_PMGR_PS_PWRGATE"), exit_.index("KbdblRecordFinalExit"))
        self.assertIn("if (KbdblIsFinalExit(TargetState, action))", exit_)
        final = device[device.index("static BOOLEAN KbdblIsFinalExit("):]
        final = final[:final.index("\n}\n")]
        for term in ("WdfPowerDeviceD3Final", "PowerActionShutdown ",
                     "PowerActionShutdownReset", "PowerActionShutdownOff"):
            self.assertIn(term.strip(), final)
        record = device[device.index("static VOID KbdblRecordFinalExit("):]
        record = record[:record.index("\n}\n")]
        self.assertIn("ZwFlushKey", record)
        self.assertNotIn("WdfSpinLock", record)   # registry at PASSIVE, no lock held
        # EXP2491: removal deletes Device Parameters; the receipt lives in the
        # service Parameters key, which the INF creates.
        self.assertIn("WdfDriverOpenParametersRegistryKey", record)
        self.assertNotIn("PLUGPLAY_REGKEY_DEVICE", record)
        inf = (DRIVER / "windows/AppleKbdBacklight.inf").read_text()
        self.assertIn("HKR,Parameters,,0x00000010", inf)

    def test_user_level_survives_devnode_removal_with_migration(self):
        """Architect decision after EXP2491: UserLevel in the service key,
        copied once from the device key when only the old value exists."""
        device = (DRIVER / "windows/src/device.c").read_text()
        load = device[device.index("static ULONG KbdblLoadUserLevel("):]
        load = load[:load.index("\n}\n")]
        self.assertIn("WdfDriverOpenParametersRegistryKey", load)
        query = load.index("WdfRegistryQueryULong")
        fallback = load.index("KbdblLoadDeviceValue(Device, KbdblLevelValueName", query)
        self.assertLess(fallback, load.index("WdfRegistryAssignULong"))
        persist = device[device.index("VOID KbdblEvtPersistWork("):]
        persist = persist[:persist.index("\n}\n")]
        self.assertIn("WdfDriverOpenParametersRegistryKey", persist)
        self.assertNotIn("PLUGPLAY_REGKEY_DEVICE", persist)
        self.assertIn("KbdblLoadUserLevel(Device)", device)

    def test_driver_never_touches_pmgr(self):
        for source in (DRIVER / "windows" / "src").glob("*.c"):
            text = source.read_text()
            self.assertNotRegex(text, r"(?i)0x23b7", source.name)



class PowerReferenceRemovalTests(unittest.TestCase):
    def test_removing_forces_no_light_wanted(self):
        """Review of d34245a9: an acquire in flight at SelfManagedIoCleanup must
        release on its re-decide; cleanup sets Removing under the lock and the
        decision then wants no light."""
        src = (DRIVER / "windows" / "src" / "device.c").read_text()
        upd = src[src.index("VOID KbdblUpdatePowerReference("):]
        upd = upd[:upd.index("\n}\n")]
        self.assertIn("!Context->Removing &&", upd)
        cleanup = src[src.index("VOID KbdblEvtSelfManagedIoCleanup("):]
        cleanup = cleanup[:cleanup.index("\n}\n")]
        self.assertLess(cleanup.index("context->Removing = TRUE;"),
                        cleanup.index("kbdbl_power_ref_decide("))


if __name__ == "__main__":
    unittest.main()
