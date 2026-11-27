#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline check of a macOS twin folder (run-twin.sh output), PWR11 / architect ruling 2026-11-27.

The frozen decision rule (run-twin.sh header) needs the 4-thread block covered for its whole 600 s.
The script's original stand-in for coverage (samples >= SECONDS_BLOCK) assumed exactly 1.000 s per
powermetrics sample; EXP3005 logged 599 samples over ~610 s. Ruling: coverage means
  first powermetrics sample <= LOAD_START, last sample >= LOAD_END, no gap > 3 s between samples.
The medians and the Nominal test are the frozen script definitions, unchanged:
  first60 = samples 6..65, last300 = the last 300 of samples 1..SECONDS_BLOCK+5, every pressure sample Nominal.

all8 (comparison only): prints the P-frequency onset second and CPU power around it, for the H1/H2
question (power budget vs temperature loop). Descriptive only, no verdict.

Usage: twin_check.py <twin-folder> [--seconds 600]
Exit: 0 NO_THROTTLE, 3 THROTTLES, 2 INCOMPLETE (coverage fails), 1 usage/input error.
"""
import argparse
import datetime as dt
import os
import re
import statistics
import sys

GAP_MAX_S = 3.0
FREQ_SHARE = 0.97
HDR = re.compile(r"^\*\*\* Sampled system activity \((.+?)\)")
PFREQ = re.compile(r"^P\d*-Cluster HW active frequency:\s*(\d+)")
CPUPWR = re.compile(r"^CPU Power:\s*(\d+)\s*mW")
PRESS = re.compile(r"^Current pressure level:\s*(\S+)")
LOADMARK = re.compile(r"^(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ) (LOAD_START|LOAD_END) (\S+)")


def parse_hdr_time(s):
    s = re.sub(r"\s+", " ", s.strip())
    return dt.datetime.strptime(s, "%a %b %d %H:%M:%S %Y %z").timestamp()


def read_powermetrics(path):
    """One dict per sample: t (epoch, sample stamp), pfreq, cpu_mw, pressure (None when absent)."""
    out = []
    cur = None
    with open(path, errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            m = HDR.match(line)
            if m:
                cur = {"t": parse_hdr_time(m.group(1)), "pfreq": None, "cpu_mw": None, "pressure": None}
                out.append(cur)
                continue
            if cur is None:
                continue
            m = PFREQ.match(line.strip())
            if m and cur["pfreq"] is None:
                cur["pfreq"] = int(m.group(1))
                continue
            m = CPUPWR.match(line.strip())
            if m:
                cur["cpu_mw"] = int(m.group(1))
                continue
            m = PRESS.match(line.strip())
            if m:
                cur["pressure"] = m.group(1)
    return out


def read_marks(run_log, tag):
    start = end = None
    with open(run_log, errors="replace") as f:
        for line in f:
            m = LOADMARK.match(line.strip())
            if not m or m.group(3) != tag:
                continue
            t = dt.datetime.strptime(m.group(1), "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=dt.timezone.utc).timestamp()
            if m.group(2) == "LOAD_START":
                start = t
            else:
                end = t
    return start, end


def median_lo(vals):
    """The script's median: sorted, element (n+1)/2 (lower median for even n)."""
    if not vals:
        return 0
    s = sorted(vals)
    return s[(len(s) + 1) // 2 - 1]


def coverage(samples, start, end):
    if start is None or end is None or not samples:
        return False, "missing LOAD_START/LOAD_END or samples"
    ts = [s["t"] for s in samples]
    gaps = [b - a for a, b in zip(ts, ts[1:])]
    max_gap = max(gaps) if gaps else 0.0
    first_ok = ts[0] <= start
    last_ok = ts[-1] >= end
    gap_ok = max_gap <= GAP_MAX_S
    why = "first_minus_start=%+.1fs last_minus_end=%+.1fs max_gap=%.2fs n=%d" % (ts[0] - start, ts[-1] - end, max_gap, len(ts))
    return first_ok and last_ok and gap_ok, why


def block(folder, tag, seconds):
    pm = read_powermetrics(os.path.join(folder, "powermetrics-%s.txt" % tag))
    start, end = read_marks(os.path.join(folder, "run.log"), tag)
    freqs = [s["pfreq"] for s in pm if s["pfreq"] is not None]
    press = [s["pressure"] for s in pm if s["pressure"] is not None]
    first60 = median_lo(freqs[5:65])
    last300 = median_lo(freqs[: seconds + 5][-300:])
    nonnom = sum(1 for p in press if p != "Nominal")
    cov_ok, cov_why = coverage(pm, start, end)
    return {"pm": pm, "start": start, "end": end, "first60": first60, "last300": last300,
            "nonnom": nonnom, "npress": len(press), "cov_ok": cov_ok, "cov_why": cov_why}


def onset(pm, first60, start, share_pct=97):
    """First sample after LOAD_START that is itself below share_pct % of first60 and from which every later 30-sample median stays below."""
    xs = [(s["t"], s["pfreq"]) for s in pm if s["pfreq"] is not None and (start is None or s["t"] >= start)]
    for i in range(len(xs) - 30 + 1):
        if xs[i][1] * 100 < first60 * share_pct and all(median_lo([f for _, f in xs[j:j + 30]]) * 100 < first60 * share_pct
                                                           for j in range(i, len(xs) - 30 + 1)):
            return xs[i][0]
    return None


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("folder")
    ap.add_argument("--seconds", type=int, default=600)
    a = ap.parse_args(argv)
    try:
        p4 = block(a.folder, "p4", a.seconds)
    except (OSError, ValueError) as e:
        print("TWIN_CHECK FAIL input: %s" % e)
        return 1
    print("p4: first60=%dMHz last300=%dMHz non_nominal=%d/%d coverage=%s (%s)" % (
        p4["first60"], p4["last300"], p4["nonnom"], p4["npress"], "PASS" if p4["cov_ok"] else "FAIL", p4["cov_why"]))
    if not p4["cov_ok"]:
        print("VERDICT p4: INCOMPLETE (coverage) => no decision")
        rc = 2
    elif p4["first60"] > 0 and p4["last300"] * 100 >= p4["first60"] * 97 and p4["nonnom"] == 0 and p4["npress"] > 0:
        print("VERDICT p4: MACOS_NO_THROTTLE => TZCP: no passive trip for sustained CPU load, critical trip only")
        rc = 0
    else:
        print("VERDICT p4: MACOS_THROTTLES => copy the onset as the TZCP trip")
        rc = 3
    try:
        a8 = block(a.folder, "all8", a.seconds)
    except (OSError, ValueError) as e:
        print("all8: unreadable (%s)" % e)
        return rc
    print("all8 (not gated): first60=%dMHz last300=%dMHz non_nominal=%d/%d coverage=%s (%s)" % (
        a8["first60"], a8["last300"], a8["nonnom"], a8["npress"], "PASS" if a8["cov_ok"] else "FAIL", a8["cov_why"]))
    t_on = onset(a8["pm"], a8["first60"], a8["start"])
    if t_on is None:
        print("all8_onset: none")
        return rc
    pw = [(s["t"], s["cpu_mw"]) for s in a8["pm"] if s["cpu_mw"] is not None]
    pre = [w for t, w in pw if a8["start"] is not None and a8["start"] + 5 <= t < t_on]
    post = [w for t, w in pw if t >= t_on and (a8["end"] is None or t <= a8["end"])]
    def stats(v):
        if len(v) < 2:
            return "n=%d" % len(v)
        m = statistics.mean(v)
        return "n=%d mean=%.0fmW cv=%.3f max=%d" % (len(v), m, statistics.pstdev(v) / m if m else 0.0, max(v))
    print("all8_onset: +%.0fs after LOAD_START; cpu_power before: %s; after: %s" % (
        t_on - (a8["start"] or t_on), stats(pre), stats(post)))
    return rc


if __name__ == "__main__":
    sys.exit(main())
