#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""B17 macOS arm verdict (preregistered 2026-11-27, before the macOS data).

Windows reference, EXP3008 (b17bench): F = 2916 MHz, I64 = 1918.7 MB/s, C64 = 1937.8 MB/s (medians over 4 P threads).
Compare the same code per clock: r = (I64_mac / F_mac) / (I64_win / F_win). Rate and F share the guest clock on each
OS, so r does not depend on the macOS clock running slow under the HV.
  PLACEMENT  median F_mac >= 2600 MHz (P cores; M1 E ~2064), else INCONCLUSIVE
  DRIFT      I64 block median fpre within 3 % of the F block median, else INCONCLUSIVE
  r in [0.97, 1.03]  -> LIBRARY: same code, same speed per clock; the 9.1 % gap is SymCrypt vs corecrypto.
                        B17 closes as a measurement artefact of the hash library.
  r > 1.05           -> CORE: the same code is faster per cycle on macOS; offline HID/core-config comparison next.
  1.03 < r <= 1.05   -> MIXED: a 3-5 % per-cycle difference plus the library; below the 5 % action threshold.
  r < 0.97           -> INCONCLUSIVE: macOS slower with the same code (placement, E cores or HV effect; not B17).
Also printed (not in the rule): CC64 per clock vs Windows C64 per clock (reproduces the original gap).
Usage: b17mac_verdict.py <b17mac.csv>    Exit: 0 decided, 2 INCONCLUSIVE, 1 input error.
"""
import csv
import statistics
import sys

WIN = {"F": 2916.0, "I64": 1918.7, "C64": 1937.8}


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if len(argv) != 1:
        print(__doc__)
        return 1
    try:
        with open(argv[0], newline="") as f:
            rows = list(csv.DictReader(ln for ln in f if not ln.startswith("#")))
        med = {b: statistics.median(float(r["rate"]) for r in rows if r["block"] == b) for b in ("F", "CC64", "I64")}
        fpre = statistics.median(float(r["fpre_mhz"]) for r in rows if r["block"] == "I64")
    except (OSError, ValueError, KeyError, statistics.StatisticsError) as e:
        print("B17MAC FAIL input: %s" % e)
        return 1
    r = (med["I64"] / med["F"]) / (WIN["I64"] / WIN["F"])
    cc = (med["CC64"] / med["F"]) / (WIN["C64"] / WIN["F"])
    print("B17MAC_MEDIANS F=%.0fMHz CC64=%.1f I64=%.1f fpre_I64=%.0f r_same_code=%.3f cc_vs_bcrypt=%.3f" % (
        med["F"], med["CC64"], med["I64"], fpre, r, cc))
    if med["F"] < 2600:
        print("B17MAC_VERDICT INCONCLUSIVE placement: median F %.0f < 2600 MHz" % med["F"])
        return 2
    if abs(fpre / med["F"] - 1.0) > 0.03:
        print("B17MAC_VERDICT INCONCLUSIVE drift: I64 fpre %.0f vs F %.0f" % (fpre, med["F"]))
        return 2
    if 0.97 <= r <= 1.03:
        print("B17MAC_VERDICT LIBRARY r=%.3f: same code same speed per clock; gap is SymCrypt vs corecrypto" % r)
    elif r > 1.05:
        print("B17MAC_VERDICT CORE r=%.3f: same code faster per cycle on macOS" % r)
    elif r > 1.03:
        print("B17MAC_VERDICT MIXED r=%.3f: 3-5 %% per-cycle difference plus the library" % r)
    else:
        print("B17MAC_VERDICT INCONCLUSIVE r=%.3f: macOS slower with the same code" % r)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
