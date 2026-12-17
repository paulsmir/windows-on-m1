#!/usr/bin/env python3
"""C84 premise verdict (D3D12-C84 revision 1): does a runtime queue Wait hold a second kernel context of that queue?

Inputs (diagnostic package, APPLE_AGX_D3D12_INGRESS_PROBE=1):
  --qwait-std  QWAIT probe stdout (QWAIT_SIGNAL_QPC <variant> <qpc> lines, AGX_D3D12_QWAIT_<V> lines)
  --qwait-umd  that run's UMD trace (measure-d3d12-ingress-setup / -probe receipts)
  --gm-umd     optional: a traced GravityMark PERF run with the switch set (per-Execute ingress pass latency)

Receipt measure-d3d12-ingress-probe words: value, us until the queue-context fence passed, us until the second-context
fence passed (0xffffffff = not within the 5 ms poll), seen0, seen1 (values before signalling, low words), qpc lo, qpc hi.

QWAIT on the default queue (per-queue sequence): CPULATE Executes 1..8 (waited, released by the CPU Signal), OTHERQ 9..16
(waited, released by a second queue), ALREADY 17..24 (unwaited), CROSS 25..28 (waited until Q2's Signal). The windows are cut by the probe's
QWAIT_SIGNAL_QPC lines, so receipts of other queues (CROSS on Q2, TEARDOWN on Q3) are told apart by time and sequence.

Verdict (fixed before the run):
  PREMISE_HOLDS    every waited Execute's second-context fence did NOT pass within the poll, the first Execute after each
                   releasing Signal saw the waited values passed (seen1 >= last waited value), and every unwaited Execute's
                   second-context fence passed within the poll
  PREMISE_FAILS    any waited Execute's second-context fence passed within the poll (the runtime Wait did not hold it)
  INCONCLUSIVE     anything else (missing receipts or setup, unwaited Executes not passing, release not observed)
GM: distribution of the second-context pass latency (the fix's hot-path cost), share <= 50 us.
"""
import argparse
import re
import sys

NONE = 0xffffffff
WAITED = 8


def receipts(path, tag):
    out = []
    with open(path, errors="replace") as fh:
        for line in fh:
            p = line.split()
            if not p or p[0] != tag:
                continue
            status = p[1].split("=", 1)[1] if p[1].startswith("hr=") else ""
            words = [int(x, 16) for x in p[6:]]
            qpc = int(p[5][4:]) if p[5].startswith("qpc=") else 0
            out.append({"status": status, "w": words, "qpc": qpc})
    return out


def signals(path):
    s = {}
    with open(path, errors="replace") as fh:
        for line in fh:
            m = re.match(r"QWAIT_SIGNAL_QPC (\S+) (-?\d+)", line.strip())
            if m:
                s[m.group(1)] = int(m.group(2))
    return s


def pct(v, q):
    v = sorted(v)
    return v[min(len(v) - 1, int(q * len(v)))] if v else None


def latency(rows, idx):
    vals = [r["w"][idx] for r in rows if len(r["w"]) >= 7]
    passed = [v for v in vals if v != NONE]
    return {"n": len(vals), "held": len(vals) - len(passed), "p50": pct(passed, 0.5), "p90": pct(passed, 0.9),
            "p99": pct(passed, 0.99), "max": max(passed) if passed else None,
            "le50": (sum(1 for v in passed if v <= 50) / len(passed)) if passed else None}


def qwait_verdict(std, umd, out=sys.stdout):
    sig = signals(std)
    setup = receipts(umd, "measure-d3d12-ingress-setup")
    rows = [r for r in receipts(umd, "measure-d3d12-ingress-probe") if len(r["w"]) >= 7]
    why = []
    if not setup or not all(r["w"][:3] == [1, 1, 1] for r in setup):
        why.append("setup missing or refused")
    if "CPULATE" not in sig or "OTHERQ" not in sig:
        why.append("signal qpc missing")
    if why:
        print(f"C84_PREMISE INCONCLUSIVE ({'; '.join(why)})", file=out)
        return "INCONCLUSIVE"
    t1, t2 = sig["CPULATE"], sig["OTHERQ"]
    t3 = sig.get("TEARDOWN", 1 << 62)
    cpulate = [r for r in rows if r["qpc"] < t1 and 1 <= r["w"][0] <= WAITED]
    otherq = [r for r in rows if t1 <= r["qpc"] < t2 and WAITED < r["w"][0] <= 2 * WAITED]
    after1 = next((r for r in rows if r["qpc"] >= t1 and r["w"][0] == WAITED + 1), None)
    after2 = next((r for r in rows if r["qpc"] >= t2 and r["w"][0] == 2 * WAITED + 1), None)
    # ALREADY only: CROSS's Executes on the default queue are issued before Q2 signals FB in program order, so they are
    # (briefly) waited too
    unwaited = [r for r in rows if t2 <= r["qpc"] < t3 and 2 * WAITED < r["w"][0] <= 3 * WAITED]
    held = lambda rs: all(r["w"][2] == NONE for r in rs)
    leaked = [r["w"][0] for r in cpulate + otherq if r["w"][2] != NONE]
    print(f"C84_WAITED cpulate {len(cpulate)} otherq {len(otherq)} second_ctx_passed_in_poll {leaked} "
          f"queue_ctx_held {sum(1 for r in cpulate + otherq if r['w'][1] == NONE)}", file=out)
    print(f"C84_RELEASE after_cpulate seen1={after1['w'][4] if after1 else None} after_otherq "
          f"seen1={after2['w'][4] if after2 else None}", file=out)
    lu = latency(unwaited, 2)
    print(f"C84_UNWAITED n {lu['n']} held {lu['held']} p50 {lu['p50']} p90 {lu['p90']} max {lu['max']} us", file=out)
    if leaked:
        verdict = "PREMISE_FAILS"
    elif (len(cpulate) == WAITED and len(otherq) == WAITED and held(cpulate) and held(otherq) and after1 and after2
          and after1["w"][4] >= WAITED and after2["w"][4] >= 2 * WAITED and lu["n"] >= 8 and lu["held"] == 0):
        verdict = "PREMISE_HOLDS"
    else:
        verdict = "INCONCLUSIVE"
    print(f"C84_PREMISE {verdict}", file=out)
    return verdict


def gm_report(umd, out=sys.stdout):
    rows = [r for r in receipts(umd, "measure-d3d12-ingress-probe") if len(r["w"]) >= 7]
    for name, idx in (("second_ctx", 2), ("queue_ctx", 1)):
        l = latency(rows, idx)
        share = f"{l['le50']:.3f}" if l["le50"] is not None else "na"
        print(f"C84_GM_{name} n {l['n']} held {l['held']} p50 {l['p50']} p90 {l['p90']} p99 {l['p99']} max {l['max']} us "
              f"le50us_share {share}", file=out)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--qwait-std", required=True)
    ap.add_argument("--qwait-umd", required=True)
    ap.add_argument("--gm-umd")
    a = ap.parse_args(argv)
    qwait_verdict(a.qwait_std, a.qwait_umd)
    if a.gm_umd:
        gm_report(a.gm_umd)
    return 0


if __name__ == "__main__":
    sys.exit(main())
