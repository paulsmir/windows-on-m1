#!/usr/bin/env python3
"""ring_pattern.py <raw.txt> [<raw2.txt>]: SpkRingRcpt (AppleAudio 0.1.12.27) offline, for sheet S-RING.

Input: the text of `reg query HKLM\\SYSTEM\\CurrentControlSet\\Services\\AppleAudio\\Parameters`, saved after the stream.
Prints whether the run is valid, how strong the V sense repeats with the speaker ring and with which shortest period,
and, given two runs, whether both repeat the same block (at any shift: a capture starts anywhere in the ring).
Exit 0: every run valid; 1: a run not valid; 2: receipt missing or cut.
"""
import math
import re
import struct
import sys
from operator import mul

RING_LEN, SENSE_LEN, FMAX = 51240, 2000, 2560
SIDES = ("L V", "R V")


def _value(text, name, size):
    m = re.search(r"^\s*%s\s+REG_BINARY\s+([0-9A-Fa-f]+)\s*$" % name, text, re.M)
    if not m:
        raise ValueError(name + ": none")
    if len(m.group(1)) != 2 * (size + 24):  # the driver's instance trailer
        raise ValueError("%s: %d characters, not %d" % (name, len(m.group(1)), 2 * (size + 24)))
    return bytes.fromhex(m.group(1))


def read(text):
    s = struct.unpack_from("<12I", _value(text, "SpkSenseRcpt", SENSE_LEN))
    b = _value(text, "SpkRingRcpt", RING_LEN)
    h = struct.unpack_from("<8I", b)
    if s[0] != 3 or h[0] != 1 or not 0 <= h[3] <= FMAX:
        raise ValueError("unknown receipt version")
    n = struct.unpack_from("<%dH" % (2 * FMAX), b, 40)
    t = struct.unpack_from("<%di" % (4 * FMAX), b, 40 + 4 * FMAX)
    f = h[3]
    r = dict(sense_chunks=s[3], sense_short=s[4], starts=s[5], errors=s[8], elapsed=s[10], gap=s[11], capture=h[2],
             frames=f, chunk=h[4], chunks=h[5], added=h[6], short=h[7], mean=None)
    if f and all(n[k * FMAX + i] for k in (0, 1) for i in range(f)):
        r["mean"] = [[[t[(2 * k + v) * FMAX + i] / n[k * FMAX + i] for i in range(f)] for k in (0, 1)] for v in (0, 1)]
    return r


def problems(r):
    p = []
    want = (r["sense_chunks"] - 1) * 50000  # elapsed: first to last completion
    if abs(r["elapsed"] - want) > 5000:
        p.append("elapsed %d us, %d chunks need %d: the places in the ring do not hold" % (r["elapsed"], r["sense_chunks"], want))
    if r["gap"] >= 75000:
        p.append("gap %d us, not below 75000" % r["gap"])
    if r["capture"] != r["starts"]:
        p.append("capture %d, starts %d: another stream" % (r["capture"], r["starts"]))
    if r["chunks"] != r["sense_chunks"] or r["short"] or r["sense_short"] or r["errors"]:
        p.append("chunks %d/%d, short %d/%d, DMA errors %d" % (r["chunks"], r["sense_chunks"], r["short"], r["sense_short"], r["errors"]))
    if r["added"] * r["chunk"] < 50 * 48000:
        p.append("less than 50 s summed")
    if r["frames"] != FMAX or r["mean"] is None:
        p.append("ring of %d frames or not every place summed" % r["frames"])
    return p


def _centred(x):
    m = sum(x) / len(x)
    return [a - m for a in x]


def _power(a, b, length):
    """(power repeated with `length`, noise power of one bank) from the two banks: their noise is independent."""
    f = len(a)
    a, b = (_centred([sum(x[i::length]) * length / f for i in range(length)]) for x in (a, b))
    return sum(map(mul, a, b)) / length, sum((x - y) ** 2 for x, y in zip(a, b)) / 2 / length


def folds(r):
    out = []
    for v in (0, 1):
        f = r["frames"]
        whole, noise = _power(*r["mean"][v], f)
        limit = 5 * noise / math.sqrt(f)
        d = dict(v=v, rms=math.sqrt(max(0.0, whole)), limit=math.sqrt(limit), repeats=whole > limit, period=None, share={})
        if d["repeats"]:
            d["period"] = f
            for n in (1280, 640, 512, 256, 128, 64, 32, 16):
                d["share"][n] = _power(*r["mean"][v], n)[0] / whole
                if d["share"][n] >= 0.8:
                    d["period"] = n
        out.append(d)
    return out


def compare(r1, r2):
    sides = [v for v, (a, b) in enumerate(zip(folds(r1), folds(r2))) if a["repeats"] and b["repeats"]]
    if not sides or r1["frames"] != r2["frames"]:
        return dict(verdict="NOT COMPARABLE", shift=None, match=[])
    f = r1["frames"]
    x, y, p = {}, {}, {}
    for v in sides:
        x[v], y[v] = (_centred([(a + b) / 2 for a, b in zip(*r["mean"][v])]) for r in (r1, r2))
        p[v] = math.sqrt(_power(*r1["mean"][v], f)[0] * _power(*r2["mean"][v], f)[0])
        x[v] += x[v]
    score = [{v: sum(map(mul, x[v][s:s + f], y[v])) / f / p[v] for v in sides} for s in range(f)]
    shift = max(range(f), key=lambda s: sum(score[s].values()))
    each = [max(score[s][v] for s in range(f)) for v in sides]
    match = [score[shift][v] for v in sides]
    verdict = "SAME" if min(match) >= 0.7 else "DIFFERENT" if max(each) < 0.4 else "UNCLEAR"
    return dict(verdict=verdict, shift=shift, match=match)


def main(names):
    runs, bad = [], False
    for name in names:
        try:
            r = read(open(name, encoding="utf-8", errors="replace").read())
        except ValueError as e:
            print("RING %s: NOT READ - %s" % (name, e))
            return 2
        p = problems(r)
        bad |= bool(p)
        print("RING %s: %s, chunks %d, elapsed %d us, gap %d us" % (name, "NOT VALID - " + "; ".join(p) if p else "VALID", r["chunks"], r["elapsed"], r["gap"]))
        if r["mean"] is None:
            continue
        runs.append(r)
        for d in folds(r):
            print("  %s: %.3f LSB rms, limit %.3f: %s" % (SIDES[d["v"]], d["rms"], d["limit"],
                  "REPEATS every %d frames; share left: %s" % (d["period"], " ".join("%d=%.0f%%" % (n, 100 * s) for n, s in d["share"].items()))
                  if d["repeats"] else "NOTHING REPEATS"))
    if len(names) == 2 and len(runs) == 2:
        c = compare(*runs)
        print("RING PATTERNS: %s%s" % (c["verdict"], "" if c["shift"] is None else ", shift %d frames, match %s" % (c["shift"], " ".join("%.2f" % m for m in c["match"]))))
    return 1 if bad else 0


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1:]))
