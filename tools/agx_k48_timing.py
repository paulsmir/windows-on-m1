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
import os
import random
import statistics as st
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
TAGS = ("measure-gpu-completion", "measure-gpu-stages", "measure-gpu-prelude", "measure-gpu-tvb", "measure-d3d12-present")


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


def load_arm(path, tag, nxt, t_lo_s=10.0, t_hi_s=70.0):
    import agx_gpu_frame_breakdown as B
    with open(path, errors="ignore") as fh:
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


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--off", nargs=2, required=True)
    ap.add_argument("--on", nargs=2, required=True)
    ap.add_argument("--tag", default="97efffb3")
    ap.add_argument("--next", default="b1db88bf")
    ap.add_argument("--gap", type=float, default=0.209)
    a = ap.parse_args(argv)
    tag, nxt = int(a.tag, 16), int(a.next, 16)
    try:
        arms = [load_arm(p, tag, nxt) for p in (a.off[0], a.off[1], a.on[0], a.on[1])]
    except (OSError, ValueError) as e:
        print(f"K48_TIMING_VERDICT INVALID (arm log unusable: {e})")
        return 1
    v, _ = verdict(arms[0], arms[1], arms[2], arms[3], a.gap)
    return 0 if v in ("CODE_OWNS", "NOT_CODE", "MIXED") else 1


if __name__ == "__main__":
    sys.exit(main())
