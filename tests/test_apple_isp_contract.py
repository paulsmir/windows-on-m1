"""Apple ISP camera contract and portability.

Catches: a machine table that disagrees with the guest layout the hypervisor
builds, a stale generated ACPI/test file, an ASL that iasl rejects, a
boot-time sentinel Mu could not patch exactly once, windows out of role
order, and SoC/machine names or addresses creeping into driver logic (they
belong in config/<machine>-isp.json, the SoC table or the sensor table)."""
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import generate_isp_contract as gen  # noqa: E402

WEBCAM = ROOT / "drivers/webcam"
DSDT = ROOT / "mu/Platform/MacBookAirMid2020Pkg/AcpiTables/DSDT.asl"
# Driver logic: everything except the per-SoC / per-sensor tables.
LOGIC = sorted(p for p in [*WEBCAM.glob("windows/*.[ch]"), *WEBCAM.glob("windows/*.inf"),
                           *WEBCAM.glob("protocol/src/*.c"), *WEBCAM.glob("protocol/include/*.h")]
               if not p.name.endswith("_tables.c"))
FORBIDDEN = re.compile(r"(?i)\bj3\d\d\b|\bt8\d{3}\b|\bt60\d\d\b|\bimx\d{3}\b|0x22a000000|0x23b70|0x200014000")


class AppleIspContract(unittest.TestCase):
    def setUp(self):
        self.paths = gen.machines()
        self.assertTrue(self.paths, "no config/*-isp.json machine table")
        self.c = {p.name: gen.load(p) for p in self.paths}

    def test_generated_files_are_current(self):
        self.assertEqual(gen.main(["--check"]), 0, "run tools/generate_isp_contract.py")

    def test_driver_logic_names_no_soc_or_machine(self):
        hits = []
        for path in LOGIC:
            for n, line in enumerate(path.read_text(errors="ignore").splitlines(), 1):
                if FORBIDDEN.search(line):
                    hits.append(f"{path.relative_to(ROOT)}:{n}: {line.strip()}")
        self.assertEqual(hits, [], "SoC/machine constants belong in tables or config")

    def test_dma_view_matches_guest_layout(self):
        c = self.c["j313-isp.json"]
        layout = json.loads((ROOT / "config/j313-guest-layout.json").read_text())
        v = {k: int(c["dma_view"][k], 16) for k in ("low_ipa", "low_pa", "low_size", "ram_base", "ram_end")}
        self.assertEqual(v["low_ipa"], int(layout["low_mem_ipa"], 16))
        self.assertEqual(v["low_pa"], int(layout["low_mem_pa"], 16))
        self.assertEqual(v["low_size"], int(layout["low_mem_size"], 16))
        self.assertEqual(v["ram_end"], int(layout["ram_end"], 16))
        self.assertLessEqual(v["ram_base"], int(layout["phys_base"], 16))
        ans = (ROOT / "drivers/storage/appleans/common/ans_direct.h").read_text()
        self.assertIn(f"#define ANSD_RAM_BASE 0x{v['ram_base']:x}ULL", ans)

    def test_icfg_layout(self):
        for c in self.c.values():
            raw = gen.icfg_bytes(c)
            self.assertEqual(len(raw), 0x88)
            self.assertEqual(raw[:8], b"AISPCFG1")
            for off in range(0x50, 0x88, 8):
                self.assertEqual(int.from_bytes(raw[off + 4:off + 8], "little"), gen.SENTINEL_TAG)

    def test_interrupts_do_not_collide_with_known_guest_vintids(self):
        used = {64, 857, 865} | set(range(880, 889))  # NVMe synthetic, xHCI, input, AGX G2
        for c in self.c.values():
            for irq in c["interrupts"]:
                self.assertNotIn(irq["guest_vintid"], used, irq["name"])
                self.assertTrue(irq["level"])

    def test_hid_is_unique_in_the_platform_dsdt(self):
        if not DSDT.exists():
            self.skipTest("mu checkout not present in this worktree")
        for c in self.c.values():
            for inc in DSDT.parent.glob("*.asl*"):
                self.assertNotIn(f'"{c["acpi_hid"]}"', inc.read_text(errors="ignore"), inc.name)

    def test_asl_compiles_and_sentinels_patch_exactly_once(self):
        iasl = shutil.which("iasl")
        if not iasl:
            self.skipTest("iasl not installed")
        for c in self.c.values():
            asl_text = gen.render_asl(c)
            with tempfile.TemporaryDirectory() as tmp:
                asl = Path(tmp) / "t.asl"
                asl.write_text('DefinitionBlock ("", "DSDT", 2, "TEST", "ISPTEST", 1)\n{\n Scope (\\_SB)\n {\n'
                               + asl_text + " }\n}\n")
                run = subprocess.run([iasl, "-vs", str(asl)], cwd=tmp, capture_output=True, text=True)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                aml = (Path(tmp) / "t.aml").read_bytes()
            self.assertIn(c["acpi_hid"].encode(), aml)
            self.assertIn(b"AISPCFG1", aml)
            values = {name: 0x1000 + i for i, name in enumerate(c["_sentinels"])}
            patched = gen.patch_aml(aml, values, c["_sentinels"])
            # only the IDAP count sentinel is left (Mu fills it separately)
            self.assertEqual(patched.count(gen.SENTINEL_TAG.to_bytes(4, "little")), 1)
            at = patched.find(b"AISPDAP1")
            self.assertGreaterEqual(at, 0)
            self.assertEqual(patched.find(b"AISPDAP1", at + 1), -1)
            idap = gen.idap_bytes(c)
            # iasl keeps every byte of the buffer, so Mu can patch the entries in place
            self.assertEqual(patched[at:at + len(idap)], idap)
            with self.assertRaises(ValueError):
                gen.patch_aml(patched, values, c["_sentinels"])  # already patched
            with self.assertRaises(KeyError):
                gen.patch_aml(aml, {}, c["_sentinels"])

    def test_mu_patch_carries_current_shared_files(self):
        """drivers/webcam/mu/mu-camera-isp.patch adds copies of shared code and
        the generated ASL; they must equal the repository files."""
        patch = (WEBCAM / "mu/mu-camera-isp.patch").read_text()
        added, current = {}, None
        for line in patch.splitlines():
            if line.startswith("+++ "):
                current = line.split()[1].split("/")[-1]
                added[current] = []
            elif current and line.startswith("+") and not line.startswith("+++"):
                added[current].append(line[1:])
        wanted = {
            "apple_isp.h": WEBCAM / "protocol/include/apple_isp.h",
            "aisp_types.h": WEBCAM / "protocol/include/aisp_types.h",
            "aisp_internal.h": WEBCAM / "protocol/src/aisp_internal.h",
            "aisp_icfg.c": WEBCAM / "protocol/src/aisp_icfg.c",
            "aisp_fwabi.c": WEBCAM / "protocol/src/aisp_fwabi.c",
            "J313AppleIsp.asl.inc": WEBCAM / "acpi/J313AppleIsp.asl.inc",
        }
        for name, path in wanted.items():
            self.assertIn(name, added, name)
            self.assertEqual("\n".join(added[name]), path.read_text().rstrip("\n"), name)

    def test_guest_vintids_equal_the_registry(self):
        """The camera's guest interrupt numbers must be the ones registered for it
        in the architect's IPA/GSIV registry (untracked .local), and no other line
        may claim them (the audio/GPU collision lesson)."""
        cands = [ROOT / ".local/handoff/IPA-GSIV-REGISTRY.md"]
        try:
            common = subprocess.run(["git", "rev-parse", "--git-common-dir"], cwd=ROOT, text=True,
                                    capture_output=True, check=True).stdout.strip()
            cands.append((ROOT / common).resolve().parent / ".local/handoff/IPA-GSIV-REGISTRY.md")
        except (OSError, subprocess.CalledProcessError):
            pass
        reg = next((c for c in cands if c.exists()), None)
        if reg is None:
            self.skipTest("IPA-GSIV-REGISTRY.md not on this machine")
        camera, others = set(), set()
        for line in reg.read_text().splitlines():
            if not line.lstrip().startswith("|"):
                continue
            cells = [c.strip() for c in line.strip().strip("|").split("|")]
            if len(cells) < 3 or cells[1] in ("GSIV", "---") or set(cells[1]) <= set("-: "):
                continue
            nums = {int(n) for n in re.findall(r"\b(\d{2,4})\b", cells[1])}
            (camera if cells[2].lower().startswith("camera") else others).update(nums)
        for c in self.c.values():
            ours = {i["guest_vintid"] for i in c["interrupts"]}
            self.assertTrue(ours <= camera, f"not registered for the camera: {sorted(ours - camera)}")
            self.assertFalse(ours & others, f"claimed by another line: {sorted(ours & others)}")
        header = (WEBCAM / "m1n1/hv_camera_isp_j313.generated.h").read_text()
        gen_vintids = {int(v) for v in re.findall(r"VINTID\s+(\d+)u?", header)}
        self.assertEqual(gen_vintids, {i["guest_vintid"] for i in self.c["j313-isp.json"]["interrupts"]})

    def test_diag_addresses_match_the_contract(self):
        """The AISP_DIAG build reads two pages outside _CRS; their addresses in
        the SoC diag table must be the machine contract's."""
        c = json.loads((ROOT / "config/j313-isp.json").read_text())
        src = (WEBCAM / "protocol/src/aisp_diag_tables.c").read_text()
        field = lambda n: int(re.search(r"\." + n + r" = (0x[0-9a-f]+)", src).group(1), 16)
        self.assertEqual(field("soc_id"), int(c["soc_id"], 16))
        dapf = [w for w in c["mmio_windows"] if w["name"] == c["dapf"]["window"]]
        self.assertEqual(field("dapf_pa"), int(dapf[0]["base"], 16))
        self.assertEqual(field("pmgr_pa"), int(c["pmgr_base"], 16))
        self.assertEqual(field("ps_isp_sys"), int(c["pmgr_parent_domains"]["ps_isp_sys"], 16))
        self.assertEqual(field("ps_rmx"), int(c["pmgr_parent_domains"]["ps_rmx"], 16))
        darts = [int(w["base"], 16) for w in c["mmio_windows"] if w["role"] == "dart"]
        # the DAPF page sits inside the ISP DART block, next to dart0
        self.assertTrue(min(darts) < field("dapf_pa") < max(darts))

    def test_inf_driver_version_equals_versioninfo(self):
        """Code 31 lesson: INF DriverVer (vcxproj TimeStamp) must equal the .sys
        VERSIONINFO (AppleIsp.rc) for every stage/diag combination."""
        proj = (WEBCAM / "windows/AppleIsp.vcxproj").read_text()
        rc = (WEBCAM / "windows/AppleIsp.rc").read_text()
        ts = re.search(r"<TimeStamp>0\.(\d+)\.\$\(AppleIspStage\)\.\$\(AppleIspVariant\)</TimeStamp>", proj)
        self.assertIn("FILEVERSION 0, AISP_MINOR, AISP_STAGE, AISP_VARIANT", rc)
        self.assertIn("AISP_VARIANT=$(AppleIspVariant)", proj)
        minor = re.search(r"#define AISP_MINOR (\d+)", rc)
        self.assertTrue(ts and minor)
        self.assertEqual(ts.group(1), minor.group(1))
        # Every portable source except the Mu-only ICFG patcher links into the
        # driver (a missing one fails only at the WDK link, as aisp_session.c did).
        for src in sorted(p.name for p in (WEBCAM / "protocol/src").glob("*.c")):
            if src != "aisp_icfg.c":
                self.assertIn(f"..\\protocol\\src\\{src}", proj, src)

    @staticmethod
    def _preprocessor_branches(text, needle):
        """For every line containing `needle`, the stack of enclosing
        #if/#else conditions as (condition, in_else) pairs."""
        stack, out = [], []
        for line in text.splitlines():
            t = line.strip()
            if t.startswith("#if"):
                stack.append([t, False])
            elif t.startswith("#else") and stack:
                stack[-1][1] = True
            elif t.startswith("#endif") and stack:
                stack.pop()
            elif needle in line:
                out.append([tuple(x) for x in stack])
        return out

    def test_ch_start_only_outside_s2a_and_isr_dpc_only_in_stage2(self):
        """Privacy/S2a contract: the one CH_START construction in the Windows
        driver sits in the #else branch of AISP_NO_CH_START, and no other
        driver file builds CH_START.  S1b contract: the ISR queues its DPC
        only in stage 2 (a stage-1 AISP_IRQ build acknowledges and counts)."""
        hw = (WEBCAM / "windows/hw.c").read_text()
        sites = self._preprocessor_branches(hw, "aisp_cmd_ch_start(")
        self.assertEqual(len(sites), 1, sites)
        self.assertIn(("#if AISP_NO_CH_START", True), sites[0])
        for other in ("driver.c", "pin.c"):
            self.assertNotIn("aisp_cmd_ch_start(", (WEBCAM / "windows" / other).read_text(), other)
        isr = hw[hw.index("BOOLEAN AispIsr("):]
        isr = isr[: isr.index("\n}\n") + 3]
        dpc = self._preprocessor_branches(isr, "KeInsertQueueDpc(&Dev->Dpc,")
        self.assertEqual(len(dpc), 1, dpc)
        self.assertIn(("#if AISP_STAGE >= 2", False), dpc[0])

    def test_safe_build_is_the_default(self):
        """Privacy review P4: a build that can start the sensor channel needs
        the explicit flag; the default stage-2 build is AISP_NO_CH_START."""
        proj = (WEBCAM / "windows/AppleIsp.vcxproj").read_text()
        self.assertIn("<AppleIspNoStart Condition=\"'$(AppleIspNoStart)'==''\">1</AppleIspNoStart>", proj)
        ps = (WEBCAM / "windows/build-offline.ps1").read_text()
        self.assertRegex(ps, r"\[int\]\$NoStart = 1")

    ADDRESS_CLASS = re.compile(r"phys|iova|Iova|addr|Addr|Readback|DartFault\b(?!\.(error|instance)\b)|DartErrorAtInit\b(?!\[i\]\[0\])|_pa\b|Pa\b|Va\b|seg\[")

    def test_receipts_carry_no_identifiers(self):
        """Privacy review P5 / round 2 R2: outside the diagnostic build the
        receipt carries no identifier and no address - checked by the class of
        every written value (its name and its source expression), not by a
        list of names.  The serial is never written in any build."""
        drv = (WEBCAM / "windows/driver.c").read_text()
        body = drv[drv.index("VOID AispWriteReceipt("):]
        body = body[: body.index("\n}\n")]
        self.assertNotIn('L"AispSensorSerial"', body)
        self.assertNotIn("module_sn[i]", body)
        stack, checked = [], 0
        for line in body.splitlines():
            t = line.strip()
            if t.startswith("#if"):
                stack.append([t, False])
            elif t.startswith("#else") and stack:
                stack[-1][1] = True
            elif t.startswith("#endif") and stack:
                stack.pop()
            elif re.match(r"Put(Dword|Qword|Binary)\(key", t):
                diag = any(c == "#if AISP_DIAG" and not e for c, e in stack)
                if not diag:
                    checked += 1
                    self.assertIsNone(self.ADDRESS_CLASS.search(t.split("/*")[0]), t)
        self.assertGreater(checked, 20)

    # Round 3: every non-diagnostic receipt value has a declared class; a new
    # value fails until it is classified (no addresses, no identifiers).
    RECEIPT_CLASSES = {
        "AispStep": "status", "AispStage": "version", "AispStatus": "status", "AispSocId": "model",
        "AispOsFirmware": "version", "AispBootPhase": "status", "AispBootError": "status",
        "AispRevision": "version", "AispChanCount": "count", "AispExtraSize": "size",
        "AispLastCmdOpcode": "status", "AispLastCmdStatus": "status", "AispChannels": "count",
        "AispSensorVersion": "model", "AispSensorSerialRead": "flag", "AispSensorSerialLength": "size",
        "AispFirmwareBoots": "count", "AispIspIrqs": "count", "AispIrqConnect": "status",
        "AispSmMallocs": "count", "AispSmFrees": "count", "AispS2aHeld": "count", "AispDartFaults": "count",
        "AispDartFaultInstance": "index", "AispDartFaultError": "status", "AispFramesDelivered": "count",
        "AispFramesDropped": "count", "AispSetfileSize": "size", "AispSetfileState": "status",
        "AispFaultTeardowns": "count", "AispDartInvalTimeouts": "count", "AispDmaLeakedRegions": "count",
        "AispQuiesceTimeouts": "count", "AispSvcFaulted": "flag", "AispDapfEntries": "count",
        "AispDapfError": "status", "AispDapfProgrammed": "count", "AispDapfVerifyPass": "flag",
        "AispDapfVerifiedSlots": "count", "AispParentPowerRefusals": "count",
        "AispDartErrorWordsAtInit": "status", "AispIrqStorms": "count", "AispDartStatusAtStart": "count",
        "AispArmed": "flag",
    }

    def test_receipt_values_are_classified(self):
        drv = (WEBCAM / "windows/driver.c").read_text()
        body = drv[drv.index("VOID AispWriteReceipt("):]
        body = body[: body.index("\n}\n")]
        stack, names = [], []
        for line in body.splitlines():
            t = line.strip()
            if t.startswith("#if"):
                stack.append([t, False])
            elif t.startswith("#else") and stack:
                stack[-1][1] = True
            elif t.startswith("#endif") and stack:
                stack.pop()
            else:
                m = re.match(r'(?:Put\w+\(key, |RtlInitUnicodeString\(&n, )L"(\w+)"', t)
                if m and not any(c == "#if AISP_DIAG" and not e for c, e in stack):
                    names.append(m.group(1))
        unclassified = [n for n in names if n not in self.RECEIPT_CLASSES]
        self.assertEqual(unclassified, [], "classify every non-diagnostic receipt value")
        self.assertNotIn("address", set(self.RECEIPT_CLASSES.values()))

    def test_round2_windows_layer_decisions(self):
        """Round 2: R1 the teardown and the resume use the core policy; R3 the
        frame pages are zeroed after DartInvalidate on the normal path; R4
        every region is zeroed before it is freed; R6 the format is set under
        StateLock and never by a second pin; R8 the staging scrub zeroes
        outside the stream spinlock."""
        hw = (WEBCAM / "windows/hw.c").read_text()
        drv = (WEBCAM / "windows/driver.c").read_text()
        pin = (WEBCAM / "windows/pin.c").read_text()

        def fn(text, head):
            f = text[text.index(head):]
            return f[: f.index("\n}\n")]

        self.assertIn("aisp_policy_teardown", fn(hw, "VOID AispHwStopStream("))
        self.assertIn("aisp_policy_resume_restart", fn(drv, "static VOID AispResumeWork("))
        self.assertIn("aisp_policy_resume_restart", fn(drv, "static void AispSetPower("))
        self.assertIn("aisp_policy_dart_fault", fn(hw, "VOID AispDpc("))
        shut = fn(hw, "VOID AispHwShutdown(PAISP_DEVICE Dev)\n{")
        normal = shut[shut.index("if (Dev->Boot.phase == AISP_PHASE_READY)"):]
        self.assertLess(normal.index("DartInvalidate(Dev);"), normal.index("ScrubFrameDma(Dev);"))
        rel = fn(hw, "static VOID ReleaseDma(")
        self.assertLess(rel.index("RtlZeroMemory(Dev->Region[i].Va"), rel.index("MmFreeContiguousMemory"))
        fmt = fn(pin, "static NTSTATUS PinSetDataFormat(")
        self.assertIn("AispStateLock(dev);", fmt)
        self.assertIn("dev->Pin != NULL && dev->Pin != Pin", fmt)
        scrub = fn(hw, "static VOID SsScrub(")
        locked = scrub[scrub.index("KeAcquireSpinLock"): scrub.index("KeReleaseSpinLock")]
        self.assertNotIn("RtlZeroMemory", locked)
        self.assertIn("RtlZeroMemory", scrub[scrub.index("KeReleaseSpinLock"):])

    def test_frame_copies_scrubbed_and_setfile_states(self):
        """Privacy review P6/P7: staging is zeroed in the sequencer's scrub,
        the DMA frame pages after the ASC halt on both shutdown paths; a
        malformed setfile has its own receipt value."""
        hw = (WEBCAM / "windows/hw.c").read_text()
        scrub = hw[hw.index("static VOID SsScrub("):]
        scrub = scrub[: scrub.index("\n}\n")]
        self.assertIn("RtlZeroMemory(Dev->Staging[i]", scrub)
        shut = hw[hw.index("VOID AispHwShutdown(PAISP_DEVICE Dev)\n{"):]
        shut = shut[: shut.index("\n}\n")]
        self.assertEqual(shut.count("ScrubFrameDma(Dev);"), 2)
        wedged, normal = shut.split("ScrubFrameDma(Dev);")[:2]
        self.assertIn("reg.control, 0);", wedged[-200:])  # WEDGED: after the halt
        self.assertIn("DartInvalidate(Dev);", normal[-120:])  # normal: after the DART mapping is gone (R3)
        load = hw[hw.index("static VOID LoadSetfile("):]
        load = load[: load.index("\n}\n")]
        for state in ("AISP_SETFILE_ABSENT", "AISP_SETFILE_LOADED", "AISP_SETFILE_MALFORMED", "AISP_SETFILE_READ_ERR"):
            self.assertIn(state, load)

    def test_pin_has_a_video_intersect_handler(self):
        """S2/S3: the pin negotiates KS_DATAFORMAT_VIDEOINFOHEADER itself
        (ks.h PFNKSINTERSECTHANDLEREX); without it a Media Foundation client
        cannot select the NV12 format from a KS_DATARANGE_VIDEO."""
        pin = (WEBCAM / "windows/pin.c").read_text()
        self.assertIn("Dev->PinDesc.IntersectHandler = PinIntersect;", pin)
        body = pin[pin.index("static NTSTATUS PinIntersect("):]
        body = body[: body.index("\n}\n")]
        for needle in ("STATUS_BUFFER_OVERFLOW", "STATUS_BUFFER_TOO_SMALL", "KS_SIZE_VIDEOHEADER", "STATUS_NO_MATCH"):
            self.assertIn(needle, body)
        self.assertNotIn("dev->", body)  # no device state in negotiation
        self.assertNotIn("-h", body)  # never negate a caller-supplied LONG (LONG_MIN overflow)

    def test_round3_windows_layer_decisions(self):
        """Round 3: H1 the ISR records the fault sticky (DeviceFault) at
        DIRQL; H2 the latch is consumed atomically, never written back
        blindly; H3 the sequencer asks whether a fault was seen during a start;
        G2 the fault work item is bound to its stream generation."""
        hw = (WEBCAM / "windows/hw.c").read_text()
        drv = (WEBCAM / "windows/driver.c").read_text()

        def fn(text, head):
            f = text[text.index(head):]
            return f[: f.index("\n}\n")]

        isr = fn(hw, "BOOLEAN AispIsr(")
        self.assertIn("InterlockedExchange(&Dev->DeviceFault, 1)", isr)
        store = fn(hw, "static VOID PolicyStore(")
        self.assertNotIn("InterlockedExchange(&Dev->DartFaulted", store)
        self.assertNotIn("InterlockedExchange(&Dev->DeviceFault, P->device_fault", store)
        self.assertIn("InterlockedCompareExchange(&Dev->DartFaulted, 0, 1)", store)
        self.assertIn("Dev->SsOps.faulted = SsFaulted;", hw)
        self.assertIn("aisp_policy_fault_work", fn(drv, "VOID AispFaultWork("))
        self.assertIn("FaultGen", fn(hw, "VOID AispDpc("))

    def test_exp2800_dart_line_is_quiet_before_connect_and_guarded(self):
        """EXP2800: the DART line is cleared (aisp_dart_quiesce) and the ISR's
        DART gate opened BEFORE IoConnectInterruptEx; the ISR runs a storm
        guard whose trip hands a targeted DPC -> work item that disconnects
        the interrupt; shutdown clears the DART status after the
        invalidation; the firmware boots at start only when armed."""
        hw = (WEBCAM / "windows/hw.c").read_text()
        drv = (WEBCAM / "windows/driver.c").read_text()

        def fn(text, head):
            f = text[text.index(head):]
            return f[: f.index("\n}\n")]

        start = fn(drv, "static NTSTATUS AispStart(")
        self.assertLess(start.index("AispHwQuiesceDart(dev)"), start.index("AispConnectIrq(dev)"))
        self.assertLess(start.index("AispHwSetRegsLive(dev, TRUE)"), start.index("AispConnectIrq(dev)"))
        self.assertIn("AispArmConsume(dev)", start)
        self.assertLess(start.index("AispArmConsume(dev)"), start.index("AispHwDetect(dev)"))
        isr = fn(hw, "BOOLEAN AispIsr(")
        self.assertIn("aisp_storm_note(", isr)
        self.assertIn("KeInsertQueueDpc(&Dev->StormDpc", isr)
        self.assertIn("AispDisconnectIrq(dev);", fn(drv, "VOID AispStormWork("))
        self.assertIn("IoDisconnectInterruptEx", fn(drv, "static VOID AispDisconnectIrq("))
        shut = fn(hw, "VOID AispHwShutdown(PAISP_DEVICE Dev)\n{")
        self.assertIn("aisp_dart_quiesce(", shut)

    def test_stack_frame_bound_is_enforced(self):
        """Cross-review F2: ARM64 kernel stacks are 24 KiB.  The project must
        use AppleIsp.ruleset (WDK driver minimum rules + C6262 as an error)
        with /analyze:stacksize at most 4096, so a large local table fails
        the build instead of overflowing the stack at stream start."""
        proj = (WEBCAM / "windows/AppleIsp.vcxproj").read_text()
        self.assertIn("<CodeAnalysisRuleSet>$(ProjectDir)AppleIsp.ruleset</CodeAnalysisRuleSet>", proj)
        self.assertIn("<RunCodeAnalysis>true</RunCodeAnalysis>", proj)
        size = re.search(r"/analyze:stacksize(\d+)", proj)
        self.assertTrue(size and int(size.group(1)) <= 4096)
        rules = (WEBCAM / "windows/AppleIsp.ruleset").read_text()
        self.assertIn('<Include Path="DriverMinimumRules.ruleset" Action="Default" />', rules)
        self.assertIn('<Rule Id="C6262" Action="Error" />', rules)
        hw = (WEBCAM / "windows/hw.c").read_text()
        self.assertNotRegex(hw, r"struct aisp_cmd \w+\[AISP_PLAN_MAX\]")
        self.assertNotRegex(hw, r"struct aisp_dapf_write \w+\[")

    def test_idap_layout(self):
        """IDAP header (apple_isp.h): magic, version, t8020 format, 24-byte
        entries, capacity 32, count sentinel, DAPF base relative to coproc."""
        c = self.c["j313-isp.json"]
        raw = gen.idap_bytes(c)
        self.assertEqual(len(raw), 0x28 + 32 * 24)
        self.assertEqual(raw[:8], b"AISPDAP1")
        self.assertEqual(int.from_bytes(raw[0x1c:0x20], "little"), gen.SENTINEL_TAG)
        coproc = int(c["mmio_windows"][0]["base"], 16)
        dapf = [int(w["base"], 16) for w in c["mmio_windows"] if w["name"] == "dapf"][0]
        self.assertEqual(int.from_bytes(raw[0x20:0x28], "little"), dapf - coproc)
        self.assertEqual(raw[0x28:], bytes(32 * 24))

    def test_loader_rejects_bad_tables(self):
        base = json.loads(self.paths[0].read_text())
        cases = []
        overlap = json.loads(json.dumps(base))
        overlap["mmio_windows"].append({"role": "registers", "name": "x", "base": "0x22c0e8000",
                                        "size": "0x4000", "source": "t"})
        cases.append(overlap)
        disorder = json.loads(json.dumps(base))
        disorder["mmio_windows"][0], disorder["mmio_windows"][1] = disorder["mmio_windows"][1], disorder["mmio_windows"][0]
        cases.append(disorder)
        no_ps = json.loads(json.dumps(base))
        no_ps["mmio_windows"] = [w for w in no_ps["mmio_windows"] if w["role"] != "power-states"]
        cases.append(no_ps)
        for bad in cases:
            with tempfile.TemporaryDirectory() as tmp:
                p = Path(tmp) / "c.json"
                p.write_text(json.dumps(bad))
                with self.assertRaises(ValueError):
                    gen.load(p)


if __name__ == "__main__":
    unittest.main()
