#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""All-core passive law from a macOS twin all8 block with smclog beside it (PWR11 parity item, architect order
2026-11-27). Rule preregistered before any data.

Inputs (one twin folder, run-twin.sh with smclog): powermetrics-all8.txt, smc-all8.csv, smc-p4.csv, run.log.
  ONSET    t_on = start of the slide = twin_check.onset(share_pct=99): the first sample after LOAD_START below 99 % of
           the first-60 s P median from which every later 30-sample median stays below 99 %. No onset -> NO_SLIDE.
  T_on(S)  median of key S over the 10 s before t_on, for S in the SoC's candidate keys (t8103: TCMz, Te3z).
  SEPARATE margin(S) = T_on(S) - max(P-only maximum of S): the Windows P-only maxima of the SoC table and the
           macOS p4 block of the same session (smc-p4.csv). The zone must never engage on P-only load at full
           frequency, so margin(S) >= 1.0 K is required. Choose the S with the larger margin.
           No S qualifies -> NO_TEMPERATURE_SEPARATION: a temperature trip cannot be all-core-only (stop; the
           alternative is a design question, e.g. a zone limiting the E cluster).
  LAW      _PSV = floor(T_on(S) to 0.1 C) on the chosen key's zone; _TSP 10 (1 s); _TC1 0 (no rate term: 1 s steps
           of the sensor are noisy, EXP2960/2961); _TC2 = max(1, round(g)), where g = the macOS slide slope:
             g = (100 * (f(t_on) - f(t_on + W)) / f_first60 / W) / mean(T_S - T_on) over [t_on, t_on + W], W = 120 s
           (% per K per second at TSP 1 s, as the Windows law applies TC2 per sample). _MTL stays the machine row's
           (a safety floor, not the target).
  OUTPUT   ALLCORE_LAW key=<S> psv_c=<x> tc1=0 tc2=<n> tsp_ds=10 margin_k=<m> plus the inputs; exit 0.
Exit: 0 law produced, 3 NO_SLIDE or NO_TEMPERATURE_SEPARATION, 2 INCONCLUSIVE (coverage or missing key), 1 input error.
Per-SoC table: SOC below; M4 Pro row (keys from smclog --list) after its own twin.
"""
import argparse
import csv
import datetime as dt
import math
import os
import statistics
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "macos_cpuload"))
import twin_check  # noqa: E402

SOC = {
    # Windows P-only maxima: EXP2981/2990/2995/2999 p4 blocks (600 s, 4 threads, affinity 0xF0), smc-log.csv
    "t8103": {"keys": ["TCMz", "Te3z"], "win_ponly_max": {"TCMz": 113.2, "Te3z": 102.0}},
}
MARGIN_K = 1.0
PRE_S = 10
W_S = 120


def read_smc(path):
    """{key: [(epoch, value)]} from smclog / Windows smc-log.csv (status 0 rows only)."""
    out = {}
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            if r.get("status") not in ("0", "ok"):
                continue
            try:
                t = dt.datetime.strptime(r["utc"][:19], "%Y-%m-%dT%H:%M:%S").replace(tzinfo=dt.timezone.utc).timestamp()
                t += float("0." + r["utc"][20:23]) if len(r["utc"]) > 22 and r["utc"][19] == "." else 0.0
                v = float(r["value"])
            except (KeyError, ValueError):
                continue
            if not math.isnan(v):
                out.setdefault(r["key"], []).append((t, v))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("folder")
    ap.add_argument("--soc", default="t8103", choices=sorted(SOC))
    a = ap.parse_args(argv)
    soc = SOC[a.soc]
    try:
        blk = twin_check.block(a.folder, "all8", 600)
        smc8 = read_smc(os.path.join(a.folder, "smc-all8.csv"))
        smc4 = read_smc(os.path.join(a.folder, "smc-p4.csv"))
    except (OSError, ValueError) as e:
        print("ALLCORE FAIL input: %s" % e)
        return 1
    if not blk["cov_ok"]:
        print("ALLCORE INCONCLUSIVE coverage: %s" % blk["cov_why"])
        return 2
    t_on = twin_check.onset(blk["pm"], blk["first60"], blk["start"], share_pct=99)
    if t_on is None:
        print("ALLCORE NO_SLIDE: P frequency holds in all8 (first60 %d, last300 %d MHz)" % (blk["first60"], blk["last300"]))
        return 3
    freqs = [(s["t"], s["pfreq"]) for s in blk["pm"] if s["pfreq"] is not None]
    f_at = lambda t: statistics.median([f for ts, f in freqs if abs(ts - t) <= 5] or [0])
    best = None
    for k in soc["keys"]:
        xs = smc8.get(k, [])
        pre = [v for t, v in xs if t_on - PRE_S <= t <= t_on]
        if not pre:
            print("ALLCORE note: key %s has no samples before the onset" % k)
            continue
        t_on_k = statistics.median(pre)
        mac_p4 = max((v for _, v in smc4.get(k, [])), default=float("-inf"))
        ponly = max(soc["win_ponly_max"][k], mac_p4)
        margin = t_on_k - ponly
        win = [v - t_on_k for t, v in xs if t_on <= t <= t_on + W_S]
        excess = statistics.mean(win) if win else 0.0
        drop_pct = 100.0 * (f_at(t_on) - f_at(t_on + W_S)) / blk["first60"] if blk["first60"] else 0.0
        g = (drop_pct / W_S) / excess if excess > 0 else float("inf")
        print("ALLCORE key=%s T_on=%.2f win_ponly_max=%.1f mac_p4_max=%.2f margin=%.2fK excess_mean=%.2fK drop=%.2f%%/%ds g=%.3f"
              % (k, t_on_k, soc["win_ponly_max"][k], mac_p4, margin, excess, drop_pct, W_S, g))
        if margin >= MARGIN_K and (best is None or margin > best[2]):
            best = (k, t_on_k, margin, g)
    print("ALLCORE onset +%.0fs after LOAD_START" % (t_on - blk["start"]))
    if best is None:
        print("ALLCORE NO_TEMPERATURE_SEPARATION: no key clears the P-only maximum by %.1f K at the onset" % MARGIN_K)
        return 3
    k, t_on_k, margin, g = best
    if not math.isfinite(g):
        print("ALLCORE INCONCLUSIVE slope: no temperature excess above T_on in the %d s window on %s" % (W_S, k))
        return 2
    print("ALLCORE_LAW key=%s psv_c=%.1f tc1=0 tc2=%d tsp_ds=10 margin_k=%.2f" % (k, math.floor(t_on_k * 10) / 10, max(1, round(g)), margin))
    return 0


if __name__ == "__main__":
    sys.exit(main())
