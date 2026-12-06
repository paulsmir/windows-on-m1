"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The arrival wake is promoted to the standing class (EXP3123 KEEP); its KIT-ARW measurement plumbing is not. The
Wom1ArrivalWake receipt export (a ~1 ms registry write on the job worker at most every 2 s) and the in-boot re-read
(Wom1ArrivalWakeLive) must be compiled only under APPLE_AGX_ARRIVAL_WAKE_MEASURE, which no standing recipe sets,
while the wake decision and its default-on switch stay unconditional in the job-ahead build. A planted call outside
the guard must be caught by the same checker.
"""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "drivers/apple-agx/render-admission/src/backend_platform_windows.c"
GUARD = "#if ADMISSION_ARRIVAL_MEASURE_BUILD"
MEASURE = ("AdmissionArrivalWakeExportWindows", "AdmissionArrivalWakeRereadWindows", "AdmissionPlatformSwitchRead",
           'L"Wom1ArrivalWakeLive"', 'L"Wom1ArrivalWake"')


def unguarded(text):
    """Lines that mention a measurement name outside an ADMISSION_ARRIVAL_MEASURE_BUILD block."""
    bad, stack = [], []
    for n, line in enumerate(text.splitlines(), 1):
        t = line.strip()
        if t.startswith("#if"):
            stack.append(t.startswith(GUARD))
        elif t.startswith("#else") or t.startswith("#elif"):
            if stack:
                stack[-1] = False
        elif t.startswith("#endif"):
            if stack:
                stack.pop()
        elif any(m in line for m in MEASURE) and not any(stack):
            if not t.startswith("*") and not t.startswith("/*"):
                bad.append(n)
    return bad


class ArrivalMeasureClass(unittest.TestCase):
    def setUp(self):
        self.text = SRC.read_text(errors="replace")

    def test_guard_definition(self):
        self.assertIn("#if ADMISSION_JOB_AHEAD_BUILD && defined(APPLE_AGX_ARRIVAL_WAKE_MEASURE)\n"
                      "#define ADMISSION_ARRIVAL_MEASURE_BUILD 1\n#else\n#define ADMISSION_ARRIVAL_MEASURE_BUILD 0",
                      self.text)

    def test_measurement_plumbing_is_guarded(self):
        self.assertEqual(unguarded(self.text), [])
        self.assertIn("#else\n  runtime->ArrivalLive = FALSE;\n#endif", self.text)

    def test_wake_stays_standing(self):
        self.assertIn('L"Wom1JobArrivalWake"', self.text)
        arrival = self.text[self.text.index("VOID AdmissionPlatformRuntimeArrival("):]
        arrival = arrival[:arrival.index("\n}\n")]
        self.assertNotIn("ADMISSION_ARRIVAL_MEASURE_BUILD", arrival)
        self.assertIn("AdmissionJobAheadArrivalWake(&arrival)", arrival)

    def test_no_recipe_defines_the_measure_switch(self):
        hits = []
        for p in list((ROOT / "drivers").rglob("*.vcxproj")) + list((ROOT / "drivers").rglob("*.props")) + \
                list((ROOT / "tools").rglob("*.ps1")):
            if "APPLE_AGX_ARRIVAL_WAKE_MEASURE" in p.read_text(errors="replace"):
                hits.append(str(p))
        self.assertEqual(hits, [])

    def test_planted_unguarded_call_is_caught(self):
        planted = self.text.replace("  AdmissionPlatformWorkerFinished(runtime);\n}",
                                    "  AdmissionArrivalWakeExportWindows(runtime);\n  AdmissionPlatformWorkerFinished(runtime);\n}", 1)
        self.assertNotEqual(planted, self.text)
        self.assertNotEqual(unguarded(planted), [])


if __name__ == "__main__":
    unittest.main()
