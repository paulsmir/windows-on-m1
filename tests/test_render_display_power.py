"""B1 step A: display off/on through the broker CAP_DISPLAY_POWER (design
investigation/analysis/COMPLETENESS-B1B3B4-display-off-sleep-lid.md).

WHAT REAL BUG OR INVARIANT THESE TESTS CATCH: a driver that, on a broker
without the capability, answers SetPowerState / NotifyAcpiEvent differently
or touches a display-power register (the old-m1n1 behaviour must stay
byte-identical); a child power request that changes the adapter-level case;
a blank issued without the present gate or after new flips may still reach
the broker; a flip to a blanked panel sent to the broker (it would be
refused DISPLAY_BLANK) instead of being deferred like a flip to a hidden
source; a blank latch reported to dxgkrnl as a flip; teardown racing a
pending blank swap; a lid event accepted without the capability or any other
ACPI event accepted; a receipt whose layout drifts from the C_ASSERTs.  The
state machine table and the broker client run in the host suite
drivers/apple-agx/shared/tests/apple_agx_display_power_test.c.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers" / "apple-agx" / "render-admission"
SHARED = ROOT / "drivers" / "apple-agx" / "shared"
WDK = ROOT / ".local" / "reference" / "wdk26100"
WINSDK = ROOT / ".local" / "reference" / "winsdk26100"


def function_body(source: str, name: str) -> str:
    match = re.search(rf"\b{name}\s*\([^;]*?\)\s*\{{", source, re.S)
    if match is None:
        raise AssertionError(f"function {name} was not found")
    start = match.end()
    depth = 1
    index = start
    while index < len(source) and depth:
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
        index += 1
    if depth:
        raise AssertionError(f"function {name} has an unterminated body")
    return source[start:index - 1]


class SharedDisplayPowerTests(unittest.TestCase):
    def test_shared_display_power_suite(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "apple_agx_display_power_test"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-Wconversion", "-Wsign-conversion",
                "-fsanitize=address,undefined",
                "-I", str(SHARED / "include"),
                str(SHARED / "tests" / "apple_agx_display_power_test.c"),
                str(SHARED / "src" / "apple_agx_display_power.c"),
                str(SHARED / "src" / "apple_agx_scanout.c"),
                "-o", str(binary),
            ], check=True, cwd=ROOT)
            run = subprocess.run([str(binary)], cwd=ROOT, capture_output=True,
                                 text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("apple_agx_display_power_test: OK", run.stdout)

    def test_header_stays_freestanding_without_unions_or_machine_names(self):
        for name in ("apple_agx_display_power.h",):
            header = (SHARED / "include" / name).read_text()
            for hosted in ("stdbool.h", "stddef.h", "stdint.h"):
                self.assertNotIn(hosted, header)
            self.assertNotIn("union", header)
        for path in (SHARED / "include" / "apple_agx_display_power.h",
                     SHARED / "src" / "apple_agx_display_power.c",
                     RENDER / "src" / "display_power_windows.c"):
            text = path.read_text()
            self.assertNotRegex(text, r"(?i)j313|t8103", path.name)


class SetPowerStateTests(unittest.TestCase):
    def setUp(self):
        self.lifecycle = (RENDER / "src" / "lifecycle.c").read_text()
        self.glue = (RENDER / "src" / "display_power_windows.c").read_text()

    def test_adapter_case_is_unchanged_and_children_go_to_the_owner(self):
        body = function_body(self.lifecycle, "AdmissionDdiSetPowerState")
        dispatch = body.index("if (DeviceUid != DISPLAY_ADAPTER_HW_ID)")
        self.assertLess(dispatch, body.index("AdmissionDisplayPowerSetChild("))
        adapter = body[body.index("AdmissionDisplayPowerSetChild("):]
        adapter = adapter[adapter.index(";") + 1:]
        # The adapter path still only returns success.
        self.assertIn("return STATUS_SUCCESS;", adapter)
        self.assertNotIn("Scanout", adapter)
        self.assertNotIn("DisplayPower", adapter)

    def test_without_the_capability_every_child_call_succeeds(self):
        body = function_body(self.glue, "AdmissionDisplayPowerSetChild")
        self.assertIn("NTSTATUS status = STATUS_SUCCESS;", body)
        supported = body.index("if (power->Machine.Supported) {")
        refusal = body.index("status = STATUS_INVALID_PARAMETER;")
        self.assertLess(supported, refusal)
        unsupported = body[body.index("/* Recorded for the receipt; nothing is owed"):]
        unsupported = unsupported.split("AdmissionDisplayPowerSnapshot")[0]
        self.assertNotIn("Run(", unsupported)
        self.assertNotIn("Submit", unsupported)
        self.assertNotIn("status =", unsupported)
        # Only the enumerated child and D0..D3 are taken.
        self.assertIn("DeviceUid != ADMISSION_DISPLAY_CHILD_UID", body)
        self.assertIn("DevicePowerState < PowerDeviceD0", body)
        self.assertIn("DevicePowerState > PowerDeviceD3", body)
        self.assertIn("ChildRelations[0].ChildUid = 0;",
                      (RENDER / "src" / "display.c").read_text())
        header = (RENDER / "include" / "render_admission.h").read_text()
        self.assertIn("#define ADMISSION_DISPLAY_CHILD_UID 0u", header)

    def test_broker_commands_only_through_the_capability_and_the_gate(self):
        scanout = (RENDER / "src" / "scanout_windows.c").read_text()
        submit = function_body(scanout, "AdmissionScanoutDisplayPowerSubmit")
        self.assertIn("!AppleAgxScanoutDisplayPowerAdvertised(&runtime->Panel.Scanout)",
                      submit)
        # BLANK: the panel stops being visible, then DisplayDark, then the
        # gate, then the command.
        hide = submit.index("AppleAgxFixedPanelSetVisible(&runtime->Panel, 0u,")
        dark = submit.index("InterlockedExchange(&runtime->DisplayDark, 1);")
        gate = submit.index("AdmissionScanoutTakeGateWithin(")
        command = submit.index("AppleAgxScanoutQueueDisplayPower(")
        self.assertLess(hide, dark)
        self.assertLess(dark, gate)
        self.assertLess(gate, command)
        # A pending swap keeps the gate; anything else frees it.
        pending = submit.index("InterlockedExchange(&runtime->DisplayPowerPending, 1);")
        self.assertLess(pending, submit.index("InterlockedExchange(&runtime->PresentGate, 0);"))
        # The only callers of the broker command are this function.
        self.assertEqual(scanout.count("AppleAgxScanoutQueueDisplayPower("), 1)
        for name in ("lifecycle.c", "display.c", "callbacks.c",
                     "display_power_windows.c", "brightness_windows.c"):
            self.assertNotIn("AppleAgxScanoutQueueDisplayPower(",
                             (RENDER / "src" / name).read_text())


class FlipDeferralTests(unittest.TestCase):
    def setUp(self):
        self.scanout = (RENDER / "src" / "scanout_windows.c").read_text()

    def test_flips_to_a_dark_panel_take_the_hidden_source_deferral(self):
        present = function_body(self.scanout, "AdmissionScanoutQueuePresent")
        branch = present.index("if (!Context->SourceVisible ||\n"
                               "      InterlockedCompareExchange(&runtime->DisplayDark, 0, 0) != 0) {")
        self.assertLess(branch, present.index("InterlockedCompareExchange(&runtime->PresentGate, 1, 0)"))
        # The race where the panel went dark after that check is deferred too.
        self.assertIn("if (result == AppleAgxFixedPanelDeferred) {", present)
        deferred = function_body(self.scanout, "AdmissionScanoutQueueDeferred")
        self.assertIn("InterlockedCompareExchange(&runtime->DisplayDark, 0, 0) != 0", deferred)
        visible = function_body(self.scanout, "AdmissionScanoutSetVisible")
        self.assertIn("Visible && InterlockedCompareExchange(&runtime->DisplayDark", visible)
        mpo = function_body(self.scanout, "AdmissionScanoutMpoCommit")
        self.assertIn("InterlockedCompareExchange(&runtime->DisplayDark, 0, 0) != 0", mpo)

    def test_unblank_requeues_the_deferred_primary(self):
        show = function_body(self.scanout, "AdmissionScanoutDisplayPowerShow")
        lit = show.index("InterlockedExchange(&runtime->DisplayDark, 0)")
        self.assertLess(lit, show.index("APPLE_AGX_SCANOUT_TRUE"))
        self.assertLess(show.index("APPLE_AGX_SCANOUT_TRUE"),
                        show.index("AdmissionScanoutQueueDeferred(Context)"))
        seed = function_body(self.scanout, "AdmissionScanoutSeedResume")
        # A newer deferred flip wins over the resumed primary.
        self.assertIn("Runtime->Panel.DeferredValid ||", seed)

    def test_blank_latch_never_reports_a_flip(self):
        isr = function_body(self.scanout, "AdmissionScanoutProcessInterrupt")
        start = isr.index("&runtime->DisplayPowerPending, 0,")
        end = isr.index("} else if ((irq_status & APPLE_AGX_SCANOUT_IRQ_LATCHED)"
                        " != 0u &&\n        InterlockedCompareExchange(&runtime->PendingValid")
        branch = isr[start:end]
        self.assertIn("InterlockedExchange(&runtime->PresentGate, 0);", branch)
        self.assertIn("InterlockedExchange(&runtime->DisplayPowerLatchSeen, 1);", branch)
        self.assertIn("InterlockedExchange(&runtime->Slot1Shown, 0);", branch)
        for forbidden in ("AppleAgxVsyncLatch", "matched = ",
                          "DxgkCbNotifyInterrupt", "AdmissionMpoQueueCommit"):
            self.assertNotIn(forbidden, branch)
        stop = function_body(self.scanout, "AdmissionScanoutStop")
        self.assertIn("InterlockedCompareExchange(&runtime->DisplayPowerPending, 0, 0) != 0",
                      stop)


class VisibilityAndAcpiTests(unittest.TestCase):
    def setUp(self):
        self.display = (RENDER / "src" / "display.c").read_text()
        self.callbacks = (RENDER / "src" / "callbacks.c").read_text()
        self.glue = (RENDER / "src" / "display_power_windows.c").read_text()

    def test_visibility_feeds_the_machine_after_the_source_state(self):
        body = function_body(self.display, "AdmissionDdiSetVidPnSourceVisibility")
        self.assertLess(body.index("context->SourceVisible = "),
                        body.index("AdmissionDisplayPowerVisibility(context, context->SourceVisible);"))
        hook = function_body(self.glue, "AdmissionDisplayPowerVisibility")
        unsupported = hook[hook.index("} else {"):]
        self.assertNotIn("Run(", unsupported.split("AdmissionDisplayPowerSnapshot")[0])

    def test_lid_is_recorded_and_accepted_only_with_the_capability(self):
        ddi = function_body(self.callbacks, "AdmissionDdiNotifyAcpiEvent")
        self.assertIn("AdmissionDisplayPowerAcpiEvent(", ddi)
        body = function_body(self.glue, "AdmissionDisplayPowerAcpiEvent")
        self.assertLess(body.index("*AcpiFlags = 0;"),
                        body.index("return STATUS_NOT_SUPPORTED;"))
        self.assertIn("EventType == DxgkPowerStateEvent", body)
        self.assertIn("Event == PO_CB_LID_SWITCH_STATE", body)
        self.assertIn("accepted = lid && power->Machine.Supported ? TRUE : FALSE;", body)
        self.assertIn("return accepted ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED;", body)
        self.assertNotIn("SetMonitor", body)
        if (WINSDK / "km" / "wdm.h").exists():
            self.assertIn("#define PO_CB_LID_SWITCH_STATE          4",
                          (WINSDK / "km" / "wdm.h").read_text(errors="replace"))
        if (WDK / "dispmprt.h").exists():
            self.assertIn("DxgkPowerStateEvent",
                          (WDK / "dispmprt.h").read_text(errors="replace"))


class ReceiptAndProjectTests(unittest.TestCase):
    def test_receipt_layout_and_publication(self):
        receipts = (RENDER / "src" / "receipts.c").read_text()
        self.assertIn("C_ASSERT(sizeof(ADMISSION_DISPLAY_POWER_EVENT) == 24);", receipts)
        self.assertIn("C_ASSERT(sizeof(ADMISSION_DISPLAY_POWER_RECEIPT) == 864);", receipts)
        record = function_body(receipts, "AdmissionRecordDisplayPower")
        self.assertIn('L"Wom1DisplayPower"', record)
        self.assertIn("KeGetCurrentIrql() != PASSIVE_LEVEL", record)
        header = (RENDER / "include" / "render_admission.h").read_text()
        self.assertIn("ADMISSION_DISPLAY_POWER DisplayPower;", header)
        lifecycle = (RENDER / "src" / "lifecycle.c").read_text()
        self.assertIn("AdmissionDisplayPowerInitialize(context);", lifecycle)

    def test_project_builds_the_new_sources(self):
        project = (RENDER / "AppleAgxRenderAdmission.vcxproj").read_text()
        self.assertIn('<ClCompile Include="src\\display_power_windows.c" />', project)
        self.assertIn(r'..\shared\src\apple_agx_display_power.c', project)
        self.assertIn(r'..\shared\include\apple_agx_display_power.h', project)

    def test_new_kmd_code_has_no_nameless_unions(self):
        glue = (RENDER / "src" / "display_power_windows.c").read_text()
        self.assertNotIn("union", glue)


if __name__ == "__main__":
    unittest.main()
