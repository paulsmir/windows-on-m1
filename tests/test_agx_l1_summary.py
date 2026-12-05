#!/usr/bin/env python3
"""agx_l1_summary segmentation: a run of consecutive same-tag split replays (traversal: five launches per cycle) is ONE
full-span segment. Before the fix every replay of the run started its own segment, so the reader saw five nested suffix
spans (shapes 1j..5j) and summed them, counting launch k k+1 times (EXP3104: traversal dT -0.0986 against a full-span
-0.0306; architect ruling 2026-12-05)."""
import os
import pathlib
import statistics as st
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.dont_write_bytecode = True
import agx_l1_summary as L  # noqa: E402

TRAV, K48 = 0x7aa43c6c, 0x97efffb3
C, R = "compute", "render"
# EXP3104 off per-launch exact ms per cycle (launch #0..#4 of the traversal run)
LAUNCH_MS = [0.026, 0.080, 1.086, 0.311, 0.303]


def build(cycles, launch_ms=LAUNCH_MS, k48_ms=0.636):
    """Replays, submits and jobs of `cycles` cycles: five traversal launches (replay, one compute job each), then k48."""
    reps, subs, jobs = [], [], []
    q = 1000
    for _ in range(cycles):
        for e in launch_ms:
            reps.append((q, TRAV)); q += 1
            subs.append((len(subs), q, q + 1)); jobs.append({"kind": C, "exact": e, "cmp": q + 1}); q += 2
        reps.append((q, K48)); q += 1
        subs.append((len(subs), q, q + 1)); jobs.append({"kind": C, "exact": k48_ms, "cmp": q + 1}); q += 2
        subs.append((len(subs), q, q + 1)); jobs.append({"kind": R, "exact": None, "cmp": q + 1}); q += 2
    reps.append((q, TRAV))          # closes the last k48 segment
    return reps, subs, jobs


def legacy_nested(reps, subs, jobs, tag):
    """The pre-fix reading: every replay starts a segment to the next other-tag replay; per-shape medians summed."""
    import bisect
    import collections
    befores = [s[1] for s in subs]
    by = collections.defaultdict(list)
    for k, (q, tt) in enumerate(reps):
        if tt != tag:
            continue
        q2 = next((qq for qq, t2 in reps[k + 1:] if t2 != tt), None)
        if q2 is None:
            continue
        a = bisect.bisect_left(befores, q)
        idx = [i for i in range(a, len(subs)) if subs[i][1] <= q2 and subs[i][2] <= q2]
        comp = [i for i in idx if jobs[i]["kind"] == C]
        by[len(comp)].append(sum(jobs[i]["exact"] for i in comp))
    return sum(st.median(v) for v in by.values())


def full_span(reps, subs, jobs):
    return st.median(ms for _, ms in L.segments_from(reps, subs, jobs, 0, 10 ** 9, (TRAV, K48), C)[TRAV])


class NestedReplays(unittest.TestCase):
    def test_run_is_one_full_span_segment(self):
        reps, subs, jobs = build(40)
        out = L.segments_from(reps, subs, jobs, 0, 10 ** 9, (TRAV, K48), C)
        self.assertEqual(len(out[TRAV]), 40)
        self.assertEqual({n for n, _ in out[TRAV]}, {(5, 5)})
        for _, ms in out[TRAV]:
            self.assertAlmostEqual(ms, sum(LAUNCH_MS), places=9)

    def test_old_sum_of_nested_shapes_was_about_three_times(self):
        reps, subs, jobs = build(40)
        self.assertGreater(legacy_nested(reps, subs, jobs, TRAV) / full_span(reps, subs, jobs), 3.0)   # 6.21 / 1.806

    def test_change_is_read_once(self):
        """A change in launch #2 reads as that change, not (k+1) times it."""
        reps, subs, jobs = build(40)
        faster = list(LAUNCH_MS)
        faster[2] -= 0.0236
        reps2, subs2, jobs2 = build(40, faster)
        self.assertAlmostEqual(full_span(reps2, subs2, jobs2) - full_span(reps, subs, jobs), -0.0236, places=9)
        self.assertAlmostEqual(legacy_nested(reps2, subs2, jobs2, TRAV) - legacy_nested(reps, subs, jobs, TRAV),
                               -0.0236 * 3, places=9)      # launch #2 was counted three times before the fix

    def test_single_replay_groups_unchanged(self):
        reps, subs, jobs = build(10)
        out = L.segments_from(reps, subs, jobs, 0, 10 ** 9, (TRAV, K48), C)
        self.assertEqual(len(out[K48]), 10)
        self.assertEqual({n for n, _ in out[K48]}, {(2, 1)})      # the k48 job + the render job before the next replay
        for _, ms in out[K48]:
            self.assertAlmostEqual(ms, 0.636, places=9)

    def test_per_shape_table_reads_traversal_as_one_shape(self):
        self.assertEqual(L.PER_SHAPE["traversal"], 1)


def _exp3104():
    for base in (ROOT / ".local", ROOT.parents[1] / ".local"):
        d = base / "experiments" / "EXP3104-rowb" / "evidence" / "gate"
        if (d / "gm-gm3104off1" / "gm3104off1-umd.log").exists():
            return d
    return None


@unittest.skipUnless(_exp3104() and os.environ.get("AGX_SLOW_TESTS", "1") != "0", "EXP3104 logs not present")
class Exp3104RealFiles(unittest.TestCase):
    def test_traversal_full_span_change_is_about_minus_0p030(self):
        d = _exp3104()
        L.GROUP_TAGS = tuple(L.GROUPS2.values())
        med = {}
        for arm in ("off1", "rb1"):
            by, share, n = L.shaped(str(d / f"gm-gm3104{arm}" / f"gm3104{arm}-umd.log"), TRAV, L.PER_SHAPE["traversal"])
            self.assertEqual(list(by), [(5, 5)])
            self.assertGreaterEqual(share, 0.95)
            self.assertGreater(n, 2500)
            med[arm] = st.median(by[(5, 5)])
        self.assertAlmostEqual(med["off1"], 1.7787, delta=0.002)     # the old 5j shape of off1
        dT = med["rb1"] - med["off1"]
        self.assertTrue(-0.034 < dT < -0.027, dT)                     # ~-0.0306, not the summed -0.0986


if __name__ == "__main__":
    unittest.main()
