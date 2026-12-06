"""Arrival wake vs the depth-two kick: the wake moves only the time of the prebind, never the kick decision.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Standing runs with the depth-two kick on (Depth2General forces JobDepth2Kick; EXP3112 exported Wom1CrossProcessPairsReceipt,
which needs it). The arrival-wake lever (e88a5f8b1) was registered as "firmware depth stays one"; that was false (correction
2026-12-06). Its real effect is that C6 -> R7 can be prebound while C6 runs and is then decided by the existing kick path, as
C2 -> R3 / C4 -> R5 are today. The invariant that must hold: the wake never makes kickable a pair that the kick-refusal table
refuses. It holds by construction when
  1. the arrival hooks (AdmissionJobAheadArrivalWake, AdmissionPlatformRuntimeArrival, the re-read and the export) reference no
     kick, window or depth-two code;
  2. the kick-refusal input (ADMISSION_JOB_WINDOW_KICK_STATE) carries no arrival field, so the table cannot see the wake;
  3. the kick path (AdmissionJobWindowKickWindows) references no arrival state, and its only call site stays guarded by
     JobDepth2Kick && prebindDone && !kickDone (the kick follows a prebind, as before the lever).
A planted kick call in a copy of the hook must be caught by the same checker.
"""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
RA = ROOT / "drivers/apple-agx/render-admission"
AHEAD = RA / "src/render_job_ahead.c"
WORKER = RA / "src/backend_platform_windows.c"
WINDOW_H = RA / "include/render_job_window.h"

KICK_WORDS = ("Kick", "AdmissionJobWindow", "Depth2")


def body(text, signature):
    """The brace-matched body of the DEFINITION whose signature line contains `signature` (a prototype ending in ';' is skipped)."""
    pos = 0
    while True:
        i = text.index(signature, pos)
        j = i
        while text[j] not in "{;":
            j += 1
        if text[j] == ";":
            pos = j
            continue
        depth, k = 0, j
        while True:
            if text[k] == "{":
                depth += 1
            elif text[k] == "}":
                depth -= 1
                if depth == 0:
                    return text[j:k + 1]
            k += 1


def struct_body(text, name):
    i = text.index(f"typedef struct {name} {{")
    return text[i:text.index("}", i) + 1]


def kick_refs(code):
    return [w for w in KICK_WORDS if w in code]


class ArrivalKickSeparation(unittest.TestCase):
    def setUp(self):
        self.ahead = AHEAD.read_text(errors="replace")
        self.worker = WORKER.read_text(errors="replace")
        self.window = WINDOW_H.read_text(errors="replace")

    def hooks(self):
        return {
            "AdmissionJobAheadArrivalWake": body(self.ahead, "unsigned int AdmissionJobAheadArrivalWake("),
            "AdmissionPlatformRuntimeArrival": body(self.worker, "VOID AdmissionPlatformRuntimeArrival("),
            "AdmissionArrivalWakeRereadWindows": body(self.worker, "static VOID AdmissionArrivalWakeRereadWindows("),
            "AdmissionArrivalWakeExportWindows": body(self.worker, "static VOID AdmissionArrivalWakeExportWindows("),
        }

    def test_arrival_hooks_never_reach_the_kick_path(self):
        for name, code in self.hooks().items():
            self.assertGreater(len(code), 40, name)
            self.assertEqual(kick_refs(code), [], name)

    def test_kick_refusal_input_has_no_arrival_field(self):
        state = struct_body(self.window, "_ADMISSION_JOB_WINDOW_KICK_STATE")
        self.assertIn("PagingPending", state)            # the right struct
        self.assertNotRegex(state, r"(?i)arrival|wake")

    def test_kick_path_ignores_arrival_and_follows_a_prebind(self):
        kick = body(self.worker, "static BOOLEAN AdmissionJobWindowKickWindows(")
        self.assertNotRegex(kick, r"Arrival")
        sites = [m.start() for m in re.finditer(r"AdmissionJobWindowKickWindows\(adapter", self.worker)]
        self.assertEqual(len(sites), 1)
        guard = self.worker[max(0, sites[0] - 200):sites[0]]
        self.assertIn("if (runtime->JobDepth2Kick && prebindDone && !kickDone) {", guard)

    def test_planted_kick_call_is_caught(self):
        code = self.hooks()["AdmissionPlatformRuntimeArrival"]
        planted = code.replace("{", "{ (void)AdmissionJobWindowKickWindows(adapter, runtime, 0, 0);", 1)
        self.assertNotEqual(planted, code)
        self.assertNotEqual(kick_refs(planted), [])


if __name__ == "__main__":
    unittest.main()
