"""Arrival wake (device value Wom1JobArrivalWake, default on; REG_DWORD 0 turns it off) -- host model.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
EXP3112 (GravityMark HD, standing 3047, benchmark seconds 14-84): render R7 is prebound behind compute C6 in only 4.4 % of
frames and starts 0.32 ms after C6's end, against 0.05 ms for R1 / R3 / R5, which are prebound behind their compute. Every
render reaches the KMD 0.03-0.11 ms after its compute starts; C6 runs 0.70 ms, the others 2.2-6.2 ms. A submission that
arrives while the worker polls a running job does not wake it (AdmissionPlatformRuntimeSubmit wakes only an idle worker,
WorkScheduled 0 -> 1). The worker sees the new head only at its next poll wake: sleeps are capped at 250 us while nothing is
bound, but they ran 220 us late on average (Wom1JobPoll). With a ~0.17 ms bind, a short predecessor ends first, and the
successor is bound at completion instead (EXP3112: +0.185 ms after completion-seen against +0.015 when prebound).
The fix: when a G4 submission is queued as the pending head and the scheduler's next fence, while the worker polls a running
job with no bound successor, set the worker's poll event once for that head (AdmissionJobAheadArrivalWake). This test checks:
  D  the decision table (wake once; never when a successor is bound, the head is not the next fence or not Queued, the head
     is the running job, the worker is idle (the 0 -> 1 path is unchanged), or the switch is off);
  M  a poll-schedule model of the worker: with the wake every successor that arrives at least bind time before its
     predecessor's end is bound while the predecessor runs; without it a 0.70 ms predecessor loses most of them (the
     EXP3112 shape); the model has no kick: the depth-two kick decision is outside the wake (standing runs it ON via
     Depth2General; see test_render_job_arrival_kick_separation); at most one wake per pending
     successor, and a policy without the once-latch is caught (planted false check);
  W  the KMD wiring: the decision is called at the arrival site, the poll sleep consumes an arrival flag after
     KeClearEvent (no lost wake), the switch is read as default on, and the explicit Wom1JobDepth2Kick switch read is
     unchanged (Depth2General still forces the kick on in standing; correction 2026-12-06).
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
G3 = RA / "src/gpuva_g3_windows.c"
ADMISSION_H = INCLUDE / "render_admission.h"

PROGRAM = r'''
#include <stdio.h>
#include <string.h>
#include "render_job_ahead.h"

#define CHECK(c) do { if (!(c)) { printf("CHECK_FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)

static ADMISSION_JOB_AHEAD_ARRIVAL base(void) {
  ADMISSION_JOB_AHEAD_ARRIVAL a;
  memset(&a, 0, sizeof(a));
  a.Enabled = 1u; a.WorkerPolling = 1u; a.RunningFence = 10u; a.SuccessorBound = 0u;
  a.HeadFence = 11u; a.HeadState = ADMISSION_JOB_AHEAD_PENDING_QUEUED; a.QueuedFence = 11u; a.WokenFence = 0u;
  return a;
}

/* ---- D: decision table ---- */
static int table(void) {
  ADMISSION_JOB_AHEAD_ARRIVAL a;
  a = base(); CHECK(AdmissionJobAheadArrivalWake(&a) == 1u);
  a = base(); a.WokenFence = 11u; CHECK(AdmissionJobAheadArrivalWake(&a) == 0u);       /* once per head */
  a = base(); a.WokenFence = 9u; CHECK(AdmissionJobAheadArrivalWake(&a) == 1u);        /* an older latch does not hold */
  a = base(); a.SuccessorBound = 1u; CHECK(AdmissionJobAheadArrivalWake(&a) == 0u);
  a = base(); a.QueuedFence = 12u; CHECK(AdmissionJobAheadArrivalWake(&a) == 0u);      /* a CPU / paging packet first */
  a = base(); a.QueuedFence = 0u; CHECK(AdmissionJobAheadArrivalWake(&a) == 0u);
  a = base(); a.HeadState = ADMISSION_JOB_AHEAD_PENDING_PREBOUND; CHECK(AdmissionJobAheadArrivalWake(&a) == 0u);
  a = base(); a.HeadState = ADMISSION_JOB_AHEAD_PENDING_DROPPED; CHECK(AdmissionJobAheadArrivalWake(&a) == 0u);
  a = base(); a.WorkerPolling = 0u; CHECK(AdmissionJobAheadArrivalWake(&a) == 0u);     /* idle: the 0 -> 1 path wakes it */
  a = base(); a.RunningFence = 0u; CHECK(AdmissionJobAheadArrivalWake(&a) == 0u);
  a = base(); a.HeadFence = 10u; a.QueuedFence = 10u; CHECK(AdmissionJobAheadArrivalWake(&a) == 0u);
  a = base(); a.HeadFence = 0u; a.QueuedFence = 0u; CHECK(AdmissionJobAheadArrivalWake(&a) == 0u);
  a = base(); a.Enabled = 0u; CHECK(AdmissionJobAheadArrivalWake(&a) == 0u);
  CHECK(AdmissionJobAheadArrivalWake(NULL) == 0u);
  printf("TABLE_OK\n");
  return 0;
}

/* ---- M: poll-schedule model (microseconds) ----
 * One predecessor job of duration D starts at 0; its successor arrives at A (the KMD's submit). At each wake the worker tries
 * the prebind (BIND us, synchronous in the wake), then waits STEP us while nothing is bound and to the predicted end once
 * bound; every wait ends LATE us after its request unless the event wakes it first (the completion doorbell ends the job's
 * poll at D). STEP: the standing path is the IRQ wait (Wom1IrqCompletion armed): AdmissionJobPollPlan spins on a short job
 * whose learned slack (the largest of the last 8 lateness samples) leaves no sleep, and a spin becomes a bounded wait of
 * ADMISSION_IRQ_SPIN_WAIT_US = 500; without a large slack it sleeps at most the rc90 cap, 250. The successor is kicked only
 * after the predecessor's completion in this model (the model has no kick path; the real kick needs a prebind first). policy: 0 no arrival wake (today), 1 the decision, 2 planted false: wake
 * on every arrival call, no latch. */
#define BIND 170ull
typedef struct { unsigned wakes, kicks_before_end, bound_before_end; } outcome;
static outcome run(unsigned long long D, unsigned long long A, unsigned long long LATE, int policy, unsigned dups,
                   unsigned long long STEP) {
  outcome o = {0u, 0u, 0u};
  unsigned long long t = 0ull, bound_at = 0ull;
  int arrived = 0, bound = 0;
  unsigned woken = 0u, r;
  while (t < D) {
    unsigned long long wake;
    if (arrived && !bound) { bound = 1; t += BIND; bound_at = t; }
    if (t >= D) break;
    wake = t + (bound ? (D - t) : STEP) + LATE;
    if (!arrived && A >= t && A < wake) {
      int event = 0;
      arrived = 1;
      for (r = 0u; r <= dups; ++r) {     /* dups: further arrival calls for the same head (e.g. a resubmission) */
        ADMISSION_JOB_AHEAD_ARRIVAL a;
        memset(&a, 0, sizeof(a));
        a.Enabled = policy != 0; a.WorkerPolling = 1u; a.RunningFence = 10u; a.SuccessorBound = (unsigned)bound;
        a.HeadFence = 11u; a.HeadState = ADMISSION_JOB_AHEAD_PENDING_QUEUED; a.QueuedFence = 11u; a.WokenFence = woken;
        if (policy == 1 && AdmissionJobAheadArrivalWake(&a)) { woken = 11u; ++o.wakes; event = 1; }
        if (policy == 2) { ++o.wakes; event = 1; }
      }
      if (event) wake = A;
    }
    t = wake;
  }
  o.bound_before_end = bound && bound_at <= D ? 1u : 0u;
  return o;
}

static int model(void) {
  /* EXP3112 shape: C6 0.70 ms, R7 arrives 0.03-0.11 ms after C6 starts; timer lateness 0..440 us (mean 220). */
  static const unsigned long long arrive[] = {30ull, 50ull, 70ull, 110ull};
  static const unsigned long long late[] = {0ull, 110ull, 220ull, 330ull, 440ull};
  static const unsigned long long step[] = {500ull, 250ull};
  unsigned i, j, k, today = 0u, fixed = 0u, n = 0u;
  for (k = 0u; k < 2u; ++k) for (i = 0u; i < 4u; ++i) for (j = 0u; j < 5u; ++j) {
    outcome o0 = run(700ull, arrive[i], late[j], 0, 0u, step[k]);
    outcome o1 = run(700ull, arrive[i], late[j], 1, 0u, step[k]);
    outcome o3 = run(700ull, arrive[i], late[j], 1, 3u, step[k]);
    outcome op = run(700ull, arrive[i], late[j], 2, 3u, step[k]);
    ++n; fixed += o1.bound_before_end;
    if (k == 0u) today += o0.bound_before_end;
    CHECK(o1.bound_before_end == 1u);                            /* arrival + bind < 700: always bound with the wake */
    CHECK(o0.wakes == 0u && o1.wakes == 1u && o3.wakes == 1u);   /* at most one wake per pending successor */
    CHECK(op.wakes > 1u);                                        /* planted false check: the no-latch policy is caught */
    CHECK(o0.kicks_before_end == 0u && o1.kicks_before_end == 0u);   /* the model has no kick path */
  }
  CHECK(fixed == n);
  /* the standing IRQ-wait path without the wake: bound in time only when the 500 us wait ends early enough
   * (LATE = 0 here; EXP3112: 4.4 % of frames) */
  CHECK(today * 4u <= n / 2u);
  for (k = 0u; k < 2u; ++k) for (i = 0u; i < 4u; ++i) for (j = 0u; j < 5u; ++j) {   /* a 2.2 ms predecessor (C4) */
    CHECK(run(2200ull, arrive[i], late[j], 0, 0u, step[k]).bound_before_end == 1u);
    CHECK(run(2200ull, arrive[i], late[j], 1, 0u, step[k]).bound_before_end == 1u);
  }
  printf("MODEL_OK today(IRQ wait) %u/%u fixed %u/%u\n", today, n / 2u, fixed, n);
  return 0;
}

int main(void) { return table() || model(); }
'''


def build_and_run(prog, extra=()):
    with tempfile.TemporaryDirectory() as d:
        c = os.path.join(d, "m.c")
        exe = os.path.join(d, "m")
        Path(c).write_text(prog)
        r = subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Werror", *extra, "-I", str(INCLUDE), c,
                            str(SOURCE), "-o", exe], capture_output=True, text=True)
        if r.returncode != 0:
            return None, r.stdout + r.stderr
        r = subprocess.run([exe], capture_output=True, text=True)
        return r.returncode, r.stdout + r.stderr


class ArrivalWakeModel(unittest.TestCase):
    def test_decision_and_poll_model(self):
        rc, out = build_and_run(PROGRAM)
        self.assertEqual(rc, 0, out)
        self.assertIn("TABLE_OK", out)
        self.assertIn("MODEL_OK", out)

    def test_planted_false_check_fails(self):
        # the harness's CHECK must fail when a check is false, also under -DNDEBUG
        prog = PROGRAM.replace("CHECK(AdmissionJobAheadArrivalWake(NULL) == 0u);",
                               "CHECK(AdmissionJobAheadArrivalWake(NULL) == 7u);")
        self.assertNotEqual(prog, PROGRAM)
        rc, out = build_and_run(prog, ("-DNDEBUG",))
        self.assertIsNotNone(rc, out)
        self.assertNotEqual(rc, 0, out)
        self.assertIn("CHECK_FAIL", out)


class ArrivalWakeWiring(unittest.TestCase):
    def setUp(self):
        self.worker = WORKER.read_text(errors="replace")
        self.g3 = G3.read_text(errors="replace")
        self.adm = ADMISSION_H.read_text(errors="replace")

    def test_switch_default_on_and_kick_default_off(self):
        self.assertRegex(self.worker, r'runtime->ArrivalWake = runtime->JobAhead &&\s*\n\s*'
                                      r'!AdmissionPlatformSwitchDisabled\(Context, L"Wom1JobArrivalWake"\)')
        self.assertRegex(self.worker, r'runtime->JobDepth2Kick = runtime->Depth2Capabilities != 0u &&\s*\n\s*'
                                      r'AdmissionPlatformSwitchEnabled\(Context, L"Wom1JobDepth2Kick"\)')

    def test_arrival_site_calls_the_platform_hook(self):
        i = self.g3.index("entry->State = AdmissionG4PendingQueued;")
        tail = self.g3[i:i + 2500]
        j = tail.index("KeReleaseSpinLock(&adapter->SchedulerLock, old_irql);")
        k = tail.index("AdmissionPlatformRuntimeArrival(adapter, args->SubmissionFenceId);")
        self.assertLess(j, k)                     # called after the scheduler lock is released
        self.assertIn("AdmissionPlatformRuntimeArrival(", self.adm)

    def test_hook_uses_the_decision_and_sets_the_poll_event(self):
        i = self.worker.index("_Use_decl_annotations_ VOID AdmissionPlatformRuntimeArrival(")
        body = self.worker[i:i + 3500]
        self.assertIn("AdmissionJobAheadArrivalWake(&arrival)", body)
        self.assertIn("InterlockedExchange(&runtime->ArrivalWakePending, 1)", body)
        self.assertIn("KeSetEvent(&runtime->JobPollTimerEvent", body)

    def test_poll_sleep_consumes_the_arrival_flag_after_clear(self):
        i = self.worker.index("static NTSTATUS AdmissionJobPollSleepWindows(")
        body = self.worker[i:i + 2500]
        clear = body.index("KeClearEvent(&runtime->JobPollTimerEvent);")
        flag = body.index("InterlockedExchange(&runtime->ArrivalWakePending, 0)")
        self.assertLess(clear, flag)
        j = self.worker.index("static NTSTATUS AdmissionJobPollWaitWindows(")
        wait = self.worker[j:j + 3000]
        self.assertIn("InterlockedExchange(&runtime->ArrivalWakePending, 0)", wait)


if __name__ == "__main__":
    unittest.main()
