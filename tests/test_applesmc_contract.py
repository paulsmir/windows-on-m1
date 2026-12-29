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

    def test_irq_variant_is_current_and_only_adds_the_wake_interrupt(self):
        """PWR-E1: the Mu J313_SMC_IRQ variant = the default SMC0 + exactly one level,
        wake-capable Interrupt on the reserved GSIV for the recv-not-empty line."""
        irq = (DRV / "acpi/J313AppleSmcIrq.asl.inc").read_text()
        self.assertEqual(irq, gen.render(self.c, "config/j313-smc.json", "irq"))
        k = self.c["irq_candidate"]
        self.assertEqual(k["gsiv"], 962)
        self.assertEqual(k["physical_aic"], self.c["mailbox_irqs_aic"]["recv_not_empty"])
        self.assertEqual(irq.count("Interrupt ("), 1)
        self.assertIn("Interrupt (ResourceConsumer, Level, ActiveHigh, ExclusiveAndWake) { 962 }", irq)
        base = [l for l in ASL.read_text().splitlines()[1:]]
        rest = [l for l in irq.splitlines()[1:] if "Interrupt" not in l and "recv-not-empty AIC" not in l]
        self.assertEqual(base, rest)
        bad = copy.deepcopy(self.c)
        bad["irq_candidate"]["physical_aic"] = 400   # send-empty: wrong line
        with self.assertRaises(ValueError):
            gen.validate(bad)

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
        # R1 rev 3: waiting RTKit system requests are acked, and the ack is an exact echo of a
        # received SYSLOG_LOG (ep 2) / IOREPORT 0x8, 0xc (ep 4). Never ep 0, never a write.
        sysreq = [(2, (5 << 52) | 3), (4, (0xC << 52) | 9), (4, (0x3 << 52) | 1), (0, (7 << 52) | 0x20)]
        f = smc_census.FakeSmc(live=True, stale=0, system=sysreq)
        mb = smc_census.Mailbox(f.base, f.read32, f.read64, f.write64, now=f.now)
        smc_census.census(mb, log=lambda *_: None)
        extra = [s for s in mb.sent if s[0] != 0x20]
        self.assertEqual(extra, [(2, (5 << 52) | 3), (4, (0xC << 52) | 9)])
        self.assertEqual(mb.acked, extra)
        self.assertTrue(all(s in mb.received for s in extra))
        self.assertFalse(any(ep == 0 for ep, _ in mb.sent))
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
        # PWR11: APPL0009 (thermal sensor) binds the same binary without the battery class code
        self.assertEqual(re.findall(r"ACPI\\\\?APPL\d{4}", inf), ["ACPI\\APPL0008", "ACPI\\APPL0009"])
        self.assertIn("AppleSmc_Install,ACPI\\APPL0008", inf)
        self.assertIn("AppleSmcSensor_Install,ACPI\\APPL0009", inf)
        sensor = inf[inf.index("[AppleSmcSensor_Install.NT]"):inf.index("[AppleSmcSensor_Install.NT.Services]")]
        self.assertNotIn("Battery_Inst", sensor)
        self.assertNotIn("battery.inf", sensor)
        self.assertEqual(len(re.findall(r"AddService=AppleSmc,", inf)), 2)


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
        # 0.1.0.9: ownership = woken by this AP, not quiesced, not crashed (wake review D1)
        self.assertIn("smc_client_owns_session(&ctx->Client)", b)
        core = (DRV / "common/smc_client.c").read_text()
        own = core[core.index("int smc_client_owns_session"):]
        self.assertIn("RTK_F_WOKEN", own[:own.index("\n}\n")])
        q = core[core.index("enum smc_status smc_client_quiesce"):]
        self.assertIn("if (!(c->rtk.flags & RTK_F_WOKEN))", q[:q.index("\n}\n")])

    def test_wake_is_opt_in(self):
        # 0.1.0.9: the wake runs only on the one-shot armed branch (AllowRtkitWake=1 read at
        # Prepare); the default branch is the live attach (wake review D2/D5)
        b = self.body("AppleSmcEvtD0Entry")
        armed = b[b.index("if (ctx->WakeArmed)"):b.index("} else if (smc_client_attach_live(")]
        self.assertEqual(b.count("smc_client_start("), 1)
        self.assertIn("smc_client_start(", armed)
        src = (DRV / "windows/src/driver.c").read_text()
        self.assertIn("AllowRtkitWake = v == 1", src)
        # 0.1.0.11: the one-shot arm applies to the kill-switch (legacy) mode only
        self.assertIn("ctx->WakeArmed = ctx->StartMode == APPLESMC_MODE_LEGACY && ctx->AllowRtkitWake", src)
        self.assertNotIn("AllowRtkitWake", (DRV / "windows/AppleSmc.inf").read_text())

    def test_standing_mode_contract(self):
        """PWR-B0 (0.1.0.11): standing mode by default, kill switch SmcStartMode=0; one bring-up
        per PrepareHardware (live attach, a wake only without an answer); no RTKit quiesce on a
        failed wake nor at ReleaseHardware unless QuiesceOnRelease=1 (EXP2410/EXP2414); nothing
        at D0Exit; receipts after every start and stop; the INF sets none of these values."""
        drv = re.sub(r"/\*.*?\*/", "", (DRV / "windows/src/driver.c").read_text(), flags=re.S)
        prep = drv[drv.index("NTSTATUS AppleSmcEvtPrepareHardware("):]
        prep = prep[:prep.index("\n}\n")]
        self.assertIn("ctx->StartMode = APPLESMC_MODE_STANDING;", prep)
        self.assertRegex(prep, r"&mode, &v\)\) && v == 0\)\s*ctx->StartMode = APPLESMC_MODE_LEGACY;")
        self.assertIn("ctx->BringUpTried = FALSE;", prep)
        d0 = drv[drv.index("NTSTATUS AppleSmcEvtD0Entry(WDFDEVICE"):]
        d0 = d0[:d0.index("\n}\n")]
        st = d0[d0.index("if (ctx->StartMode == APPLESMC_MODE_STANDING)"):d0.index("} else if (ctx->WakeArmed)")]
        self.assertEqual(d0.count("smc_client_bring_up("), 1)
        self.assertIn("if (!ctx->BringUpTried)", st)
        self.assertLess(st.index("ctx->BringUpTried = TRUE;"), st.index("smc_client_bring_up("))
        self.assertLess(st.index("ctx->Client.quiesce_on_fail = 0;"), st.index("smc_client_bring_up("))
        self.assertIn("receipt_status = bs;", st)
        self.assertIn("AppleSmcFinishStartReceipt(ctx, receipt_status)", d0)
        self.assertNotIn("smc_client_start(", st)
        # 0.1.0.12 (architect condition 1): the wake fallback is opt-in, default off
        self.assertIn("ctx->WakeFallback = FALSE;", prep)
        self.assertIn("ctx->WakeFallback = v == 1;", prep)
        self.assertIn("smc_client_bring_up(&ctx->Client, ctx->WakeFallback ? 1 : 0,", st)
        rel = drv[drv.index("NTSTATUS AppleSmcEvtReleaseHardware"):]
        rel = rel[:rel.index("\n}\n")]
        self.assertRegex(rel, r"if \(ctx->StartMode == APPLESMC_MODE_LEGACY \|\| ctx->QuiesceOnRelease\)\s*ctx->QuiesceResult = smc_client_quiesce\(")
        self.assertIn("APPLESMC_QUIESCE_SKIPPED", rel)
        self.assertIn("AppleSmcWriteQuiesceReceipt(ctx)", rel)
        core = (DRV / "common/smc_client.c").read_text()
        self.assertIn("if (c->quiesce_on_fail && rtk_running(&c->rtk))", core)
        bu = core[core.index("enum smc_status smc_client_bring_up"):]
        bu = bu[:bu.index("\n}\n")]
        self.assertLess(bu.index("smc_client_attach_live("), bu.index("smc_client_start("))
        self.assertIn("if (c->rtk.phase != RTK_IDLE)", bu)
        inf = (DRV / "windows/AppleSmc.inf").read_text()
        for v in ("SmcStartMode", "QuiesceOnRelease", "SmcWakeFallback", "StartReceipt", "StartCount"):
            self.assertNotIn(v, inf)


    def test_events_and_buttons_stay_read_only_and_opt_in(self):
        """PWR-E1: no NTAP (or any) key write; buttons only with the ButtonsEnabled
        mask (INF default: test_power_button_default_in_inf); the interrupt object only from an interrupt resource."""
        src = "".join((DRV / "windows/src" / f).read_text() for f in ("driver.c", "events.c", "platform.c"))
        code = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
        self.assertNotIn("NTAP", code)
        self.assertNotRegex(code, r"smc_(msg_write|write_key|client_write)")
        self.assertEqual(code.count("WdfInterruptCreate("), 1)
        self.assertRegex(code, r"CmResourceTypeInterrupt(?:.*\n){0,30}.*WdfInterruptCreate\(")
        ev = (DRV / "windows/src/events.c").read_text()
        for needle in ("SMC_KEY_MSLD", "SMC_KEY_BHLD", "GUID_DEVICE_SYS_BUTTON",
                       "smc_event_actions", "IOCTL_GET_SYS_BUTTON_CAPS"):
            self.assertIn(needle, ev)

    def test_power_button_default_in_inf(self):
        """0.1.0.25 (EXP3434): the power key is reported by default, the lid is not (a start with
        the lid closed is not settled). One DWORD in the device key the driver reads, created only
        when missing (FLG_ADDREG_NOCLOBBER), so an update keeps the owner's value; the thermal
        sensor devices do not get it."""
        inf = re.sub(r";.*", "", (DRV / "windows/AppleSmc.inf").read_text())
        sections, name = {}, None
        for line in filter(None, map(str.strip, inf.splitlines())):
            if line.startswith("["):
                name = line.strip("[]")
                self.assertNotIn(name, sections)
                sections[name] = []
            else:
                sections[name].append(line)
        # a .HW section writes HKR to the device key, which AppleSmcButtonsReadMask opens
        self.assertEqual(sections.get("AppleSmc_Install.NT.HW"), ["AddReg=AppleSmc_DeviceDefaults"])
        self.assertIn("PLUGPLAY_REGKEY_DEVICE", (DRV / "windows/src/events.c").read_text())
        self.assertEqual(len(sections["AppleSmc_DeviceDefaults"]), 1)
        root, sub, value, flags, data = sections["AppleSmc_DeviceDefaults"][0].split(",")
        self.assertEqual((root, sub, value), ("HKR", "", "ButtonsEnabled"))
        flags = int(flags, 0)
        self.assertEqual(flags & 0x00010001, 0x00010001)  # REG_DWORD
        self.assertTrue(flags & 0x2)                       # NOCLOBBER: an existing value stays
        self.assertEqual(flags, 0x00010003)                # and nothing else (no delete, no append)
        mask = int(data, 0)
        hdr = (DRV / "common/smc_buttons.h").read_text()
        bit = {n: int(v) for n, v in re.findall(r"#define SMC_BTN_(\w+) (\d+)u", hdr)}
        self.assertEqual(mask, bit["PWR"])
        self.assertFalse(mask & bit["LID"])
        self.assertEqual(inf.count("ButtonsEnabled"), 1)
        self.assertEqual([n for n, l in sections.items() if any(x.startswith(("AddReg", "DelReg")) for x in l)],
                         ["AppleSmc_Install.NT.HW"])

    def test_system_button_contract_of_pdc(self):
        """PWR12 (pdc.sys 26100.10248 read with public symbols): the only consumer opens
        GUID_DEVICE_SYS_BUTTON, drops its file object and sends CAPS/EVENT IRPs with FileObject
        NULL. So: one interface, nothing may depend on the file object, no file-object class that
        makes KMDF require one, one wait queue that is not power managed, events only to kernel
        callers, and an invalid ButtonsEnabled value means off."""
        ev = (DRV / "windows/src/events.c").read_text()
        code = re.sub(r"/\*.*?\*/", "", ev, flags=re.S)
        self.assertNotIn("GUID_DEVICE_LID", code)
        self.assertEqual(code.count("WdfDeviceCreateDeviceInterface("), 1)
        self.assertIn("&GUID_DEVICE_SYS_BUTTON, NULL)", code)
        for banned in ("WdfRequestGetFileObject", "WdfFileObjectGetFileName",
                       "WdfDeviceInitSetFileObjectConfig", "WDF_FILEOBJECT_CONFIG"):
            self.assertNotIn(banned, code)
        self.assertEqual(code.count("WdfIoQueueCreate("), 1)
        self.assertIn("q.PowerManaged = WdfFalse;", code)
        ioctl = code[code.index("void AppleSmcButtonIoctl"):]
        self.assertLess(ioctl.index("WdfRequestGetRequestorMode(Request) != KernelMode"),
                        ioctl.index("TakeWordLocked(Ctx)"))
        self.assertIn("smc_buttons_mask_valid(v)", code)
        dev = (DRV / "windows/include/applesmc_device.h").read_text()
        self.assertIn("ULONG ButtonsEnabled;", dev)
        self.assertIn("#define APPLESMC_LID_TICKS 5", dev)


    def test_interrupt_contract_review_0105(self):
        """review-applesmc-0105 (verified on MS Learn / WDF source): (1) WdfInterruptAcquireLock only
        while IrqLocked, which is set only in D0EntryPostInterruptsEnabled and cleared in
        D0ExitPreInterruptsDisabled; (2) WdfInterruptCreate without a parent (else
        AutomaticSerialization must be TRUE); (3) ReleaseHardware forgets the handle (KMDF deletes a
        Prepare-created interrupt after ReleaseHardware); (5) no string-key I/O out of D0."""
        drv = (DRV / "windows/src/driver.c").read_text()
        plat = (DRV / "windows/src/platform.c").read_text()
        bat = (DRV / "windows/src/battery.c").read_text()
        recv = plat[plat.index("static int IrqRecv"):plat.index("void AppleSmcPlatformSetRecv")]
        lockfree, locked = recv.split("WdfInterruptAcquireLock(ctx", 1)
        self.assertIn("if (!ctx->IrqLocked || !ctx->Interrupt)", lockfree)
        self.assertIn("return smc_ring_pop", lockfree)
        self.assertEqual(plat.count("WdfInterruptAcquireLock("), 1)
        sets = re.findall(r"IrqLocked = TRUE", drv)
        self.assertEqual(len(sets), 1)
        post = drv[drv.index("AppleSmcEvtD0EntryPostInterruptsEnabled(WDFDEVICE"):]
        self.assertIn("IrqLocked = TRUE", post[:post.index("return STATUS_SUCCESS")])
        pre = drv[drv.index("AppleSmcEvtD0ExitPreInterruptsDisabled(WDFDEVICE"):]
        self.assertIn("IrqLocked = FALSE", pre[:pre.index("return STATUS_SUCCESS")])
        self.assertIn("pnp.EvtDeviceD0EntryPostInterruptsEnabled", drv)
        self.assertIn("pnp.EvtDeviceD0ExitPreInterruptsDisabled", drv)
        self.assertRegex(drv, r"WdfInterruptCreate\(Device, &ic, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt\)")
        rel = drv[drv.index("NTSTATUS AppleSmcEvtReleaseHardware"):]
        self.assertIn("ctx->Interrupt = NULL;", rel[:rel.index("return STATUS_SUCCESS")])
        rsk = bat[bat.index("static ULONG ReadStringKey"):]
        rsk = rsk[:rsk.index("smc_client_key_info")]
        self.assertIn("if (!Ctx->InD0)", rsk)


    def test_every_receive_path_is_d0_gated(self):
        """re-review 0.1.0.6: the lock-free receive branch is safe only because every SMC receive
        outside D0Entry (line not connected yet) and ReleaseHardware (line disconnected) runs
        under an InD0 check. Walk the call graph of the Windows glue: every function that
        reaches a client receive API must be D0Entry/ReleaseHardware, check InD0 itself, or be
        reachable only from such functions."""
        src = "".join((DRV / "windows/src" / f).read_text()
                      for f in ("driver.c", "events.c", "battery.c", "platform.c"))
        code = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
        funcs = {}
        for m in re.finditer(r"^(?:static\s+)?[A-Z_a-z][\w \*]*?\b(\w+)\(([^;{]*?)\)\s*\n\{", code, re.M):
            name, start = m.group(1), m.end()
            depth, i = 1, start
            while depth:
                depth += {"{": 1, "}": -1}.get(code[i], 0)
                i += 1
            funcs[name] = code[start:i]
        receive = ("smc_client_service", "smc_client_read", "smc_client_key_info", "smc_client_poll_battery",
                   "smc_client_attach_live", "smc_client_start", "smc_client_probe_battery",
                   "smc_client_quiesce", "smc_client_key_count")
        roots_ok = {"AppleSmcEvtD0Entry", "AppleSmcEvtReleaseHardware"}
        def calls(body, names):
            return any(re.search(r"\b%s\(" % n, body) for n in names)
        def gated(n):
            return "InD0" in funcs[n] or n in roots_ok
        # U: functions with a receive path that no InD0 check (or safe root) covers
        ungated = {n for n, b in funcs.items() if calls(b, receive) and not gated(n)}
        changed = True
        while changed:
            changed = False
            for n, b in funcs.items():
                if n not in ungated and not gated(n) and calls(b, ungated):
                    ungated.add(n)
                    changed = True
        # every such function must be a helper called only from gated code (no entry point)
        for n in sorted(ungated):
            callers = [c for c, b in funcs.items() if c != n and re.search(r"\b%s\(" % n, b)]
            self.assertTrue(callers, "%s (entry point) reaches an SMC receive without an InD0 gate" % n)
        self.assertGreater(len(funcs), 30)   # the parser found the glue
        # and the sweep never drops a non-SMC-endpoint message
        cl = (DRV / "common/smc_client.c").read_text()
        sw = cl[cl.index("static void sweep_pending"):cl.index("enum smc_status smc_client_attach_live")]
        self.assertIn("if ((smc_u8)m1 == SMC_ENDPOINT)", sw)
        self.assertIn("rtk_receive(&c->rtk, (smc_u8)m1, m0, &o)", sw)
        self.assertIn("flush_out(c, &o, deadline)", sw)
        self.assertNotIn("smc_ring_init", (DRV / "windows/src/driver.c").read_text())


    def test_wake_path_review_glue(self):
        """Wake-path review (0.1.0.9): D1 servicing/quiesce independent of READY, D2 no live probe
        in a wake attempt, D5 one-shot arm consumed in the registry before the first management
        message, a receipt after every attempt, no client re-init over an owned session."""
        drv = re.sub(r"/\*.*?\*/", "", (DRV / "windows/src/driver.c").read_text(), flags=re.S)
        ev = re.sub(r"/\*.*?\*/", "", (DRV / "windows/src/events.c").read_text(), flags=re.S)
        d0 = drv[drv.index("NTSTATUS AppleSmcEvtD0Entry(WDFDEVICE"):]
        d0 = d0[:d0.index("\n}\n")]
        # D5: owned session -> no re-init
        own = d0.index("smc_client_owns_session(&ctx->Client)")
        self.assertLess(own, d0.index("smc_client_init("))
        # D5: arm consumed (registry write) before the wake; D2: no attach_live on the wake branch
        wake = d0[d0.index("if (ctx->WakeArmed)"):]
        wake_branch = wake[:wake.index("} else if (smc_client_attach_live(")]
        self.assertIn("AppleSmcConsumeWakeArm(ctx)", wake_branch)
        self.assertLess(wake_branch.index("AppleSmcConsumeWakeArm(ctx)"), wake_branch.index("smc_client_start("))
        self.assertNotIn("smc_client_attach_live", wake_branch)
        self.assertIn("AppleSmcWriteWakeReceipt(ctx", wake_branch)
        consume = drv[drv.index("static BOOLEAN AppleSmcConsumeWakeArm"):]
        consume = consume[:consume.index("\n}\n")]
        self.assertIn('L"AllowRtkitWake"', consume)
        self.assertIn("WdfRegistryAssignULong(key, &name, 0)", consume)
        # D1: servicing and the teardown quiesce do not depend on READY
        rel = drv[drv.index("NTSTATUS AppleSmcEvtReleaseHardware"):]
        rel = rel[:rel.index("\n}\n")]
        self.assertIn("smc_client_owns_session(&ctx->Client)", rel)
        self.assertIn("APPLESMC_QUIESCE_ACK_US", rel)
        timer = drv[drv.index("VOID AppleSmcEvtPollTimer"):]
        timer = timer[:timer.index("\n}\n")]
        self.assertIn("smc_client_needs_service(&ctx->Client)", timer)
        work = ev[ev.index("VOID AppleSmcEvtEventWork"):]
        self.assertIn("smc_client_needs_service(&ctx->Client)", work)
        self.assertNotIn("RTK_READY", work[:work.index("\n}\n")])
        self.assertNotIn("AllowRtkitWake", (DRV / "windows/AppleSmc.inf").read_text())


class HostCore(unittest.TestCase):
    def test_common_core(self):
        r = subprocess.run(["sh", str(DRV / "common/tests/run.sh")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("test_smc: OK", r.stdout)

    def test_exp2787_findings_fixed(self):
        """EXP2787: registry snapshot also every 30 s (not only on a change); the UniqueID has a
        fallback when BMSN is unreadable (live mode); the start latency uses the performance
        counter; telemetry carries probe misses and per-key result codes."""
        bat = (DRV / "windows/src/battery.c").read_text()
        self.assertIn("if (changed || ++Ctx->PollsSinceWrite >= APPLESMC_TELEMETRY_EVERY_POLLS)", bat)
        self.assertIn("smc_battery_unique_id(&ctx->Raw, id, sizeof(id))", bat)
        self.assertIn("T->ProbeMisses = c->stats.probe_misses;", bat)
        self.assertIn("T->KeyInfo[i].Result = c->kinfo[i].result;", bat)
        drv = re.sub(r"/\*.*?\*/", "", (DRV / "windows/src/driver.c").read_text(), flags=re.S)
        self.assertIn("KeQueryPerformanceCounter(&freq)", drv)
        dur = drv[drv.index("ctx->StartDurationUs ="):]
        self.assertIn("KeQueryPerformanceCounter(NULL)", dur[:dur.index(";")])

    def test_exp2788_receipt_identity(self):
        """EXP2788: a stale receipt must never pass. PrepareHardware first rewrites StartReceipt
        as STARTED with this boot's instant and this start's number (persisted StartCount);
        D0Entry writes the RESULT with the same identity, once per start, in any mode."""
        drv = re.sub(r"/\*.*?\*/", "", (DRV / "windows/src/driver.c").read_text(), flags=re.S)
        prep = drv[drv.index("NTSTATUS AppleSmcEvtPrepareHardware("):]
        prep = prep[:prep.index("\n}\n")]
        first = prep[prep.index("{") + 1:]
        self.assertLess(first.index("AppleSmcBeginStartReceipt(ctx);"), first.index("WdfCmResourceListGetCount"))
        begin = drv[drv.index("static void AppleSmcBeginStartReceipt(PAPPLESMC_DEVICE ctx)\n{"):]
        begin = begin[:begin.index("\n}\n")]
        # EXP2794: identity = SharedUserData->BootId (+ StartCount); the wall clock is informative
        self.assertIn("C_ASSERT(FIELD_OFFSET(KUSER_SHARED_DATA, BootId) == 0x2c4);", drv)
        for needle in ("ctx->BootId = SharedUserData->BootId;", "r.BootId = ctx->BootId;",
                       "r.SinceBootMs = ctx->SinceBootMs;", "r.Version = 4;"):
            self.assertIn(needle, drv[drv.index("static void AppleSmcBeginStartReceipt(PAPPLESMC_DEVICE ctx)\n{"):])
        for needle in ("smc_boot_time_unix(", "ctx->StartCount = AppleSmcQueryDeviceULong(ctx, &cnt, 0) + 1u;",
                       "AppleSmcAssignDeviceULong(ctx, &cnt, ctx->StartCount);", "r.State = APPLESMC_RECEIPT_STARTED;",
                       "r.NtStatus = STATUS_PENDING;", "ctx->ResultPending = TRUE;", 'L"StartReceipt"'):
            self.assertIn(needle, begin)
        w = drv[drv.index("static void AppleSmcWriteStartReceipt("):]
        w = w[:w.index("\n}\n")]
        self.assertIn("r.State = APPLESMC_RECEIPT_RESULT;", w)
        self.assertIn("r.StartCount = ctx->StartCount;", w)
        self.assertIn("r.BootTimeUnix = ctx->BootTimeUnix;", w)
        self.assertIn("r.BootId = ctx->BootId;", w)
        self.assertIn("r.Version = 4;", w)
        bat = (DRV / "windows/src/battery.c").read_text()
        self.assertIn("T->BootId = Ctx->BootId;", bat)
        self.assertIn("smc_battery_permille(&Ctx->View)", bat)
        self.assertNotIn("+ 1u", w)
        d0 = drv[drv.index("NTSTATUS AppleSmcEvtD0Entry(WDFDEVICE"):]
        d0 = d0[:d0.index("\n}\n")]
        # every D0Entry exit that finishes a start writes the result (restart-device keeps the
        # live session in the device context, so the early branches finish starts too)
        self.assertEqual(d0.count("AppleSmcFinishStartReceipt(ctx,"), 3)
        self.assertEqual(d0.count("return STATUS_SUCCESS;"), 3)
        fin = drv[drv.index("static void AppleSmcFinishStartReceipt(PAPPLESMC_DEVICE ctx, enum smc_status cs)\n{"):]
        fin = fin[:fin.index("\n}\n")]
        self.assertRegex(fin, r"if \(!ctx->ResultPending\)\s*return;\s*ctx->ResultPending = FALSE;\s*AppleSmcWriteStartReceipt\(ctx, cs\);")

    def test_receipt_decoder_selftest(self):
        r = subprocess.run([sys.executable, str(ROOT / "tools/smc_receipt_decode.py"), "--selftest"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_census_selftest(self):
        r = subprocess.run([sys.executable, str(ROOT / "tools/smc_census.py"), "--selftest"],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


class KeyPathPwr10(unittest.TestCase):
    """PWR10 (GPU thermal step 0): a read-only key path for a user-mode sensor tool."""

    def setUp(self):
        strip = lambda t: re.sub(r"/\*.*?\*/", "", t, flags=re.S)
        self.keys_c = strip((DRV / "common/smc_keys.c").read_text())
        self.win = strip((DRV / "windows/src/keys.c").read_text())
        self.drv = strip((DRV / "windows/src/driver.c").read_text())
        self.ioctl = (DRV / "windows/include/applesmc_ioctl.h").read_text()
        self.tool = strip((DRV / "tool/smcsensor.c").read_text())

    def test_no_write_reachable(self):
        client = (DRV / "common/smc_client.c").read_text()
        allowed = client[client.index("static int command_allowed("):]
        allowed = allowed[:allowed.index("\n}\n")]
        self.assertNotIn("WRITE", allowed)
        self.assertNotIn("RW_KEY", allowed)
        for src in (self.keys_c, self.win, self.tool):
            for bad in ("smc_msg_write", "smc_msg_rw", "WRITE_KEY", "smc_client_write"):
                self.assertNotIn(bad, src)

    def test_ioctl_shape_and_gates(self):
        self.assertRegex(self.ioctl, r"IOCTL_APPLESMC_KEY \\\s*CTL_CODE\(FILE_DEVICE_APPLESMC, 0x802, METHOD_BUFFERED, FILE_READ_ACCESS\)")
        for needle in ("SeTokenIsAdmin(", "Irp->RequestorMode == UserMode", 'L"SmcKeyAccess"',
                       "return Ctx->KeyAccess == 1u ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;",
                       "C_ASSERT(sizeof(APPLESMC_KEY_RESPONSE) == 120);", "WdfWaitLockAcquire(Ctx->Lock, NULL);"):
            self.assertIn(needle, self.win)
        # checked in the caller's context before the queue, and never handed to battc
        pre = self.drv[self.drv.index("NTSTATUS AppleSmcWdmDeviceControl("):]
        pre = pre[:pre.index("\n}\n")]
        self.assertLess(pre.index("IOCTL_APPLESMC_KEY"), pre.index("BatteryClassIoctl"))
        self.assertIn("AppleSmcKeyPreprocess(ctx, Irp)", pre)
        inf = (DRV / "windows/AppleSmc.inf").read_text()
        self.assertNotIn("SmcKeyAccess", inf)  # off by default; an admin turns it on

    def test_read_classes_and_rate(self):
        self.assertIn("cls == 'T' || cls == 'P' || cls == 'V' || cls == 'I' || cls == 'B'", self.keys_c)
        hdr = (DRV / "common/smc_keys.h").read_text()
        self.assertIn("#define SMC_KEY_RATE_PER_S 25u", hdr)
        self.assertIn("kp->disabled = 1;", self.keys_c)
        self.assertIn("c->stats.errors = err0;", self.keys_c)  # battery Errors gate unchanged

    def test_start_path_untouched(self):
        prep = self.drv[self.drv.index("NTSTATUS AppleSmcEvtPrepareHardware("):]
        prep = prep[:prep.index("\n}\n")]
        self.assertIn("AppleSmcKeyPathReset(ctx);", prep)
        for fn in ("NTSTATUS AppleSmcEvtD0Entry(WDFDEVICE", "NTSTATUS AppleSmcEvtD0Exit(",
                   "NTSTATUS AppleSmcEvtReleaseHardware("):
            body = self.drv[self.drv.index(fn):]
            body = body[:body.index("\n}\n")]
            self.assertNotIn("KeyPath", body)
            self.assertNotIn("smc_keypath", body)

    def test_tool_rates(self):
        self.assertIn("#define SENSOR_MAX_KEYS 16", self.tool)
        self.assertIn("#define SENSOR_CENSUS_MAX_RATE 25u", self.tool)
        self.assertIn("LONGLONG due = t0.QuadPart + (LONGLONG)tick * freq.QuadPart;", self.tool)
        self.assertNotIn("CreateFileW(det->DevicePath, GENERIC_WRITE", self.tool)

    def test_no_machine_sensor_keys_in_logic(self):
        """Owner rule 2026-11-26: sensor keys, types and the thermal map are per-machine data;
        no J313 (or any machine's) sensor key name in driver or tool logic (tests may name them)."""
        tool_logic = self.tool[:self.tool.index("#ifdef SMCSENSOR_HOST_TEST")] + \
            self.tool[self.tool.index("static HANDLE sensor_open(void)"):]
        pat = re.compile(r"\"[TP][A-Za-z0-9]{3}\"|SMC_KEY4\('[TP]'")
        for name, src in (("smc_keys.c", self.keys_c), ("keys.c", self.win), ("driver.c", self.drv),
                          ("smcsensor.c", tool_logic)):
            self.assertIsNone(pat.search(src), name)

    def test_tool_rate_matches_driver(self):
        # EXP2976: the logger's cycle gap is computed against the driver's key-path bucket
        drv = re.search(r"#define SMC_KEY_RATE_PER_S (\d+)u", (DRV / "common/smc_keys.h").read_text())
        tool = re.search(r"#define SENSOR_KEY_RATE_PER_S (\d+)u", (DRV / "tool/smcsensor.c").read_text())
        self.assertTrue(drv and tool)
        self.assertEqual(drv.group(1), tool.group(1))
        self.assertIn("cost = shmem ? 2 : 1;", (DRV / "common/smc_keys.c").read_text())

    def test_tool_host_helpers(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "t"
            b = subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic",
                                "-fsanitize=address,undefined", "-DSMCSENSOR_HOST_TEST",
                                str(DRV / "tool/smcsensor.c"), "-o", str(exe)],
                               capture_output=True, text=True)
            self.assertEqual(b.returncode, 0, b.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("test_smcsensor: OK", r.stdout)

class ThermalSensorPwr11(unittest.TestCase):
    """PWR11: thermal-zone sensor role (ACPI\\APPL0009) in the same binary."""

    def setUp(self):
        strip = lambda t: re.sub(r"/\*.*?\*/", "", t, flags=re.S)
        self.sensor = strip((DRV / "windows/src/sensor.c").read_text())
        self.keys = strip((DRV / "windows/src/keys.c").read_text())
        self.drv = strip((DRV / "windows/src/driver.c").read_text())
        self.thermal = strip((DRV / "common/smc_thermal.c").read_text())
        self.props = strip((DRV / "common/smc_acpi_props.c").read_text())
        self.ioctl = (DRV / "windows/include/applesmc_ioctl.h").read_text()

    def test_no_new_ioctl_surface(self):
        # the sensor answers only the Windows thermal IOCTL; the SMC read is an in-driver call
        self.assertEqual(re.findall(r"IOCTL_\w+", self.sensor),
                         ["IOCTL_ACPI_EVAL_METHOD", "IOCTL_THERMAL_READ_TEMPERATURE"])
        self.assertNotIn("IOCTL_APPLESMC", self.sensor)
        callers = [n for n, src in (("sensor.c", self.sensor), ("driver.c", self.drv))
                   if "AppleSmcThermalRead(" in src]
        self.assertEqual(callers, ["sensor.c"])
        # the thermal read is the read-only key path (allow-list + read commands), its own bucket
        body = self.keys[self.keys.index("BOOLEAN AppleSmcThermalRead("):]
        body = body[:body.index("\n}\n")]
        self.assertIn("SMC_KOP_READ", body)
        self.assertIn("smc_keypath_do(&Ctx->ThermalPath", body)
        self.assertNotIn("KeyAccess", body)

    def test_thermal_path_holds_off_instead_of_latching(self):
        self.assertIn("smc_keypath_set_holdoff(&Ctx->ThermalPath, APPLESMC_THERMAL_HOLDOFF_US)", self.keys)
        # EXP2967: the PWR10 tool path holds off and retries too (it latched for the start before)
        self.assertIn("smc_keypath_set_holdoff(&Ctx->KeyPath, APPLESMC_KEY_HOLDOFF_US)", self.keys)

    def test_sensor_has_no_battery_or_smc_ownership(self):
        for bad in ("GUID_DEVICE_BATTERY", "BatteryClass", "MmMapIoSpace", "smc_client_",
                    "smc_rtkit", "WdfInterruptCreate"):
            self.assertNotIn(bad, self.sensor, bad)

    def test_every_read_feeds_the_state_machine(self):
        body = self.sensor[self.sensor.index("static void SensorReadOnce"):]
        body = body[:body.index("\n}\n")]
        self.assertIn("smc_thermal_tick(&S->St, &S->Cfg, ok ? 1 : 0, milli)", body)
        # a fail-safe transition writes the receipt at once (architect condition 1)
        self.assertIn("failsafe_entries != S->LastFailsafeEntries", body)

    def test_registry_lifecycle(self):
        prep = self.drv[self.drv.index("NTSTATUS AppleSmcEvtPrepareHardware"):]
        prep = prep[:prep.index("\n}\n")]
        self.assertTrue(prep.rstrip().endswith("return STATUS_SUCCESS;"))
        self.assertRegex(prep, r"AppleSmcRegisterSmc\(ctx\);\s*\n\s*return STATUS_SUCCESS;$")
        rel = self.drv[self.drv.index("NTSTATUS AppleSmcEvtReleaseHardware"):]
        first = rel[rel.index("{"):][:400]
        self.assertIn("AppleSmcUnregisterSmc(ctx);", first)
        self.assertLess(rel.index("AppleSmcUnregisterSmc"), rel.index("WdfWaitLockAcquire(ctx->Lock"))
        self.assertIn("ULONG role = AppleSmcSelectRole(DeviceInit);", self.drv)

    def test_receipt_matches_decoder(self):
        hdr = self.ioctl[self.ioctl.index("typedef struct _APPLESMC_SENSOR_RECEIPT"):]
        hdr = hdr[:hdr.index("} APPLESMC_SENSOR_RECEIPT;")]
        hdr = re.sub(r"/\*.*?\*/", "", hdr, flags=re.S)
        names = []
        for decl in re.findall(r"unsigned int ([^;]+);", hdr):
            names += [n.strip() for n in decl.split(",")]
        self.assertEqual(len(names), 33)
        self.assertIn("C_ASSERT(sizeof(APPLESMC_SENSOR_RECEIPT) == 33 * sizeof(unsigned int));",
                      (DRV / "windows/src/sensor.c").read_text())
        sys.path.insert(0, str(ROOT / "tools"))
        import smc_receipt_decode as dec
        self.assertEqual(dec.SENSOR_V1, names)

    def test_no_machine_keys(self):
        pat = re.compile(r"\"[TP][A-Za-z0-9]{3}\"|SMC_KEY4\('[TP]'")
        for name, src in (("sensor.c", self.sensor), ("smc_thermal.c", self.thermal),
                          ("smc_acpi_props.c", self.props)):
            self.assertIsNone(pat.search(src), name)

    def test_inf_version(self):
        inf = (DRV / "windows/AppleSmc.inf").read_text()
        self.assertIn("DriverVer=12/29/2026,0.1.0.25", inf)

    def test_dsd_names_match_generator(self):
        """Every _DSD property the sensor reads is emitted by the generator, and vice versa."""
        read = set(re.findall(r'"(apple,sensor-[a-z-]+)"', self.sensor))
        asl = (DRV / "acpi/J313AppleSmcThermalT0.asl.inc").read_text()
        emitted = set(re.findall(r'"(apple,sensor-[a-z-]+)"', asl))
        self.assertEqual(read, emitted)
        self.assertEqual(asl.count('"APPL0009"'), 3)

    def test_role_selection_checks_every_hardware_id(self):
        """EXP2941: Windows lists ACPI\\VEN_APPL&DEV_0009 first; 0.1.0.17 compared only the
        first string and the sensors took the SMC role (Code 10, 0xC0000182). Architect order:
        scan every hardware ID and the compatible IDs; an undecidable devnode fails closed."""
        body = self.sensor[self.sensor.index("ULONG AppleSmcSelectRole("):]
        body = body[:body.index("\n}\n")]
        self.assertIn("DevicePropertyHardwareID", body)
        self.assertIn("DevicePropertyCompatibleIDs", body)
        self.assertIn("smc_hwid_role(hw, nhw, cid, ncid)", body)
        self.assertIn('L"AppleSmcRole"', body)
        self.assertNotIn("RtlEqualUnicodeString", self.sensor)
        add = self.drv[self.drv.index("NTSTATUS AppleSmcEvtDeviceAdd"):]
        add = add[:add.index("WdfDeviceInitSetDeviceType")]
        self.assertIn("if (role == SMC_ROLE_SENSOR)\n            return AppleSmcSensorDeviceAdd(DeviceInit);", add)
        self.assertIn("if (role != SMC_ROLE_SMC)\n            return STATUS_NOT_SUPPORTED;", add)
        self.assertIn('<ClCompile Include="..\\common\\smc_hwid.c" />',
                      (DRV / "windows/AppleSmc.vcxproj").read_text())

    def test_addpath_gate_tool(self):
        tool = (DRV / "tool/swdevgate.c").read_text()
        self.assertIn("\"SwDeviceCreate\"", tool)
        self.assertIn("ci.pszzHardwareIds = ids;", tool)    # exact order as given
        self.assertIn('L"AppleSmcRole"', tool)
        self.assertIn("sw_close(dev);", tool)
        # EXP2946 tool note: per-case instance id; stale and own records uninstalled (device key
        # deleted) so receipts never carry over between cases or runs.
        self.assertNotIn('L"gate0"', tool)
        self.assertIn('swprintf_s(inst_id, 64, L"gate-%ls", argv[1]);', tool)
        self.assertIn('"CM_Uninstall_DevNode"', tool)
        self.assertIn("CM_LOCATE_DEVNODE_PHANTOM", tool)
        main = tool[tool.index("int wmain"):]
        self.assertLess(main.index("uninstall_record(cm_uninstall, full_id)"), main.index("sw_create("))
        self.assertLess(main.rindex("sw_close(dev);"), main.rindex("uninstall_record("))
        self.assertIn("swdevgate.c", (DRV / "tool/build-tool.ps1").read_text())

if __name__ == "__main__":
    unittest.main()
