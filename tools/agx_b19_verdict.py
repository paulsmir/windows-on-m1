#!/usr/bin/env python3
"""B19 conformance set verdict, fixed before the run (BEFORE-B19.txt). Input: the kit's run.log; the step writes one
line per arm (order off_a, C2, C3, C5, C6, off_b):
  B19_ARM <arm> mask <hex|0> suite <pass>/<fail> fps <fps|none> conf_receipt <mask seen in the UMD log|0> faults <n>
  resets <n> tdr <n> defender <0|1>
Per conformance item (C2 C3 C5 C6):
  INVALID       its arm has defender 1, fps none, or the UMD receipt mask differs from the arm's mask; or the two off
                arms differ by more than 2 % fps (repeat the set)
  INCORRECT     suite fail > 0 or pass != the reference count (119), or any fault / reset / TDR in the arm
  REGRESSION    fps < off_mean x (1 - thr), thr = max(1 %, 2 x the off arms' relative spread)
  NO_REGRESSION otherwise (the conformance KEEP is decided on parity, not on fps; no performance claim)
usage: agx_b19_verdict.py run.log [--suite-ref 119]"""
import argparse
import re
import sys

ITEMS = {"C2": 0x1, "C3": 0x2, "C5": 0x4, "C6": 0x8}
LINE = re.compile(r"B19_ARM (\S+) mask (\S+) suite (\d+)/(\d+) fps (\S+) conf_receipt (\S+) faults (-?\d+) resets (-?\d+) "
                  r"tdr (-?\d+) defender (\d)")


def parse(path):
    arms = {}
    for line in open(path, encoding="utf-8", errors="replace"):
        m = LINE.search(line)
        if m:
            a = m.group(1)
            fps = None if m.group(5) == "none" else float(m.group(5))
            arms[a] = dict(mask=int(m.group(2), 16), sp=int(m.group(3)), sf=int(m.group(4)), fps=fps,
                           conf=int(m.group(6), 16), faults=int(m.group(7)), resets=int(m.group(8)),
                           tdr=int(m.group(9)), defender=int(m.group(10)))
    return arms


def verdict(arms, suite_ref=119, out=sys.stdout):
    offs = [arms.get("off_a"), arms.get("off_b")]
    if any(o is None or o["fps"] is None for o in offs):
        print("B19_VERDICT INVALID (an off arm has no fps)", file=out)
        return {k: "INVALID" for k in ITEMS}
    lo, hi = sorted(o["fps"] for o in offs)
    mean = (lo + hi) / 2
    spread = (hi - lo) / mean
    thr = max(0.01, 2 * spread)
    print(f"B19_OFF fps {offs[0]['fps']:.3f} {offs[1]['fps']:.3f} mean {mean:.3f} spread {spread:.4f} thr {thr:.4f}",
          file=out)
    res = {}
    for item, mask in ITEMS.items():
        a = arms.get(item)
        if spread > 0.02:
            v, why = "INVALID", "off arms differ > 2 %"
        elif a is None:
            v, why = "INVALID", "arm missing"
        elif a["defender"] or a["fps"] is None or a["conf"] != mask or a["mask"] != mask:
            v, why = "INVALID", f"defender {a['defender']} fps {a['fps']} receipt {a['conf']:#x} mask {a['mask']:#x}"
        elif a["sf"] or a["sp"] != suite_ref or a["faults"] or a["resets"] or a["tdr"]:
            v, why = "INCORRECT", f"suite {a['sp']}/{a['sf']} faults {a['faults']} resets {a['resets']} tdr {a['tdr']}"
        elif a["fps"] < mean * (1 - thr):
            v, why = "REGRESSION", f"fps {a['fps']:.3f} < {mean * (1 - thr):.3f}"
        else:
            v, why = "NO_REGRESSION", f"fps {a['fps']:.3f} ({(a['fps'] / mean - 1) * 100:+.2f} %)"
        res[item] = v
        print(f"B19_ITEM {item} {v} ({why})", file=out)
    return res


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("runlog")
    ap.add_argument("--suite-ref", type=int, default=119)
    a = ap.parse_args(argv)
    res = verdict(parse(a.runlog), a.suite_ref)
    return 0 if all(v == "NO_REGRESSION" for v in res.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
