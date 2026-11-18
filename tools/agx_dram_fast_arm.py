#!/usr/bin/env python3
"""Classify one benchmark arm by the DRAM configuration m1n1 held during it.

Input: the "HV: CPPC ..." lines m1n1 printed inside the arm (the probe's per-arm
m1n1-cppc.txt), in print order:

  HV: CPPC dt_ms=77279 rd=128 E wr=40 want=600..2064 tr=10 ps=5 | P wr=88 want=600..2988 tr=22 ps=12 | dram_fast=1

What a line proves (m1n1 src/hv_cppc.c, cppc_hook report block): ps= and
dram_fast= are the values AT PRINT TIME.  The window of dt_ms before the print is
summarised only by tr= (cluster P-state transitions in the window); want= is the
range of per-CPU requests, not of the cluster state.  m1n1 flips the DRAM
configuration at every crossing of the threshold state, so a line with P tr > 0
does not prove one configuration for its window.

A line's window is [print - dt_ms, print].  Windows of consecutive lines are
contiguous, so every line after the first lies inside the arm; the first line's
window may start before the arm.  Use --skip-first unless the probe started the
extraction right after a receipt line printed with the arm's load already on.

Verdict:
  FAST          every window line: dram_fast=1, P ps >= --min-ps, P tr = 0
  FAST_SAMPLED  as FAST but some P tr > 0, and the guest frequency samples
                (--fingerprint) show a P core at or above --fast-mhz in at least
                --min-fast-share of the sampled seconds (weaker: state it)
  SLOW          every window line: dram_fast=0, P ps <  --min-ps, P tr = 0
  SLOW_SAMPLED  as SLOW but some P tr > 0, and the guest frequency samples
                (--fingerprint) show a P core at or above --fast-mhz in at most
                --max-fast-share of the sampled seconds
  FAST_HELD / SLOW_HELD  (--held fast|slow, m1n1 built with DRAM_POLICY_OP): every
                window line has the matching dram_fast AND is followed by its
                "HV: CPPC dram policy=N dram_fast=B" line with the matching policy
                (1 fast, 2 slow).  P transitions are irrelevant: the hold decides.
  MIXED         anything else: not evidence for either configuration
  INSUFFICIENT  fewer than --min-lines window lines (repeat the arm)

--fingerprint: fp2-sample.ps1 output ("FP hh:mm:ss \\processor information(0,N)\\
processor frequency MHZ"); P cores are N >= --p-first-core.

Long windows (DRAMFAST-1, EXP2722): with the P cluster pegged Windows hardly touches
the CPPC registers, so m1n1 prints rarely - one line of 107..194 s for a whole arm -
and "at least two lines after the boundary line" can never be met. When the probe
stamps each line with the host's receive time ("@<epoch_ms> " before the line) and
passes --load-start-ms / --arm-start-ms / --arm-end-ms, lines are assigned by their
window [T - dt_ms, T]: a line counts when its window lies inside the time the arm's
condition was in force ([load start, arm end]; for a 0 arm load start = arm start),
and the arm is INSUFFICIENT unless the counted windows cover at least --min-coverage
of [arm start, arm end].  --skip-first and --min-lines are ignored in that mode.

usage: agx_dram_fast_arm.py TAG m1n1-cppc.txt [--skip-first] [--fingerprint F]
Exit status 0 always; the verdict is in the DRAM_ARM line.
"""
import argparse
import re
import sys

STAMP = re.compile(r"@(\d+)\s")
LINE = re.compile(
    r"HV: CPPC dt_ms=(\d+) .*?\| P [^|]*?\btr=(\d+) ps=(\d+) \| dram_fast=([01])\s*$")
POLICY = re.compile(r"HV: CPPC dram policy=(\d) dram_fast=([01])\s*$")
FP = re.compile(
    r"^FP (\S+) \\processor information\(\d+,(\d+)\)\\processor frequency (\d+)", re.I)


def parse(text):
    """-> [(dt_ms, p_tr, p_ps, dram_fast)] in print order."""
    rows = []
    for raw in text.splitlines():
        m = LINE.search(raw.rstrip("\r"))
        if m:
            rows.append(tuple(int(m.group(i)) for i in (1, 2, 3, 4)))
    return rows


def parse_stamped(text):
    """-> [(t_ms or None, dt_ms, p_tr, p_ps, dram_fast)]; t_ms from an "@<epoch_ms> " stamp."""
    rows = []
    for raw in text.splitlines():
        raw = raw.rstrip("\r")
        m = LINE.search(raw)
        if not m:
            continue
        t = STAMP.search(raw[:m.start()])
        rows.append((int(t.group(1)) if t else None,) + tuple(int(m.group(i)) for i in (1, 2, 3, 4)))
    return rows


def select_by_window(rows, load_start_ms, arm_start_ms, arm_end_ms):
    """Lines whose whole window lies in [load start, arm end], and the share of
    [arm start, arm end] their windows cover.  Unstamped lines never count."""
    kept, covered = [], 0
    for t, dt, tr, ps, fast in rows:
        if t is None or t - dt < load_start_ms or t > arm_end_ms:
            continue
        kept.append((dt, tr, ps, fast))
        covered += max(0, min(t, arm_end_ms) - max(t - dt, arm_start_ms))
    span = arm_end_ms - arm_start_ms
    return kept, (covered / span if span > 0 else 0.0)


def parse_held(text):
    """-> [(dt_ms, p_tr, p_ps, dram_fast, policy or None)]: each CPPC line with the policy
    line m1n1 printed right after it (None when no policy line follows)."""
    rows = []
    for raw in text.splitlines():
        raw = raw.rstrip("\r")
        m = LINE.search(raw)
        if m:
            rows.append([int(m.group(i)) for i in (1, 2, 3, 4)] + [None])
            continue
        m = POLICY.search(raw)
        if m and rows and rows[-1][4] is None and int(m.group(2)) == rows[-1][3]:
            rows[-1][4] = int(m.group(1))
    return [tuple(r) for r in rows]


def classify_held(rows, held, skip_first=False, min_lines=2):
    want_fast, want_policy = (1, 1) if held == "fast" else (0, 2)
    rows = rows[1:] if skip_first else rows
    if len(rows) < min_lines:
        return "INSUFFICIENT"
    if all(f == want_fast and pol == want_policy for _, _, _, f, pol in rows):
        return "FAST_HELD" if held == "fast" else "SLOW_HELD"
    return "MIXED"


def fast_sample_share(text, fast_mhz=2184, p_first_core=4):
    """Share of sampled seconds in which any P core reads >= fast_mhz; None if no sample."""
    best = {}
    for raw in text.splitlines():
        m = FP.match(raw.strip())
        if m and int(m.group(2)) >= p_first_core:
            best[m.group(1)] = max(best.get(m.group(1), 0), int(m.group(3)))
    if not best:
        return None
    return sum(1 for v in best.values() if v >= fast_mhz) / len(best)


def classify(rows, min_ps=8, skip_first=False, min_lines=2, fast_share=None,
             max_fast_share=0.10, min_fast_share=0.90):
    rows = rows[1:] if skip_first else rows
    r = {"lines": len(rows), "window_ms": sum(x[0] for x in rows),
         "p_tr": sum(x[1] for x in rows),
         "p_ps_min": min((x[2] for x in rows), default=None),
         "p_ps_max": max((x[2] for x in rows), default=None),
         "fast_share": fast_share}
    if len(rows) < min_lines:
        r["verdict"] = "INSUFFICIENT"
    elif all(f == 1 and ps >= min_ps for _, _, ps, f in rows):
        if r["p_tr"] == 0:
            r["verdict"] = "FAST"
        elif fast_share is not None and fast_share >= min_fast_share:
            r["verdict"] = "FAST_SAMPLED"
        else:
            r["verdict"] = "MIXED"
    elif all(f == 0 and ps < min_ps for _, _, ps, f in rows):
        if r["p_tr"] == 0:
            r["verdict"] = "SLOW"
        elif fast_share is not None and fast_share <= max_fast_share:
            r["verdict"] = "SLOW_SAMPLED"
        else:
            r["verdict"] = "MIXED"
    else:
        r["verdict"] = "MIXED"
    return r


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("tag")
    ap.add_argument("path")
    ap.add_argument("--min-ps", type=int, default=8)
    ap.add_argument("--skip-first", action="store_true")
    ap.add_argument("--min-lines", type=int, default=2)
    ap.add_argument("--fingerprint")
    ap.add_argument("--fast-mhz", type=int, default=2184)
    ap.add_argument("--p-first-core", type=int, default=4)
    ap.add_argument("--max-fast-share", type=float, default=0.10)
    ap.add_argument("--min-fast-share", type=float, default=0.90)
    ap.add_argument("--held", choices=("fast", "slow"))
    ap.add_argument("--load-start-ms", type=int)
    ap.add_argument("--arm-start-ms", type=int)
    ap.add_argument("--arm-end-ms", type=int)
    ap.add_argument("--min-coverage", type=float, default=0.8)
    a = ap.parse_args(argv)
    share = None
    if a.fingerprint:
        with open(a.fingerprint, "rb") as f:
            share = fast_sample_share(f.read().decode("ascii", "ignore"), a.fast_mhz,
                                      a.p_first_core)
    if a.held:
        with open(a.path, "rb") as f:
            rows = parse_held(f.read().decode("ascii", "ignore"))
        used = rows[1:] if a.skip_first else rows
        print("DRAM_ARM %s lines=%d window_ms=%d held=%s verdict=%s" % (
            a.tag, len(used), sum(x[0] for x in used), a.held,
            classify_held(rows, a.held, a.skip_first, a.min_lines)))
        return 0
    if a.arm_start_ms is not None and a.arm_end_ms is not None:
        load = a.load_start_ms if a.load_start_ms is not None else a.arm_start_ms
        with open(a.path, "rb") as f:
            kept, cover = select_by_window(parse_stamped(f.read().decode("ascii", "ignore")),
                                           load, a.arm_start_ms, a.arm_end_ms)
        r = classify(kept, a.min_ps, False, 1, share, a.max_fast_share, a.min_fast_share)
        if cover < a.min_coverage:
            r["verdict"] = "INSUFFICIENT"
        print("DRAM_ARM %s lines=%d window_ms=%d p_tr=%d p_ps=%s..%s coverage=%.2f fast_sample_share=%s verdict=%s" % (
            a.tag, r["lines"], r["window_ms"], r["p_tr"], r["p_ps_min"], r["p_ps_max"], cover,
            "na" if share is None else "%.3f" % share, r["verdict"]))
        return 0
    with open(a.path, "rb") as f:
        r = classify(parse(f.read().decode("ascii", "ignore")), a.min_ps, a.skip_first,
                     a.min_lines, share, a.max_fast_share, a.min_fast_share)
    print("DRAM_ARM %s lines=%d window_ms=%d p_tr=%d p_ps=%s..%s fast_sample_share=%s verdict=%s" % (
        a.tag, r["lines"], r["window_ms"], r["p_tr"], r["p_ps_min"], r["p_ps_max"],
        "na" if share is None else "%.3f" % share, r["verdict"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
