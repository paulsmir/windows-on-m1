#!/usr/bin/env python3
"""C84 receipt run (KIT-C84R, BEFORE-C84R.txt): per-Execute ingress receipts -> the facts that price C2 and N.

Input: a traced UMD log with APPLE_AGX_D3D12_INGRESS_PROBE=2. measure-d3d12-ingress-exec words: Execute number, ingress
value, pending at issue (0 passed at the single read, 1 not passed, 2 signal refused), writes a swapchain buffer, position
(Executes on the queue since its last Present), issue qpc lo, hi, us from issue to pass (0 when passed at issue; codes
0xfffffffc arm failed, 0xfffffffd ring full, 0xfffffffe shutdown pending). Optional GPU jobs (measure-gpu-completion /
-stages, agx_gpu_frame_breakdown.parse) give today's submit and GPU start of each Execute's first owner job.

Reports:
  INGRESS_EXEC n, pending share, by swapchain / position, codes
  INGRESS_WAIT pending wait p50 / p90 / max (us)
  INGRESS_IMMEDIATE the not-pending share and its signal path (pending 0 = passed at the single read: no added latency)
  C2_PRICE / N_PRICE (with jobs): per Execute delay = max(0, submit + w - gpu_start) of its first job, frame cost = the
           largest delay in the frame (later work shifts with it), mean ms per frame and share of the mean frame time.
           N = the same with only swapchain-writing Executes deferred.
  ETW_CHECK against the EXP2996-dx reading, fixed before the run: pending share >= 0.80 and wait p50 in [5, 45] ms
           -> CONSISTENT; pending share < 0.5 or p50 < 2 ms -> CONTRADICTS (the release wait is not what holds the
           queue, or it is satisfied before issue); otherwise PARTIAL.
usage: agx_ingress_exec.py UMD_LOG [--jobs]"""
import argparse
import bisect
import collections
import os
import statistics
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

CODES = {0xfffffffc: "arm_failed", 0xfffffffd: "ring_full", 0xfffffffe: "shutdown"}


def receipts(lines):
    out = []
    for line in lines:
        if not line.startswith("measure-d3d12-ingress-exec "):
            continue
        f = line.split()
        w = [int(x, 16) for x in f[1:] if "=" not in x]
        if len(w) < 8:
            continue
        out.append(dict(seq=w[0], value=w[1], pending=w[2], swap=w[3], pos=w[4], qpc=w[5] | (w[6] << 32), wait=w[7]))
    out.sort(key=lambda r: r["qpc"])
    return out


def pct(v, p):
    if not v:
        return None
    v = sorted(v)
    return v[min(len(v) - 1, int(p * len(v)))]


def summary(rows, hz=None, jobs=None, out=sys.stdout, frame_ms=None):
    n = len(rows)
    pend = [r for r in rows if r["pending"] == 1]
    real = [r for r in pend if r["wait"] not in CODES]
    codes = collections.Counter(CODES[r["wait"]] for r in pend if r["wait"] in CODES)
    share = len(pend) / n if n else 0.0
    sw = collections.Counter((r["swap"], r["pending"]) for r in rows)
    pos = collections.Counter((min(r["pos"], 5), r["pending"]) for r in rows)
    print(f"INGRESS_EXEC n {n} pending {len(pend)} share {share:.3f} refused {sum(1 for r in rows if r['pending'] == 2)} "
          f"codes {dict(codes)}", file=out)
    print("INGRESS_SWAPCHAIN " + " ".join(f"swap{s}_pending{p}={c}" for (s, p), c in sorted(sw.items())), file=out)
    print("INGRESS_POSITION " + " ".join(f"pos{q}{'+' if q == 5 else ''}_pending{p}={c}" for (q, p), c in sorted(pos.items())),
          file=out)
    waits = [r["wait"] for r in real]
    p50, p90 = pct(waits, 0.5), pct(waits, 0.9)
    print(f"INGRESS_WAIT n {len(waits)} p50 {p50} p90 {p90} max {max(waits) if waits else None} us", file=out)
    print(f"INGRESS_IMMEDIATE n {n - len(pend)} (passed at the single read after the signal: no added latency)", file=out)
    res = {"n": n, "share": share, "p50": p50}
    if jobs is not None and hz:
        for name, sel in (("C2", lambda r: True), ("N", lambda r: r["swap"] == 1)):
            cost = price(rows, jobs, hz, sel, frame_ms)
            if cost:
                frames, mean_ms, frame_ms = cost
                print(f"{name}_PRICE frames {frames} mean {mean_ms:.3f} ms/frame share {mean_ms / frame_ms:.4f} "
                      f"(frame {frame_ms:.3f} ms; upper bound: GPU backlog after the job not credited; "
                      f"pending Executes skipped for an unmapped first job {price.skipped})", file=out)
                res[name] = mean_ms / frame_ms
    if n == 0:
        v = "NO_DATA"
    elif share >= 0.80 and p50 is not None and 5000 <= p50 <= 45000:
        v = "CONSISTENT"
    elif share < 0.5 or (p50 is not None and p50 < 2000):
        v = "CONTRADICTS"
    else:
        v = "PARTIAL"
    print(f"ETW_CHECK {v} (EXP2996-dx: ~91 % pending, release unwait p50 29 ms, 17-43 ms)", file=out)
    res["etw"] = v
    return res


def price(rows, jobs, hz, sel, frame_ms=None):
    """jobs: [(submit qpc, gpu start qpc, frame id)] sorted by submit. Each Execute's first job = the first submitted at
    or after its issue and before the next Execute's issue."""
    if not jobs:
        return None
    subs = [j[0] for j in jobs]
    issues = [r["qpc"] for r in rows]
    per_frame = collections.defaultdict(float)
    frames = set(j[2] for j in jobs)
    price.skipped = 0
    for i, r in enumerate(rows):
        k = bisect.bisect_left(subs, r["qpc"])
        nxt = issues[i + 1] if i + 1 < len(rows) else float("inf")
        if k >= len(jobs) or jobs[k][0] >= nxt:
            continue
        sub, start, frame = jobs[k]
        if r["pending"] != 1 or r["wait"] in CODES or not sel(r):
            continue
        if start is None:   # first job's GPU start not on the QPC axis (gm_jobs)
            price.skipped = getattr(price, "skipped", 0) + 1
            continue
        w = r["wait"] * hz / 1e6
        delay = max(0.0, sub + w - start) * 1e3 / hz
        per_frame[frame] = max(per_frame[frame], delay)
    if not frames:
        return None
    if frame_ms is None:   # synthetic callers with one clock; gm_jobs passes the present period
        span = (max(j[1] for j in jobs if j[1] is not None) - min(j[1] for j in jobs if j[1] is not None)) * 1e3 / hz
        frame_ms = span / max(1, len(frames))
    return len(frames), sum(per_frame.values()) / len(frames), frame_ms


def umd_submits(lines, pid):
    """(command VA, QPC before) of the process's successful UMD submits (measure-umd-submit, UMD clock), in log order"""
    out = []
    for l in lines:
        if not l.startswith("measure-umd-submit "):
            continue
        p = l.split()
        if p[2] != f"pid={pid}":
            continue
        w = [int(x, 16) for x in p[6:]]
        if len(w) >= 14 and w[9] == 0:
            out.append((w[2] | w[3] << 32, w[10] | w[11] << 32))
    return out


def gm_jobs(lines):
    """EXP3027 fix (C2_PRICE 333075 ms/frame, frame 177 ms on a 55.9 fps run): the first version mixed three clocks -
    the Execute issue QPC (UMD), the job's KMD submit QPC (DdiSubmitCommandVirtual, 7-20 ms after the UMD submit; K48 audit
    T1) and the raw j['start'] word, which is not on the QPC axis (its range spanned 736 s over a 98 s run); and the frame
    period came from that range. Now: submit = the job's own UMD submit (measure-umd-submit, paired with the completions
    by order and command VA, >= 0.99 or refused), GPU start = the firmware start mapped onto the QPC axis by
    agx_gpu_frame_breakdown.timeline (compute: end_q - exact; render: lo_fw + prelude_kick; jobs without either are left
    out and counted), frame = the present interval holding the UMD submit, frame period = the mean present interval.
    Returns (hz, [(umd submit qpc, mapped gpu start qpc, frame)], frame_ms, facts)."""
    import agx_gpu_frame_breakdown as fb
    pid, hz, jobs, presents = fb.parse(lines)
    fb.timeline(jobs, hz)
    vas = {}
    for l in lines:
        if l.startswith("measure-gpu-completion ") and f" pid={pid} " in l:
            w = [int(x, 16) for x in l.split()[6:]]
            if len(w) == 13:
                vas[w[0] | w[1] << 32] = w[2] | w[3] << 32
    subs = umd_submits(lines, pid)
    n = min(len(jobs), len(subs))
    match = sum(1 for j, s in zip(jobs, subs) if vas.get(j["seq"]) == s[0]) / n if n and len(jobs) == len(subs) else 0.0
    if match < 0.99:
        raise ValueError(f"UMD submits ({len(subs)}) do not pair with completions ({len(jobs)}): VA match {match:.3f}")
    if len(presents) < 2:
        raise ValueError("fewer than two presents")
    out, missing = [], 0
    ends = sorted((s[1], j["end_q"]) for j, s in zip(jobs, subs))
    for j, s in zip(jobs, subs):
        if j.get("exact") is not None:
            start = j["end_q"] - j["exact"] * hz / 1e3
        elif j.get("prelude_kick") is not None:
            start = j["lo_fw"] + j["prelude_kick"] * hz / 1e3
        else:   # kept, so an Execute whose first job is unmapped is skipped, not paired with a later job
            missing += 1
            start = None
        out.append((s[1], start, bisect.bisect_right(presents, s[1])))
    out.sort(key=lambda t: t[0])
    gaps = sorted(b - a for a, b in zip(presents, presents[1:]))
    frame_ms = gaps[len(gaps) // 2] * 1e3 / hz   # median present interval (the loading phase is not a frame)
    return hz, out, frame_ms, {"jobs": len(jobs), "mapped": len(out) - missing, "unmapped": missing, "va_match": match,
                               "ends": ends, "frames": len(presents) - 1}


def idle(rows, ends, hz, frames, frame_ms):
    """C2_IDLE (architect 2026-11-27: the price that matters is the frame-rate change, not the sum of waits): for each
    pending Execute, the GPU backlog at its issue = (latest mapped GPU end of the jobs submitted before it) - issue; had
    the Execute been held for its wait, the GPU would idle max(0, wait - backlog). Static estimate on today's submission
    timeline; the steady-state frame-rate change needs a C2 prototype behind a switch. Returns (n, idle p50, backlog p50,
    share with idle, mean idle ms per frame, share of the frame)."""
    keys = [a for a, _ in ends]
    runmax, m = [], 0
    for _, e in ends:
        m = max(m, e)
        runmax.append(m)
    idl, back = [], []
    for r in rows:
        if r["pending"] != 1 or r["wait"] in CODES:
            continue
        k = bisect.bisect_left(keys, r["qpc"]) - 1
        b = (runmax[k] - r["qpc"]) * 1e3 / hz if k >= 0 else 0.0
        back.append(b)
        idl.append(max(0.0, r["wait"] / 1e3 - b))
    if not idl or not frames:
        return None
    per_frame = sum(idl) / frames
    return (len(idl), pct(idl, 0.5), pct(back, 0.5), sum(1 for x in idl if x > 0) / len(idl), per_frame,
            per_frame / frame_ms)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("umd")
    ap.add_argument("--jobs", action="store_true")
    a = ap.parse_args(argv)
    lines = open(a.umd, encoding="utf-8", errors="replace").readlines()
    hz = jobs = frame_ms = None
    if a.jobs:
        try:
            hz, jobs, frame_ms, facts = gm_jobs(lines)
            print(f"INGRESS_JOBS jobs {facts['jobs']} mapped {facts['mapped']} unmapped {facts['unmapped']} "
                  f"va_match {facts['va_match']:.4f} frame {frame_ms:.3f} ms")
        except ValueError as e:
            print(f"INGRESS_JOBS none ({e})")
    rows = receipts(lines)
    summary(rows, hz, jobs, frame_ms=frame_ms)
    if jobs is not None:
        r = idle(rows, facts["ends"], hz, facts["frames"], frame_ms)
        if r:
            print(f"C2_IDLE n {r[0]} idle_p50 {r[1]:.3f} ms backlog_p50 {r[2]:.3f} ms share_idle {r[3]:.3f} "
                  f"mean {r[4]:.3f} ms/frame share {r[5]:.4f} (static: GPU idle if each pending Execute were held for its "
                  f"wait on today's timeline; the fps change needs a C2 prototype)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
