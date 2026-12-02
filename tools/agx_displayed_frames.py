#!/usr/bin/env python3
"""Displayed-frames guard of the acceptance kits (architect 2026-12-02; thresholds registered here before any data).

GravityMark's process = the process with the most measure-d3d12-present rows (as agx_gm_perf.py).
Instruments (GM-DISPLAYED-FLIPS-BY-PACKAGE.md):
- Flips per present (whole arm): delta Wom1MpoReceipt AcceptedIds1 (every PresentId of an accepted Set3 on layer 1) between
  the arm's pre and post kmd-receipts dumps (agx_mpo_receipt.py decode, v9; Set3Calls must advance, else INVALID), divided
  by ALL of GM's present rows in the arm's UMD log. Both cover the whole arm.
- Presents per second, PERF WINDOW: the window of agx_gm_perf.py PERF (fps_frames): anchor = the present after the last gap
  of >= 1 s within the first 60 s of presents, window = anchor + 10 s for 60 s; rate = GM presents in [begin, end) / 60.
  QPC rate from the measure-gpu-completion rows. (The arm-span average, ~42 /s, contains ~12 s of loading and is not used.)

Rule, per candidate C2-off windowed PERF arm:
  FAIL    flips / presents < 95.0 %                                (absolute)
  FAIL    PERF-window presents/s < 95 % of the pinned standing reference (--ref; kits pin it in BASE.env)
  INVALID an arm unreadable (no QPC rate, no presents, a window with < 100 presents, a receipt that does not decode or is
          stale) or no reference
  PASS    otherwise.
Standing reference (3022 acceptance arms EXP3042 p1 / p2, this window): 47.600 and 47.567 /s, REF_PPS = 47.58; FAIL below
45.20 /s. Other recorded arms on the same window: EXP3037 poff 47.67, EXP3048 p1 47.65, EXP3037 pon (C2 on) 29.68.

Usage: agx_displayed_frames.py --ref PPS --arm NAME PRE POST UMD [--arm ...]
Prints DISPLAYED_ARM lines and one DISPLAYED_VERDICT PASS / FAIL / INVALID. Exit 0 PASS, 1 FAIL, 2 INVALID."""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # kits run tools with python3 -I
import agx_mpo_receipt as M  # noqa: E402

MIN_FLIP_SHARE = 0.950
MIN_RATE_SHARE = 0.95
REF_PPS_3022 = 47.58
SKIP_S, WINDOW_S, ANCHOR_SEARCH_S, MIN_WINDOW_PRESENTS = 10, 60, 60, 100


def open_log(path):
    """Text reader for a UMD log kept plain or gzip-compressed (the bench compresses old kits' logs losslessly): PATH itself
    when it exists (gzip by its magic, else plain), else PATH.gz. Raises FileNotFoundError naming PATH when neither exists."""
    import gzip
    if not os.path.exists(path) and os.path.exists(path + ".gz"):
        path = path + ".gz"
    with open(path, "rb") as fh:
        gz = fh.read(2) == b"\x1f\x8b"
    return gzip.open(path, "rt", errors="ignore") if gz else open(path, errors="ignore")


def log_exists(path):
    return os.path.exists(path) or os.path.exists(path + ".gz")


def umd_presents(path):
    """(all presents, PERF-window presents/s) of GravityMark's process; raises ValueError when unreadable"""
    pres, rates = {}, set()
    with open_log(path) as fh:
        for line in fh:
            if line.startswith("measure-d3d12-present "):
                meta = dict(x.split("=", 1) for x in line.split()[1:] if "=" in x)
                pres.setdefault(int(meta["pid"]), []).append(int(meta["qpc"]))
            elif line.startswith("measure-gpu-completion "):
                w = [int(x, 16) for x in line.split()[1:] if "=" not in x]
                if len(w) == 13 and (w[11] | w[12] << 32):
                    rates.add(w[11] | w[12] << 32)
    if len(rates) != 1:
        raise ValueError(f"need exactly one QPC rate, found {len(rates)}")
    hz = rates.pop()
    if not pres:
        raise ValueError("no measure-d3d12-present rows")
    q = sorted(pres[max(pres, key=lambda p: len(pres[p]))])
    anchor = q[0]
    for a, b in zip(q, q[1:]):
        if a - q[0] > ANCHOR_SEARCH_S * hz:
            break
        if b - a >= hz:
            anchor = b
    begin = anchor + SKIP_S * hz
    end = begin + WINDOW_S * hz
    n = sum(1 for x in q if begin <= x < end)
    if n < MIN_WINDOW_PRESENTS:
        raise ValueError(f"PERF window holds {n} presents (< {MIN_WINDOW_PRESENTS})")
    return len(q), n / WINDOW_S


def flips(pre, post):
    """delta AcceptedIds1; raises ValueError when a receipt does not decode or is stale"""
    a, b = M.decode(M.from_receipts(pre)), M.decode(M.from_receipts(post))
    if b["Set3Calls"] <= a["Set3Calls"]:
        raise ValueError(f"stale receipt: Set3Calls {a['Set3Calls']} -> {b['Set3Calls']}")
    d = b["AcceptedIds1"] - a["AcceptedIds1"]
    if d < 0:
        raise ValueError(f"AcceptedIds1 went back {a['AcceptedIds1']} -> {b['AcceptedIds1']}")
    return d


def verdict(ref, arms, out=sys.stdout):
    """ref = standing PERF-window presents/s; arms = [(name, pre, post, umd)]; returns PASS / FAIL / INVALID"""
    if not ref or ref <= 0 or not arms:
        print("DISPLAYED_VERDICT INVALID (no reference or no arm)", file=out)
        return "INVALID"
    bad = False
    try:
        for name, pre, post, umd in arms:
            n, rate = umd_presents(umd)
            f = flips(pre, post)
            share = f / n
            sok, rok = share >= MIN_FLIP_SHARE, rate >= MIN_RATE_SHARE * ref
            print(f"DISPLAYED_ARM {name} presents {n} flips {f} flips_per_present {100 * share:.1f} % -> "
                  f"{'PASS' if sok else 'FAIL'} (min {100 * MIN_FLIP_SHARE:.1f} %) | perf_window_presents_per_s {rate:.2f} vs ref "
                  f"{ref:.2f} ({100 * (rate / ref - 1):+.1f} %) -> {'PASS' if rok else 'FAIL'} (min {100 * MIN_RATE_SHARE:.0f} %)",
                  file=out)
            bad |= not (sok and rok)
    except (OSError, ValueError, KeyError) as e:
        print(f"DISPLAYED_VERDICT INVALID ({e})", file=out)
        return "INVALID"
    v = "FAIL" if bad else "PASS"
    print(f"DISPLAYED_VERDICT {v}", file=out)
    return v


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--ref", type=float, required=True, help="standing PERF-window presents/s (3022: %.2f)" % REF_PPS_3022)
    ap.add_argument("--arm", nargs=4, action="append", default=[], metavar=("NAME", "PRE", "POST", "UMD"))
    a = ap.parse_args(argv)
    return {"PASS": 0, "FAIL": 1}.get(verdict(a.ref, [tuple(x) for x in a.arm]), 2)


if __name__ == "__main__":
    sys.exit(main())
