#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verdict for one b17bench run (PWR11 plan rows B17 and B18). Rules preregistered 2026-11-27.

B17 rule, evaluated in order on per-block medians over threads (the median is robust to the one half-rate thread of B18):
  MODEL     the fastest F thread must lie in [0.85 x P_nominal, 1.10 x P_single] MHz, else the chain model
            (2 dependent single-cycle ops per step) is invalid -> INCONCLUSIVE.
  DRIFT     every P hash block's median pre-block clock (fpre) within 3 % of the F block median, else
            INCONCLUSIVE (clock moved between blocks), unless R1 already fires.
  R1        median F < 0.95 x P_nominal                    -> CLOCK_STEAL (clock or time taken from the vCPU)
  R2        median C64 >= 1.07 x median C8                -> MEMORY_PATH (4K stage-1 pages / prefetch / fabric state)
  R3        median I64 >= 1.07 x median C64               -> LIBRARY (SymCrypt slower than the portable intrinsics code)
  R4        otherwise                                     -> LIBRARY_OR_CORE_PENDING_IMAC
Amendment before any data (2026-11-27): the first draft compared I64 against the macOS rate Rm. On the host Mac
(M4 Pro) sha256_i runs about 16 % below CommonCrypto, so I64 could not reach Rm even if the hash library were the
whole gap. R3 is now Windows-internal. Comparing the library with corecrypto needs sha256_i on macOS
(cpuload_mac built with -DWITH_SHA256_I, next macOS session).

B18 per thread (descriptive): work below 0.7 x the block median is a HALF thread. CPU time (user + kernel) over
wall time tells the cases apart:
  >= 0.9 -> charged full but did less work: time invisible to Windows (hypothesis: HV steal on that vCPU);
  else and its CPU histogram shares its main CPU with another thread -> sharing a core;
  else -> not charged and not sharing (hypothesis: DPC/ISR time on that CPU).

Usage: b17_verdict.py <b17.csv> [--rm 2174] [--rm-source summary|raw] [--soc t8103]
Exit: 0 decided (R1..R4), 2 INCONCLUSIVE, 1 input error.
"""
import argparse
import csv
import statistics
import sys

# Per-SoC CPU clocks (MHz): P nominal with all P cores busy, P single-core maximum. M4 Pro row to be measured.
SOC = {
    "t8103": {"p_nominal": 2988, "p_single": 3204},
}
F_LOW = 0.95
MEM_GAIN = 1.07
LIB_GAIN = 1.07
DRIFT = 0.03
HALF = 0.7
CHARGED = 0.9


def read(path):
    rows = []
    with open(path, newline="") as f:
        lines = [ln for ln in f if not ln.startswith("#")]
    for r in csv.DictReader(lines):
        for k in ("work", "thread", "error"):
            r[k] = int(r[k])
        for k in ("wall_s", "user_s", "kernel_s", "rate", "fpre_mhz"):
            r[k] = float(r[k])
        r["hist"] = {}
        for item in filter(None, r["cpu_hist"].split(";")):
            c, n = item.split(":")
            r["hist"][int(c)] = int(n)
        rows.append(r)
    return rows


def block(rows, cluster, name):
    return [r for r in rows if r["cluster"] == cluster and r["block"] == name]


def med(vals):
    return statistics.median(vals) if vals else 0.0


def b18(rows):
    out = []
    for (cl, name) in sorted({(r["cluster"], r["block"]) for r in rows}):
        b = block(rows, cl, name)
        m = med([r["rate"] for r in b])
        for r in b:
            if m <= 0 or r["rate"] >= HALF * m:
                continue
            charged = (r["user_s"] + r["kernel_s"]) / r["wall_s"] if r["wall_s"] > 0 else 0.0
            main = max(r["hist"], key=r["hist"].get) if r["hist"] else -1
            sharers = [o["thread"] for o in b if o is not r and o["hist"].get(main, 0) > 0.1 * sum(o["hist"].values())]
            if charged >= CHARGED:
                why = "charged %.2f of wall, work %.2f of median: time invisible to Windows (hypothesis: HV steal)" % (charged, r["rate"] / m)
            elif sharers:
                why = "charged %.2f, shares cpu %d with thread(s) %s: core sharing" % (charged, main, sharers)
            else:
                why = "charged %.2f, cpu %d not shared: hypothesis DPC/ISR time on that cpu" % (charged, main)
            out.append("B18_HALF %s/%s thread=%d rate=%.1f median=%.1f main_cpu=%d %s" % (cl, name, r["thread"], r["rate"], m, main, why))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("csv")
    ap.add_argument("--rm", type=float, default=2174.0, help="macOS MB/s per P thread on 8 MiB CC_SHA256")
    ap.add_argument("--rm-source", default="summary", choices=("summary", "raw"))
    ap.add_argument("--soc", default="t8103", choices=sorted(SOC))
    a = ap.parse_args(argv)
    try:
        rows = read(a.csv)
    except (OSError, ValueError, KeyError) as e:
        print("B17 FAIL input: %s" % e)
        return 1
    soc = SOC[a.soc]
    pn = soc["p_nominal"]
    need = ["F", "C8", "C64", "I8", "I64"]
    if any(not block(rows, "P", n) for n in need) or any(r["error"] for r in rows):
        print("B17 FAIL input: missing P block or thread error")
        return 1
    m = {n: med([r["rate"] for r in block(rows, "P", n)]) for n in need}
    fmax = max(r["rate"] for r in block(rows, "P", "F"))
    print("B17_MEDIANS soc=%s F=%.0fMHz C8=%.1f C64=%.1f I8=%.1f I64=%.1f MB/s Rm=%.1f(%s)" % (
        a.soc, m["F"], m["C8"], m["C64"], m["I8"], m["I64"], a.rm, a.rm_source))
    gap = 1.0 - m["C8"] / (a.rm * m["F"] / pn) if m["F"] > 0 and a.rm > 0 else 0.0
    print("B17_SHARES clock=%.3f memory=%.3f lib_vs_portable=%.3f gap_at_equal_clock=%.3f" % (
        1.0 - m["F"] / pn, m["C64"] / m["C8"] - 1.0 if m["C8"] else 0.0, m["I64"] / m["C64"] - 1.0 if m["C64"] else 0.0, gap))
    for e in ("C8", "I8"):
        b = block(rows, "E", e)
        if b:
            print("B17_E %s median=%.1f MB/s fpre=%.0fMHz (reported, not in the rule)" % (e, med([r["rate"] for r in b]), med([r["fpre_mhz"] for r in b])))
    for line in b18(rows):
        print(line)

    if not (0.85 * pn <= fmax <= 1.10 * soc["p_single"]):
        print("B17_VERDICT INCONCLUSIVE model: fastest F thread %.0f MHz outside [%.0f, %.0f]" % (fmax, 0.85 * pn, 1.10 * soc["p_single"]))
        return 2
    if m["F"] < F_LOW * pn:
        print("B17_VERDICT CLOCK_STEAL median F %.0f < %.0f MHz" % (m["F"], F_LOW * pn))
        return 0
    drift = []
    for n in ("C8", "C64", "I8", "I64"):
        fp = med([r["fpre_mhz"] for r in block(rows, "P", n)])
        if fp <= 0 or abs(fp / m["F"] - 1.0) > DRIFT:
            drift.append("%s fpre=%.0f" % (n, fp))
    if drift:
        print("B17_VERDICT INCONCLUSIVE drift: %s vs F %.0f MHz" % (", ".join(drift), m["F"]))
        return 2
    if m["C64"] >= MEM_GAIN * m["C8"]:
        print("B17_VERDICT MEMORY_PATH C64/C8=%.3f >= %.2f" % (m["C64"] / m["C8"], MEM_GAIN))
        return 0
    if m["I64"] >= LIB_GAIN * m["C64"]:
        print("B17_VERDICT LIBRARY I64/C64=%.3f >= %.2f" % (m["I64"] / m["C64"], LIB_GAIN))
        return 0
    print("B17_VERDICT LIBRARY_OR_CORE_PENDING_IMAC clock full, memory flat (C64/C8=%.3f), I64/C64=%.3f; "
          "gap at equal clock %.3f needs sha256_i on macOS" % (m["C64"] / m["C8"], m["I64"] / m["C64"], gap))
    return 0


if __name__ == "__main__":
    sys.exit(main())
