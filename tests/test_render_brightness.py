"""C1: panel brightness through DxgkDdiQueryInterface (design
investigation/analysis/COMPLETENESS-C1-brightness.md).

WHAT REAL BUG OR INVARIANT THESE TESTS CATCH: an interface handed to
dxgkrnl without CAP_BRIGHTNESS, before StartDevice, with a Size/Version
other than the pinned WDK's, or for BRIGHTNESS_3; a GUID that differs from
dispmprt.h; a QueryInterface request missing from the receipt; a 0 % level
that turns the backlight off; callbacks that run after StopDevice; a
non-monotonic slider and lost/duplicated requests under BUSY (host suite
drivers/apple-agx/shared/tests/apple_agx_brightness_test.c).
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


class QueryInterfaceReceiptTests(unittest.TestCase):
    def setUp(self):
        self.callbacks = (RENDER / "src" / "callbacks.c").read_text()
        self.receipts = (RENDER / "src" / "receipts.c").read_text()
        self.header = (RENDER / "include" / "render_admission.h").read_text()

    def test_every_request_is_recorded_with_the_answered_status(self):
        body = function_body(self.callbacks, "AdmissionDdiQueryInterface")
        self.assertIn("AdmissionRecordQueryInterface(", body)
        self.assertNotIn("FAIL2(AdmissionDdiQueryInterface", self.callbacks)
        record = function_body(self.receipts, "AdmissionRecordQueryInterface")
        # Counted before any early return; GUID copied only when present.
        self.assertLess(record.index("InterlockedIncrement(&receipt->Calls)"),
                        record.index("KeGetCurrentIrql() != PASSIVE_LEVEL"))
        self.assertIn("Query->InterfaceType != NULL", record)
        self.assertIn('L"Wom1QueryInterface"', record)
        self.assertIn("C_ASSERT(sizeof(ADMISSION_QUERY_INTERFACE_RECEIPT) == 536)",
                      self.receipts)
        self.assertIn("ADMISSION_QUERY_INTERFACE_RECEIPT QueryInterfaceReceipt;",
                      self.header)

    def test_answer_comes_only_from_the_brightness_owner(self):
        body = function_body(self.callbacks, "AdmissionDdiQueryInterface")
        self.assertIn("AdmissionBrightnessQueryInterface(context, QueryInterface)",
                      body)
        self.assertLess(body.index("AdmissionBrightnessQueryInterface("),
                        body.index("AdmissionRecordQueryInterface("))
        self.assertNotIn("->Interface", body)


class BrightnessInterfaceTests(unittest.TestCase):
    def setUp(self):
        self.source = (RENDER / "src" / "brightness_windows.c").read_text()
        self.scanout = (RENDER / "src" / "scanout_windows.c").read_text()

    def test_guids_match_the_pinned_wdk(self):
        if not (WDK / "dispmprt.h").exists():
            self.skipTest("pinned WDK reference not linked")
        header = (WDK / "dispmprt.h").read_text(errors="replace")

        def wdk(name):
            m = re.search(rf"DEFINE_GUID\({name},\s*([^)]*)\)", header)
            self.assertIsNotNone(m, name)
            return [int(v, 16) for v in m.group(1).replace(" ", "").split(",")]

        def ours(name):
            m = re.search(rf"static const GUID {name} = \{{\s*([^;]*)\}};",
                          self.source, re.S)
            self.assertIsNotNone(m, name)
            return [int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]+",
                                                   m.group(1))]

        self.assertEqual(ours("AdmissionGuidBrightness"),
                         wdk("GUID_DEVINTERFACE_BRIGHTNESS"))
        self.assertEqual(ours("AdmissionGuidBrightness2"),
                         wdk("GUID_DEVINTERFACE_BRIGHTNESS_2"))
        self.assertEqual(ours("AdmissionGuidBrightness3"),
                         wdk("GUID_DEVINTERFACE_BRIGHTNESS_3"))

    def test_query_is_gated_exact_and_v3_is_refused(self):
        query = function_body(self.source, "AdmissionBrightnessQueryInterface")
        self.assertIn("size = (USHORT)sizeof(DXGK_BRIGHTNESS_INTERFACE);", query)
        self.assertIn("size = (USHORT)sizeof(DXGK_BRIGHTNESS_INTERFACE_2);",
                      query)
        self.assertIn("Query->Size != size", query)
        self.assertIn("Query->Version != version", query)
        # The interface is filled only after the bind succeeded.
        self.assertLess(query.index("AdmissionBrightnessBind(Context)"),
                        query.index("v1->Context = Context"))
        self.assertNotIn("DXGK_BRIGHTNESS_INTERFACE_3", query)
        bind = function_body(self.source, "AdmissionBrightnessBind")
        self.assertIn("if (!Context->Started)", bind)
        # Off by default: the switch is asked before the broker is.
        self.assertLess(bind.index("&brightness->Enabled, 0, 0) == 0"),
                        bind.index("AdmissionScanoutBrightnessInfo("))
        self.assertIn('AdmissionDeviceDword(Context, L"Wom1Brightness", 0u) == 1u',
                      self.scanout)
        self.assertIn("AdmissionScanoutBrightnessInfo(Context, &info)", bind)
        info = function_body(self.scanout, "AdmissionScanoutBrightnessInfo")
        self.assertLess(info.index("AppleAgxScanoutBrightnessAdvertised"),
                        info.index("AppleAgxScanoutReadBrightness"))

    def test_callbacks_fail_closed_after_stop(self):
        for name in ("AdmissionBrightnessGetPossible", "AdmissionBrightnessSet",
                     "AdmissionBrightnessGet", "AdmissionBrightnessGetCaps",
                     "AdmissionBrightnessSetState",
                     "AdmissionBrightnessSetOptimization",
                     "AdmissionBrightnessDpc"):
            body = function_body(self.source, name)
            self.assertIn("AdmissionBrightnessEnter(", body, name)
            self.assertIn("AdmissionBrightnessLeave(", body, name)
        stop = function_body(self.source, "AdmissionBrightnessStop")
        self.assertLess(stop.index("InterlockedExchange(&brightness->Exposed, 0)"),
                        stop.index("ExWaitForRundownProtectionRelease"))
        scanout_stop = function_body(self.scanout, "AdmissionScanoutStop")
        self.assertLess(scanout_stop.index("AdmissionBrightnessStop(Context)"),
                        scanout_stop.index("Context->ScanoutRuntime;"))

    def test_caps_are_truthful_zero(self):
        caps = function_body(self.source, "AdmissionBrightnessGetCaps")
        self.assertIn("Caps->Value = 0u;", caps)
        state = function_body(self.source, "AdmissionBrightnessSetState")
        self.assertIn("State->Value == 0u ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED",
                      state)

    def test_brightness_swap_never_reports_a_flip(self):
        isr = function_body(self.scanout, "AdmissionScanoutProcessInterrupt")
        branch = isr[isr.index("&runtime->BrightnessPending, 0, 0) != 0"):
                     isr.index("} else if ((irq_status & APPLE_AGX_SCANOUT_IRQ_LATCHED)"
                               " != 0u &&\n        InterlockedCompareExchange(&runtime->PendingValid")]
        self.assertIn("InterlockedExchange(&runtime->PresentGate, 0);", branch)
        self.assertNotIn("AppleAgxVsyncLatch", branch)
        self.assertNotIn("matched = ", branch)
        submit = function_body(self.scanout, "AdmissionScanoutBrightnessSubmitLocked")
        self.assertLess(submit.index("InterlockedCompareExchange(&runtime->PresentGate, 1, 0)"),
                        submit.index("AppleAgxScanoutQueueSetBrightness"))

    def test_project_builds_the_new_sources(self):
        project = (RENDER / "AppleAgxRenderAdmission.vcxproj").read_text()
        self.assertIn('<ClCompile Include="src\\brightness_windows.c" />', project)
        self.assertIn(r'..\shared\src\apple_agx_brightness.c', project)

    def test_shared_brightness_suite(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "apple_agx_brightness_test"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-Wconversion", "-Wsign-conversion",
                "-fsanitize=address,undefined",
                "-I", str(SHARED / "include"),
                str(SHARED / "tests" / "apple_agx_brightness_test.c"),
                str(SHARED / "src" / "apple_agx_brightness.c"),
                str(SHARED / "src" / "apple_agx_scanout.c"),
                "-o", str(binary),
            ], check=True, cwd=ROOT)
            run = subprocess.run([str(binary)], cwd=ROOT, capture_output=True,
                                 text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("apple_agx_brightness_test: OK", run.stdout)

    def test_headers_stay_freestanding_without_unions(self):
        for name in ("apple_agx_brightness.h", "apple_agx_scanout.h"):
            header = (SHARED / "include" / name).read_text()
            for hosted in ("stdbool.h", "stddef.h", "stdint.h"):
                self.assertNotIn(hosted, header)
            self.assertNotIn("union", header)


if __name__ == "__main__":
    unittest.main()
