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


    def test_every_power_note_has_portability(self):
        notes = sorted((ROOT / "docs/drivers/power").glob("PWR*.md"))
        self.assertGreaterEqual(len(notes), 6)
        for note in notes:
            self.assertIn("## PORTABILITY", note.read_text(encoding="utf-8"), note.name)

    def test_wdk_mirrors_are_pinned(self):
        """Every poclass value mirrored in the WDK-free core is C_ASSERTed in the driver."""
        core = (DRV / "common/smc_battery.h").read_text() + (DRV / "common/smc_events.h").read_text()
        glue = (DRV / "windows/src/battery.c").read_text()
        mirrors = re.findall(r"#define (SMC_(?:BATT|SYS_BUTTON)_[A-Z_]+) 0x", core)
        self.assertGreaterEqual(len(mirrors), 17)
        for name in mirrors:
            wdk = name[len("SMC_"):]
            if wdk.startswith("BATT_"):
                wdk = "BATTERY_" + wdk[len("BATT_"):]
            self.assertRegex(glue, r"C_ASSERT\(%s == %s\);" % (name, wdk), name)


    def test_battery_class_wmi_is_wired(self):
        """MS Learn: battery miniclass drivers must support WMI via BatteryClassSystemControl,
        and their QueryWmiDataBlock callback must call BatteryClassQueryWmiDataBlock."""
        drv = (DRV / "windows/src/driver.c").read_text()
        bat = (DRV / "windows/src/battery.c").read_text()
        self.assertRegex(drv, r"WdfDeviceInitAssignWdmIrpPreprocessCallback\(DeviceInit, AppleSmcWdmSystemControl,\s*IRP_MJ_SYSTEM_CONTROL")
        self.assertIn("BatteryClassSystemControl(", drv)
        self.assertIn("BatteryClassQueryWmiDataBlock(", bat)
        self.assertIn("WMIREG_ACTION_DEREGISTER", bat)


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

    def test_census_transport_sends_only_reads(self):
        """PWR-R1 v2 (architect review 2026-11-17): no RTKit management message, no power state,
        no write opcode, no INITIALIZE, no stop; every message is READ_KEY <= 4 bytes on ep 0x20."""
        for live, stale in ((True, 3), (False, 0)):
            f = smc_census.FakeSmc(live=live, stale=stale)
            mb = smc_census.Mailbox(f.base, f.read32, f.read64, f.write64, now=f.now)
            out = smc_census.census(mb, log=lambda *_: None)
            self.assertTrue(mb.sent)
            for ep, m in mb.sent:
                self.assertEqual(ep, 0x20)
                self.assertEqual(m & 0xFF, 0x10)
                self.assertTrue(1 <= (m >> 16) & 0xFF <= 4)
            self.assertTrue(all(off in (smc_census.A2I_SEND0, smc_census.A2I_SEND1)
                                for off, _ in f.writes))
            if live:
                self.assertTrue(out["end_check_ok"])
            else:
                self.assertEqual(len(mb.sent), 1)
        mb = smc_census.Mailbox(0, lambda a: 0, lambda a: 0, lambda a, v: None)
        for ep, m in ((0, (6 << 52) | 0x220), (0, (0xB << 52) | 0x10), (0x20, 0x11 | (1 << 16)),
                      (0x20, 0x20 | (1 << 16) | (1 << 24)), (0x20, 0x17), (0x20, 0x13)):
            with self.assertRaises(PermissionError):
                mb.send(ep, m)

    def test_census_source_has_no_state_changing_calls(self):
        src = (ROOT / "tools/smc_census.py").read_text()
        code = "\n".join(l for l in src.splitlines() if not l.lstrip().startswith("#"))
        for banned in ("import m1n1.setup", "from m1n1.setup", "m1n1.fw.smc", "m1n1.fw.asc",
                       ".stop(", "reset_panic_counter(", "spmi.write", "CPU_CONTROL.set", ".boot("):
            self.assertNotIn(banned, code, banned)

    def test_inf_binds_only_appl0008_as_battery(self):
        inf = (DRV / "windows/AppleSmc.inf").read_text()
        self.assertIn("Class=Battery", inf)
        self.assertIn("{72631E54-78A4-11D0-BCF7-00AA00B7B32A}", inf)
        self.assertEqual(re.findall(r"ACPI\\\\?APPL\d{4}", inf), ["ACPI\\APPL0008"])


class DriverMessagePolicy(unittest.TestCase):
    """Architect review: no quiesce on Dx/shutdown; quiesce only on removal of a session the
    driver woke itself; the Asahi wake only behind AllowRtkitWake=1."""

    def body(self, name):
        src = (DRV / "windows/src/driver.c").read_text()
        i = src.index(f"NTSTATUS {name}(")
        return src[i:src.index("\n}\n", i)]

    def test_d0exit_sends_nothing(self):
        b = self.body("AppleSmcEvtD0Exit")
        self.assertNotIn("smc_client_", b)

    def test_quiesce_only_on_release_of_woken_session(self):
        src = (DRV / "windows/src/driver.c").read_text()
        self.assertEqual(src.count("smc_client_quiesce("), 1)
        b = self.body("AppleSmcEvtReleaseHardware")
        self.assertIn("smc_client_quiesce(", b)
        self.assertIn("RTK_F_WOKEN", b)

    def test_wake_is_opt_in(self):
        b = self.body("AppleSmcEvtD0Entry")
        self.assertLess(b.index("smc_client_attach_live("), b.index("smc_client_start("))
        self.assertIn("ctx->AllowRtkitWake", b)
        self.assertIn("AllowRtkitWake = v == 1", (DRV / "windows/src/driver.c").read_text())
        self.assertNotIn("AllowRtkitWake", (DRV / "windows/AppleSmc.inf").read_text())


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
