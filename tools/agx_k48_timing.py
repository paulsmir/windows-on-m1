#!/usr/bin/env python3
"""K48 transplant timing verdict (preregistered in KIT-K48R BEFORE-K48R.txt).

Arms: GM HD PERF traced, APPLE_AGX_D3D12_SPLIT_TAGS=<tag>,<next> in every arm (k48 is its own compute job), off1 on1 off2
on2 (on = APPLE_AGX_D3D12_SHADER_REPLACE set). The diagnostic build writes measure-d3d12-split-replay {tag, qpc} at each
split dispatch's replay, after the split submitted the batch before it. The k48 job is the batch the NEXT split submits:
the one UMD submit (measure-umd-submit, UMD clock) that starts after the k48 replay and returns before the next split
replay; its completion record (measure-gpu-completion, same order and command VA as the UMD submits of the process) gives
T = the job's firmware exact time (agx_gpu_frame_breakdown).
K48 audit 2026-11-27: the completion record's submit QPC is the KMD's DdiSubmitCommandVirtual time, which dxgkrnl's
scheduler calls 7-20 ms (p50 12.3 ms, 99.9 % of jobs) after the UMD submit returns (EXP2310 b, EXP2315 c1: 81791 /
76547 jobs, every pair VA-matched), so it cannot be compared with the UMD replay QPC; the first version did that.

Window: jobs completed 10..70 s after the first present (the PERF window). Per arm the median; D = median(off) -
median(on) over the pooled arms; CI = 95 % bootstrap interval of D (2000 resamples, seed 48).
code_share = D / GAP (GAP = ours - Apple k48 time, default 0.209 ms).
Verdict: CODE_OWNS >= 0.7, NOT_CODE <= 0.3, else MIXED; INVALID when the CI is wider than 0.02 ms, the two off arms'
medians differ by more than 0.02 ms, or an arm has fewer than 500 k48 jobs.
"""
import argparse
import collections
import json
import os
import random
import statistics as st
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))


def open_log(path):
    """Text reader for a UMD log kept plain or gzip-compressed (the bench compresses old kits' logs losslessly): PATH itself
    when it exists (gzip by its magic, else plain), else PATH.gz. Raises FileNotFoundError naming PATH when neither exists."""
    import gzip
    if not os.path.exists(path) and os.path.exists(path + ".gz"):
        path = path + ".gz"
    with open(path, "rb") as fh:
        gz = fh.read(2) == b"\x1f\x8b"
    return gzip.open(path, "rt", errors="ignore") if gz else open(path, errors="ignore")


TAGS = ("measure-gpu-completion", "measure-gpu-stages", "measure-gpu-prelude", "measure-gpu-tvb", "measure-d3d12-present")


# MT0 instrument blobs: the shader-replace receipt (measure-d3d12-shader-replace {hash hi, hash lo, result, code_size, fnv,
# push}; fnv = agx_win32_replace_fnv, FNV-1a over the blob's code) identifies the installed blob. An arm whose receipt
# matches is an INSTRUMENT arm (extra atomics per loop trip): its time is never a D input, in any mode.
INSTRUMENT_RECEIPTS = {(0x1CF8, 0x72FA5673): "MT0 traversal (traversal-mt0.agxr 9543c2d8)",
                       (0x15AC, 0x75FB46C6): "MT0-k48 (k48-MT0.agxr 940d0cb1)"}


def blob_receipt(path):
    """(code_size, fnv) of an AGXR blob file, as the loader's receipt reports it."""
    import struct
    with open(path, "rb") as fh:
        b = fh.read()
    if len(b) < 32 or b[:4] != b"AGXR":
        raise ValueError(f"{path}: not an AGXR blob")
    n = struct.unpack_from("<I", b, 28)[0]
    h = 2166136261
    for x in b[32:32 + n]:
        h = ((h ^ x) * 16777619) & 0xFFFFFFFF
    return n, h


def replace_receipts(path):
    """set of (code_size, fnv) of the successful shader-replace receipts in one arm log"""
    got = set()
    with open_log(path) as fh:
        for l in fh:
            if l.startswith("measure-d3d12-shader-replace "):
                p = l.split()
                try:
                    w = [int(x, 16) for x in p[6:12]]
                except ValueError:
                    continue
                if len(w) == 6 and w[2] == 1:
                    got.add((w[3], w[4]))
    return got


def refuse_instrument(paths, extra=(), out=None):
    """K48_TIMING_REFUSED when any arm log carries an instrument receipt; returns True when refused."""
    out = out or sys.stdout
    known = dict(INSTRUMENT_RECEIPTS)
    for p in extra:
        known[blob_receipt(p)] = f"declared instrument blob {p}"
    hit = []
    for p in paths:
        try:
            r = replace_receipts(p)
        except OSError:
            continue        # an unreadable log is reported by the arm loader
        hit += [(p, known[k]) for k in sorted(r) if k in known]
    for p, name in hit:
        print(f"K48_TIMING_REFUSED INSTRUMENT_ARM {name} in {p}: an instrumented arm is never a D input", file=out)
    return bool(hit)


def split_replays(lines, tags):
    out = []
    for l in lines:
        if not l.startswith("measure-d3d12-split-replay "):
            continue
        p = l.split()
        w = [int(x, 16) for x in p[6:9]]
        if len(w) == 3 and w[0] in tags:
            out.append((w[1] | w[2] << 32, w[0]))
    return sorted(out)


def umd_submits(lines, pid):
    """(command VA, QPC before, QPC after) of the process's successful UMD submits, in log order."""
    out = []
    for l in lines:
        if not l.startswith("measure-umd-submit "):
            continue
        p = l.split()
        if p[2] != f"pid={pid}":
            continue
        w = [int(x, 16) for x in p[6:]]
        if len(w) >= 14 and w[9] == 0:
            out.append((w[2] | w[3] << 32, w[10] | w[11] << 32, w[12] | w[13] << 32))
    return out


def align(jobs, submits):
    """Jobs (sequence order) and UMD submits pair one to one in order; returns the share whose command VAs agree."""
    n = min(len(jobs), len(submits))
    if not n or len(jobs) != len(submits):
        return 0.0
    return sum(1 for j, s in zip(jobs, submits) if j.get("va") == s[0]) / n


def k48_times_umd(jobs, submits, replays, tag, compute_kind, t_lo=None, t_hi=None):
    """jobs in sequence order, submits aligned with them; replays sorted (qpc, tag). The k48 job is the only submit
    with before >= the k48 replay and after <= the next other-tag replay. Returns [(cmp, exact ms)]."""
    import bisect
    befores = [s[1] for s in submits]
    out = []
    for k, (q, t) in enumerate(replays):
        if t != tag:
            continue
        q2 = next((qq for qq, tt in replays[k + 1:] if tt != tag), None)
        if q2 is None:
            continue
        a = bisect.bisect_left(befores, q)
        idx = [i for i in range(a, len(submits)) if submits[i][1] <= q2 and submits[i][2] <= q2]
        idx = [i for i in idx if befores[i] >= q]
        if len(idx) != 1:
            continue
        j = jobs[idx[0]]
        if j["kind"] == compute_kind and j.get("exact") is not None:
            if (t_lo is None or j["cmp"] >= t_lo) and (t_hi is None or j["cmp"] <= t_hi):
                out.append((j["cmp"], j["exact"]))
    return out


def k48_times(jobs, replays, tag, compute_kind, t_lo=None, t_hi=None):
    """First version (KMD submit QPC against the UMD replay QPC): wrong clock point on hardware, kept for the
    regression test only."""
    """jobs: dicts with sub, cmp, kind, exact; replays: sorted (qpc, tag). Returns [(cmp, exact ms)]."""
    subs = sorted((j["sub"], i) for i, j in enumerate(jobs))
    keys = [s for s, _ in subs]
    import bisect
    out = []
    for k, (q, t) in enumerate(replays):
        if t != tag:
            continue
        q2 = next((qq for qq, tt in replays[k + 1:] if tt != tag), None)
        if q2 is None:
            continue
        a = bisect.bisect_right(keys, q)
        if a < len(keys) and keys[a] <= q2:
            j = jobs[subs[a][1]]
            if j["kind"] == compute_kind and j.get("exact") is not None:
                if (t_lo is None or j["cmp"] >= t_lo) and (t_hi is None or j["cmp"] <= t_hi):
                    out.append((j["cmp"], j["exact"]))
    return out


def verdict(off1, off2, on1, on2, gap=0.209, out=sys.stdout, n_boot=2000):
    arms = {"off1": off1, "off2": off2, "on1": on1, "on2": on2}
    med = {k: st.median(v) if v else None for k, v in arms.items()}
    print("K48_TIMING " + " ".join(f"{k} n {len(v)} median {med[k]:.4f}" if v else f"{k} n 0" for k, v in arms.items()),
          file=out)
    why = [f"{k} has {len(v)} k48 jobs (< 500)" for k, v in arms.items() if len(v) < 500]
    if why:
        print(f"K48_TIMING_VERDICT INVALID ({'; '.join(why)})", file=out)
        return "INVALID", None
    off, on = off1 + off2, on1 + on2
    d = st.median(off) - st.median(on)
    rng = random.Random(48)
    boots = sorted(st.median(rng.choices(off, k=len(off))) - st.median(rng.choices(on, k=len(on))) for _ in range(n_boot))
    lo, hi = boots[int(0.025 * n_boot)], boots[int(0.975 * n_boot) - 1]
    share = d / gap
    print(f"K48_TIMING D {d:.4f} ms CI [{lo:.4f}, {hi:.4f}] width {hi - lo:.4f} off_drift {abs(med['off1'] - med['off2']):.4f} "
          f"code_share {share:.3f} (gap {gap})", file=out)
    if hi - lo > 0.02:
        why.append(f"CI width {hi - lo:.4f} > 0.02 ms")
    if abs(med["off1"] - med["off2"]) > 0.02:
        why.append(f"off arms differ by {abs(med['off1'] - med['off2']):.4f} > 0.02 ms")
    if why:
        print(f"K48_TIMING_VERDICT INVALID ({'; '.join(why)})", file=out)
        return "INVALID", share
    v = "CODE_OWNS" if share >= 0.7 else "NOT_CODE" if share <= 0.3 else "MIXED"
    print(f"K48_TIMING_VERDICT {v} code_share {share:.3f}", file=out)
    return v, share


def verdict_arms(off, variants, gap=0.189, out=sys.stdout, n_boot=2000, own=0.05, contrib=0.02):
    """Mutation series (architect 2026-11-27): off = [off1, off2] job-time lists, variants = {name: list}. Each variant's
    dT = median(variant) - median(off pooled), CI = 95 % bootstrap; class OWNS >= own ms, CONTRIBUTES >= contrib, NONE
    below (a mutation slows Apple's binary toward ours, so dT > 0 is the expected sign). INVALID per variant on < 500 jobs
    or CI wider than 0.02; the whole series INVALID on < 500 off jobs or off drift > 0.02. Returns {name: (class, dT)}."""
    pooled = off[0] + off[1]
    med = lambda v: st.median(v) if v else None
    print("K48_MUT off1 n %d median %s off2 n %d median %s" % (len(off[0]), "%.4f" % med(off[0]) if off[0] else "-",
          len(off[1]), "%.4f" % med(off[1]) if off[1] else "-"), file=out)
    if len(off[0]) < 500 or len(off[1]) < 500:
        print("K48_MUT_SERIES INVALID (off arms < 500 jobs)", file=out)
        return {k: ("INVALID", None) for k in variants}
    drift = abs(med(off[0]) - med(off[1]))
    if drift > 0.02:
        print(f"K48_MUT_SERIES INVALID (off drift {drift:.4f} > 0.02 ms)", file=out)
        return {k: ("INVALID", None) for k in variants}
    rng = random.Random(48)
    res, ci = {}, {}
    for name, v in variants.items():
        if len(v) < 500:
            print(f"K48_MUT {name} n {len(v)} INVALID (< 500 jobs)", file=out)
            res[name] = ("INVALID", None)
            continue
        d = med(v) - med(pooled)
        boots = sorted(st.median(rng.choices(v, k=len(v))) - st.median(rng.choices(pooled, k=len(pooled)))
                       for _ in range(n_boot))
        lo, hi = boots[int(0.025 * n_boot)], boots[int(0.975 * n_boot) - 1]
        ci[name] = (lo, hi)
        if hi - lo > 0.02:
            cls = "INVALID"
        else:
            cls = "OWNS" if d >= own else "CONTRIBUTES" if d >= contrib else "NONE"
        print(f"K48_MUT {name} n {len(v)} median {med(v):.4f} dT {d:.4f} ms CI [{lo:.4f}, {hi:.4f}] share {d / gap:.3f} "
              f"class {cls}", file=out)
        res[name] = (cls, d)
    named = [res[k][1] for k in ("M1", "M2", "M3") if k in res and res[k][1] is not None]
    if len(named) == 3:
        tot = sum(named)
        print(f"K48_MUT_SUM M1+M2+M3 {tot:.4f} ms = {tot / gap:.3f} of {gap} -> "
              f"{'EXPLAINED' if tot >= 0.6 * gap else 'RESIDUAL (next set from the preregistered list)'}", file=out)
        if "M_all" in res and res["M_all"][1] is not None:
            print(f"K48_MUT_INTERACTION M_all {res['M_all'][1]:.4f} vs sum {tot:.4f} (difference "
                  f"{res['M_all'][1] - tot:+.4f})", file=out)
    if "M4a" in res and "M4b" in res and res["M4a"][1] is not None and res["M4b"][1] is not None:
        # EXP3023: M4a 0.0009 CI [-0.0001, 0.0019], M4b -0.0006 CI [-0.0018, 0.0004] printed a meaningless -1.35
        if any(res[k][0] == "INVALID" or ci.get(k, (0.0, 0.0))[0] <= 0.0 for k in ("M4a", "M4b")):
            print(f"K48_MUT_ITER undefined (M4a {res['M4a'][1]:.4f} CI [{ci['M4a'][0]:.4f}, {ci['M4a'][1]:.4f}], M4b "
                  f"{res['M4b'][1]:.4f} CI [{ci['M4b'][0]:.4f}, {ci['M4b'][1]:.4f}]: the ratio needs both CIs above 0)",
                  file=out)
        else:
            print(f"K48_MUT_ITER M4a/M4b = {res['M4a'][1] / res['M4b'][1]:.2f} (mean loop iterations per thread, proxy)",
                  file=out)
    return res


def load_arm(path, tag, nxt, t_lo_s=10.0, t_hi_s=70.0):
    import agx_gpu_frame_breakdown as B
    with open_log(path) as fh:
        raw = [l.rstrip("\r\n") for l in fh if l.startswith(TAGS) or l.startswith(("measure-d3d12-split-replay ",
                                                                                     "measure-umd-submit "))]
    pid, hz, jobs, presents = B.parse([l for l in raw if l.startswith(TAGS)])
    B.timeline(jobs, hz)
    vas = {}
    for l in raw:
        if l.startswith("measure-gpu-completion ") and f" pid={pid} " in l:
            w = [int(x, 16) for x in l.split()[6:]]
            if len(w) == 13:
                vas[w[0] | w[1] << 32] = w[2] | w[3] << 32
    for j in jobs:
        j["va"] = vas.get(j["seq"])
    submits = umd_submits(raw, pid)
    share = align(jobs, submits)
    if share < 0.99:
        raise ValueError(f"{path}: UMD submits ({len(submits)}) do not pair with completions ({len(jobs)}): VA match {share:.3f}")
    print(f"K48_TIMING_ALIGN {os.path.basename(path)} jobs {len(jobs)} submits {len(submits)} va_match {share:.4f} "
          f"replays {len(split_replays(raw, {tag, nxt}))}")
    t0 = presents[0] if presents else 0
    rows = k48_times_umd(jobs, submits, split_replays(raw, {tag, nxt}), tag, B.COMPUTE, t0 + int(t_lo_s * hz),
                         t0 + int(t_hi_s * hz))
    return [e for _, e in rows]


def launch_jobs(jobs, submits, replays, tag):
    """--per-launch: every replay of the tag (in order) -> index of its kernel job: the FIRST UMD submit that starts
    after the replay and before the next replay of any split tag. With APPLE_AGX_D3D12_SPLIT_AFTER=<tag> the kernel's
    job ends at its dispatch, and the overflow observer's phase-1 copies (and the next launch's phase 0) are submitted
    after it, so the first submit is the kernel alone. Returns a list aligned with the tag's replays (None = no job)."""
    import bisect
    befores = [s[1] for s in submits]
    out = []
    for k, (q, t) in enumerate(replays):
        if t != tag:
            continue
        q2 = replays[k + 1][0] if k + 1 < len(replays) else None
        a = bisect.bisect_left(befores, q)
        i = a if a < len(submits) and (q2 is None or befores[a] <= q2) else None
        out.append(i)
    return out


def load_arm_per_launch(path, tag, nxt, t_lo_s=10.0, t_hi_s=70.0, out=sys.stdout, overflow_mask=0x84):
    """--per-launch arm: {position in frame: [exact ms]} plus observer facts. Launch records (measure-d3d12-launch,
    written right after each split replay of the tag) pair with the tag's replays in order; position = index among the
    pipeline's launches since the last present (agx_trav_gate.positions)."""
    import agx_gpu_frame_breakdown as B
    import agx_trav_gate as T
    with open_log(path) as fh:
        raw = [l.rstrip("\r\n") for l in fh if l.startswith(TAGS) or l.startswith((
            "measure-d3d12-split-replay ", "measure-umd-submit ", "measure-d3d12-launch ", "measure-d3d12-trav-observe"))]
    pid, hz, jobs, presents = B.parse([l for l in raw if l.startswith(TAGS)])
    B.timeline(jobs, hz)
    vas = {}
    for l in raw:
        if l.startswith("measure-gpu-completion ") and f" pid={pid} " in l:
            w = [int(x, 16) for x in l.split()[6:]]
            if len(w) == 13:
                vas[w[0] | w[1] << 32] = w[2] | w[3] << 32
    for j in jobs:
        j["va"] = vas.get(j["seq"])
    submits = umd_submits(raw, pid)
    share = align(jobs, submits)
    if share < 0.99:
        raise ValueError(f"{path}: UMD submits ({len(submits)}) do not pair with completions ({len(jobs)}): VA match {share:.3f}")
    reps = split_replays(raw, {tag, nxt})
    launches, pres_qpc = T.parse_launches(raw, tag)
    T.positions(launches, pres_qpc)
    idx = launch_jobs(jobs, submits, reps, tag)
    if len(idx) != len(launches):
        raise ValueError(f"{path}: {len(idx)} replays of the tag but {len(launches)} launch records")
    obs = {}
    drops = 0
    for l in raw:
        if l.startswith("measure-d3d12-trav-observe-drop "):
            drops += 1
        elif l.startswith("measure-d3d12-trav-observe "):
            w = [int(x, 16) for x in l.split()[6:]]
            if len(w) == 7:
                obs[w[0]] = w[1:]
    t0 = presents[0] if presents else 0
    lo, hi = t0 + int(t_lo_s * hz), t0 + int(t_hi_s * hz)
    times = collections.defaultdict(list)
    seen, observed, overflow = collections.Counter(), collections.Counter(), collections.Counter()
    for x, i in zip(launches, idx):
        if i is None:
            continue
        j = jobs[i]
        if j["kind"] != B.COMPUTE or j.get("exact") is None or not (lo <= j["cmp"] <= hi) or x["pos"] is None:
            continue
        p = x["pos"]
        seen[p] += 1
        o = obs.get(x["seq"])
        if o is not None:
            observed[p] += 1
            f0, f1 = o[0], o[3]
            if (f1 & ~f0) & overflow_mask:
                overflow[p] += 1
        times[p].append(j["exact"])
    print(f"K48_LAUNCH_ARM {os.path.basename(path)} va_match {share:.4f} launches {len(launches)} drops {drops} " +
          " ".join(f"pos{p} n {seen[p]} observed {observed[p]} overflow {overflow[p]}" for p in sorted(seen)), file=out)
    return {"times": dict(times), "seen": seen, "observed": observed, "overflow": overflow}


def verdict_per_launch(off, on, gap, out=sys.stdout, n_boot=2000, min_jobs=500, observe=True):
    """Per launch class (position in frame): D_p = median(off) - median(on) over the pooled arms with its 95 % bootstrap
    CI; a class is INVALID on < min_jobs in an arm, CI wider than 0.02 ms, off drift > 0.02 ms, an observed overflow in
    any arm, or (observe) observer coverage < 99 % in an arm. D_frame = sum of the valid classes' D_p (each class runs
    once per frame); code_share = D_frame / gap, verdict as the pooled one (CODE_OWNS >= 0.7, NOT_CODE <= 0.3) only when
    every class present in all arms is valid."""
    arms = off + on
    classes = sorted(set.intersection(*[set(a["times"]) for a in arms])) if arms else []
    rng = random.Random(48)
    total, why_all = 0.0, []
    for p in classes:
        why = []
        for name, a in zip(("off1", "off2", "on1", "on2"), arms):
            n = len(a["times"][p])
            if n < min_jobs:
                why.append(f"{name} n {n} < {min_jobs}")
            if a["overflow"][p]:
                why.append(f"{name} overflow in {a['overflow'][p]} launches")
            if observe and a["seen"][p] and a["observed"][p] < 0.99 * a["seen"][p]:
                why.append(f"{name} observed {a['observed'][p]}/{a['seen'][p]}")
        if why:
            print(f"K48_LAUNCH_CLASS pos {p} INVALID ({'; '.join(why)})", file=out)
            why_all.append(f"pos {p}")
            continue
        o = off[0]["times"][p] + off[1]["times"][p]
        n_ = on[0]["times"][p] + on[1]["times"][p]
        drift = abs(st.median(off[0]["times"][p]) - st.median(off[1]["times"][p]))
        d = st.median(o) - st.median(n_)
        boots = sorted(st.median(rng.choices(o, k=len(o))) - st.median(rng.choices(n_, k=len(n_))) for _ in range(n_boot))
        lo, hi = boots[int(0.025 * n_boot)], boots[int(0.975 * n_boot) - 1]
        bad = [w for w, c in ((f"CI width {hi - lo:.4f}", hi - lo > 0.02), (f"off drift {drift:.4f}", drift > 0.02)) if c]
        print(f"K48_LAUNCH_CLASS pos {p} off median {st.median(o):.4f} on median {st.median(n_):.4f} D {d:.4f} "
              f"CI [{lo:.4f}, {hi:.4f}]{' INVALID (' + '; '.join(bad) + ')' if bad else ''}", file=out)
        if bad:
            why_all.append(f"pos {p}")
            continue
        total += d
    if not classes:
        print("K48_LAUNCH_VERDICT INVALID (no launch class present in every arm)", file=out)
        return "INVALID", None
    share = total / gap
    if why_all:
        print(f"K48_LAUNCH_VERDICT INVALID (classes {', '.join(why_all)}) D_frame_valid {total:.4f}", file=out)
        return "INVALID", share
    v = "CODE_OWNS" if share >= 0.7 else "NOT_CODE" if share <= 0.3 else "MIXED"
    print(f"K48_LAUNCH_VERDICT {v} D_frame {total:.4f} ms classes {len(classes)} code_share {share:.3f} (gap {gap})",
          file=out)
    return v, share


def mt_reading(ci, load, depth):
    """MT registration rule (architect 2026-12-02): LOAD_COUNT if the ratio CI contains the load-count prediction and not
    the depth one, DEPTH in the mirror case, TIED if it contains both, MIXED if it lies between them and contains
    neither, NEITHER if it lies outside both."""
    lo, hi = ci
    has_l, has_d = lo <= load <= hi, lo <= depth <= hi
    if has_l and has_d:
        return "TIED"
    if has_l:
        return "LOAD_COUNT"
    if has_d:
        return "DEPTH"
    a, b = min(load, depth), max(load, depth)
    return "MIXED" if a < lo and hi < b else "NEITHER"


def verdict_per_launch_series(base, variants, prices, out=sys.stdout, n_boot=2000, min_jobs=500, observe=True):
    """Per-launch variant series (MT1..MT4): base = the two Apple-transplant arms (m183 unmodified), variants = {name: arm}
    (m183 with one of our forms). Per registered class p and variant: ratio = median(variant) / median(base pooled) with a
    95 % bootstrap CI (seed 48) and the reading from mt_reading against prices[name][p] = {"load": r, "depth": r}. A class
    is INVALID on < min_jobs in any arm, an observed overflow, observer coverage < 99 % (observe), base drift > 0.02 ms or
    a time CI wider than 0.02 ms. Returns {name: {p: reading or INVALID}}."""
    rng = random.Random(48)
    res = {}
    for name, arm in variants.items():
        res[name] = {}
        reg = prices.get(name)
        if not reg:
            print(f"K48_MT_SERIES {name} INVALID (no registered prices)", file=out)
            continue
        for p in sorted(reg, key=int):
            q, pr = int(p), reg[p]
            why = []
            for an, a in (("base1", base[0]), ("base2", base[1]), (name, arm)):
                n = len(a["times"].get(q, []))
                if n < min_jobs:
                    why.append(f"{an} n {n} < {min_jobs}")
                if a["overflow"][q]:
                    why.append(f"{an} overflow in {a['overflow'][q]} launches")
                if observe and a["seen"][q] and a["observed"][q] < 0.99 * a["seen"][q]:
                    why.append(f"{an} observed {a['observed'][q]}/{a['seen'][q]}")
            if why:
                print(f"K48_MT {name} pos {q} INVALID ({'; '.join(why)})", file=out)
                res[name][q] = "INVALID"
                continue
            b = base[0]["times"][q] + base[1]["times"][q]
            v = arm["times"][q]
            drift = abs(st.median(base[0]["times"][q]) - st.median(base[1]["times"][q]))
            mb, mv = st.median(b), st.median(v)
            ratios, ds = [], []
            for _ in range(n_boot):
                x, y = st.median(rng.choices(v, k=len(v))), st.median(rng.choices(b, k=len(b)))
                ratios.append(x / y)
                ds.append(x - y)
            ratios.sort()
            ds.sort()
            ci = (ratios[int(0.025 * n_boot)], ratios[int(0.975 * n_boot) - 1])
            dw = ds[int(0.975 * n_boot) - 1] - ds[int(0.025 * n_boot)]
            bad = [w for w, c in ((f"time CI width {dw:.4f}", dw > 0.02), (f"base drift {drift:.4f}", drift > 0.02)) if c]
            reading = "INVALID" if bad else mt_reading(ci, pr["load"], pr["depth"])
            print(f"K48_MT {name} pos {q} base median {mb:.4f} variant median {mv:.4f} ratio {mv / mb:.4f} "
                  f"CI [{ci[0]:.4f}, {ci[1]:.4f}] registered load {pr['load']:.4f} depth {pr['depth']:.4f} -> {reading}"
                  f"{' (' + '; '.join(bad) + ')' if bad else ''}", file=out)
            res[name][q] = reading
    return res


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--off", nargs=2, required=True)
    ap.add_argument("--on", nargs=2)
    ap.add_argument("--variant", action="append", default=[], metavar="NAME=LOG",
                    help="mutation series: one arm per variant (the series verdict replaces the on/off verdict)")
    ap.add_argument("--gap", type=float, default=0.209)
    ap.add_argument("--tag", default="97efffb3")
    ap.add_argument("--next", default="b1db88bf")
    ap.add_argument("--per-launch", action="store_true",
                    help="traversal: one job per launch, verdict per launch class (position in frame)")
    ap.add_argument("--no-observe", action="store_true", help="--per-launch without the overflow observer coverage rule")
    ap.add_argument("--overflow-mask", default="84", help="observer flag bits that mean overflow (hex): traversal 84, k49 2000")
    ap.add_argument("--prices", metavar="JSON", help="--per-launch --variant: registered ratios {variant: {pos: {load, depth}}}")
    ap.add_argument("--instrument-blob", action="append", default=[], metavar="AGXR",
                    help="another instrument blob whose receipt refuses an arm (the MT0 blobs are built in)")
    a = ap.parse_args(argv)
    tag, nxt = int(a.tag, 16), int(a.next, 16)
    arm_paths = list(a.off) + list(a.on or []) + [kv.split("=", 1)[-1] for kv in a.variant]
    if refuse_instrument(arm_paths, a.instrument_blob):
        return 3
    if a.per_launch and a.variant:
        # MT series: --off = the two Apple-transplant (unmodified m183) arms, --variant NAME=LOG per mutation, --prices
        if not a.prices:
            ap.error("--per-launch --variant needs --prices (the registered off/on ratios)")
        try:
            prices = json.load(open(a.prices))
            base = [load_arm_per_launch(p, tag, nxt, overflow_mask=int(a.overflow_mask, 16)) for p in a.off]
            var = {kv.split("=", 1)[0]: load_arm_per_launch(kv.split("=", 1)[1], tag, nxt, overflow_mask=int(a.overflow_mask, 16))
                   for kv in a.variant}
        except (OSError, ValueError) as e:
            print(f"K48_MT_SERIES INVALID (arm log or prices unusable: {e})")
            return 1
        res = verdict_per_launch_series(base, var, prices, observe=not a.no_observe)
        return 0 if res and all(r != "INVALID" for v in res.values() for r in v.values()) and all(res.values()) else 1
    if a.per_launch:
        if not a.on:
            ap.error("--per-launch needs --on")
        try:
            arms = [load_arm_per_launch(p, tag, nxt, overflow_mask=int(a.overflow_mask, 16))
                    for p in (a.off[0], a.off[1], a.on[0], a.on[1])]
        except (OSError, ValueError) as e:
            print(f"K48_LAUNCH_VERDICT INVALID (arm log unusable: {e})")
            return 1
        v, _ = verdict_per_launch(arms[:2], arms[2:], a.gap, observe=not a.no_observe)
        return 0 if v in ("CODE_OWNS", "NOT_CODE", "MIXED") else 1
    if a.variant:
        try:
            off = [load_arm(p, tag, nxt) for p in a.off]
            var = {kv.split("=", 1)[0]: load_arm(kv.split("=", 1)[1], tag, nxt) for kv in a.variant}
        except (OSError, ValueError) as e:
            print(f"K48_MUT_SERIES INVALID (arm log unusable: {e})")
            return 1
        res = verdict_arms(off, var, a.gap)
        return 0 if all(c != "INVALID" for c, _ in res.values()) else 1
    if not a.on:
        ap.error("--on is required without --variant")
    try:
        arms = [load_arm(p, tag, nxt) for p in (a.off[0], a.off[1], a.on[0], a.on[1])]
    except (OSError, ValueError) as e:
        print(f"K48_TIMING_VERDICT INVALID (arm log unusable: {e})")
        return 1
    v, _ = verdict(arms[0], arms[1], arms[2], arms[3], a.gap)
    return 0 if v in ("CODE_OWNS", "NOT_CODE", "MIXED") else 1


if __name__ == "__main__":
    sys.exit(main())
