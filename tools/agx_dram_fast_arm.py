#!/usr/bin/env python3
"""Classify one benchmark arm by the DRAM configuration m1n1 held during it.

Input: the "HV: CPPC ..." lines m1n1 printed inside the arm window (the probe's
per-arm m1n1-cppc.txt).  Each line summarises dt_ms of hypervisor time and ends
with the DRAM configuration current at print time:

  HV: CPPC dt_ms=77279 rd=128 E wr=40 want=600..2064 tr=10 ps=5 | P wr=88 want=600..2988 tr=22 ps=12 | dram_fast=1

Verdict (time-weighted by dt_ms):
  FAST    every line dram_fast=1 and P ps >= --min-ps
  SLOW    every line dram_fast=0
  MIXED   anything else (the arm is not a valid FAST or SLOW arm)
  NO_DATA no parsable line

usage: agx_dram_fast_arm.py TAG m1n1-cppc.txt [--min-ps 8]
Exit status 0 always; the verdict is in the DRAM_ARM line.
"""
import argparse
import re
import sys

LINE = re.compile(
    r"HV: CPPC dt_ms=(\d+) .*?\| P [^|]*?\bps=(\d+) \| dram_fast=([01])\s*$")


def parse(text):
    rows = []
    for raw in text.splitlines():
        m = LINE.search(raw.rstrip("\r"))
        if m:
            rows.append((int(m.group(1)), int(m.group(2)), int(m.group(3))))
    return rows


def classify(rows, min_ps=8):
    if not rows:
        return {"lines": 0, "fast_frac": None, "p_ps_min": None,
                "p_ps_max": None, "verdict": "NO_DATA"}
    total = sum(max(dt, 1) for dt, _, _ in rows)
    fast = sum(max(dt, 1) for dt, _, f in rows if f)
    ps = [p for _, p, _ in rows]
    if all(f == 1 for _, _, f in rows) and min(ps) >= min_ps:
        verdict = "FAST"
    elif all(f == 0 for _, _, f in rows):
        verdict = "SLOW"
    else:
        verdict = "MIXED"
    return {"lines": len(rows), "fast_frac": fast / total,
            "p_ps_min": min(ps), "p_ps_max": max(ps), "verdict": verdict}


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("tag")
    ap.add_argument("path")
    ap.add_argument("--min-ps", type=int, default=8)
    a = ap.parse_args(argv)
    with open(a.path, "rb") as f:
        r = classify(parse(f.read().decode("ascii", "ignore")), a.min_ps)
    ff = "na" if r["fast_frac"] is None else "%.3f" % r["fast_frac"]
    print("DRAM_ARM %s lines=%d fast_frac=%s p_ps=%s..%s verdict=%s" % (
        a.tag, r["lines"], ff, r["p_ps_min"], r["p_ps_max"], r["verdict"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
