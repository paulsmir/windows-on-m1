"""Arrival wake in-boot re-read (measurement plumbing for KIT-ARW; gate Wom1ArrivalWakeLive=1, default absent = read once).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
KIT-ARW flips the kill switch Wom1JobArrivalWake between arms of ONE boot (architect 2026-12-06, option B). With the gate value
Wom1ArrivalWakeLive=1 the worker re-reads the switch at most once a second, at a worker-idle boundary. Checked:
  R1 a re-read is due only with the gate set, the worker idle (no job polled), no successor bound and no arrival wake pending,
     and at least 1 s after the last read (throttle);
  R2 a failed read keeps the last value; an absent value means on (the switch's default); a present value is on unless 0;
  R3 a flip in either direction clears a pending arrival flag and the once-latch (no wake carried across a flip);
  R4 without the gate the switch is read once (standing behaviour unchanged);
  W  the KMD calls the decision at the worker-finished boundary and reads the gate once at start.
A planted false check must fail (also under -DNDEBUG).
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RA = ROOT / "drivers/apple-agx/render-admission"
INCLUDE = RA / "include"
SOURCE = RA / "src/render_job_ahead.c"
WORKER = RA / "src/backend_platform_windows.c"

PROGRAM = r'''
#include <stdio.h>
#include <string.h>
#include "render_job_ahead.h"
#define CHECK(c) do { if (!(c)) { printf("CHECK_FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)
static ADMISSION_JOB_AHEAD_REREAD base(void) {
  ADMISSION_JOB_AHEAD_REREAD r; memset(&r, 0, sizeof(r));
  r.Live = 1u; r.NowUs = 5000000ull; r.LastReadUs = 3000000ull; return r;
}
int main(void) {
  ADMISSION_JOB_AHEAD_REREAD r;
  ADMISSION_JOB_AHEAD_ARRIVAL_SWITCH s;
  r = base(); CHECK(AdmissionJobAheadArrivalRereadDue(&r) == 1u);
  r = base(); r.Live = 0u; CHECK(AdmissionJobAheadArrivalRereadDue(&r) == 0u);              /* R4 */
  r = base(); r.WorkerBusy = 1u; CHECK(AdmissionJobAheadArrivalRereadDue(&r) == 0u);
  r = base(); r.SuccessorBound = 1u; CHECK(AdmissionJobAheadArrivalRereadDue(&r) == 0u);
  r = base(); r.WakePending = 1u; CHECK(AdmissionJobAheadArrivalRereadDue(&r) == 0u);
  r = base(); r.LastReadUs = r.NowUs - 999999ull; CHECK(AdmissionJobAheadArrivalRereadDue(&r) == 0u);   /* throttle */
  r = base(); r.LastReadUs = r.NowUs - 1000000ull; CHECK(AdmissionJobAheadArrivalRereadDue(&r) == 1u);
  r = base(); r.LastReadUs = 0ull; r.NowUs = 10ull; CHECK(AdmissionJobAheadArrivalRereadDue(&r) == 1u);  /* first read */
  CHECK(AdmissionJobAheadArrivalRereadDue(NULL) == 0u);
  /* R2 */
  CHECK(AdmissionJobAheadArrivalApply(1u, ADMISSION_JOB_AHEAD_READ_FAILED, 0u) == 1u);
  CHECK(AdmissionJobAheadArrivalApply(0u, ADMISSION_JOB_AHEAD_READ_FAILED, 1u) == 0u);
  CHECK(AdmissionJobAheadArrivalApply(0u, ADMISSION_JOB_AHEAD_READ_ABSENT, 0u) == 1u);
  CHECK(AdmissionJobAheadArrivalApply(1u, ADMISSION_JOB_AHEAD_READ_PRESENT, 0u) == 0u);
  CHECK(AdmissionJobAheadArrivalApply(0u, ADMISSION_JOB_AHEAD_READ_PRESENT, 7u) == 1u);
  /* R3 */
  memset(&s, 0, sizeof(s)); s.Enabled = 1u; s.WakePending = 1u; s.WokenFence = 42u;
  AdmissionJobAheadArrivalSwitchSet(&s, 0u); CHECK(s.Enabled == 0u && s.WakePending == 0u && s.WokenFence == 0u);
  s.WakePending = 1u; s.WokenFence = 43u;
  AdmissionJobAheadArrivalSwitchSet(&s, 1u); CHECK(s.Enabled == 1u && s.WakePending == 0u && s.WokenFence == 0u);
  s.WakePending = 1u; s.WokenFence = 44u;
  AdmissionJobAheadArrivalSwitchSet(&s, 1u); CHECK(s.WakePending == 1u && s.WokenFence == 44u);   /* no flip: untouched */
  AdmissionJobAheadArrivalSwitchSet(NULL, 1u);
  printf("REREAD_OK\n");
  return 0;
}
'''


def build_and_run(prog, extra=()):
    with tempfile.TemporaryDirectory() as d:
        c = os.path.join(d, "m.c"); exe = os.path.join(d, "m")
        Path(c).write_text(prog)
        r = subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror", *extra, "-I", str(INCLUDE), c, str(SOURCE),
                            "-o", exe], capture_output=True, text=True)
        if r.returncode != 0:
            return None, r.stdout + r.stderr
        r = subprocess.run([exe], capture_output=True, text=True)
        return r.returncode, r.stdout + r.stderr


class ArrivalReread(unittest.TestCase):
    def test_state_machine(self):
        rc, out = build_and_run(PROGRAM)
        self.assertEqual(rc, 0, out)
        self.assertIn("REREAD_OK", out)

    def test_planted_false_check_fails(self):
        prog = PROGRAM.replace("CHECK(AdmissionJobAheadArrivalRereadDue(NULL) == 0u);",
                               "CHECK(AdmissionJobAheadArrivalRereadDue(NULL) == 9u);")
        self.assertNotEqual(prog, PROGRAM)
        rc, out = build_and_run(prog, ("-DNDEBUG",))
        self.assertIsNotNone(rc, out)
        self.assertNotEqual(rc, 0, out)
        self.assertIn("CHECK_FAIL", out)

    def test_wiring(self):
        w = WORKER.read_text(errors="replace")
        self.assertIn('AdmissionPlatformSwitchEnabled(Context, L"Wom1ArrivalWakeLive")', w)
        i = w.index("static VOID AdmissionPlatformWorkerFinished(")
        body = w[i:i + 2500]
        self.assertIn("AdmissionArrivalWakeRereadWindows(Runtime)", body)
        j = w.index("static VOID AdmissionArrivalWakeRereadWindows(ADMISSION_PLATFORM_RUNTIME *Runtime) {")
        rr = w[j:j + 3000]
        self.assertIn("AdmissionJobAheadArrivalRereadDue(&due)", rr)
        self.assertIn("AdmissionJobAheadArrivalApply(", rr)
        self.assertIn("KeGetCurrentIrql() != PASSIVE_LEVEL", rr)


if __name__ == "__main__":
    unittest.main()
