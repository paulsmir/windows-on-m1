"""C6 steps 1-3: the per-display structure of the KMD.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
A display field left on (or put back onto) the adapter is silently shared by
every display once a second one exists; a code path that indexes Display[0]
or compares an id with 0 hides the same defect.  The binding helpers must
give the identity binding for every display count up to the compile-time
maximum.  The single-panel behaviour itself is pinned by the rc106 fake
VidPN manager and the vsync replay tests.
"""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / "drivers/apple-agx/render-admission"
PER_DISPLAY = ("ScanoutRuntime", "DisplayActive", "SourceVisible", "CommittedWidth",
               "CommittedHeight", "CommittedStride", "CommittedFormat", "CommittedScaling",
               "MpoHold", "MpoHoldNext", "MpoHoldLock", "MpoCommitDpc", "MpoHoldFirstQpc",
               "MpoDeadlineTimer", "MpoDeadlineArmed", "MpoLastVsyncQpc", "MpoPhase",
               "MpoPeriodQpc", "MpoLeadQpc", "MpoNoLatchRun")


def struct_body(header, name):
    start = header.index("typedef struct _%s {" % name)
    end = header.index("} %s;" % name, start)
    return header[start:end]


class C6DisplaySet(unittest.TestCase):
    def test_binding_helpers(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "display_topology_test"
            subprocess.run([os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-Wconversion", "-Wsign-conversion", "-pedantic", "-fsanitize=address,undefined",
                            "-I", str(DRIVER / "include"), str(DRIVER / "tests/display_topology_test.c"),
                            str(DRIVER / "src/display_topology.c"), "-o", str(binary)], cwd=ROOT, check=True)
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("display_topology_test: OK", run.stdout)

    def test_vsync_period_is_a_run_time_value(self):
        """Step 2: the panel rate set at run time reproduces the constant-rate
        periods and deadlines exactly; other rates give their own grid."""
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "display_vsync_rate_test"
            subprocess.run([os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-I", str(ROOT / "drivers/apple-agx/shared/include"),
                            str(DRIVER / "tests/display_vsync_rate_test.c"), "-o", str(binary)],
                           cwd=ROOT, check=True)
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("display_vsync_rate_test: OK", run.stdout)

    def test_modes_and_rate_come_from_the_display_provider(self):
        display = (DRIVER / "src/display.c").read_text()
        self.assertNotIn("APPLE_AGX_SCANOUT_J313", display[:display.index("AdmissionDdiSetVidPnSourceAddress(")])
        self.assertNotIn("AdmissionScanoutSourceModeAt(", display)
        self.assertNotIn("AdmissionScanoutResolveScaling(", display)
        self.assertNotIn("266630000", display)
        scanout = (DRIVER / "src/scanout_windows.c").read_text()
        self.assertIn("AppleAgxVsyncSetRate(&runtime->Timeline, display->VsyncRateNumerator,", scanout)
        self.assertNotIn("RateNumerator = APPLE_AGX_VSYNC_RATE_NUMERATOR", scanout)
        mpo = (DRIVER / "src/mpo_windows.c").read_text()
        self.assertNotIn("APPLE_AGX_VSYNC_RATE_NUMERATOR", mpo)

    def test_ids_are_resolved_through_the_binding(self):
        """Step 3: no display DDI compares a source, target or child id with 0."""
        for name in ("display.c", "mpo_windows.c", "allocation_windows.c", "scanout_windows.c"):
            text = (DRIVER / "src" / name).read_text()
            self.assertIsNone(re.search(r"(VidPnSourceId|VidPnTargetId|VideoPresentTargetId|ChildUid|TargetId)"
                                        r"\s*[!=]=\s*0u?\b", text), name)

    def test_display_state_lives_only_in_the_display(self):
        header = (DRIVER / "include/render_admission.h").read_text()
        display = struct_body(header, "ADMISSION_DISPLAY")
        adapter = struct_body(header, "ADMISSION_CONTEXT")
        for field in PER_DISPLAY:
            self.assertRegex(display, r"\b%s\b" % field)
            self.assertNotRegex(adapter, r"[ ,]%s(\[|;|,)" % field, field)
        self.assertIn("ADMISSION_DISPLAY Display[ADMISSION_MAX_DISPLAYS];", adapter)
        self.assertIn("ADMISSION_DISPLAY_BINDING Binding;", adapter)
        topology = (DRIVER / "include/display_topology.h").read_text()
        self.assertRegex(topology, r"#define ADMISSION_MAX_DISPLAYS ([4-9]|[1-9]\d+)u")
        self.assertIn("unsigned int SourceToTarget[ADMISSION_MAX_DISPLAYS];", topology)

    def test_sources_reach_displays_only_through_the_accessors(self):
        fields = "|".join(PER_DISPLAY)
        for path in sorted((DRIVER / "src").glob("*.c")):
            text = path.read_text(errors="ignore")
            self.assertNotRegex(text, r"\bDisplay\[0", path.name)
            self.assertIsNone(re.search(r"\b[Cc]ontext->(%s)\b|\b[Aa]dapter->(%s)\b" % (fields, fields), text),
                              path.name)
        project = (DRIVER / "AppleAgxRenderAdmission.vcxproj").read_text()
        self.assertIn('<ClCompile Include="src\\display_topology.c" />', project)
        self.assertIn('<ClCompile Include="src\\display_fixed_panel.c" />', project)
        lifecycle = (DRIVER / "src/lifecycle.c").read_text()
        self.assertIn("AdmissionDisplayInitialize(context, ADMISSION_BROKER_PAGE_DISPLAYS);", lifecycle)


if __name__ == "__main__":
    unittest.main()
