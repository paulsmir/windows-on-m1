#!/usr/bin/env python3
"""C4 (TA core_mask from the GPU ID registers) verdict, fixed before the run (BEFORE-C4CM.txt).
Per arm (off1, on1, off2, on2; one traced GM HD PERF umd log each): agx_gpu_frame_breakdown.positions() gives per-render
medians over the dominant frame signature (CRCRCRCR). The TA measure is to_ta (render lo -> TA end: launch, prelude and
TA; 'ta' needs prelude stamps the standing trace does not carry). TA_sum = to_ta of R5 + R7 (the 3rd and 4th render),
the two renders whose to_ta is TA work and not a wait (EXP3007 gm3007p1: R1/R3 1.40 ms include waiting on compute,
R5 0.191, R7 0.186); all four are reported. TA_R7 = the 4096x4096 pass alone. Optional kmd-receipts per arm for the read-back
(agx_tacm_decode: on arms must read APPLIED, off arms ABSENT).
  spread = |TA_sum(off1) - TA_sum(off2)|, effect = mean(off) - mean(on), thr = max(0.01 ms, 2 x spread)
  LEVER       effect >= thr and both on arms below both off arms
  REGRESSION  effect <= -thr
  NO_EFFECT   otherwise
  INVALID     spread > 0.02 ms, a different frame signature between arms, a read-back not APPLIED/ABSENT as required,
              or an arm marked --invalid (e.g. a Defender update during it)
usage: agx_c4_verdict.py --off L1 L2 --on L3 L4   (each L may be 'p1.log,p2.log': averaged) [--tacm-off R1 R2 --tacm-on R3 R4] [--invalid ARM ...]"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import agx_gpu_frame_breakdown as fb  # noqa: E402
import agx_tacm_decode as td  # noqa: E402

ARMS = ("off1", "on1", "off2", "on2")


def arm_ta(path, skip=0.3):
    """One log, or a comma-separated list (the boot's two perf-gate runs p1,p2): per-render values averaged."""
    if "," in path:
        rs = [arm_ta(x, skip) for x in path.split(",")]
        if any(r is None for r in rs) or len({r["signature"] for r in rs}) != 1:
            return None
        ta = [sum(r["ta"][i] for r in rs) / len(rs) for i in range(4)]
        return {"signature": rs[0]["signature"], "frames": sum(r["frames"] for r in rs), "ta": ta,
                "sum": ta[2] + ta[3], "r7": ta[3]}
    with open(path, encoding="utf-8", errors="replace") as fh:
        p = fb.positions(fh.readlines(), skip)
    tas = [r.get("to_ta") for r in p["positions"] if r["kind"] == "R"]
    if len(tas) != 4 or any(t is None for t in tas):
        return None
    return {"signature": p["signature"], "frames": p["frames"], "ta": tas, "sum": tas[2] + tas[3], "r7": tas[3]}


def verdict(logs, tacm=None, invalid=(), out=sys.stdout, measure=arm_ta):
    res = {a: measure(logs[a]) for a in ARMS}
    for a in ARMS:
        r = res[a]
        print(f"C4_ARM {a} " + ("no render TA" if r is None else
              f"signature {r['signature']} frames {r['frames']} ta {' '.join(f'{t:.4f}' for t in r['ta'])} "
              f"sum {r['sum']:.4f} r7 {r['r7']:.4f}"), file=out)
    why = []
    if any(res[a] is None for a in ARMS):
        why.append("an arm without render TA spans")
    elif len({res[a]["signature"] for a in ARMS}) != 1:
        why.append("frame signature differs between arms")
    if tacm:
        for a in ARMS:
            v = td.decode(tacm[a], out=open(os.devnull, "w"))
            want = "APPLIED" if a.startswith("on") else "ABSENT"
            print(f"C4_TACM {a} {v} (want {want})", file=out)
            if v != want:
                why.append(f"read-back {a} {v}")
    for a in invalid:
        why.append(f"arm {a} marked invalid")
    if why:
        print(f"C4_VERDICT INVALID ({'; '.join(why)})", file=out)
        return "INVALID"
    s = {a: res[a]["sum"] for a in ARMS}
    spread = abs(s["off1"] - s["off2"])
    effect = (s["off1"] + s["off2"]) / 2 - (s["on1"] + s["on2"]) / 2
    r7 = (res["off1"]["r7"] + res["off2"]["r7"]) / 2 - (res["on1"]["r7"] + res["on2"]["r7"]) / 2
    thr = max(0.01, 2 * spread)
    print(f"C4_EFFECT ta_sum_effect {effect:+.4f} ms r7_effect {r7:+.4f} ms spread {spread:.4f} thr {thr:.4f}", file=out)
    if spread > 0.02:
        v = "INVALID"
        print("C4_VERDICT INVALID (off/off spread > 0.02 ms: repeat off2)", file=out)
        return v
    if effect >= thr and max(s["on1"], s["on2"]) < min(s["off1"], s["off2"]):
        v = "LEVER"
    elif effect <= -thr:
        v = "REGRESSION"
    else:
        v = "NO_EFFECT"
    print(f"C4_VERDICT {v}", file=out)
    return v


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--off", nargs=2, required=True)
    ap.add_argument("--on", nargs=2, required=True)
    ap.add_argument("--tacm-off", nargs=2)
    ap.add_argument("--tacm-on", nargs=2)
    ap.add_argument("--invalid", nargs="*", default=[])
    a = ap.parse_args(argv)
    logs = {"off1": a.off[0], "off2": a.off[1], "on1": a.on[0], "on2": a.on[1]}
    tacm = None
    if a.tacm_off and a.tacm_on:
        tacm = {"off1": a.tacm_off[0], "off2": a.tacm_off[1], "on1": a.tacm_on[0], "on2": a.tacm_on[1]}
    v = verdict(logs, tacm, a.invalid)
    return 0 if v in ("LEVER", "NO_EFFECT") else 1


if __name__ == "__main__":
    sys.exit(main())
