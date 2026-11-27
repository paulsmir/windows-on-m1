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


def summary(rows, hz=None, jobs=None, out=sys.stdout):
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
            cost = price(rows, jobs, hz, sel)
            if cost:
                frames, mean_ms, frame_ms = cost
                print(f"{name}_PRICE frames {frames} mean {mean_ms:.3f} ms/frame share {mean_ms / frame_ms:.4f} "
                      f"(frame {frame_ms:.3f} ms; upper bound: GPU backlog after the job not credited)", file=out)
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


def price(rows, jobs, hz, sel):
    """jobs: [(submit qpc, gpu start qpc, frame id)] sorted by submit. Each Execute's first job = the first submitted at
    or after its issue and before the next Execute's issue."""
    if not jobs:
        return None
    subs = [j[0] for j in jobs]
    issues = [r["qpc"] for r in rows]
    per_frame = collections.defaultdict(float)
    frames = set(j[2] for j in jobs)
    for i, r in enumerate(rows):
        k = bisect.bisect_left(subs, r["qpc"])
        nxt = issues[i + 1] if i + 1 < len(rows) else float("inf")
        if k >= len(jobs) or jobs[k][0] >= nxt:
            continue
        sub, start, frame = jobs[k]
        if r["pending"] != 1 or r["wait"] in CODES or not sel(r):
            continue
        w = r["wait"] * hz / 1e6
        delay = max(0.0, sub + w - start) * 1e3 / hz
        per_frame[frame] = max(per_frame[frame], delay)
    if not frames:
        return None
    span = (max(j[1] for j in jobs) - min(j[1] for j in jobs)) * 1e3 / hz
    frame_ms = span / max(1, len(frames))
    return len(frames), sum(per_frame.values()) / len(frames), frame_ms


def gm_jobs(lines):
    import agx_gpu_frame_breakdown as fb
    pid, hz, jobs, presents = fb.parse(lines)
    fb.timeline(jobs, hz)
    out = []
    for j in jobs:
        if not j.get("start"):
            continue
        f = bisect.bisect_right(presents, j["sub"])
        out.append((j["sub"], j["start"], f))
    out.sort()
    return hz, out


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("umd")
    ap.add_argument("--jobs", action="store_true")
    a = ap.parse_args(argv)
    lines = open(a.umd, encoding="utf-8", errors="replace").readlines()
    hz = jobs = None
    if a.jobs:
        try:
            hz, jobs = gm_jobs(lines)
        except ValueError as e:
            print(f"INGRESS_JOBS none ({e})")
    summary(receipts(lines), hz, jobs)
    return 0


if __name__ == "__main__":
    sys.exit(main())
