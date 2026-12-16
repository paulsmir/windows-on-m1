"""EXP3161 join (architect 2026-12-09): --group-table and agx_dispatch_join.py.

Real bugs these invariants catch:
- dispatches attributed to the wrong group: render jobs not cutting compute
  runs, or runs merged into a group of the wrong size;
- a calibration that differs from line 2's proportional method:
  - the split total leaves out compute no dispatch owns;
  - the unsplit run is cut differently;
  - the scale is applied across runs;
- frames outside the 14-84 s window, or partly timed frames, leaking into the
  means;
- a join that pairs dispatches whose threadgroup size, kind or direct grid
  differ, or that accepts a function pairing that is not one-to-one;
- a header change in the Apple table that the reader silently mis-parses.
"""
import csv
import io
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests"))
import agx_dispatch_join as join  # noqa: E402
import agx_etw_frame_budget as etw  # noqa: E402
import agx_etw_schema as schema  # noqa: E402
import test_etw_frame_budget as fb  # noqa: E402

HZ, MS = fb.HZ, fb.MS
A, B, C, D = 0x18243f879d68f3e1, 0x00000000bbbb0002, 0x00000000cccc0003, 0x00000000dddd0004
# one frame: C0 = run 0 (A direct, B indirect), a render blit, run 1 (C); a draw;
# C2 = run 2 (an unowned compute job 0.2 ms, D indirect, A direct again); a draw
SPLIT = [("d", A, (391, 1, 1), (256, 1, 1), 1.0), ("d", B, (0, 0, 0), (128, 1, 1), 0.5), ("r", 0.1),
         ("d", C, (4, 1, 1), (64, 1, 1), 0.25), ("r", 0.3),
         ("c", 0.2), ("d", D, (0, 0, 0), (256, 1, 1), 0.8), ("d", A, (391, 1, 1), (256, 1, 1), 1.0), ("r", 0.4)]
# the same frame unsplit: run 0 one 1.2 ms job, run 1 0.25, run 2 two jobs 0.7 + 0.8
UNSPLIT = [("c", 1.2), ("r", 0.1), ("c", 0.25), ("r", 0.3), ("c", 0.7), ("c", 0.8), ("r", 0.4)]
SCALE = [1.2 / 1.5, 0.25 / 0.25, 1.5 / 2.0]
GROUPS = "C0=3,C2=2"

APPLE_CSV = """# EXPLORATORY: EXP3161 D1 2630 frames < 3000 floor (DSPLIT_INVALID stands). 95% CI = 1 s block bootstrap, B=2000
group,enc,disp,library,kind,groups,threads,d1_own_ms,own_lo,own_hi,own_rel_halfwidth,cal_prop_ms,prop_lo,prop_hi,cal_add_ms,add_lo,add_hi
C0,1,0,c5d818256fe4ae75,d,4x1x1,64x1x1,0.30,0,0,0,0.27,0,0,0.2,0,0
C0,0,0,aaaa000000000001,d,391x1x1,256x1x1,0.70,0,0,0,0.65,0,0,0.6,0,0
C0,0,1,bbbb000000000002,i,0x0x0,128x1x1,0.40,0,0,0,0.35,0,0,0.3,0,0
C2,11,0,dddd000000000004,i,0x0x0,256x1x1,0.90,0,0,0,0.85,0,0,0.8,0,0
C2,12,0,aaaa000000000001,d,391x1x1,256x1x1,0.70,0,0,0,0.66,0,0,0.6,0,0
"""


def model(plan, frames=40, slow_first=False, edit=None, split_flag=lambda n: 1, gap_after=None):
    lines = ["AGX_ETL_DUMP 1\n"]
    t, fence, seq = 10 * HZ, 900, 0
    for n in range(frames + 1):
        lines.append("EVENT {%s} FrameMark pid=7 Kind=2 Execution=%d Present=%d Qpc=%d\n" % (
            schema.UMD_PROVIDER_GUID, n, n + 1, t))
        if n == frames:
            break
        cursor = t + MS
        for step in (plan(n) if callable(plan) else plan):
            kind, ms = step[0], step[-1]
            if slow_first and n == 0:
                ms *= 9
            if kind == "d":
                seq += 1
                _, h, g, th, _ = step
                lines.append("EVENT {%s} Dispatch pid=7 Sequence=%d ShaderHash=%d GroupsX=%d GroupsY=%d "
                             "GroupsZ=%d ThreadsX=%d ThreadsY=%d ThreadsZ=%d Indirect=%d IndirectOffset=0 "
                             "Split=%d Qpc=%d\n" % (schema.UMD_PROVIDER_GUID, seq, h, g[0], g[1], g[2],
                                                     th[0], th[1], th[2], 0 if g[0] else 1, split_flag(n),
                                                     cursor))
            fence += 1
            start = cursor + 100
            j = dict(fence=fence, pid=7, compute=kind != "r", umd=True, failed=False, sub=cursor + 20,
                     before=cursor + 30, after=cursor + 40, start_q=start, end_q=start + int(ms * MS),
                     isr=0, dpc=0, cmp=start + int(ms * MS) + 50)
            if kind == "r":
                j.update(ta_end=start + 10, prelude=(start, start + 5))
            if edit:
                edit(n, step, j)
            f = fb.jobdone(j)
            lines.append("EVENT {%s} JobDone pid=7 %s\n" % (
                schema.KMD_PROVIDER_GUID, " ".join("%s=%d" % kv for kv in f.items())))
            cursor += int(ms * MS) + MS // 2
        t += 30 * MS + (2 * HZ if n == gap_after else 0)  # a loading / shader-compile stall
    return etw.read_dump(lines), lines


WINDOW = (0.1, 1.0)


def kept_frames(frames=40):
    marks = [10 * HZ + i * 30 * MS for i in range(frames + 1)]
    return len(etw._window_frames(marks, HZ, WINDOW, 0.0))


class GroupTableTests(unittest.TestCase):
    def table(self, **kw):
        split, _ = model(SPLIT, slow_first=True, edit=kw.pop("split_edit", None))
        unsplit, _ = model(UNSPLIT, edit=kw.pop("unsplit_edit", None))
        cal = etw.unsplit_runs(unsplit, WINDOW)
        return etw.group_table(split, cal, etw.parse_groups(kw.pop("groups", GROUPS)), WINDOW), cal

    def test_runs_groups_positions_and_proportional_calibration(self):
        (rows, summary), cal = self.table()
        self.assertEqual([round(v, 4) for v in cal["run_ms"]], [1.2, 0.25, 1.5])
        self.assertEqual(summary["runs"], 3)
        self.assertEqual(summary["run_dispatches"], [2, 1, 2])
        self.assertEqual(summary["frames"], kept_frames())  # frame 0 (9x slower) is outside the window
        self.assertEqual([round(v, 4) for v in summary["run_split_ms"]], [1.5, 0.25, 2.0])
        self.assertEqual([round(v, 4) for v in summary["run_extra_ms"]], [0.0, 0.0, 0.2])
        self.assertEqual([(r["group"], r["group_position"], r["run"]) for r in rows],
                         [("C0", 0, 0), ("C0", 1, 0), ("C0", 2, 1), ("C2", 0, 2), ("C2", 1, 2)])
        self.assertEqual([r["kind"] for r in rows], ["d", "i", "d", "i", "d"])
        self.assertEqual(rows[1]["groups"], "0x0x0")
        self.assertEqual(rows[0]["shader_hash"], "%016x" % A)
        own = [1.0, 0.5, 0.25, 0.8, 1.0]
        scale = [SCALE[r["run"]] for r in rows]
        for r, o, s in zip(rows, own, scale):
            self.assertAlmostEqual(float(r["own_ms"]), o, places=3)
            self.assertAlmostEqual(float(r["cal_prop_ms"]), o * s, places=3)
        g = summary["groups"]
        self.assertAlmostEqual(g["C0"]["cal_prop_ms"], 1.2 + 0.25, places=3)
        # the unowned 0.2 ms job is in the split total, so C2's sum is below the unsplit run
        self.assertAlmostEqual(g["C2"]["cal_prop_ms"], 1.8 * 0.75, places=3)
        self.assertAlmostEqual(g["C2"]["unsplit_ms"], 1.5, places=3)

    def test_untimed_frame_is_dropped_whole(self):
        def fail(n, step, j):
            if n == 10 and step[0] == "d" and step[1] == D:
                j["failed"] = True
        (rows, summary), _ = self.table(split_edit=fail)
        self.assertEqual(summary["frames"], kept_frames() - 1)
        self.assertEqual(summary["skipped_frames"]["untimed"], 1)

    def test_a_second_job_in_a_dispatch_interval_drops_the_frame(self):
        # a compute job no dispatch owns after D (before A): D's interval holds two jobs
        plan = lambda n: SPLIT[:7] + [("c", 0.05)] + SPLIT[7:] if n == 12 else SPLIT
        split, _ = model(plan)
        unsplit, _ = model(UNSPLIT)
        rows, summary = etw.group_table(split, etw.unsplit_runs(unsplit, WINDOW), etw.parse_groups(GROUPS), WINDOW)
        self.assertEqual(summary["frames"], kept_frames() - 1)
        self.assertEqual(summary["skipped_frames"]["untimed"], 1)
        self.assertAlmostEqual(float(rows[3]["own_ms"]), 0.8, places=3)

    def test_same_qpc_job_belongs_to_its_dispatch_and_unsplit_frames_drop(self):
        def same(n, step, j):
            if step[0] == "d":
                j["sub"] -= 20  # the job's submit QPC equals its Dispatch event's
        split, _ = model(SPLIT, edit=same, split_flag=lambda n: 0 if n == 15 else 1)
        unsplit, _ = model(UNSPLIT)
        rows, summary = etw.group_table(split, etw.unsplit_runs(unsplit, WINDOW), etw.parse_groups(GROUPS), WINDOW)
        self.assertEqual([round(float(r["own_ms"]), 3) for r in rows], [1.0, 0.5, 0.25, 0.8, 1.0])
        self.assertEqual(summary["frames"], kept_frames() - 1)
        self.assertEqual(summary["skipped_frames"], dict(not_split=1, untimed=0))

    def test_means_use_the_modal_signature_only(self):
        odd = [("d", A, (390, 1, 1), (256, 1, 1), 5.0)] + SPLIT[1:]  # another grid, 5x the time
        split, _ = model(lambda n: odd if n == 22 else SPLIT)
        unsplit, _ = model(UNSPLIT)
        rows, summary = etw.group_table(split, etw.unsplit_runs(unsplit, WINDOW), etw.parse_groups(GROUPS), WINDOW)
        self.assertEqual(summary["other_signatures"], 1)
        self.assertEqual(summary["frames"], kept_frames() - 1)
        self.assertEqual(rows[0]["groups"], "391x1x1")
        self.assertAlmostEqual(float(rows[0]["own_ms"]), 1.0, places=3)

    def test_window_anchors_after_the_last_long_gap_like_agx_gm_perf(self):
        slow = lambda n: [s[:-1] + (s[-1] * 3,) for s in SPLIT] if n < 3 else SPLIT  # loading frames (3x)
        split, _ = model(slow, gap_after=2)
        unsplit, _ = model(UNSPLIT, gap_after=2)
        cal = etw.unsplit_runs(unsplit, (0.0, 0.6))
        rows, summary = etw.group_table(split, cal, etw.parse_groups(GROUPS), (0.0, 0.6))
        marks = [10 * HZ + i * 30 * MS + (2 * HZ if i > 2 else 0) for i in range(41)]
        self.assertEqual(etw._anchor(marks, HZ), marks[3])
        self.assertAlmostEqual(summary["anchor_s"], 2.09, places=3)
        self.assertEqual(summary["frames"], 20)  # frames 3..22 end within anchor + 0.6 s
        self.assertAlmostEqual(float(rows[0]["own_ms"]), 1.0, places=3)  # no loading frame inside
        rows, summary = etw.group_table(split, None, None, (0.0, 0.6), anchor="first")
        self.assertEqual(summary["frames"], 2)  # the first present: frames 0 and 1 only (then the gap)
        self.assertAlmostEqual(float(rows[0]["own_ms"]), 3.0, places=3)

    def test_a_wrapped_etl_is_refused(self):
        _, lines = model(SPLIT)
        _, unsplit = model(UNSPLIT)
        frame3 = next(k for k, l in enumerate(lines) if "Present=4 " in l)
        cases = {
            "umd start lost": [l for k, l in enumerate(lines) if k >= frame3 or " JobDone " in l or k == 0],
            "kmd start lost": [l for k, l in enumerate(lines) if k >= frame3 or " JobDone " not in l],
            "present gap": [l for l in lines if "Present=7 " not in l],
            "dispatch start lost": [l for l in lines if " Sequence=1 " not in l],
        }
        for name, cut in cases.items():
            with self.assertRaises(etw.DumpError, msg=name):
                etw.group_table(etw.read_dump(cut), None, None, WINDOW)
        cut = [l for k, l in enumerate(unsplit) if k >= frame3 or " JobDone " not in l]
        with self.assertRaises(etw.DumpError):
            etw.unsplit_runs(etw.read_dump(cut), WINDOW)
        etw.group_table(etw.read_dump(lines), None, None, WINDOW)  # the whole run passes

    def test_group_counts_must_tile_the_runs(self):
        for bad in ("C0=1,C2=4", "C0=3,C2=1", "C0=3,C2=2,C4=1", "C0=4,C2=1"):
            with self.assertRaises(etw.DumpError, msg=bad):
                self.table(groups=bad)
        with self.assertRaises(etw.DumpError):
            etw.parse_groups("C0=0")

    def test_unsplit_drops_failed_frames_and_keeps_the_modal_run_count(self):
        def fail(n, step, j):
            if n == 12 and step == ("c", 0.7):
                j["failed"] = True
        merged = [s for k, s in enumerate(UNSPLIT) if k != 1]  # no render between runs 0 and 1
        unsplit, _ = model(lambda n: merged if n == 20 else UNSPLIT, edit=fail)
        cal = etw.unsplit_runs(unsplit, WINDOW)
        self.assertEqual(cal["frames"], kept_frames() - 2)
        self.assertEqual(cal["untimed_frames"], 1)
        self.assertEqual(cal["other_run_counts"], {2: 1})
        self.assertEqual([round(v, 4) for v in cal["run_ms"]], [1.2, 0.25, 1.5])

    def test_a_rotated_calibration_is_matched_by_its_one_rotation(self):
        """EXP3180: run B (unsplit, no Submit events) cut its frames one run later than
        run C, so run_ms came rotated and C6's scale was 8.8x. The one rotation under
        which every run is within 2x is taken; none or several are refused."""
        (_, base), cal = self.table()
        split, _ = model(SPLIT, slow_first=True)
        for r in (1, 2):
            rot = dict(cal, run_ms=cal["run_ms"][-r:] + cal["run_ms"][:-r])
            rows, summary = etw.group_table(split, rot, etw.parse_groups(GROUPS), WINDOW)
            self.assertEqual(summary["calibration_rotation"], r)
            self.assertEqual([round(v, 6) for v in summary["run_scale"]], [round(v, 6) for v in base["run_scale"]])
            self.assertAlmostEqual(summary["groups"]["C2"]["unsplit_ms"], 1.5, places=3)
        flat = dict(cal, run_ms=[1.0, 1.0, 1.0])  # 0.25 ms run vs 1.0: no rotation fits
        with self.assertRaisesRegex(etw.DumpError, "under 0 rotations"):
            etw.group_table(split, flat, etw.parse_groups(GROUPS), WINDOW)

    def test_calibration_with_other_runs_is_refused(self):
        split, _ = model(SPLIT)
        unsplit, _ = model([("c", 1.2), ("r", 0.1), ("c", 0.25)])
        with self.assertRaises(etw.DumpError):
            etw.group_table(split, etw.unsplit_runs(unsplit, WINDOW), etw.parse_groups(GROUPS), WINDOW)


class JoinTests(unittest.TestCase):
    def ours(self, plan=SPLIT):
        split, _ = model(plan)
        unsplit, _ = model(UNSPLIT)
        rows, _ = etw.group_table(split, etw.unsplit_runs(unsplit, WINDOW), etw.parse_groups(GROUPS), WINDOW)
        return [{k: str(v) for k, v in r.items()} for r in rows]

    def apple(self, text=APPLE_CSV):
        return list(csv.DictReader(line for line in io.StringIO(text) if not line.startswith("#")))

    def test_join_ok_and_aggregate(self):
        ok, problems, joined, agg = join.join(self.apple(), self.ours())
        self.assertTrue(ok, problems)
        self.assertEqual([(r["group"], r["position"], r["apple_id"]) for r in joined],
                         [("C0", 0, "aaaa000000000001"), ("C0", 1, "bbbb000000000002"),
                          ("C0", 2, "c5d818256fe4ae75"), ("C2", 0, "dddd000000000004"),
                          ("C2", 1, "aaaa000000000001")])
        a = [e for e in agg if e["apple_id"] == "aaaa000000000001"]
        self.assertEqual([(e["group"], e["count"]) for e in a], [("C0", 1), ("C2", 1)])
        self.assertAlmostEqual(a[1]["ours"], 0.75, places=3)
        self.assertAlmostEqual(float(joined[4]["delta_ms"]), 0.75 - 0.66, places=3)

    def test_evidence_listed_apple_exclusion(self):
        """EXP3180: Apple C0 enc 9 / C2 enc 13 disp 4-9 have no Windows Dispatch event.
        Listed exclusions drop exactly those Apple rows (an absent key is an error);
        without them the group sizes differ and the join fails."""
        extra = APPLE_CSV + "C2,13,4,eeee000000000005,d,1x1x1,64x1x1,0.01,0,0,0,0.009,0,0,0.0,0,0\n"
        ok, problems, _, _ = join.join(self.apple(extra), self.ours())
        self.assertFalse(ok)
        self.assertIn("C2: 3 apple dispatches, 2 ours", problems)
        kept, dropped = join.exclude(self.apple(extra), join.parse_exclude("C2:13:4"))
        self.assertEqual([(r["group"], r["enc"], r["disp"]) for r in dropped], [("C2", "13", "4")])
        ok, problems, joined, _ = join.join(kept, self.ours())
        self.assertTrue(ok, problems)
        self.assertEqual(len(joined), 5)
        self.assertEqual(join.parse_exclude("C0:9:4-6"), {("C0", "9", "4"), ("C0", "9", "5"), ("C0", "9", "6")})
        with self.assertRaises(join.InputError):
            join.exclude(self.apple(extra), join.parse_exclude("C2:13:5"))
        with self.assertRaises(join.InputError):
            join.parse_exclude("C2-13-4")

    def test_threads_kind_and_grid_mismatches_fail(self):
        for old, new in (("C0,0,1,bbbb000000000002,i,0x0x0,128x1x1", "C0,0,1,bbbb000000000002,i,0x0x0,64x1x1"),
                         ("C0,1,0,c5d818256fe4ae75,d,4x1x1", "C0,1,0,c5d818256fe4ae75,i,0x0x0"),
                         ("C0,1,0,c5d818256fe4ae75,d,4x1x1", "C0,1,0,c5d818256fe4ae75,d,5x1x1")):
            ok, problems, _, _ = join.join(self.apple(APPLE_CSV.replace(old, new)), self.ours())
            self.assertFalse(ok, new)

    def test_identity_must_be_one_to_one(self):
        two = APPLE_CSV.replace("C2,12,0,aaaa000000000001", "C2,12,0,eeee000000000005")
        ok, problems, _, _ = join.join(self.apple(two), self.ours())
        self.assertFalse(ok)
        self.assertTrue(any("several apple ids" in p for p in problems), problems)
        split_id = APPLE_CSV.replace("C2,11,0,dddd000000000004", "C2,11,0,bbbb000000000002")
        ok, problems, _, _ = join.join(self.apple(split_id), self.ours())
        self.assertFalse(ok)
        self.assertTrue(any("several of our hashes" in p for p in problems), problems)
        self.assertFalse(any("several apple ids" in p for p in problems), problems)
        swapped = APPLE_CSV.replace("C0,0,0,aaaa000000000001", "C0,0,0,dddd000000000004")
        ok, problems, _, _ = join.join(self.apple(swapped), self.ours())
        self.assertFalse(ok)
        ok, problems, _, _ = join.join(self.apple(), self.ours(),
                                       {"aaaa000000000001": "%016x" % B})
        self.assertFalse(ok)
        ok, problems, _, _ = join.join(self.apple(), self.ours(),
                                       {"aaaa000000000001": "%016x" % A})
        self.assertTrue(ok, problems)

    def test_counts_groups_and_missing_calibration_fail(self):
        short = "\n".join(line for line in APPLE_CSV.splitlines() if not line.startswith("C2,11")) + "\n"
        self.assertFalse(join.join(self.apple(short), self.ours())[0])
        renamed = APPLE_CSV.replace("\nC2,", "\nC4,")
        self.assertFalse(join.join(self.apple(renamed), self.ours())[0])
        ours = self.ours()
        for r in ours:
            r["cal_prop_ms"] = ""
        ok, problems, _, _ = join.join(self.apple(), ours)
        self.assertFalse(ok)
        self.assertIn("no --calibrate", problems[-1])

    def test_cli_end_to_end(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = pathlib.Path(tmp)
            split_txt, unsplit_txt = tmp / "split.txt", tmp / "unsplit.txt"
            split_txt.write_text("".join(model(SPLIT)[1]))
            unsplit_txt.write_text("".join(model(UNSPLIT)[1]))
            (tmp / "apple.csv").write_text(APPLE_CSV)
            tool = [sys.executable, str(ROOT / "tools" / "agx_etw_frame_budget.py")]
            base = tool + [str(split_txt), "--group-table", str(tmp / "ours.csv"), "--window", "0.1", "1.0"]
            out = subprocess.run(base + ["--calibrate", str(unsplit_txt), "--groups", GROUPS],
                                 capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stderr)
            plain = (tmp / "ours.csv").read_text()
            import gzip
            for p in (split_txt, unsplit_txt):  # the builder gzips the dumps (python -m gzip)
                with gzip.open(str(p) + ".gz", "wt") as z:
                    z.write(p.read_text())
            gz = tool + [str(split_txt) + ".gz", "--group-table", str(tmp / "ours.csv"), "--window", "0.1", "1.0",
                         "--calibrate", str(unsplit_txt) + ".gz", "--groups", GROUPS]
            out = subprocess.run(gz, capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stderr)
            self.assertEqual((tmp / "ours.csv").read_text(), plain)
            self.assertEqual((tmp / "ours.csv").read_text().splitlines()[0],
                             ",".join(etw.GROUP_TABLE_COLUMNS))
            joiner = [sys.executable, str(ROOT / "tools" / "agx_dispatch_join.py"),
                      str(tmp / "apple.csv"), str(tmp / "ours.csv"), "--out", str(tmp / "j.csv")]
            out = subprocess.run(joiner, capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
            self.assertIn("DISPATCH_JOIN_OK", out.stdout)
            self.assertIn("GROUP C2 apple 1.510 ours 1.350 delta -0.160 ms", out.stdout)
            self.assertEqual(len((tmp / "j.csv").read_text().splitlines()), 6)
            bad = subprocess.run(base + ["--groups", "C0=9"], capture_output=True, text=True)
            self.assertEqual(bad.returncode, 2)
            # without --groups the join names the --groups string to use
            subprocess.run(base, capture_output=True, text=True, check=True)
            out = subprocess.run(joiner, capture_output=True, text=True)
            self.assertEqual(out.returncode, 2)
            self.assertIn("--groups C0=3,C2=2", out.stderr)
            (tmp / "apple.csv").write_text(APPLE_CSV.replace("cal_prop_ms", "prop_ms"))
            out = subprocess.run(joiner, capture_output=True, text=True)
            self.assertEqual(out.returncode, 2)


if __name__ == "__main__":
    unittest.main()
