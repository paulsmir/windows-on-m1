"""Display power: the monitor D-state through broker CAP_DISPLAY_POWER.

WHAT REAL BUG OR INVARIANT THESE TESTS CATCH: any broker access, receipt or
state change while REG_DWORD Wom1DisplayPower is off or the broker lacks the
capability; a power call whose sleeps add up past its budget; a panel that stays dark after Windows hangs, after a refused ON,
or after a blank swap that failed or never ended; a renewal that keeps a dead
guest's panel dark; a blank latch reported to dxgkrnl as a flip or retried as
one; a flip sent to a blanked broker; teardown racing the blank swap; a panel
that waits for a D0 Windows need not send; a panel lit without a path or with a
picture whose memory is gone; a renewal by a Windows that runs no threads.
"""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_render_mpo_slot1_retire import typedef
from test_scanout_vsync_replay import ROOT, compile_and_run, function

RENDER = ROOT / "drivers" / "apple-agx" / "render-admission"
SHARED = ROOT / "drivers" / "apple-agx" / "shared"


class DisplayPowerTests(unittest.TestCase):
    def test_shared_machine_and_client(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "display_power"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-Wconversion", "-Wsign-conversion",
                "-fsanitize=address,undefined", "-I", str(SHARED / "include"),
                str(SHARED / "tests" / "apple_agx_display_power_test.c"),
                str(SHARED / "src" / "apple_agx_display_power.c"),
                str(SHARED / "src" / "apple_agx_scanout.c"),
                "-o", str(binary)], check=True)
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_real_owner_runtime_and_isr_replay(self):
        glue = (RENDER / "src" / "display_power_windows.c").read_text()
        scanout = (RENDER / "src" / "scanout_windows.c").read_text()
        scenario = (ROOT / "tests/fixtures/display_power_scenarios.c").read_text()
        scenario = scenario.replace("/*SET_VISIBLE*/", "\n".join([
            typedef(scanout, "ADMISSION_SCANOUT_VISIBLE_ARGS"),
            function(scanout, "_Use_decl_annotations_ static BOOLEAN AdmissionScanoutVisibleSync("),
            function(scanout, "_Use_decl_annotations_ NTSTATUS AdmissionScanoutSetVisible("),
            function(scanout, "_Use_decl_annotations_ NTSTATUS AdmissionScanoutCommit("),
            function(scanout, "static NTSTATUS AdmissionScanoutDeferPresent("),
            function(scanout, "static ULONG AdmissionScanoutBrightnessSubmitLocked("),
            typedef(scanout, "ADMISSION_SCANOUT_BRIGHTNESS_ARGS"),
            function(scanout, "_Use_decl_annotations_ static BOOLEAN AdmissionScanoutBrightnessSync("),
            function(scanout, "_Use_decl_annotations_ ULONG AdmissionScanoutBrightnessSubmit(")]))
        scenario = scenario.replace(
            "/*GLUE*/", glue.replace('#include "render_admission.h"', ""))
        compile_and_run(scenario)

    def test_ddi_wiring(self):
        lifecycle = (RENDER / "src" / "lifecycle.c").read_text()
        body = function(lifecycle, "_Use_decl_annotations_ NTSTATUS AdmissionDdiSetPowerState(")
        # The adapter case is untouched and every case still answers SUCCESS.
        self.assertLess(body.index("DeviceUid != DISPLAY_ADAPTER_HW_ID"),
                        body.index("AdmissionDisplayPowerSetChild("))
        self.assertEqual(re.findall(r"return (\w+);", body), ["STATUS_SUCCESS"])
        self.assertIn("AdmissionDisplayPowerInitialize(context);", lifecycle)
        display = (RENDER / "src" / "display.c").read_text()
        body = function(display, "_Use_decl_annotations_ NTSTATUS AdmissionDdiSetVidPnSourceVisibility(")
        self.assertLess(body.index("AdmissionScanoutQueueDeferred(context)"),
                        body.index("AdmissionDisplayPowerVisibility("))
        scanout = (RENDER / "src" / "scanout_windows.c").read_text()
        self.assertEqual(scanout.count('L"Wom1DisplayPower"'), 1)
        present = function(scanout, "_Use_decl_annotations_ NTSTATUS AdmissionScanoutQueuePresent(")
        self.assertLess(present.index("&runtime->DisplayDark, 0, 0) != 0) {"),
                        present.index("InterlockedCompareExchange(&runtime->PresentGate, 1, 0)"))
        # Stop cancels the lease timer also after a start that ended with the
        # panel's ownership unknown.
        start = function(scanout, "_Use_decl_annotations_ NTSTATUS AdmissionScanoutStart(")
        self.assertLess(start.index("KeInitializeTimer(&runtime->DisplayLeaseTimer)"),
                        start.index("AppleAgxFixedPanelStart("))
        # After the panel's state for this commit is known, and on success only.
        commit = function(display, "_Use_decl_annotations_ NTSTATUS AdmissionDdiCommitVidPn(")
        self.assertRegex(commit, r"if \(NT_SUCCESS\(status\) && context != NULL && CommitVidPn != NULL\)\s+"
                                 r"AdmissionDisplayPowerCommit\(\s+context,")
        self.assertLess(commit.index("context->DisplayActive = TRUE;"),
                        commit.index("AdmissionDisplayPowerCommit("))
        self.assertIn('L"Wom1DisplayPowerReceipt"', (RENDER / "src" / "receipts.c").read_text())
        project = (RENDER / "AppleAgxRenderAdmission.vcxproj").read_text()
        for name in (r"src\display_power_windows.c",
                     r"..\shared\src\apple_agx_display_power.c"):
            self.assertIn(f'<ClCompile Include="{name}" />', project)


if __name__ == "__main__":
    unittest.main()
