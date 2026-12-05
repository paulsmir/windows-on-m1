#!/usr/bin/env python3
"""l1_summary.py (from KIT-SWX swx_summary.py): KIT-L1CSE / KIT-L1CSE2 (r2 mode, below) switch readings, registered before data (BEFORE-L1CSE.txt).

  l1_summary.py --arm NAME=UMDLOG ...      arms off1..off3, L1, L1R (one boot)

Kernel groups (APPLE_AGX_D3D12_SPLIT_TAGS=97efffb3,b1db88bf,7aa43c6c; 3028 has no SPLIT_AFTER, so a group is the work
from its tag's split replay to the next other-tag split replay). Kit-local reader load_group (architect 2026-12-03: no
package rebuild; agx_k48_timing.load_arm counts only one-submit segments): a segment's time = the SUM of the firmware exact
times of the COMPUTE jobs among the UMD submits that start after the replay and return before the next other-tag replay
(render jobs carry no firmware exact time and no switch changes them; EXP3062 oF1: 9 submits per k49 -> next-k48 segment,
of which the compute ones are summed) (same submit /
completion alignment as load_arm, VA match >= 0.99, PERF window by the segment's last completion, INTEGER tags). The
segment's shape (submit count, compute-job count) must be one value per group: the modal shape of each arm must equal the
other arms' and >= 95 % of an arm's segments must have it (segments with another count are dropped and counted), else that group is INVALID.
  k48 = (97efffb3 -> b1db88bf), k49 = (b1db88bf -> 7aa43c6c), traversal = (7aa43c6c -> 97efffb3).
Per switch S in {L1}, per group g:
  dT_g = median(S arms pooled) - median(off arms pooled), 95 % bootstrap CI; r_g = max |median(off_i) - median(off_j)| over
  this boot's off arms (floored at 0.0015 ms).
    IMPROVES      dT_g <= -2 r_g and the CI below 0
    NEUTRAL       |dT_g| < 2 r_g
    WORSE         dT_g >= 2 r_g and the CI above 0
    INCONCLUSIVE  otherwise; SPLIT when the switch's two arms differ in sign beyond r_g
  A group whose compile the switch does not change (l1-compiles.json: same binary FNV) must read NEUTRAL, else that
  switch's reading is ENVIRONMENT (timing moved without a code change). L1 changes all three kernels (l1-compiles.json),
  so the ENVIRONMENT check has no unchanged group here; the off arms' drift r is the control. CONFIRMED / CONTRADICTED =
  IMPROVES / WORSE on a changed group.
  Per kernel (architect 2026-12-03): L1_KERNEL g KEEP when IMPROVES, DROP otherwise. L1_VERDICT: KEEP when every group
  keeps, DROP when none does, PER_KERNEL when they disagree (a per-kernel keep rule is designed next, a second variable).
Validity: a group with < 500 jobs in any arm is INVALID for that group; a CI wider than 0.02 ms is INVALID."""
import json
import os
import random
import statistics as st
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "tools"))
GROUPS = {"k48": (0x97efffb3, 0xb1db88bf), "k49": (0xb1db88bf, 0x7aa43c6c), "traversal": (0x7aa43c6c, 0x97efffb3)}
GROUP_TAGS = (0x97efffb3, 0xb1db88bf, 0x7aa43c6c)
HASH = {"k48": "a8260e4297efffb3", "k49": "6cf11e8ab1db88bf", "traversal": "97ae4b027aa43c6c"}
SWITCHES = ("L1",)
R_FLOOR = 0.0015
NB = 2000


def load_group(path, tag, nxt, t_lo_s=10.0, t_hi_s=70.0):
    """(segment times ms, modal submit count, share of segments with it, segments seen)."""
    import collections, bisect
    import agx_k48_timing as t
    import agx_gpu_frame_breakdown as B
    with t.open_log(path) as fh:
        raw = [l.rstrip("\r\n") for l in fh if l.startswith(t.TAGS) or l.startswith(("measure-d3d12-split-replay ",
                                                                                        "measure-umd-submit "))]
    pid, hz, jobs, presents = B.parse([l for l in raw if l.startswith(t.TAGS)])
    B.timeline(jobs, hz)
    vas = {}
    for l in raw:
        if l.startswith("measure-gpu-completion ") and f" pid={pid} " in l:
            w = [int(x, 16) for x in l.split()[6:]]
            if len(w) == 13:
                vas[w[0] | w[1] << 32] = w[2] | w[3] << 32
    for j in jobs:
        j["va"] = vas.get(j["seq"])
    submits = t.umd_submits(raw, pid)
    if t.align(jobs, submits) < 0.99:
        raise ValueError(f"{path}: UMD submits do not pair with completions")
    reps = t.split_replays(raw, {tag, nxt} | set(GROUP_TAGS))
    t0 = presents[0] if presents else 0
    lo, hi = t0 + int(t_lo_s * hz), t0 + int(t_hi_s * hz)
    segs = segments_from(reps, submits, jobs, lo, hi, {tag, nxt} | set(GROUP_TAGS), B.COMPUTE)[tag]
    if not segs:
        return [], 0, 0.0, 0
    mode = collections.Counter(n for n, _ in segs).most_common(1)[0][0]
    keep = [e for n, e in segs if n == mode]
    return keep, mode, len(keep) / len(segs), len(segs)


def load(path, tag, nxt):
    v, mode, share, nseg = load_group(path, tag, nxt)
    load.meta[(path, tag)] = (mode, share, nseg)
    return v


load.meta = {}


def boot_ci(a, b, rng):
    bs = sorted(st.median(rng.choices(a, k=len(a))) - st.median(rng.choices(b, k=len(b))) for _ in range(NB))
    return bs[int(0.025 * NB)], bs[int(0.975 * NB) - 1]


def changed(compiles, sw, g):
    c = compiles["compiles"][HASH[g]]
    return c[sw]["binary_fnv"] != c["off"]["binary_fnv"]


def summary(spec, compiles, out=sys.stdout):
    offs = sorted(k for k in spec if k.startswith("off"))
    rng = random.Random(3032)
    rc = 0
    words = {}
    for g, (tag, nxt) in GROUPS.items():
        t = {}
        for name, path in spec.items():
            try:
                t[name] = load(path, tag, nxt)
            except (OSError, ValueError) as e:
                print(f"L1_ARM {g} {name} INVALID (unreadable: {e})", file=out)
                t[name] = []
        bad = [k for k, v in t.items() if len(v) < 500]
        meta = {k: load.meta.get((p, tag), (0, 0.0, 0)) for k, p in spec.items()}
        modes = {m[0] for m in meta.values()}
        low = [k for k, m in meta.items() if m[1] < 0.95]
        print(f"L1_SEGMENTS {g} " + " ".join(f"{k} shape {m[0]} share {m[1]:.3f} n {m[2]}" for k, m in sorted(meta.items())), file=out)
        if len(modes) != 1 or low:
            bad.append(f"submit count not constant (modes {sorted(modes)}, share < 0.95: {low})")
        if bad or len(offs) < 2:
            print(f"L1_GROUP {g} INVALID (arms < 500 jobs or segment shape: {bad}; off arms {offs})", file=out)
            words[g] = {}
            rc = 1
            continue
        med = {k: st.median(v) for k, v in t.items()}
        print(f"L1_GROUP {g} " + " ".join(f"{k} {med[k]:.4f}" for k in sorted(med)), file=out)
        r = max(R_FLOOR, max(abs(med[a] - med[b]) for a in offs for b in offs))
        off = [x for k in offs for x in t[k]]
        words[g] = {}
        for sw in SWITCHES:
            arms = [k for k in (sw, sw + "R") if k in t]
            if not arms:
                continue
            on = [x for k in arms for x in t[k]]
            d = st.median(on) - st.median(off)
            lo, hi = boot_ci(on, off, rng)
            per = [med[k] - st.median(off) for k in arms]
            if len(per) == 2 and per[0] * per[1] < 0 and abs(per[0] - per[1]) > r:
                w = "SPLIT"          # the switch's two arms disagree in sign beyond r (judged before the pooled CI width)
            elif hi - lo > 0.02:
                w = "INVALID"
            elif d <= -2 * r and hi < 0:
                w = "IMPROVES"
            elif abs(d) < 2 * r:
                w = "NEUTRAL"
            elif d >= 2 * r and lo > 0:
                w = "WORSE"
            else:
                w = "INCONCLUSIVE"
            ch = changed(compiles, sw, g)
            note = ""
            if not ch and w != "NEUTRAL":
                note = " ENVIRONMENT (compile unchanged, timing moved)"
            elif ch and w in ("IMPROVES", "WORSE"):
                note = " CONFIRMED" if w == "IMPROVES" else " CONTRADICTED"
            words[g][sw] = (w, ch, note)
            print(f"L1_D {sw} {g} dT {d:.4f} CI [{lo:.4f}, {hi:.4f}] r {r:.4f} compile_changed {int(ch)} {w}{note}", file=out)
    for sw in SWITCHES:
        ws = {g: v[sw] for g, v in words.items() if sw in v}
        if len(ws) < len(GROUPS):
            print(f"L1_VERDICT {sw} INVALID (groups read: {sorted(ws)})", file=out)
            continue
        keep = {g: w == "IMPROVES" for g, (w, _, _) in ws.items()}
        for g, (w, _, _) in ws.items():
            print(f"L1_KERNEL {g} {'KEEP' if keep[g] else 'DROP'} ({w})", file=out)
        what = ", ".join(f"{g} {w}" for g, (w, _, _) in ws.items())
        if any("ENVIRONMENT" in n for _, _, n in ws.values()):
            print(f"L1_VERDICT {sw} ENVIRONMENT -> DROP (an unchanged kernel moved)", file=out)
        elif all(keep.values()):
            print(f"L1_VERDICT {sw} KEEP ({what})", file=out)
        elif not any(keep.values()):
            print(f"L1_VERDICT {sw} DROP ({what})", file=out)
        else:
            print(f"L1_VERDICT {sw} PER_KERNEL (" + what + "; keep " + ",".join(g for g in keep if keep[g]) + ")", file=out)
    return rc


# ---------------------------------------------------------------- KIT-L1CSE2 (BEFORE-L1CSE2.txt): l1_summary.py r2 --arm ...
GROUPS2 = {"k48": 0x97efffb3, "k49": 0xb1db88bf, "traversal": 0x7aa43c6c, "de951f8f": 0x520e6881}
ARMS2 = ("k48", "traversal", "k49", "de951f8f", "allkeep", "allL2")


def frame_jobs(path, t_lo_s=10.0, t_hi_s=70.0):
    """GPU job per frame: per present interval inside the PERF window, the sum of the firmware exact times of the jobs that
    complete in it (compute jobs; render jobs carry no exact time). ms per frame."""
    import agx_k48_timing as t
    import agx_gpu_frame_breakdown as B
    with t.open_log(path) as fh:
        raw = [l.rstrip("\r\n") for l in fh if l.startswith(t.TAGS)]
    pid, hz, jobs, presents = B.parse(raw)
    B.timeline(jobs, hz)
    if len(presents) < 2:
        return []
    t0 = presents[0]; lo, hi = t0 + int(t_lo_s * hz), t0 + int(t_hi_s * hz)
    ps = [p for p in presents if lo <= p <= hi]
    ex = sorted((j["cmp"], j["exact"]) for j in jobs if j.get("exact") is not None)
    import bisect
    keys = [c for c, _ in ex]; out = []
    for a, b in zip(ps, ps[1:]):
        i, k = bisect.bisect_left(keys, a), bisect.bisect_left(keys, b)
        out.append(sum(e for _, e in ex[i:k]))
    return out


def word(d, lo, hi, r):
    if hi - lo > 0.02:
        return "INVALID"
    if d <= -2 * r and hi < 0:
        return "IMPROVES"
    if abs(d) < 2 * r:
        return "NEUTRAL"
    if d >= 2 * r and lo > 0:
        return "WORSE"
    return "INCONCLUSIVE"


def summary_r2(spec, launch=None, out=sys.stdout):
    """Per arm and kernel group: dT_g = median(arm) - median(off1..off3 pooled), r_g = max off-pair drift (floor 0.0015).
    A kernel arm's own group gives that kernel's word; its other groups must read NEUTRAL (their compile is off), else
    ENVIRONMENT. Frame: dF = median GPU job per frame (arm) - off pooled, with CI and r_F (off drift, floor 0.0015).
    STANDING KEEP RULE: all-keep dF <= -0.05 with CI below 0 (launch wall cost judged separately). launch = {arm: (sum_ms,
    span_ms)} from l1r2_check.py launch."""
    global GROUP_TAGS
    GROUP_TAGS = tuple(GROUPS2.values())   # segments end at any of the four split tags
    offs = sorted(k for k in spec if k.startswith("off"))
    rng = random.Random(3033)
    rc = 0
    if len(offs) < 2:
        print(f"L1R2_VERDICT INVALID (off arms {offs})", file=out)
        return 1
    res = {}
    for g, tag in GROUPS2.items():
        t = {}
        for name, path in spec.items():
            try:
                t[name] = load(path, tag, 0)
            except (OSError, ValueError) as e:
                print(f"L1R2_ARM {g} {name} INVALID (unreadable: {e})", file=out)
                t[name] = []
        meta = {k: load.meta.get((p, tag), (0, 0.0, 0)) for k, p in spec.items()}
        modes = {m[0] for m in meta.values()}
        low = [k for k, m in meta.items() if m[1] < 0.95]
        small = [k for k, v in t.items() if len(v) < 500]
        print(f"L1R2_SEGMENTS {g} " + " ".join(f"{k} shape {m[0]} share {m[1]:.3f} n {m[2]}" for k, m in sorted(meta.items())), file=out)
        if len(modes) != 1 or low or small:
            print(f"L1R2_GROUP {g} INVALID (modes {sorted(modes)}, share < 0.95 {low}, < 500 jobs {small})", file=out)
            rc = 1
            continue
        med = {k: st.median(v) for k, v in t.items()}
        r = max(R_FLOOR, max(abs(med[a] - med[b]) for a in offs for b in offs))
        off = [x for k in offs for x in t[k]]
        print(f"L1R2_GROUP {g} r {r:.4f} " + " ".join(f"{k} {med[k]:.4f}" for k in sorted(med)), file=out)
        for a in ARMS2:
            if a not in t:
                continue
            d = st.median(t[a]) - st.median(off)
            lo, hi = boot_ci(t[a], off, rng)
            w = word(d, lo, hi, r)
            note = ""
            if a in GROUPS2 and a != g and w != "NEUTRAL":
                note = " ENVIRONMENT (this group's compile is off in this arm)"
            res[(a, g)] = (w, d, note)
            print(f"L1R2_D {a} {g} dT {d:.4f} CI [{lo:.4f}, {hi:.4f}] r {r:.4f} {w}{note}", file=out)
    # per kernel KEEP / DROP from its own arm
    for g in GROUPS2:
        if (g, g) in res:
            w, d, _ = res[(g, g)]
            env = [a for a in GROUPS2 if a != g and (a, g) in res and res[(a, g)][2]]
            print(f"L1R2_KERNEL {g} {'KEEP' if w == 'IMPROVES' else 'DROP'} ({w}, dT {d:.4f}{'; ENVIRONMENT in ' + ','.join(env) if env else ''})", file=out)
        else:
            print(f"L1R2_KERNEL {g} INVALID (group not read)", file=out)
            rc = 1
    # frame
    f = {}
    for name, path in spec.items():
        try:
            f[name] = frame_jobs(path)
        except (OSError, ValueError) as e:
            print(f"L1R2_FRAME {name} INVALID (unreadable: {e})", file=out)
            f[name] = []
    if any(len(f.get(k, [])) < 500 for k in offs):
        print("L1R2_FRAME INVALID (off arms < 500 frames)", file=out)
        print("L1R2_VERDICT INVALID (frame not read)", file=out)
        return 1
    fm = {k: st.median(v) for k, v in f.items() if len(v) >= 500}
    rF = max(R_FLOOR, max(abs(fm[a] - fm[b]) for a in offs for b in offs))
    offf = [x for k in offs for x in f[k]]
    print(f"L1R2_FRAME r {rF:.4f} " + " ".join(f"{k} {fm[k]:.4f}" for k in sorted(fm)), file=out)
    dF = {}
    for a in ARMS2:
        if a in fm:
            d = st.median(f[a]) - st.median(offf)
            lo, hi = boot_ci(f[a], offf, rng)
            dF[a] = (d, lo, hi)
            L = launch.get(a) if launch else None
            Lo = [launch[k] for k in offs if launch and k in launch]
            lc = ""
            if L and Lo:
                lc = f" launch sum {L[0]:.1f} ms span {L[1]:.1f} ms (off mean sum {sum(x[0] for x in Lo) / len(Lo):.1f} span {sum(x[1] for x in Lo) / len(Lo):.1f}; added {L[0] - sum(x[0] for x in Lo) / len(Lo):+.1f} ms compile)"
            print(f"L1R2_DF {a} {d:+.4f} CI [{lo:.4f}, {hi:.4f}] r {rF:.4f} {word(d, lo, hi, rF)}{lc}", file=out)
    if "allL2" in dF and "allkeep" in dF:
        lo, hi = boot_ci(f["allL2"], f["allkeep"], rng)
        print(f"L1R2_FALLBACK_PRICE allL2 - allkeep {st.median(f['allL2']) - st.median(f['allkeep']):+.4f} CI [{lo:.4f}, {hi:.4f}] (reported, no verdict)", file=out)
    if "allkeep" not in dF:
        print("L1R2_VERDICT INVALID (all-keep frame not read)", file=out)
        return 1
    d, lo, hi = dF["allkeep"]
    gain = d <= -0.05 and hi < 0
    print(f"L1R2_VERDICT all-keep dF {d:+.4f} CI [{lo:.4f}, {hi:.4f}] -> {'GAIN_MET (KEEP only if the production-form launch wall cost <= 0.5 s)' if gain else 'DROP (gain < 0.05 ms/frame or CI not below 0: L1 stays a diagnostic switch)'}", file=out)
    return rc


# ---------------------------------------------------------------- KIT-CORDER (BEFORE-CORDER.txt): l1_summary.py cord --arm ...
ARMS_CORD = ("mc1trav", "ordtrav", "ordk49", "ordk48", "orderall", "cwarall")
ARM_GROUP = {"mc1trav": "traversal", "ordtrav": "traversal", "ordk49": "k49", "ordk48": "k48"}
ORDER_ARMS = ("ordtrav", "ordk49", "ordk48", "orderall")
PER_SHAPE = {"traversal": 1}     # traversal: one full-span segment per cycle (five launches); segments_from starts a
                                 # segment only at the first replay of a same-tag run (the nested 1j..4j suffix spans are gone)
# KIT-CROW (architect 2026-12-04, after EXP3083): de951f8f is read scene-aligned. Its segment follows the GravityMark scene
# (EXP3083: the same 5.9 -> 11.0 ms trajectory in all nine arms, 20-bin medians equal to +-0.05 ms), so the pooled median
# sits on a steep part of a scene mixture and its bootstrap CI was ~0.13 ms (r 0.0143: every kernel arm ENVIRONMENT).
# Scene reading: each arm's modal-shape segments in log order are aligned to the off reference trajectory by the lag
# (|lag| <= SCENE_LAG segments) that minimises the spread of the paired differences around their median (level-invariant); dT = median of the paired differences; CI = block
# bootstrap (blocks of SCENE_BLOCK consecutive pairs: neighbouring segments share the scene); r = max |paired median| over
# off pairs (floor 0.0015). On the EXP3083 logs: CI width 0.006-0.015, off pairs 0.004-0.010.
SCENE = ("de951f8f",)
SCENE_LAG = 60
SCENE_BLOCK = 50
SCENE_MIN = 2000


def segments_from(reps, submits, jobs, lo, hi, tags, compute_kind):
    """Pure segmentation: {tag: [((submits, compute jobs), exact ms)]}. A segment starts at the FIRST replay of a run of
    consecutive same-tag replays and ends at the next replay of another tag; it holds the submits that start after the
    start replay and return before the end replay. Only the first replay of a run starts a segment: a later replay of
    the same run would start a nested suffix span of the same launches (EXP3104 traversal: five launches per cycle gave
    five nested shapes 1j..5j, and the old sum over shapes counted launch k k+1 times, ~3.2x the full span; finding and
    architect ruling 2026-12-05). Runs of one replay (k48, k49, de951f8f) are unchanged."""
    import bisect
    befores = [s[1] for s in submits]
    out = {g: [] for g in tags}
    for k, (q, tt) in enumerate(reps):
        if k > 0 and reps[k - 1][1] == tt:
            continue
        q2 = next((qq for qq, t2 in reps[k + 1:] if t2 != tt), None)
        if q2 is None:
            continue
        a = bisect.bisect_left(befores, q)
        idx = [i for i in range(a, len(submits)) if submits[i][1] <= q2 and submits[i][2] <= q2]
        comp = [i for i in idx if jobs[i]["kind"] == compute_kind]
        if not comp or any(jobs[i].get("exact") is None for i in comp):
            continue
        last = max(jobs[i]["cmp"] for i in idx)
        if lo <= last <= hi:
            out[tt].append(((len(idx), len(comp)), sum(jobs[i]["exact"] for i in comp)))
    return out


def segments(path, tag):
    """All (shape, ms) segments of a group, any shape (load_group's segmentation; GROUP_TAGS end a segment)."""
    import collections, bisect
    import agx_k48_timing as t
    import agx_gpu_frame_breakdown as B
    key = (path, tag, tuple(GROUP_TAGS))
    if key in segments.cache:
        return segments.cache[key]
    with t.open_log(path) as fh:
        raw = [l.rstrip("\r\n") for l in fh if l.startswith(t.TAGS) or l.startswith(("measure-d3d12-split-replay ",
                                                                                        "measure-umd-submit "))]
    pid, hz, jobs, presents = B.parse([l for l in raw if l.startswith(t.TAGS)])
    B.timeline(jobs, hz)
    vas = {}
    for l in raw:
        if l.startswith("measure-gpu-completion ") and f" pid={pid} " in l:
            w = [int(x, 16) for x in l.split()[6:]]
            if len(w) == 13:
                vas[w[0] | w[1] << 32] = w[2] | w[3] << 32
    for j in jobs:
        j["va"] = vas.get(j["seq"])
    submits = t.umd_submits(raw, pid)
    if t.align(jobs, submits) < 0.99:
        raise ValueError(f"{path}: UMD submits do not pair with completions")
    reps = t.split_replays(raw, set(GROUP_TAGS))
    t0 = presents[0] if presents else 0
    lo, hi = t0 + int(10.0 * hz), t0 + int(70.0 * hz)
    out = segments_from(reps, submits, jobs, lo, hi, GROUP_TAGS, B.COMPUTE)
    for g in GROUP_TAGS:                       # segments only (a few thousand tuples per group): every log parsed once
        segments.cache[(path, g, tuple(GROUP_TAGS))] = out[g]
    return out[tag]


segments.cache = {}


def shaped(path, tag, nshape):
    """Per-shape reading of a group: ({shape: [ms]} of the nshape most common shapes, share of segments in them, segments)."""
    import collections
    segs = segments(path, tag)
    if not segs:
        return {}, 0.0, 0
    top = [s for s, _ in collections.Counter(n for n, _ in segs).most_common(nshape)]
    by = {s: [e for n, e in segs if n == s] for s in top}
    return by, sum(len(v) for v in by.values()) / len(segs), len(segs)


def boot_median(xs, rng):
    """One bootstrap replicate of statistics.median(rng.choices(xs, k=n)), drawn exactly from the order-statistic law
    (xs sorted): the j-th smallest of n uniform draws is U_(j) ~ Beta(j, n-j+1) and index ceil(n U); for even n the next
    order statistic is U_(j) + (1 - U_(j)) Beta(1, n-j). Same distribution as resampling, O(1) per replicate."""
    n = len(xs); m = (n + 1) // 2
    u = rng.betavariate(m, n - m + 1)
    lo = xs[min(n - 1, int(n * u))]
    if n % 2:
        return lo
    v = u + (1 - u) * rng.betavariate(1, n - m)
    return (lo + xs[min(n - 1, int(n * v))]) / 2


def boot_ci_fast(a, b, rng):
    sa, sb = sorted(a), sorted(b)
    bs = sorted(boot_median(sa, rng) - boot_median(sb, rng) for _ in range(NB))
    return bs[int(0.025 * NB)], bs[int(0.975 * NB) - 1]


def boot_ci_shapes(a, b, rng):
    """Joint bootstrap of sum over shapes of (median(a_s) - median(b_s)): every replicate resamples every shape."""
    ss = sorted(a)
    sa = {s: sorted(a[s]) for s in ss}; sb = {s: sorted(b[s]) for s in ss}
    bs = sorted(sum(boot_median(sa[s], rng) - boot_median(sb[s], rng) for s in ss) for _ in range(NB))
    return bs[int(0.025 * NB)], bs[int(0.975 * NB) - 1]


def scene_lag(x, y):
    """lag L (|L| <= SCENE_LAG) minimising the spread of the paired differences d_i = x[i + L] - y[i] around their median
    (median |d_i - median d|) over the middle of y: level-invariant, so a uniform speed change does not move the lag (the
    scene rises and falls, so a wrong lag adds +-slope x lag and widens the spread)."""
    i0 = SCENE_LAG; i1 = min(len(y), len(x)) - SCENE_LAG
    best = None
    for L in range(-SCENE_LAG, SCENE_LAG + 1):
        d = [x[i + L] - y[i] for i in range(i0, i1)]
        c = st.median(d)
        m = st.median(abs(v - c) for v in d)
        if best is None or m < best[0]:
            best = (m, L)
    return best[1]


def scene_pairs(x, y, L):
    return [x[i + L] - y[i] for i in range(max(0, -L), min(len(y), len(x) - L))]


def scene_ref(t, offs):
    """off reference trajectory: off arms aligned to the first off arm, mean per position where every off arm has one."""
    base = t[offs[0]]; cols = [base]
    for k in offs[1:]:
        L = scene_lag(t[k], base); cols.append([t[k][i + L] if 0 <= i + L < len(t[k]) else None for i in range(len(base))])
    return [sum(c[i] for c in cols) / len(cols) for i in range(len(base)) if all(c[i] is not None for c in cols)]


def boot_ci_blocks(d, rng):
    bl = [d[i:i + SCENE_BLOCK] for i in range(0, len(d) - SCENE_BLOCK + 1, SCENE_BLOCK)]
    bs = sorted(st.median([v for b in rng.choices(bl, k=len(bl)) for v in b]) for _ in range(NB))
    return bs[int(0.025 * NB)], bs[int(0.975 * NB) - 1]


def word_w(d, lo, hi, r, width):
    """word() with the CI width limit as a parameter (per-shape groups: 0.02 x sqrt(shapes), the shapes' CIs in quadrature)."""
    if hi - lo > width:
        return "INVALID"
    if d <= -2 * r and hi < 0:
        return "IMPROVES"
    if abs(d) < 2 * r:
        return "NEUTRAL"
    if d >= 2 * r and lo > 0:
        return "WORSE"
    return "INCONCLUSIVE"


def read_groups(spec, arm_group, rng, out, P="CORD"):
    """Group readings of every non-off arm against the off arms pooled. Single-shape groups: load_group's modal-shape rule
    (share >= 0.95, >= 500 segments, one shape over all arms). PER_SHAPE groups: the same nshape shapes in every arm, each
    >= 500 segments, share of those shapes >= 0.95; dT = sum of per-shape median differences, joint bootstrap CI;
    r = max over off pairs of |sum of per-shape median differences| (floor 0.0015; one off arm: the floor).
    Returns ({(arm, group): (word, dT, lo, hi)}, rc). The other groups of a kernel arm must read NEUTRAL, else ENVIRONMENT."""
    offs = sorted(k for k in spec if k.startswith("off"))
    res, rc = {}, 0
    for g, tag in GROUPS2.items():
        ns = PER_SHAPE.get(g)
        t, meta = {}, {}
        for name, path in spec.items():
            try:
                if ns:
                    by, share, nseg = shaped(path, tag, ns)
                    t[name] = by; meta[name] = (tuple(sorted(by)), share, nseg)
                else:
                    segs = segments(path, tag)
                    import collections
                    mode = collections.Counter(n for n, _ in segs).most_common(1)[0][0] if segs else 0
                    t[name] = [e for n, e in segs if n == mode]
                    meta[name] = (mode, len(t[name]) / len(segs) if segs else 0.0, len(segs))
            except (OSError, ValueError) as e:
                print(f"{P}_ARM {g} {name} INVALID (unreadable: {e})", file=out)
                t[name] = {} if ns else []; meta[name] = (0, 0.0, 0)
        modes = {m[0] for m in meta.values()}
        low = [k for k, m in meta.items() if m[1] < 0.95]
        if ns:
            small = [k for k, v in t.items() if len(v) != ns or any(len(x) < 500 for x in v.values())]
        else:
            small = [k for k, v in t.items() if len(v) < (SCENE_MIN if g in SCENE else 500)]
        print(f"{P}_SEGMENTS {g} " + " ".join(f"{k} shape {m[0]} share {m[1]:.3f} n {m[2]}" for k, m in sorted(meta.items())), file=out)
        if len(modes) != 1 or low or small or not offs:
            print(f"{P}_GROUP {g} INVALID (shapes {sorted(map(str, modes))}, share < 0.95 {low}, < 500 segments {small}, off arms {offs})", file=out)
            rc = 1
            continue
        if ns:
            shapes = sorted(next(iter(t.values())))
            med = {k: {s: st.median(v[s]) for s in shapes} for k, v in t.items()}
            off = {s: [x for k in offs for x in t[k][s]] for s in shapes}
            offm = {s: st.median(off[s]) for s in shapes}
            r = max([R_FLOOR * ns] + [abs(sum(med[a][s] - med[b][s] for s in shapes)) for a in offs for b in offs])
            print(f"{P}_GROUP {g} per-shape r {r:.4f} " + " ".join(f"{k} " + "/".join(f"{med[k][s]:.4f}" for s in shapes) for k in sorted(med))
                  + " (shapes " + " ".join(f"{s[1]}j" for s in shapes) + ")", file=out)
            for a in spec:
                if a in offs:
                    continue
                per = [med[a][s] - offm[s] for s in shapes]
                d = sum(per)
                lo, hi = boot_ci_shapes(t[a], off, rng)
                w = word_w(d, lo, hi, r, 0.02 * ns ** 0.5)
                note = " ENVIRONMENT (this group's compile is off in this arm)" if a in arm_group and arm_group[a] != g and w != "NEUTRAL" else ""
                res[(a, g)] = (w, d, lo, hi)
                print(f"{P}_SHAPE {a} {g} " + " ".join(f"{s[1]}j {x:+.4f}" for s, x in zip(shapes, per)), file=out)
                print(f"{P}_D {a} {g} dT {d:.4f} CI [{lo:.4f}, {hi:.4f}] r {r:.4f} {w}{note}", file=out)
        elif g in SCENE:
            ref = scene_ref(t, offs)
            lag = {k: scene_lag(v, ref) for k, v in t.items()}
            pm = {k: st.median(scene_pairs(v, ref, lag[k])) for k, v in t.items()}
            pair = lambda a, b: st.median(scene_pairs(t[a], t[b], scene_lag(t[a], t[b])))
            r = max([R_FLOOR] + [abs(pair(a, b)) for a in offs for b in offs if a != b])
            print(f"{P}_GROUP {g} scene r {r:.4f} ref n {len(ref)} " + " ".join(f"{k} {pm[k]:+.4f} lag {lag[k]:+d}" for k in sorted(pm))
                  + " (paired median vs the off reference trajectory)", file=out)
            for a in spec:
                if a in offs:
                    continue
                dd = scene_pairs(t[a], ref, lag[a]); d = st.median(dd)
                lo, hi = boot_ci_blocks(dd, rng)
                w = word(d, lo, hi, r)
                note = " ENVIRONMENT (this group's compile is off in this arm)" if a in arm_group and arm_group[a] != g and w != "NEUTRAL" else ""
                res[(a, g)] = (w, d, lo, hi)
                print(f"{P}_D {a} {g} dT {d:.4f} CI [{lo:.4f}, {hi:.4f}] r {r:.4f} {w}{note} (scene-aligned, n {len(dd)})", file=out)
        else:
            med = {k: st.median(v) for k, v in t.items()}
            r = max([R_FLOOR] + [abs(med[a] - med[b]) for a in offs for b in offs])
            off = [x for k in offs for x in t[k]]
            print(f"{P}_GROUP {g} r {r:.4f} " + " ".join(f"{k} {med[k]:.4f}" for k in sorted(med)), file=out)
            for a in spec:
                if a in offs:
                    continue
                d = st.median(t[a]) - st.median(off)
                lo, hi = boot_ci_fast(t[a], off, rng)
                w = word(d, lo, hi, r)
                note = " ENVIRONMENT (this group's compile is off in this arm)" if a in arm_group and arm_group[a] != g and w != "NEUTRAL" else ""
                res[(a, g)] = (w, d, lo, hi)
                print(f"{P}_D {a} {g} dT {d:.4f} CI [{lo:.4f}, {hi:.4f}] r {r:.4f} {w}{note}", file=out)
    return res, rc


def summary_cord(spec, launch=None, out=sys.stdout, invalid=()):
    """KIT-CORDER reading (BEFORE-CORDER.txt). Groups by read_groups (traversal per launch shape). Per kernel arm KEEP when its
    own group IMPROVES with every other group NEUTRAL. ORDER(trav) - MC1(trav) = the preference's increment (reported).
    Frame dF per arm (GPU job per frame, jobsplit3 compute_exact_ms_per_frame), r_F = off drift (floor 0.0015).
    C-ORDER KEEP RULE: orderall gain -dF >= max(0.05, 2 x r_F) with CI below 0 AND no ORDER arm WORSE (frame or its own
    group); else DROP. C-WAR KEEP RULE: the same on cwarall alone (no C-WAR kernel arms); C-WAR INVALID when its armcheck
    failed (invalid). MC1 KEEP judged by mc1trav's traversal word alone. launch = {arm: (sum_ms, span_ms)}."""
    global GROUP_TAGS
    GROUP_TAGS = tuple(GROUPS2.values())
    offs = sorted(k for k in spec if k.startswith("off"))
    rng = random.Random(3035)
    if len(offs) < 2:
        print(f"CORD_VERDICT INVALID (off arms {offs})", file=out)
        return 1
    res, rc = read_groups(spec, ARM_GROUP, rng, out)
    for a, g in ARM_GROUP.items():
        if a not in spec:
            continue
        if (a, g) not in res:
            print(f"CORD_KERNEL {a} {g} INVALID (group not read)", file=out); rc = 1; continue
        w, d = res[(a, g)][:2]
        env = [x for (b, x), v in res.items() if b == a and x != g and v[0] != "NEUTRAL"]
        k = "KEEP" if w == "IMPROVES" and not env else "DROP"
        print(f"CORD_KERNEL {a} {g} {k} ({w}, dT {d:.4f}{'; ENVIRONMENT in ' + ','.join(env) if env else ''})", file=out)
    if "ordtrav" in spec and "mc1trav" in spec and ("ordtrav", "traversal") in res and ("mc1trav", "traversal") in res:
        by_o, _, _ = shaped(spec["ordtrav"], GROUPS2["traversal"], PER_SHAPE["traversal"])
        by_m, _, _ = shaped(spec["mc1trav"], GROUPS2["traversal"], PER_SHAPE["traversal"])
        if sorted(by_o) == sorted(by_m):
            d = sum(st.median(by_o[s]) - st.median(by_m[s]) for s in by_o)
            lo, hi = boot_ci_shapes(by_o, by_m, rng)
            print(f"CORD_INCREMENT ordtrav - mc1trav traversal {d:+.4f} CI [{lo:.4f}, {hi:.4f}] (the preference's increment, reported)", file=out)
    f = {}
    for name, path in spec.items():
        try:
            f[name] = frame_jobs(path)
        except (OSError, ValueError) as e:
            print(f"CORD_FRAME {name} INVALID (unreadable: {e})", file=out)
            f[name] = []
    if any(len(f.get(k, [])) < 500 for k in offs):
        print("CORD_FRAME INVALID (off arms < 500 frames)", file=out)
        print("CORD_VERDICT INVALID (frame not read)", file=out)
        return 1
    fm = {k: st.median(v) for k, v in f.items() if len(v) >= 500}
    rF = max(R_FLOOR, max(abs(fm[a] - fm[b]) for a in offs for b in offs))
    offf = [x for k in offs for x in f[k]]
    print(f"CORD_FRAME r {rF:.4f} " + " ".join(f"{k} {fm[k]:.4f}" for k in sorted(fm)), file=out)
    dF = {}
    for a in spec:
        if a in offs or a not in fm:
            continue
        d = st.median(f[a]) - st.median(offf)
        lo, hi = boot_ci_fast(f[a], offf, rng)
        dF[a] = (d, lo, hi)
        L = launch.get(a) if launch else None
        Lo = [launch[k] for k in offs if launch and k in launch]
        lc = ""
        if L and Lo:
            lc = f" launch sum {L[0]:.1f} ms span {L[1]:.1f} ms (off mean sum {sum(x[0] for x in Lo) / len(Lo):.1f} span {sum(x[1] for x in Lo) / len(Lo):.1f}; added {L[0] - sum(x[0] for x in Lo) / len(Lo):+.1f} ms compile)"
        print(f"CORD_DF {a} {d:+.4f} CI [{lo:.4f}, {hi:.4f}] r {rF:.4f} {word(d, lo, hi, rF)}{lc}", file=out)

    def keep(allarm, arms, what):
        if allarm in invalid:
            print(f"CORD_VERDICT {what} INVALID ({allarm} armcheck failed: excluded from the reading)", file=out); return 1
        if allarm not in dF:
            print(f"CORD_VERDICT {what} INVALID ({allarm} frame not read)", file=out); return 1
        d, lo, hi = dF[allarm]
        need = max(0.05, 2 * rF)
        worse = [a for a in arms if a in dF and word(*dF[a], rF) == "WORSE"] + \
                [f"{a}:{ARM_GROUP[a]}" for a in arms if a in ARM_GROUP and (a, ARM_GROUP[a]) in res and res[(a, ARM_GROUP[a])][0] == "WORSE"]
        ok = -d >= need and hi < 0 and not worse
        why = (f"gain {-d:.4f} >= {need:.4f}, CI below 0, no arm WORSE" if ok else
               f"gain {-d:.4f} vs need {need:.4f} (CI hi {hi:.4f}){'; WORSE ' + ','.join(worse) if worse else ''}")
        print(f"CORD_VERDICT {what} {allarm} dF {d:+.4f} CI [{lo:.4f}, {hi:.4f}] -> {'KEEP' if ok else 'DROP'} ({why})"
              + ("" if ok else f": {what} stays a diagnostic switch"), file=out)
        return 0
    rc |= keep("orderall", ORDER_ARMS, "C-ORDER")
    if "cwarall" in spec or "cwarall" in invalid:
        rc |= keep("cwarall", ("cwarall",), "C-WAR")
    return rc


# ---------------------------------------------------------------- KIT-CROW (BEFORE-CROW.txt): l1_summary.py crow --arm ...
ROW_ARM_GROUP = {"rowk48": "k48", "rowk49": "k49", "rowde9": "de951f8f"}
ROW_ARMS = ("rowk48", "rowk49", "rowde9", "rowall")
ORDSET_ARMS = ("rowk48", "rowk49", "rowde9", "rowall", "ordset")


def summary_crow(spec, launch=None, out=sys.stdout):
    """KIT-CROW reading (BEFORE-CROW.txt). Groups by read_groups (traversal per launch shape, de951f8f scene-aligned). Per
    kernel arm KEEP when its own group IMPROVES with every other group NEUTRAL. Frame dF per arm (GPU job per frame,
    jobsplit3 compute_exact_ms_per_frame), r_F = off drift (floor 0.0015).
    C-ROW KEEP RULE: rowall gain -dF >= max(0.05, 2 x r_F) with CI below 0 AND no ROW arm WORSE (frame or its own group).
    ORDERING SET (one candidate: C-ROW on k48 / k49 / de951f8f + C-ORDER on traversal, by TAGS): the same rule on ordset with
    every ROW arm and ordset itself (frame, own groups, ordset's traversal group); ordset - rowall on traversal and on the
    frame = the C-ORDER(traversal) increment (reported). launch = {arm: (sum_ms, span_ms)}."""
    global GROUP_TAGS
    GROUP_TAGS = tuple(GROUPS2.values())
    offs = sorted(k for k in spec if k.startswith("off"))
    rng = random.Random(3036)
    if len(offs) < 2:
        print(f"CROW_VERDICT INVALID (off arms {offs})", file=out)
        return 1
    res, rc = read_groups(spec, ROW_ARM_GROUP, rng, out, P="CROW")
    for a, g in ROW_ARM_GROUP.items():
        if a not in spec:
            continue
        if (a, g) not in res:
            print(f"CROW_KERNEL {a} {g} INVALID (group not read)", file=out); rc = 1; continue
        w, d = res[(a, g)][:2]
        env = [x for (b, x), v in res.items() if b == a and x != g and v[0] != "NEUTRAL"]
        k = "KEEP" if w == "IMPROVES" and not env else "DROP"
        print(f"CROW_KERNEL {a} {g} {k} ({w}, dT {d:.4f}{'; ENVIRONMENT in ' + ','.join(env) if env else ''})", file=out)
    if "ordset" in spec and "rowall" in spec and ("ordset", "traversal") in res and ("rowall", "traversal") in res:
        by_o, _, _ = shaped(spec["ordset"], GROUPS2["traversal"], PER_SHAPE["traversal"])
        by_r, _, _ = shaped(spec["rowall"], GROUPS2["traversal"], PER_SHAPE["traversal"])
        if sorted(by_o) == sorted(by_r):
            d = sum(st.median(by_o[s]) - st.median(by_r[s]) for s in by_o)
            lo, hi = boot_ci_shapes(by_o, by_r, rng)
            print(f"CROW_INCREMENT ordset - rowall traversal {d:+.4f} CI [{lo:.4f}, {hi:.4f}] (C-ORDER(traversal) increment, reported)", file=out)
    f = {}
    for name, path in spec.items():
        try:
            f[name] = frame_jobs(path)
        except (OSError, ValueError) as e:
            print(f"CROW_FRAME {name} INVALID (unreadable: {e})", file=out)
            f[name] = []
    if any(len(f.get(k, [])) < 500 for k in offs):
        print("CROW_FRAME INVALID (off arms < 500 frames)", file=out)
        print("CROW_VERDICT INVALID (frame not read)", file=out)
        return 1
    fm = {k: st.median(v) for k, v in f.items() if len(v) >= 500}
    rF = max(R_FLOOR, max(abs(fm[a] - fm[b]) for a in offs for b in offs))
    offf = [x for k in offs for x in f[k]]
    print(f"CROW_FRAME r {rF:.4f} " + " ".join(f"{k} {fm[k]:.4f}" for k in sorted(fm)), file=out)
    dF = {}
    for a in spec:
        if a in offs or a not in fm:
            continue
        d = st.median(f[a]) - st.median(offf)
        lo, hi = boot_ci_fast(f[a], offf, rng)
        dF[a] = (d, lo, hi)
        L = launch.get(a) if launch else None
        Lo = [launch[k] for k in offs if launch and k in launch]
        lc = ""
        if L and Lo:
            lc = f" launch sum {L[0]:.1f} ms span {L[1]:.1f} ms (off mean sum {sum(x[0] for x in Lo) / len(Lo):.1f} span {sum(x[1] for x in Lo) / len(Lo):.1f}; added {L[0] - sum(x[0] for x in Lo) / len(Lo):+.1f} ms compile)"
        print(f"CROW_DF {a} {d:+.4f} CI [{lo:.4f}, {hi:.4f}] r {rF:.4f} {word(d, lo, hi, rF)}{lc}", file=out)
    if "ordset" in dF and "rowall" in dF:
        print(f"CROW_INCREMENT ordset - rowall frame {dF['ordset'][0] - dF['rowall'][0]:+.4f} (reported)", file=out)

    def keep(allarm, arms, what):
        if allarm not in dF:
            print(f"CROW_VERDICT {what} INVALID ({allarm} frame not read)", file=out); return 1
        d, lo, hi = dF[allarm]
        need = max(0.05, 2 * rF)
        own = dict(ROW_ARM_GROUP); own["ordset"] = "traversal"
        worse = [a for a in arms if a in dF and word(*dF[a], rF) == "WORSE"] + \
                [f"{a}:{own[a]}" for a in arms if a in own and (a, own[a]) in res and res[(a, own[a])][0] == "WORSE"]
        ok = -d >= need and hi < 0 and not worse
        why = (f"gain {-d:.4f} >= {need:.4f}, CI below 0, no arm WORSE" if ok else
               f"gain {-d:.4f} vs need {need:.4f} (CI hi {hi:.4f}){'; WORSE ' + ','.join(worse) if worse else ''}")
        print(f"CROW_VERDICT {what} {allarm} dF {d:+.4f} CI [{lo:.4f}, {hi:.4f}] -> {'KEEP' if ok else 'DROP'} ({why})"
              + ("" if ok else f": {what} stays diagnostic"), file=out)
        return 0
    rc |= keep("rowall", ROW_ARMS, "C-ROW")
    if "ordset" in spec:
        rc |= keep("ordset", ORDSET_ARMS, "ORDERING-SET")
    return rc


# ---------------------------------------------------------------- KIT-CROWP (BEFORE-CROWP.txt): l1_summary.py crowp --arm ...
def frame_word(d, lo, hi, r):
    """The frame word (architect ruling 2026-12-04 after EXP3084): no CI width limit (the 0.02 limit of word() belongs to
    the kernel-group readings; frame CIs are ~0.05 wide and made every frame word INVALID, so the frame-WORSE leg could
    never fire). WORSE = d >= 2 r and lo > 0; IMPROVES = d <= -2 r and hi < 0; NEUTRAL = |d| < 2 r."""
    if d <= -2 * r and hi < 0:
        return "IMPROVES"
    if abs(d) < 2 * r:
        return "NEUTRAL"
    if d >= 2 * r and lo > 0:
        return "WORSE"
    return "INCONCLUSIVE"


CROWP_EXP3084_ROWALL = -0.1400   # EXP3084 rowall pooled frame dF (cross-boot: information only)


def scene_frame_info(f, offs, rng, out, P):
    """Information column (not the rule): scene-aligned frame reading with the two validated fixes (CI half-width
    sqrt(h_block^2 + r_off^2); INVALID at |lag| >= 0.8 SCENE_LAG or a frame count off the off mean by > 3 %)."""
    lagmax = int(0.8 * SCENE_LAG)
    pr = {}
    for i, a in enumerate(offs):
        for b in offs[i + 1:]:
            L = scene_lag(f[a], f[b]); pr[(a, b)] = (st.median(scene_pairs(f[a], f[b], L)), L)
    r = max([R_FLOOR] + [abs(v[0]) for v in pr.values()])
    nref = sum(len(f[k]) for k in offs) / len(offs)
    def one(x, y, ny):
        L = scene_lag(x, y); d = scene_pairs(x, y, L); lo, hi = boot_ci_blocks(d, rng); m = st.median(d)
        w = ((hi - lo) / 2) ** 2 + r * r
        why = ([f"lag {L:+d} >= {lagmax}"] if abs(L) >= lagmax else []) + ([f"frames {len(x)} vs {ny:.0f}"] if abs(len(x) - ny) > 0.03 * ny else [])
        return m, m - w ** 0.5, m + w ** 0.5, L, why
    for (a, b) in pr:
        m, lo, hi, L, why = one(f[a], f[b], len(f[b]))
        print(f"{P}_SCENE_OFFPAIR {a}-{b} {m:+.4f} CI [{lo:+.4f}, {hi:+.4f}] lag {L:+d} zero_in={lo <= 0 <= hi}"
              + (" INVALID " + "; ".join(why) if why else "") + " (information)", file=out)
    ref = scene_ref({k: f[k] for k in offs}, offs)
    for a in sorted(f):
        if a in offs or len(f[a]) < 500:
            continue
        m, lo, hi, L, why = one(f[a], ref, nref)
        print(f"{P}_SCENE_DF {a} {m:+.4f} CI [{lo:+.4f}, {hi:+.4f}] lag {L:+d} r_off {r:.4f}"
              + (" INVALID " + "; ".join(why) if why else "") + " (information)", file=out)


def summary_crowp(spec, launch=None, out=sys.stdout):
    """KIT-CROWP reading (BEFORE-CROWP.txt): off1 | auto1 | off2 | auto2 | off3, auto = the promotion compile (C-ROW default
    on, keep rule, no tags), off = APPLE_AGX_SCHED_ROW=0. KEEP (architect ruling 2026-12-04): pooled auto frames (auto1 +
    auto2, jobsplit3 GPU job per frame) vs the off pool: gain -dF >= max(0.05, 2 r_F) with CI below 0; auto1 and auto2
    agree within 2 r_F (|median auto1 - median auto2| < 2 r_F); no group WORSE in either auto arm (k48, k49, de951f8f scene
    reader, traversal 5-shape); no auto arm frame-WORSE (frame_word, no width limit). r_F = off drift (floor 0.0015).
    EXP3084 rowall (-0.1400) is reported as information (cross-boot), not used by the rule."""
    global GROUP_TAGS
    GROUP_TAGS = tuple(GROUPS2.values())
    offs = sorted(k for k in spec if k.startswith("off"))
    autos = sorted(k for k in spec if k.startswith("auto"))
    rng = random.Random(3039)
    if len(offs) < 2 or len(autos) != 2:
        print(f"CROWP_VERDICT INVALID (off arms {offs}, auto arms {autos})", file=out)
        return 1
    res, rc = read_groups(spec, {}, rng, out, P="CROWP")
    gworse = [f"{a}:{g}" for (a, g), v in sorted(res.items()) if v[0] == "WORSE"]
    unread = [f"{a}:{g}" for a in autos for g in GROUPS2 if (a, g) not in res]
    f = {}
    for name, path in spec.items():
        try:
            f[name] = frame_jobs(path)
        except (OSError, ValueError) as e:
            print(f"CROWP_FRAME {name} INVALID (unreadable: {e})", file=out)
            f[name] = []
    if any(len(f.get(k, [])) < 500 for k in offs + autos):
        print("CROWP_FRAME INVALID (an arm < 500 frames)", file=out)
        print("CROWP_VERDICT INVALID (frame not read)", file=out)
        return 1
    fm = {k: st.median(v) for k, v in f.items()}
    rF = max(R_FLOOR, max(abs(fm[a] - fm[b]) for a in offs for b in offs))
    offf = [x for k in offs for x in f[k]]
    print(f"CROWP_FRAME r {rF:.4f} " + " ".join(f"{k} {fm[k]:.4f}" for k in sorted(fm)), file=out)
    Lo = [launch[k] for k in offs if launch and k in launch]
    fworse = []
    for a in autos:
        d = st.median(f[a]) - st.median(offf)
        lo, hi = boot_ci_fast(f[a], offf, rng)
        w = frame_word(d, lo, hi, rF)
        fworse += [a] if w == "WORSE" else []
        L = launch.get(a) if launch else None
        lc = ""
        if L and Lo:
            lc = f" launch sum {L[0]:.1f} ms span {L[1]:.1f} ms (off mean sum {sum(x[0] for x in Lo) / len(Lo):.1f} span {sum(x[1] for x in Lo) / len(Lo):.1f}; added {L[0] - sum(x[0] for x in Lo) / len(Lo):+.1f} ms compile)"
        print(f"CROWP_DF {a} {d:+.4f} CI [{lo:.4f}, {hi:.4f}] r {rF:.4f} {w}{lc}", file=out)
    pool = f[autos[0]] + f[autos[1]]
    d = st.median(pool) - st.median(offf)
    lo, hi = boot_ci_fast(pool, offf, rng)
    agree = abs(fm[autos[0]] - fm[autos[1]])
    need = max(0.05, 2 * rF)
    print(f"CROWP_DF auto-pooled {d:+.4f} CI [{lo:.4f}, {hi:.4f}] r {rF:.4f} {frame_word(d, lo, hi, rF)} | auto1-auto2 {agree:.4f} "
          f"(need < {2 * rF:.4f}) | EXP3084 rowall {CROWP_EXP3084_ROWALL:+.4f} (cross-boot, information): this run {d - CROWP_EXP3084_ROWALL:+.4f}", file=out)
    scene_frame_info(f, offs, rng, out, "CROWP")
    why = []
    if not (-d >= need):
        why.append(f"gain {-d:.4f} < {need:.4f}")
    if not (hi < 0):
        why.append(f"CI hi {hi:.4f} not below 0")
    if not (agree < 2 * rF):
        why.append(f"auto1-auto2 {agree:.4f} >= 2 r {2 * rF:.4f}")
    if gworse:
        why.append("group WORSE " + ",".join(gworse))
    if fworse:
        why.append("frame WORSE " + ",".join(fworse))
    if unread or rc:
        print(f"CROWP_VERDICT INVALID (groups not read: {unread or 'see CROWP_GROUP lines'})", file=out)
        return 1
    ok = not why
    print(f"CROWP_VERDICT C-ROW-PROMOTION auto dF {d:+.4f} CI [{lo:.4f}, {hi:.4f}] -> {'KEEP' if ok else 'DROP'} ("
          + (f"gain {-d:.4f} >= {need:.4f}, CI below 0, auto arms agree ({agree:.4f} < {2 * rF:.4f}), no group (k48 / k49 / traversal) or frame WORSE"
             if ok else "; ".join(why)) + ")", file=out)
    return 0


def summary_vec(spec, launch=None, out=sys.stdout):
    """KIT-VEC reading (BEFORE-VEC.txt): off1 | auto1 | off2 | auto2 | off3, auto = the 3044 default (VECLICM on, decided
    before C-ROW), off = APPLE_AGX_VEC_LICM=0 (= the 3042 compile). KEEP: pooled auto frames vs the off pool: gain -dF >=
    max(0.05, 2 r_F) with CI below 0; auto1 and auto2 agree within 2 r_F; no group WORSE in either auto arm among k48, k49
    and traversal; no auto arm frame-WORSE. de951f8f (= m205, C0 launch 117) is read as its own group and is NOT part of the
    DROP rule (architect ruling 2026-12-04): on it the arms compare C-ROW's rows (off) against VECLICM's 25 instructions
    (auto, C-ROW rejected after RC122); de951f8f WORSE inside a KEEP -> "PER_KERNEL_DECISION de951f8f" (a later per-kernel
    choice, not a DROP of VECLICM). r_F = off drift (floor 0.0015). The EXP3084 rowall number is not used."""
    global GROUP_TAGS
    GROUP_TAGS = tuple(GROUPS2.values())
    offs = sorted(k for k in spec if k.startswith("off"))
    autos = sorted(k for k in spec if k.startswith("auto"))
    rng = random.Random(3044)
    if len(offs) < 2 or len(autos) != 2:
        print(f"VEC_VERDICT INVALID (off arms {offs}, auto arms {autos})", file=out)
        return 1
    res, rc = read_groups(spec, {}, rng, out, P="VEC")
    gworse = [f"{a}:{g}" for (a, g), v in sorted(res.items()) if v[0] == "WORSE" and g != "de951f8f"]
    pk = [f"{a}" for (a, g), v in sorted(res.items()) if v[0] == "WORSE" and g == "de951f8f"]
    unread = [f"{a}:{g}" for a in autos for g in GROUPS2 if (a, g) not in res]
    f = {}
    for name, path in spec.items():
        try:
            f[name] = frame_jobs(path)
        except (OSError, ValueError) as e:
            print(f"VEC_FRAME {name} INVALID (unreadable: {e})", file=out)
            f[name] = []
    if any(len(f.get(k, [])) < 500 for k in offs + autos):
        print("VEC_FRAME INVALID (an arm < 500 frames)", file=out)
        print("VEC_VERDICT INVALID (frame not read)", file=out)
        return 1
    fm = {k: st.median(v) for k, v in f.items()}
    rF = max(R_FLOOR, max(abs(fm[a] - fm[b]) for a in offs for b in offs))
    offf = [x for k in offs for x in f[k]]
    print(f"VEC_FRAME r {rF:.4f} " + " ".join(f"{k} {fm[k]:.4f}" for k in sorted(fm)), file=out)
    Lo = [launch[k] for k in offs if launch and k in launch]
    fworse = []
    for a in autos:
        d = st.median(f[a]) - st.median(offf)
        lo, hi = boot_ci_fast(f[a], offf, rng)
        w = frame_word(d, lo, hi, rF)
        fworse += [a] if w == "WORSE" else []
        L = launch.get(a) if launch else None
        lc = ""
        if L and Lo:
            lc = f" launch sum {L[0]:.1f} ms span {L[1]:.1f} ms (off mean sum {sum(x[0] for x in Lo) / len(Lo):.1f} span {sum(x[1] for x in Lo) / len(Lo):.1f}; added {L[0] - sum(x[0] for x in Lo) / len(Lo):+.1f} ms compile)"
        print(f"VEC_DF {a} {d:+.4f} CI [{lo:.4f}, {hi:.4f}] r {rF:.4f} {w}{lc}", file=out)
    pool = f[autos[0]] + f[autos[1]]
    d = st.median(pool) - st.median(offf)
    lo, hi = boot_ci_fast(pool, offf, rng)
    agree = abs(fm[autos[0]] - fm[autos[1]])
    need = max(0.05, 2 * rF)
    print(f"VEC_DF auto-pooled {d:+.4f} CI [{lo:.4f}, {hi:.4f}] r {rF:.4f} {frame_word(d, lo, hi, rF)} | auto1-auto2 {agree:.4f} "
          f"(need < {2 * rF:.4f})", file=out)
    scene_frame_info(f, offs, rng, out, "VEC")
    why = []
    if not (-d >= need):
        why.append(f"gain {-d:.4f} < {need:.4f}")
    if not (hi < 0):
        why.append(f"CI hi {hi:.4f} not below 0")
    if not (agree < 2 * rF):
        why.append(f"auto1-auto2 {agree:.4f} >= 2 r {2 * rF:.4f}")
    if gworse:
        why.append("group WORSE " + ",".join(gworse))
    if fworse:
        why.append("frame WORSE " + ",".join(fworse))
    if unread or rc:
        print(f"VEC_VERDICT INVALID (groups not read: {unread or 'see VEC_GROUP lines'})", file=out)
        return 1
    ok = not why
    if pk:
        print(f"VEC_DE951F8F WORSE in {','.join(pk)}: C-ROW rows (off) beat VECLICM's 25 instructions (auto) on this kernel"
              + (" -> PER_KERNEL_DECISION de951f8f (inside a KEEP; not a DROP of VECLICM)" if ok else " (information; the verdict is DROP for its own reasons)"), file=out)
    print(f"VEC_VERDICT VECLICM-V2 auto dF {d:+.4f} CI [{lo:.4f}, {hi:.4f}] -> {'KEEP' if ok else 'DROP'} ("
          + (f"gain {-d:.4f} >= {need:.4f}, CI below 0, auto arms agree ({agree:.4f} < {2 * rF:.4f}), no group (k48 / k49 / traversal) or frame WORSE"
             if ok else "; ".join(why)) + ")", file=out)
    return 0



def summary_dmask(spec, launch=None, out=sys.stdout):
    """KIT-DMASK reading (BEFORE-DMASK.txt): off1 | d31 | off2 | d32 | off3, d3 = APPLE_AGX_DISCARD_MASKED=3 (the edge rule:
    discard hints in masked blocks, only hint bits change), off = no word (the 3042 compile). KEEP (the standard rule, as the
    VECLICM reading): pooled d3 frames vs the off pool: gain -dF >= max(0.05, 2 r_F) with CI below 0; d31 and d32 agree within
    2 r_F; no group WORSE in either d3 arm among k48, k49, traversal AND de951f8f (every kernel changes under the switch, so
    de951f8f is an ordinary group here); no d3 arm frame-WORSE. r_F = off drift (floor 0.0015)."""
    global GROUP_TAGS
    GROUP_TAGS = tuple(GROUPS2.values())
    offs = sorted(k for k in spec if k.startswith("off"))
    autos = sorted(k for k in spec if k.startswith("d3"))
    rng = random.Random(3046)
    if len(offs) < 2 or len(autos) != 2:
        print(f"DMASK_VERDICT INVALID (off arms {offs}, d3 arms {autos})", file=out)
        return 1
    res, rc = read_groups(spec, {}, rng, out, P="DMASK")
    gworse = [f"{a}:{g}" for (a, g), v in sorted(res.items()) if v[0] == "WORSE"]
    pk = []
    unread = [f"{a}:{g}" for a in autos for g in GROUPS2 if (a, g) not in res]
    f = {}
    for name, path in spec.items():
        try:
            f[name] = frame_jobs(path)
        except (OSError, ValueError) as e:
            print(f"DMASK_FRAME {name} INVALID (unreadable: {e})", file=out)
            f[name] = []
    if any(len(f.get(k, [])) < 500 for k in offs + autos):
        print("DMASK_FRAME INVALID (an arm < 500 frames)", file=out)
        print("DMASK_VERDICT INVALID (frame not read)", file=out)
        return 1
    fm = {k: st.median(v) for k, v in f.items()}
    rF = max(R_FLOOR, max(abs(fm[a] - fm[b]) for a in offs for b in offs))
    offf = [x for k in offs for x in f[k]]
    print(f"DMASK_FRAME r {rF:.4f} " + " ".join(f"{k} {fm[k]:.4f}" for k in sorted(fm)), file=out)
    Lo = [launch[k] for k in offs if launch and k in launch]
    fworse = []
    for a in autos:
        d = st.median(f[a]) - st.median(offf)
        lo, hi = boot_ci_fast(f[a], offf, rng)
        w = frame_word(d, lo, hi, rF)
        fworse += [a] if w == "WORSE" else []
        L = launch.get(a) if launch else None
        lc = ""
        if L and Lo:
            lc = f" launch sum {L[0]:.1f} ms span {L[1]:.1f} ms (off mean sum {sum(x[0] for x in Lo) / len(Lo):.1f} span {sum(x[1] for x in Lo) / len(Lo):.1f}; added {L[0] - sum(x[0] for x in Lo) / len(Lo):+.1f} ms compile)"
        print(f"DMASK_DF {a} {d:+.4f} CI [{lo:.4f}, {hi:.4f}] r {rF:.4f} {w}{lc}", file=out)
    pool = f[autos[0]] + f[autos[1]]
    d = st.median(pool) - st.median(offf)
    lo, hi = boot_ci_fast(pool, offf, rng)
    agree = abs(fm[autos[0]] - fm[autos[1]])
    need = max(0.05, 2 * rF)
    print(f"DMASK_DF d3-pooled {d:+.4f} CI [{lo:.4f}, {hi:.4f}] r {rF:.4f} {frame_word(d, lo, hi, rF)} | d31-d32 {agree:.4f} "
          f"(need < {2 * rF:.4f})", file=out)
    scene_frame_info(f, offs, rng, out, "DMASK")
    why = []
    if not (-d >= need):
        why.append(f"gain {-d:.4f} < {need:.4f}")
    if not (hi < 0):
        why.append(f"CI hi {hi:.4f} not below 0")
    if not (agree < 2 * rF):
        why.append(f"d31-d32 {agree:.4f} >= 2 r {2 * rF:.4f}")
    if gworse:
        why.append("group WORSE " + ",".join(gworse))
    if fworse:
        why.append("frame WORSE " + ",".join(fworse))
    if unread or rc:
        print(f"DMASK_VERDICT INVALID (groups not read: {unread or 'see DMASK_GROUP lines'})", file=out)
        return 1
    ok = not why
    print(f"DMASK_VERDICT DISCARD-MASKED-3 d3 dF {d:+.4f} CI [{lo:.4f}, {hi:.4f}] -> {'KEEP' if ok else 'DROP'} ("
          + (f"gain {-d:.4f} >= {need:.4f}, CI below 0, d3 arms agree ({agree:.4f} < {2 * rF:.4f}), no group (k48 / k49 / traversal / de951f8f) or frame WORSE"
             if ok else "; ".join(why)) + ")", file=out)
    return 0


def summary_rowb(spec, launch=None, out=sys.stdout):
    """KIT-ROWB reading (BEFORE-ROWB.txt): off1 | rb1 | off2 | rb2 | off3, rb = APPLE_AGX_SCHED_ROW_BLOCK=1 (C-ROW per block: order
    only, six covered kernels change), off = no word (the 3047 compile). KEEP (the standard rule, = the ROWB / VECLICM reading):
    pooled rb frames vs the off pool: gain -dF >= max(0.05, 2 r_F) with CI below 0; rb1 and rb2 agree within 2 r_F; no group WORSE
    in either rb arm among k48, k49, traversal and de951f8f; no rb arm frame-WORSE. r_F = off drift (floor 0.0015)."""
    global GROUP_TAGS
    GROUP_TAGS = tuple(GROUPS2.values())
    offs = sorted(k for k in spec if k.startswith("off"))
    autos = sorted(k for k in spec if k.startswith("rb"))
    rng = random.Random(3049)
    if len(offs) < 2 or len(autos) != 2:
        print(f"ROWB_VERDICT INVALID (off arms {offs}, rb arms {autos})", file=out)
        return 1
    res, rc = read_groups(spec, {}, rng, out, P="ROWB")
    gworse = [f"{a}:{g}" for (a, g), v in sorted(res.items()) if v[0] == "WORSE"]
    pk = []
    unread = [f"{a}:{g}" for a in autos for g in GROUPS2 if (a, g) not in res]
    f = {}
    for name, path in spec.items():
        try:
            f[name] = frame_jobs(path)
        except (OSError, ValueError) as e:
            print(f"ROWB_FRAME {name} INVALID (unreadable: {e})", file=out)
            f[name] = []
    if any(len(f.get(k, [])) < 500 for k in offs + autos):
        print("ROWB_FRAME INVALID (an arm < 500 frames)", file=out)
        print("ROWB_VERDICT INVALID (frame not read)", file=out)
        return 1
    fm = {k: st.median(v) for k, v in f.items()}
    rF = max(R_FLOOR, max(abs(fm[a] - fm[b]) for a in offs for b in offs))
    offf = [x for k in offs for x in f[k]]
    print(f"ROWB_FRAME r {rF:.4f} " + " ".join(f"{k} {fm[k]:.4f}" for k in sorted(fm)), file=out)
    Lo = [launch[k] for k in offs if launch and k in launch]
    fworse = []
    for a in autos:
        d = st.median(f[a]) - st.median(offf)
        lo, hi = boot_ci_fast(f[a], offf, rng)
        w = frame_word(d, lo, hi, rF)
        fworse += [a] if w == "WORSE" else []
        L = launch.get(a) if launch else None
        lc = ""
        if L and Lo:
            lc = f" launch sum {L[0]:.1f} ms span {L[1]:.1f} ms (off mean sum {sum(x[0] for x in Lo) / len(Lo):.1f} span {sum(x[1] for x in Lo) / len(Lo):.1f}; added {L[0] - sum(x[0] for x in Lo) / len(Lo):+.1f} ms compile)"
        print(f"ROWB_DF {a} {d:+.4f} CI [{lo:.4f}, {hi:.4f}] r {rF:.4f} {w}{lc}", file=out)
    pool = f[autos[0]] + f[autos[1]]
    d = st.median(pool) - st.median(offf)
    lo, hi = boot_ci_fast(pool, offf, rng)
    agree = abs(fm[autos[0]] - fm[autos[1]])
    need = max(0.05, 2 * rF)
    print(f"ROWB_DF rb-pooled {d:+.4f} CI [{lo:.4f}, {hi:.4f}] r {rF:.4f} {frame_word(d, lo, hi, rF)} | rb1-rb2 {agree:.4f} "
          f"(need < {2 * rF:.4f})", file=out)
    scene_frame_info(f, offs, rng, out, "ROWB")
    why = []
    if not (-d >= need):
        why.append(f"gain {-d:.4f} < {need:.4f}")
    if not (hi < 0):
        why.append(f"CI hi {hi:.4f} not below 0")
    if not (agree < 2 * rF):
        why.append(f"rb1-rb2 {agree:.4f} >= 2 r {2 * rF:.4f}")
    if gworse:
        why.append("group WORSE " + ",".join(gworse))
    if fworse:
        why.append("frame WORSE " + ",".join(fworse))
    if unread or rc:
        print(f"ROWB_VERDICT INVALID (groups not read: {unread or 'see ROWB_GROUP lines'})", file=out)
        return 1
    ok = not why
    print(f"ROWB_VERDICT ROW-BLOCK rb dF {d:+.4f} CI [{lo:.4f}, {hi:.4f}] -> {'KEEP' if ok else 'DROP'} ("
          + (f"gain {-d:.4f} >= {need:.4f}, CI below 0, rb arms agree ({agree:.4f} < {2 * rF:.4f}), no group (k48 / k49 / traversal / de951f8f) or frame WORSE"
             if ok else "; ".join(why)) + ")", file=out)
    return 0

def main(argv):
    if argv[:1] == ["rowb"]:
        arms = dict(argv[i + 1].split("=", 1) for i, a in enumerate(argv) if a == "--arm")
        launch = {}
        for i, a in enumerate(argv):
            if a == "--launch":
                k, v = argv[i + 1].split("=", 1); sm, sp = v.split(",")
                launch[k] = (float(sm), float(sp))
        return summary_rowb(arms, launch) if arms else 2
    if argv[:1] == ["dmask"]:
        arms = dict(argv[i + 1].split("=", 1) for i, a in enumerate(argv) if a == "--arm")
        launch = {}
        for i, a in enumerate(argv):
            if a == "--launch":
                k, v = argv[i + 1].split("=", 1); sm, sp = v.split(",")
                launch[k] = (float(sm), float(sp))
        return summary_dmask(arms, launch) if arms else 2
    if argv[:1] == ["vec"]:
        arms = dict(argv[i + 1].split("=", 1) for i, a in enumerate(argv) if a == "--arm")
        launch = {}
        for i, a in enumerate(argv):
            if a == "--launch":
                k, v = argv[i + 1].split("=", 1); sm, sp = v.split(",")
                launch[k] = (float(sm), float(sp))
        return summary_vec(arms, launch) if arms else 2
    if argv[:1] == ["crowp"]:
        arms = dict(argv[i + 1].split("=", 1) for i, a in enumerate(argv) if a == "--arm")
        launch = {}
        for i, a in enumerate(argv):
            if a == "--launch":
                k, v = argv[i + 1].split("=", 1); sm, sp = v.split(",")
                launch[k] = (float(sm), float(sp))
        return summary_crowp(arms, launch) if arms else 2
    if argv[:1] == ["crow"]:
        arms = dict(argv[i + 1].split("=", 1) for i, a in enumerate(argv) if a == "--arm")
        launch = {}
        for i, a in enumerate(argv):
            if a == "--launch":
                k, v = argv[i + 1].split("=", 1); sm, sp = v.split(",")
                launch[k] = (float(sm), float(sp))
        return summary_crow(arms, launch) if arms else 2
    if argv[:1] == ["cord"]:
        arms = dict(argv[i + 1].split("=", 1) for i, a in enumerate(argv) if a == "--arm")
        invalid = tuple(argv[i + 1] for i, a in enumerate(argv) if a == "--invalid")
        launch = {}
        for i, a in enumerate(argv):
            if a == "--launch":
                k, v = argv[i + 1].split("=", 1); sm, sp = v.split(",")
                launch[k] = (float(sm), float(sp))
        return summary_cord(arms, launch, invalid=invalid) if arms else 2
    if argv[:1] == ["r2"]:
        arms = dict(argv[i + 1].split("=", 1) for i, a in enumerate(argv) if a == "--arm")
        launch = {}
        for i, a in enumerate(argv):
            if a == "--launch":
                k, v = argv[i + 1].split("=", 1); sm, sp = v.split(",")
                launch[k] = (float(sm), float(sp))
        return summary_r2(arms, launch) if arms else 2
    arms = dict(argv[i + 1].split("=", 1) for i, a in enumerate(argv) if a == "--arm")
    if not arms:
        print(__doc__)
        return 2
    compiles = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "l1-compiles.json")))
    return summary(arms, compiles)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
