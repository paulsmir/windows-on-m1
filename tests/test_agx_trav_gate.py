"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The traversal transplant gate (profile 1 of agx_d3d12_k48_gate.h, verdict tools/agx_trav_gate.py, per-launch timing
tools/agx_k48_timing.py --per-launch) must apply the rule the architect approved before the run:
- the windows the C header computes (compiled on the host) cover every m183 store site for slots below the capacity, and
  a core window outside its view is -1 (the gate refuses: the transplant is valid only on in-bounds data);
- counters and flags byte-exact, every captured byte outside the append ranges byte-exact, records compared as sorted
  (record, id) tuples, leaves as sorted 16-byte records, float transform words by the PASS_FLOAT bound, an overflow
  flag newly set = INCONCLUSIVE, no appended item = INCONCLUSIVE;
- the compared launch must be the one the rule names (position in frame from the launch dump), else INCONCLUSIVE;
- a sign difference of a float word is OUTSIDE only when |b - c| also exceeds the operand-scale bound (EXP3103 aNCD: a
  rotation entry at a zero crossing, +4.56e-08 / -1.12e-08, 0.48 ulp of its scale, was a false hazard); above the bound
  a sign flip still FAILs; the EXP3103 aF / aND gate files keep their verdict;
- per-launch timing takes the kernel's own job (the first submit after its replay) and invalidates a class with an
  observed overflow or < 99 % observer coverage.
"""
import io
import pathlib
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_trav_gate as t  # noqa: E402
import agx_k48_timing as tm  # noqa: E402

WINDOWS_H = ROOT / "drivers/apple-agx/mesa/winsys/agx_d3d12_trav_gate_windows.h"
CB = [8, 6, 0, 4, 40, 100]          # leaf cap 8, record cap 6, records at vec4 4, ids at word 40, cb5 = 100
TAG, NTH = 0x7AA43C6C, 600


def host_window(cb, slot, view):
    cc = shutil.which("cc") or shutil.which("clang")
    if not cc:
        raise unittest.SkipTest("no host C compiler")
    d = pathlib.Path(tempfile.mkdtemp())
    (d / "w.c").write_text(f'''#include <stdio.h>
#include <stdlib.h>
#include "{WINDOWS_H}"
int main(int c, char **v) {{
  unsigned cb[6]; unsigned long long a = 0, b = 0, lo = 0, hi = 0; int i, r;
  for (i = 0; i < 6; ++i) cb[i] = (unsigned)strtoul(v[1 + i], 0, 0);
  r = agx_trav_gate_window(cb, (unsigned)atoi(v[7]), strtoull(v[8], 0, 0), &a, &b, &lo, &hi);
  printf("%d %llu %llu %llu %llu\\n", r, a, b, lo, hi);
  return 0;
}}
''')
    subprocess.run([cc, "-std=c99", "-Wall", "-Werror", "-o", str(d / "w"), str(d / "w.c")], check=True)
    r = subprocess.run([str(d / "w")] + [str(x) for x in cb] + [str(slot), str(view)], check=True, capture_output=True,
                       text=True)
    return tuple(int(x) for x in r.stdout.split())


def views(cb, recs, leaves, perm_rec=None, perm_leaf=None, flags=0, ctr_before=(0, 0)):
    """A, B for the five role UAVs (whole views); recs = [(64-byte record, id)], leaves = [16-byte record]"""
    size = {2: 16 * cb[3] + 64 * cb[1] + 256, 3: 4 * (cb[4] + cb[1]) + 64, 4: 16 * cb[0] + 64, 5: 4 * cb[5] + 512,
            6: 4 * cb[5] + 512}
    rng = random.Random(7)
    a = {s: bytearray(rng.randrange(256) for _ in range(n)) for s, n in size.items()}
    r0, l0 = ctr_before
    struct.pack_into("<I", a[6], 4 * (cb[5] + 31), r0)
    struct.pack_into("<I", a[5], 4 * (cb[5] + 8), l0)
    struct.pack_into("<I", a[6], 4 * cb[5], 0)
    b = {s: bytearray(v) for s, v in a.items()}
    order = perm_rec or list(range(len(recs)))
    for k, i in enumerate(order):
        rec, ident = recs[i]
        b[2][16 * cb[3] + 64 * (r0 + k):16 * cb[3] + 64 * (r0 + k + 1)] = rec
        struct.pack_into("<I", b[3], 4 * (cb[4] + r0 + k), ident)
    lorder = perm_leaf or list(range(len(leaves)))
    for k, i in enumerate(lorder):
        b[4][16 * (l0 + k):16 * (l0 + k + 1)] = leaves[i]
    struct.pack_into("<I", b[6], 4 * (cb[5] + 31), r0 + len(recs))
    struct.pack_into("<I", b[5], 4 * (cb[5] + 8), l0 + len(leaves))
    struct.pack_into("<I", b[6], 4 * cb[5], flags)
    return a, b


def sample(n_rec=5, n_leaf=3):
    rng = random.Random(3)
    recs = []
    for i in range(n_rec):
        ints = [i, 9 * i + 1, (i << 16) | 3, 0]
        floats = [struct.unpack("<I", struct.pack("<f", rng.uniform(-4, 4)))[0] for _ in range(12)]
        recs.append((struct.pack("<16I", *(ints + floats)), 1000 + i))
    leaves = [struct.pack("<4I", 7, (i << 26) | 1, 2 * i, 3 * i) for i in range(n_leaf)]
    return recs, leaves


def write_file(path, cb, a, b, c, cpu_cb=None, gpu_cb=None, nth=NTH, groups=(12, 1, 1)):
    regions = [(3, 1, [struct.pack("<6I", *(cpu_cb or cb))]), (1, 1, [struct.pack("<6I", *(gpu_cb or cb)) + bytes(40)])]
    for s in sorted(a):
        regions.append((0, s, [bytes(a[s]), bytes(b[s]), bytes(c[s])]))
    out = struct.pack("<9I", 0x4734384B, 3, len(regions), TAG, 1, nth, *groups)
    for kind, slot, sets in regions:
        out += struct.pack("<4IQ", kind, slot, len(sets), len(sets[0]), 0) + b"".join(sets)
    pathlib.Path(path).write_bytes(out)


def dump_text(cb, nth=NTH, pos_of_nth=2, per_frame=5, frames=200, groups=(12, 1, 1)):
    lines, qpc, seq = [], 1000, 0
    for f in range(frames):
        qpc += 10
        lines.append(f"measure-d3d12-present hr=0x00000000 pid=1 tid=1 session=1 qpc={qpc} 0")
        for p in range(per_frame):
            seq += 1
            qpc += 10
            if seq == nth and p != pos_of_nth:
                pass
            w = [TAG, 0x1234, seq, *groups, 1, *cb, 0x10000, 0x10000]
            lines.append(f"measure-d3d12-launch hr=0x00000000 pid=1 tid=1 session=1 qpc={qpc} " +
                         " ".join(f"{x:08x}" for x in w))
    return "\n".join(lines) + "\n"


class TravGate(unittest.TestCase):
    def run_case(self, c_mut=None, b_extra=None, pos=None, cpu_cb=None, flags=0, n_rec=5, n_leaf=3, perm=None,
                 dump=True, nth=NTH):
        recs, leaves = sample(n_rec, n_leaf)
        a, b = views(CB, recs, leaves, flags=flags)
        _, c = views(CB, recs, leaves, perm_rec=perm, flags=flags)
        if c_mut:
            c_mut(c)
        if b_extra:
            b_extra(b, c)
        d = pathlib.Path(tempfile.mkdtemp())
        write_file(d / "g.bin", CB, a, b, c, cpu_cb=cpu_cb, nth=nth)
        (d / "umd.log").write_text(dump_text(CB))
        # seq 600 is position (600 - 1) % 5 = 4 in this dump
        out = io.StringIO()
        v = t.verdict(str(d / "g.bin"), str(d / "umd.log") if dump else None, 4 if pos is None else pos, out=out)
        return v, out.getvalue()

    def test_windows_header_matches_and_covers_store_sites(self):
        for slot, (lo, hi) in t.core_windows(CB).items():
            r, a, b, wlo, whi = host_window(CB, slot, 1 << 20)
            self.assertEqual((r, a, b), (1, lo, hi), slot)
            self.assertEqual((wlo, whi), (max(0, lo - 4096), min(1 << 20, hi + 4096)))
        # store sites for every slot below the capacity (record i: 4 vec4, id word; leaf j; the three atomics)
        w = t.core_windows(CB)
        for i in range(CB[1]):
            for k in range(4):
                self.assertTrue(w[2][0] <= 16 * (CB[3] + 4 * i + k) and 16 * (CB[3] + 4 * i + k) + 16 <= w[2][1])
            self.assertTrue(w[3][0] <= 4 * (CB[4] + i) < w[3][1])
        for j in range(CB[0]):
            self.assertTrue(w[4][0] <= 16 * j and 16 * j + 16 <= w[4][1])
        self.assertTrue(w[5][0] <= 4 * (CB[5] + 8) < w[5][1])
        self.assertTrue(w[6][0] <= 4 * CB[5] < w[6][1] and w[6][0] <= 4 * (CB[5] + 31) < w[6][1])

    def test_window_outside_view_refuses(self):
        self.assertEqual(host_window(CB, 6, 4 * CB[5] + 127)[0], -1)       # flags+counter span needs 4 cb5 + 128
        self.assertEqual(host_window(CB, 6, 4 * CB[5] + 128)[0], 1)
        self.assertEqual(host_window(CB, 5, 4 * CB[5] + 35)[0], -1)        # leaf counter word cb5 + 8
        self.assertEqual(host_window([8, 6, 0, 4, 40, 0x3fffffff], 6, 1 << 40)[0], -1)   # 32-bit guard wrap
        self.assertEqual(host_window([0, 0, 0, 4, 40, 100], 2, 1 << 20)[0], 0)          # capacity 0: nothing written

    def test_exact(self):
        self.assertEqual(self.run_case()[0], "PASS_EXACT")

    def test_sorted(self):
        self.assertEqual(self.run_case(perm=[4, 2, 0, 1, 3])[0], "PASS_SORTED")

    def test_float_jitter_is_pass_float(self):
        def jitter(c):
            off = 16 * CB[3] + 4 * 5          # record 0, word 5 (a float row word)
            u = struct.unpack_from("<I", c[2], off)[0]
            struct.pack_into("<I", c[2], off, u + 1)
        self.assertEqual(self.run_case(c_mut=jitter)[0], "PASS_FLOAT_OPSCALE")

    # TRK49-T1-T2-GATE-ANALYSIS.md section 5: operand-scale bound (EXP3034 T1/T2 failed the relative bound on
    # cancellation results: 1 ULP of the unit-scale operands on a 1e-5 entry reads as 1e-2 relative)
    @staticmethod
    def setf(view, k, word, value):
        struct.pack_into("<f", view[2], 16 * CB[3] + 64 * k + 4 * word, value)

    def float_case(self, b_vals, c_vals):
        def mut(b, c):
            for (k, w, v) in b_vals:
                self.setf(b, k, w, v)
            for (k, w, v) in c_vals:
                self.setf(c, k, w, v)
        return self.run_case(b_extra=mut)

    def test_cancellation_result_within_operand_scale_passes(self):
        u1 = 2.0 ** -23                      # ulp(1.0)
        v, out = self.float_case([(0, 5, 1e-5)], [(0, 5, 1e-5)] + [(0, 5, 1e-5 + u1)])
        self.assertEqual(v, "PASS_FLOAT_OPSCALE", out)
        self.assertIn("rel>1e-4 (info) 1", out)

    def test_rotation_error_of_order_the_value_fails(self):
        v, out = self.float_case([(0, 5, 2.0)], [(0, 5, 2.001)])
        self.assertEqual(v, "FAIL", out)
        self.assertIn("w5 opscale", out)

    def test_translation_bound_is_ulp_of_launch_translation_scale(self):
        big = 16384.0                        # S_t: ulp 2^-9
        base = [(1, 7, big), (0, 7, 0.25)]
        self.assertEqual(self.float_case(base, [(1, 7, big), (0, 7, 0.25 + 2.0 ** -9)])[0], "PASS_FLOAT_OPSCALE")
        v, out = self.float_case(base, [(1, 7, big), (0, 7, 0.25 + 100 * 2.0 ** -9)])  # record 0: depth 1, bound 80 ulp(S_t)
        self.assertEqual(v, "FAIL", out)
        self.assertIn("w7 opscale", out)

    def test_depth_scales_the_bound(self):
        u = 2.0 ** -22                       # ulp(2.0..4.0) is 2^-22; rows of sample() are within [-4, 4]
        # record 3 has depth 3 (bound 48 ulps), record 1 depth 1 (bound 16 ulps); same 20-ulp error
        self.assertEqual(self.float_case([(3, 4, 3.0)], [(3, 4, 3.0 + 20 * u)])[0], "PASS_FLOAT_OPSCALE")
        self.assertEqual(self.float_case([(1, 4, 3.0)], [(1, 4, 3.0 + 20 * u)])[0], "FAIL")
        # the registered constants (TRK49-T1-T2-GATE-ANALYSIS.md 5b)
        self.assertEqual((t.C_ROT, t.C_TRN), (16, 80))

    def test_equal_keys_are_paired_by_assignment_not_sort_order(self):
        def mut(b, c):
            for v in (b, c):
                struct.pack_into("<4I", v[2], 16 * CB[3] + 64 * 1, 0, 1, 3, 0)   # record 1 takes record 0's key
                struct.pack_into("<I", v[3], 4 * (CB[4] + 1), 1000)
            # B: X (word4 1.0, word5 2.0), Y (word4 1.0+u, word5 -3.0); C: X' (1.0+2u, 2.0), Y' (1.0, -3.0)
            u = 2.0 ** -23
            for k, (w4, w5) in enumerate([(1.0, 2.0), (1.0 + u, -3.0)]):
                self.setf(b, k, 4, w4); self.setf(b, k, 5, w5)
            for k, (w4, w5) in enumerate([(1.0 + 2 * u, 2.0), (1.0, -3.0)]):
                self.setf(c, k, 4, w4); self.setf(c, k, 5, w5)
        v, out = self.run_case(b_extra=mut)
        self.assertEqual(v, "PASS_FLOAT_OPSCALE", out)
        self.assertIn("key-groups>1 1", out)

    # architect 2026-12-05 after EXP3103: a sign difference counts only above the operand-scale bound
    def test_sign_flip_within_bound_passes(self):
        v, out = self.float_case([(0, 6, 1e-8)], [(0, 6, -1e-8)])     # 2e-8 = 0.17 ulp(scale <= 4): bound 16
        self.assertEqual(v, "PASS_FLOAT_OPSCALE", out)
        self.assertNotIn("sign", out)

    def test_sign_flip_above_bound_still_fails(self):
        v, out = self.float_case([(0, 6, 1e-3)], [(0, 6, -1e-3)])     # 2e-3 = thousands of ulp(scale)
        self.assertEqual(v, "FAIL", out)
        self.assertIn("w6 sign", out)

    def test_integer_word_differs_fails(self):
        def bad(c):
            struct.pack_into("<I", c[2], 16 * CB[3] + 4 * 1, 0xdead)
        self.assertEqual(self.run_case(c_mut=bad)[0], "FAIL")

    def test_id_word_differs_fails(self):
        self.assertEqual(self.run_case(c_mut=lambda c: struct.pack_into("<I", c[3], 4 * CB[4], 7))[0], "FAIL")

    def test_leaf_differs_fails(self):
        self.assertEqual(self.run_case(c_mut=lambda c: struct.pack_into("<I", c[4], 4, 99))[0], "FAIL")

    def test_counter_differs_fails(self):
        self.assertEqual(self.run_case(c_mut=lambda c: struct.pack_into("<I", c[6], 4 * (CB[5] + 31), 4))[0], "FAIL")

    def test_byte_outside_append_ranges_fails(self):
        self.assertEqual(self.run_case(c_mut=lambda c: c[2].__setitem__(5, c[2][5] ^ 1))[0], "FAIL")

    def test_overflow_is_inconclusive(self):
        v, out = self.run_case(flags=128)
        self.assertEqual(v, "INCONCLUSIVE")
        self.assertIn("overflow", out)

    def test_overflow_with_different_counters_fails(self):
        v, _ = self.run_case(flags=128, c_mut=lambda c: struct.pack_into("<I", c[6], 4 * (CB[5] + 31), 2))
        self.assertEqual(v, "FAIL")

    def test_nothing_appended(self):
        self.assertEqual(self.run_case(n_rec=0, n_leaf=0)[0], "INCONCLUSIVE")

    def test_wrong_launch_position_is_inconclusive(self):
        v, out = self.run_case(pos=1)
        self.assertEqual(v, "INCONCLUSIVE")
        self.assertIn("position 4, the rule names 1", out)

    def test_no_dump_is_inconclusive(self):
        self.assertIn("launch class not settled", self.run_case(dump=False)[1])

    def test_cpu_params_differ_from_gpu_copy(self):
        self.assertIn("differ from the GPU copy", self.run_case(cpu_cb=[8, 6, 0, 4, 41, 100])[1])

    def test_slot_map_violation_is_inconclusive(self):
        def ours_writes_elsewhere(b, c):
            b[3][0] ^= 0xff
            c[3][0] ^= 0xff
        v, out = self.run_case(b_extra=ours_writes_elsewhere)
        self.assertEqual(v, "INCONCLUSIVE")
        self.assertIn("slot map", out)


class PerLaunchTiming(unittest.TestCase):
    def test_kernel_job_is_first_submit_after_replay(self):
        replays = [(100, TAG), (200, TAG), (300, 0xB1DB88BF)]
        submits = [(0, 110, 120), (0, 150, 160), (0, 210, 220), (0, 250, 260)]
        self.assertEqual(tm.launch_jobs(None, submits, replays, TAG), [0, 2])

    def arm(self, times, overflow=0, observed=None):
        import collections
        seen = collections.Counter({p: len(v) for p, v in times.items()})
        obs = collections.Counter({p: (observed if observed is not None else len(v)) for p, v in times.items()})
        return {"times": times, "seen": seen, "observed": obs, "overflow": collections.Counter({0: overflow})}

    def test_classes_sum_and_overflow_invalidates(self):
        rng = random.Random(1)
        off = lambda: {p: [0.10 + 0.01 * p + rng.gauss(0, 0.001) for _ in range(600)] for p in range(5)}
        on = lambda: {p: [0.06 + 0.01 * p + rng.gauss(0, 0.001) for _ in range(600)] for p in range(5)}
        out = io.StringIO()
        v, share = tm.verdict_per_launch([self.arm(off()), self.arm(off())], [self.arm(on()), self.arm(on())], 0.25,
                                         out=out)
        self.assertEqual(v, "CODE_OWNS")
        self.assertAlmostEqual(share * 0.25, 0.20, delta=0.005)
        v, _ = tm.verdict_per_launch([self.arm(off(), overflow=1), self.arm(off())], [self.arm(on()), self.arm(on())],
                                     0.25, out=io.StringIO())
        self.assertEqual(v, "INVALID")

    def test_observer_coverage(self):
        rng = random.Random(2)
        mk = lambda m: {0: [m + rng.gauss(0, 0.001) for _ in range(600)]}
        v, _ = tm.verdict_per_launch([self.arm(mk(0.1), observed=500), self.arm(mk(0.1))],
                                     [self.arm(mk(0.05)), self.arm(mk(0.05))], 0.05, out=io.StringIO())
        self.assertEqual(v, "INVALID")




class LaunchPositions(unittest.TestCase):
    def test_gm_cycle_two_per_present_and_odd_present(self):
        """EXP3022 off1: 5 launches per present (period 5), 522 presents with 10 (two cycles), 35 with none; a present
        with a count that is not a multiple of the period is excluded rather than mislabelled. r2: the multiples of the
        period must cover >= 95 % of the presents (20 of 21 here, the real arm 4134 of 4169); with one odd present in five
        no count qualifies, the period is 0 and every launch is excluded (fail closed, nothing mislabelled)."""
        lines, qpc, seq = [], 0, 0
        for f, n in enumerate([5, 10, 5, 7, 5] + [5] * 16):
            qpc += 10
            lines.append(f"measure-d3d12-present hr=0x0 pid=1 tid=1 session=1 qpc={qpc} 0")
            for _ in range(n):
                seq += 1
                qpc += 1
                w = [TAG, 1, seq, 16, 1, 1, 1] + CB + [0, 0]
                lines.append(f"measure-d3d12-launch hr=0x0 pid=1 tid=1 session=1 qpc={qpc} " + " ".join(f"{x:08x}" for x in w))
        launches, pres = t.parse_launches(lines, TAG)
        t.positions(launches, pres)
        self.assertEqual(t.positions.period, 5)
        self.assertEqual([x["pos"] for x in launches[5:15]], [0, 1, 2, 3, 4] * 2)
        self.assertEqual({x["pos"] for x in launches[20:27]}, {None})
        self.assertEqual(t.positions.excluded, 7)
        sixth_present = [i for i, l in enumerate(lines) if l.startswith("measure-d3d12-present")][5]
        launches, pres = t.parse_launches(lines[:sixth_present], TAG)   # the first five presents only: 5 10 5 7 5
        self.assertEqual(len(launches), 32)
        t.positions(launches, pres)
        self.assertEqual((t.positions.period, t.positions.excluded), (0, len(launches)))
        self.assertEqual({x["pos"] for x in launches}, {None})

    def test_r2_period_is_the_cycle_not_the_mode(self):
        """r2 (KIT-TRAVCUT2, EXP3070 pos-2 rule defect): cut arms carry 10 launches in 65 % of the presents and 5 in
        35 % (two GM frames per present). The mode (10) mapped only the first cycle of a two-cycle present; the period
        is the smallest count whose multiples cover >= 95 % of the presents (5), so every cycle gets positions 0..4."""
        lines, qpc, seq = [], 0, 0
        for n in [10] * 13 + [5] * 7:
            qpc += 10
            lines.append(f"measure-d3d12-present hr=0x0 pid=1 tid=1 session=1 qpc={qpc} 0")
            for _ in range(n):
                seq += 1
                qpc += 1
                w = [TAG, 1, seq, 16, 1, 1, 1] + CB + [0, 0]
                lines.append(f"measure-d3d12-launch hr=0x0 pid=1 tid=1 session=1 qpc={qpc} " + " ".join(f"{x:08x}" for x in w))
        launches, pres = t.parse_launches(lines, TAG)
        t.positions(launches, pres)
        self.assertEqual((t.positions.period, t.positions.mode, t.positions.excluded), (5, 10, 0))
        self.assertEqual([x["pos"] for x in launches[:10]], [0, 1, 2, 3, 4] * 2)
        self.assertEqual(t.positions.share, 1.0)


# EXP3103 (KIT-HINT) gate at traversal launch nth 603, position 2: the one aNCD record that failed the old sign clause,
# key (id 5, words 0x150322 0x1725 0x50001 0), B = ours, C = m183-NCD (extracted from evidence/gate/k48gate-aNCD.bin)
EXP3103_NCD_B = bytes.fromhex("22031500251700000100050000000000b76bb3bcec45d7bf54fb4333306f35c5a13bc2bfafe1a13c"
                              "3da939bf05db70c339a5393f7ab71abcd63fc2bf84ad6946")
EXP3103_NCD_C = bytes.fromhex("22031500251700000100050000000000b76bb3bcec45d7bfb11240b22f6f35c5a13bc2bfa7e1a13c"
                              "3da939bf05db70c339a5393f84b71abcd53fc2bf85ad6946")
EXP3103 = next((b / "experiments/EXP3103-hint/evidence/gate" for b in (ROOT / ".local", ROOT.parents[1] / ".local")
                if (b / "experiments/EXP3103-hint/evidence/gate").is_dir()), ROOT / ".local/experiments/EXP3103-hint/evidence/gate")


class SignAtZeroCrossing(unittest.TestCase):
    def test_real_exp3103_ncd_record_is_within_the_bound(self):
        wb, wc = struct.unpack("<16f", EXP3103_NCD_B), struct.unpack("<16f", EXP3103_NCD_C)
        self.assertGreater(wb[6], 0)
        self.assertLess(wc[6], 0)                       # the word whose sign differs: w6, row 0 col 2
        self.assertEqual(struct.unpack("<4I", EXP3103_NCD_B[:16])[2] >> 16, 5)   # composition depth 5: bound 80 ulp
        out = io.StringIO()
        ok, note = t.float_records([(EXP3103_NCD_B, 5)], [(EXP3103_NCD_C, 5)], out)
        self.assertTrue(ok, out.getvalue())
        self.assertNotIn("OUTSIDE", out.getvalue())

    @unittest.skipUnless(EXP3103.is_dir(), "EXP3103 gate evidence not on this host")
    def test_real_exp3103_gate_files(self):
        """aF and aND keep PASS_FLOAT_OPSCALE (their rank is unchanged); aNCD, FAIL (w6 sign) under the old clause, is
        PASS_FLOAT_OPSCALE with the same record and leaf counts."""
        want = {"aF": "PASS_FLOAT_OPSCALE (records 39752 leaves 2102)", "aND": "PASS_FLOAT_OPSCALE (records 39690 leaves 2124)",
                "aNCD": "PASS_FLOAT_OPSCALE (records 39793 leaves 2104)"}
        for arm, word in want.items():
            with self.subTest(arm=arm):
                out = io.StringIO()
                t.verdict(str(EXP3103 / f"k48gate-{arm}.bin"), dump=str(EXP3103 / f"gm-gm3103kg{arm}/gm3103kg{arm}-umd.log"),
                          launch_pos=2, out=out)
                self.assertIn(f"TRAV_GATE_VERDICT {word}", out.getvalue())


class IsolatedRun(unittest.TestCase):
    def test_runs_under_python_isolated_mode(self):
        """kits call the tools with python3 -I, which does not put the script directory on sys.path; the first version
        failed with ModuleNotFoundError: agx_k48_gate (found by the TRK49 kit self-check)"""
        r = subprocess.run([sys.executable, "-I", str(ROOT / "tools/agx_trav_gate.py"), "/nonexistent.bin"],
                           capture_output=True, text=True)
        self.assertIn("TRAV_GATE_VERDICT INCONCLUSIVE", r.stdout, r.stderr)


CB0 = [8, 6, 0, 4, 40, 0]           # cb5 = 0: the MT0 traversal blob's counters are the absolute words 16 / 17
MT0 = {"trips": 16, "entries": 17}


class Mt0Instrument(unittest.TestCase):
    """MT0 (architect 2026-12-02): the instrumented arm's gate masks only the declared counter words; every other word
    keeps the full rule (so a PASS proves the instrument did not change the kernel's outputs, a FAIL = instrument wrong);
    counts = C - A per word; B (ours) must not touch them; trips >= entries > 0; a count >= 2^31 is refused (wrap guard);
    the blob's immediate indexes need cb5 = 0. The free-word proof on an uninstrumented file needs A == B == C there."""

    def run_mt0(self, cb=CB0, trips=1234, entries=100, b_mut=None, c_mut=None, instrument=MT0, free=None):
        recs, leaves = sample()
        a, b = views(cb, recs, leaves)
        _, c = views(cb, recs, leaves)
        for name, n in (("trips", trips), ("entries", entries)):
            w = cb[5] + MT0[name]
            if n is not None:
                struct.pack_into("<I", c[6], 4 * w, (struct.unpack_from("<I", a[6], 4 * w)[0] + n) & 0xFFFFFFFF)
        if b_mut:
            b_mut(b)
        if c_mut:
            c_mut(c)
        d = pathlib.Path(tempfile.mkdtemp())
        write_file(d / "g.bin", cb, a, b, c)
        (d / "umd.log").write_text(dump_text(cb))
        o = io.StringIO()
        v = t.verdict(str(d / "g.bin"), str(d / "umd.log"), 4, out=o, instrument_words=instrument, free=free)
        return v, o.getvalue()

    def test_counts_read_and_only_declared_words_masked(self):
        v, out = self.run_mt0()
        self.assertTrue(v.startswith("PASS"), out)
        self.assertIn("TRAV_GATE_INSTRUMENT trips 1234 (word 16) entries 100 (word 17) limit 2147483648 width 32", out)
        self.assertIn("TRAV_GATE_LOOP lanes 100 lane_trips 1234 mean_trips_per_lane 12.3400", out)
        v, out = self.run_mt0(instrument=None)          # the same file without the declaration: the counters differ
        self.assertEqual(v, "FAIL", out)

    def test_counter_wraps_modulo_word(self):
        v, out = self.run_mt0(trips=(1 << 32) - 5 + 1300, entries=100)   # C - A wraps inside 32 bits: count 1295
        self.assertIn("trips 1295", out)

    def test_other_word_changed_by_instrument_fails(self):
        v, out = self.run_mt0(c_mut=lambda c: struct.pack_into("<I", c[6], 4 * 18, 7))
        self.assertEqual(v, "FAIL", out)

    def test_ours_touching_a_counter_word_is_instrument_wrong(self):
        v, out = self.run_mt0(b_mut=lambda b: struct.pack_into("<I", b[6], 4 * 16, 1))
        self.assertEqual(v, "INSTRUMENT_WRONG", out)

    def test_wrap_guard_and_consistency(self):
        self.assertEqual(self.run_mt0(trips=1 << 31)[0], "INVALID")
        v, out = self.run_mt0(trips=50, entries=100)
        self.assertEqual(v, "INVALID")
        self.assertIn("trips 50 < entries 100", out)
        # T4 (architect 2026-12-02): no entry and no trip is a zero count, not INVALID; the outputs decide the verdict
        v, out = self.run_mt0(trips=0, entries=0)
        self.assertTrue(v.startswith("PASS"), out)
        self.assertIn("TRAV_GATE_LOOP lanes 0 lane_trips 0 (no lane entered the loop: zero count)", out)
        v, out = self.run_mt0(trips=5, entries=0)
        self.assertEqual(v, "INVALID", out)
        self.assertIn("trips 5 with no entry", out)

    def test_nonzero_cb5_is_invalid(self):
        v, out = self.run_mt0(cb=CB)
        self.assertEqual(v, "INVALID")
        self.assertIn("cb5 must be 0", out)

    def test_free_word_proof(self):
        v, out = self.run_mt0(trips=None, entries=None, instrument=None, free=[16, 17])
        self.assertIn("TRAV_GATE_FREE_WORDS PASS", out)
        self.assertTrue(v.startswith("PASS"), out)
        v, out = self.run_mt0(trips=3, entries=None, instrument=None, free=[16, 17])
        self.assertEqual(v, "FAIL")
        self.assertIn("free-word proof", out)


class CompressedDump(unittest.TestCase):
    """The bench gzips old kits' UMD logs (PATH.gz); the launch dump reader must return the same lines for either form."""

    def test_open_log_plain_gz_and_missing(self):
        import gzip
        d = pathlib.Path(tempfile.mkdtemp())
        text = "measure-d3d12-launch a b c\nmeasure-d3d12-present x\n"
        (d / "a-umd.log").write_text(text)
        with gzip.open(d / "b-umd.log.gz", "wt") as fh:
            fh.write(text)
        for p in ("a-umd.log", "b-umd.log", "b-umd.log.gz"):
            with t.open_log(str(d / p)) as fh:
                self.assertEqual(fh.read(), text, p)
        with self.assertRaises(FileNotFoundError):
            t.open_log(str(d / "c-umd.log"))


if __name__ == "__main__":
    unittest.main()
