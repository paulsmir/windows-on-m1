"""TBX-S2a: display targets as data, EDID modes and the pipe/link merge.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
A default (Wom1ExternalDisplays off, or one broker instance) that is not the
single-display driver; a second target Windows could commit while
disconnected or with a mode its EDID, the pipe or the trained link cannot
carry; a hot-plug that dxgkrnl is not told about; EDID decoding errors.
See drivers/apple-agx/render-admission/include/display_targets.h.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / "drivers/apple-agx/render-admission"


class RenderDisplayTargetsTests(unittest.TestCase):
    def test_display_targets_contract(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "display_targets_test"
            # -Wconversion/-Wsign-conversion stand in for MSVC C4242/C4244.
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-Wconversion", "-Wsign-conversion", "-pedantic",
                "-fsanitize=address,undefined",
                "-I", str(DRIVER / "include"),
                str(DRIVER / "tests/display_targets_test.c"),
                str(DRIVER / "src/display_targets.c"),
                "-o", str(binary),
            ], cwd=ROOT, check=True)
            run = subprocess.run([str(binary)], cwd=ROOT, capture_output=True,
                                 text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("display_targets_test: OK", run.stdout)

    def test_module_is_pure_and_built(self):
        source = (DRIVER / "src/display_targets.c").read_text()
        header = (DRIVER / "include/display_targets.h").read_text()
        for text in (source, header):
            for line in text.splitlines():
                if line.startswith("#include"):
                    self.assertIn("display_targets.h", line)
        project = (DRIVER / "AppleAgxRenderAdmission.vcxproj").read_text()
        self.assertIn(r'<ClCompile Include="src\display_targets.c" />', project)

    def test_external_vidpn_paths_are_compile_gated(self):
        # TBX-S2a 3/3: every external VidPN path is behind
        # APPLE_AGX_EXTERNAL_DISPLAY_VIDPN (not defined by the project), and
        # without it the instance count is forced to 1 (patch 2).
        vidpn = (DRIVER / "src/display_targets_vidpn_windows.c").read_text()
        body = vidpn.split("#if defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)", 1)
        self.assertEqual(len(body), 2)
        self.assertTrue(body[1].rstrip().endswith("#endif /* APPLE_AGX_EXTERNAL_DISPLAY_VIDPN */"))
        self.assertIn("NOT COMPILED WITH THE WDK", vidpn)
        display = (DRIVER / "src/display.c").read_text()
        for call in ("AdmissionDisplayExternalIsSupported(", "AdmissionDisplayExternalCofunc(",
                     "AdmissionDisplayExternalCommit(", "AdmissionDisplayExternalMonitorModes(",
                     "AdmissionDisplayExternalVisibility(", "AdmissionDisplayAcquirePanelPath("):
            for chunk in display.split(call)[1:]:
                before = display[:display.index(call + chunk[:40])]
                self.assertGreater(before.rfind("#if defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)"),
                                   before.rfind("#endif"), call)
        display_calls = ("AdmissionDisplayExternalPresent(", "AdmissionDisplayExternalSet3(")
        for call in display_calls:
            i = display.index(call)
            self.assertGreater(display[:i].rfind("#if defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)"),
                               display[:i].rfind("#endif"), call)
        allocation = (DRIVER / "src/allocation_windows.c").read_text()
        i = allocation.index("AdmissionDisplayExternalPrimaryOk(")
        self.assertGreater(allocation[:i].rfind("#if defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)"),
                           allocation[:i].rfind("#endif"))
        targets_src = (DRIVER / "src/display_targets_windows.c").read_text()
        for call in ("AdmissionDisplayInstancesArm(", "AdmissionDisplayInstancesQuiesce("):
            i = targets_src.index(call)
            self.assertGreater(targets_src[:i].rfind("#if defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)"),
                               targets_src[:i].rfind("#endif"), call)
        # review finding 4: pages unmapped only after the interrupt is disconnected
        lifecycle = (DRIVER / "src/lifecycle.c").read_text()
        lifecycle = lifecycle[lifecycle.index("static NTSTATUS AdmissionStopDeviceBody"):]
        self.assertLess(lifecycle.index("status = AdmissionInterruptStop(context);"),
                        lifecycle.index("AdmissionDisplayTargetsStop(context);"))
        self.assertLess(lifecycle.index("AdmissionDisplayTargetsQuiesce(context);"),
                        lifecycle.index("status = AdmissionScanoutStop(context);"))
        mpo = (DRIVER / "src/mpo_windows.c").read_text()
        i = mpo.index("AdmissionDisplayExternalCheckPlanes(")
        self.assertGreater(mpo[:i].rfind("#if defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)"),
                           mpo[:i].rfind("#endif"))
        interrupt = (DRIVER / "src/interrupt.c").read_text()
        for call in ("AdmissionDisplayInstancesInterrupt(", "AdmissionDisplayInstancesDpc(",
                     "AdmissionDisplayInstancesVsyncControl("):
            i = interrupt.index(call)
            self.assertGreater(interrupt[:i].rfind("#if defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)"),
                               interrupt[:i].rfind("#endif"), call)
        targets = (DRIVER / "src/display_targets_windows.c").read_text()
        self.assertIn("#if !defined(APPLE_AGX_EXTERNAL_DISPLAY_VIDPN)\n", targets)
        project = (DRIVER / "AppleAgxRenderAdmission.vcxproj").read_text()
        self.assertNotIn("APPLE_AGX_EXTERNAL_DISPLAY_VIDPN", project)

    def test_pages_are_touched_only_when_advertised(self):
        # An m1n1 without instance pages does not trap 0x300030000: the count
        # in the panel broker's capabilities is checked before the mapping.
        source = (DRIVER / "src/display_targets_windows.c").read_text()
        start = source[source.index("VOID AdmissionDisplayTargetsStart("):]
        start = start[:start.index("\n}\n")]
        gate = start.index("AdmissionDisplayInstancesAdvertised(capabilities) > 1u")
        self.assertLess(start.index("PanelCapabilities(Context)"), gate)
        self.assertLess(gate, start.index("MmMapIoSpaceEx("))
        self.assertLess(gate, start.index("InstanceRead("))
        # both StartDevice resource checks take the optional range
        for name in ("lifecycle.c", "backend_platform_windows.c"):
            self.assertIn("ADMISSION_DISPLAY_INSTANCE_BASE", (DRIVER / "src" / name).read_text(), name)

    def test_external_software_vsync(self):
        # Review finding 6: a committed external target gets a vsync per
        # period without flips.  The ISR latch restarts the grid, the commit
        # starts it from the committed mode, the tick reports CrtcVsync only
        # for a ready, connected, committed target while CRTC_VSYNC is on,
        # and quiesce stops and flushes the timers before the instances are
        # detached.  The timers live outside DisplayInstance (zeroed on reset).
        vidpn = (DRIVER / "src/display_targets_vidpn_windows.c").read_text()
        isr = vidpn[vidpn.index("BOOLEAN AdmissionDisplayInstancesInterrupt("):]
        isr = isr[:isr.index("\n}\n")]
        latch = isr.index("AdmissionDisplayVsyncLatch(&i->Vsync")
        self.assertGreater(latch, isr.index("if (vblank) {"))
        control = vidpn[vidpn.index("static BOOLEAN InstanceControlSynchronized("):]
        self.assertIn("AdmissionDisplayVsyncStart(&i->Vsync, Context->DisplayTargets.Target[k].Committed",
                      control[:control.index("\n}\n")])
        tick = vidpn[vidpn.index("static BOOLEAN VsyncTickSynchronized("):]
        tick = tick[:tick.index("\n}\n")]
        for condition in ("i->Ready", "DisplayVsyncStopping", "DisplayVsyncEnabled",
                          "target->Connected", "target->Committed"):
            self.assertIn(condition, tick)
        self.assertLess(tick.index("AdmissionDisplayVsyncAdvance("), tick.index("InstanceNotify("))
        self.assertIn("DxgkCbQueueDpc", tick)
        quiesce = vidpn[vidpn.index("VOID AdmissionDisplayInstancesQuiesce("):]
        quiesce = quiesce[:quiesce.index("\n}\n")]
        # RQ-1: the timers stop before any return and before the detach, and
        # that stop uses no dxgkrnl callback (Unload has no device handle).
        timers = quiesce.index("AdmissionDisplayInstancesTimerQuiesce(Context);")
        self.assertLess(timers, quiesce.index("return;"))
        self.assertLess(timers, quiesce.index("InstanceControl(Context, 1u, 0u)"))
        self.assertIn("!Context->InterfaceValid", quiesce)
        stop = vidpn[vidpn.index("VOID AdmissionDisplayInstancesTimerQuiesce("):]
        stop = stop[:stop.index("\n}\n")]
        self.assertIn("KeFlushQueuedDpcs();", stop)
        self.assertNotIn("DxgkCb", stop)
        lifecycle = (DRIVER / "src/lifecycle.c").read_text()
        remove = lifecycle[lifecycle.index("NTSTATUS AdmissionDdiRemoveDevice("):]
        remove = remove[:remove.index("\n}\n")]
        self.assertLess(remove.index("AdmissionDisplayTargetsStop(context);"),
                        remove.index("ExFreePoolWithTag(context"))
        arm = vidpn[vidpn.index("VOID AdmissionDisplayInstancesArm("):]
        self.assertLess(arm.index("VsyncInitialize(Context);"), arm.index("InstanceControl(Context, 0u"))
        header = (DRIVER / "include/render_admission.h").read_text()
        instance = header[header.index("struct _ADMISSION_DISPLAY_INSTANCE {"):]
        instance = instance[:instance.index("} DisplayInstance[")]
        self.assertNotIn("KTIMER", instance)
        self.assertIn("KTIMER DisplayVsyncTimer[ADMISSION_DISPLAY_TARGETS_MAX];", header)


if __name__ == "__main__":
    unittest.main()
