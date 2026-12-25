#!/usr/bin/env python3
"""ring_pattern.py <raw.txt> [<raw2.txt>]: SpkRingRcpt (AppleAudio 0.1.12.27) offline, for sheet S-RING.

Input: the text of `reg query HKLM\\SYSTEM\\CurrentControlSet\\Services\\AppleAudio\\Parameters`, saved after the stream.
Prints whether the run is valid, how strong the V sense repeats with the speaker ring and with which shortest period,
and, given two runs, whether both repeat the same block (at any shift: a capture starts anywhere in the ring).
Exit 0: every run valid; 1: a run not valid; 2: receipt missing or cut.
"""
import cmath
import math
import re
import struct
import sys
from operator import mul

RING_LEN, SENSE_LEN, FMAX = 51240, {3: 2000, 4: 2576}, 2560  # SENSE_LEN: by receipt version
SIDES = ("L V", "R V")


def _value(text, name, size):
    m = re.search(r"^\s*%s\s+REG_BINARY\s+([0-9A-Fa-f]+)\s*$" % name, text, re.M)
    if not m:
        raise ValueError(name + ": none")
    if len(m.group(1)) != 2 * (size + 24):  # the driver's instance trailer
        raise ValueError("%s: %d characters, not %d" % (name, len(m.group(1)), 2 * (size + 24)))
    return bytes.fromhex(m.group(1))


def sense(text):
    """The bytes of SpkSenseRcpt, any version with coherent sums; number and size must belong together."""
    for version, size in SENSE_LEN.items():
        try:
            b = _value(text, "SpkSenseRcpt", size)
        except ValueError as e:
            error = e
            continue
        if struct.unpack_from("<I", b)[0] != version:
            raise ValueError("unknown receipt version")
        return b
    raise error


def read(text):
    s = struct.unpack_from("<12I", sense(text))
    b = _value(text, "SpkRingRcpt", RING_LEN)
    h = struct.unpack_from("<8I", b)
    if h[0] != 1 or not 0 <= h[3] <= FMAX:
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
    if r["frames"] not in (FMAX, 960) or r["mean"] is None:
        p.append("ring of %d frames or not every place summed" % r["frames"])
    return p


def _fft(x):
    n = len(x)
    if n % 2:
        return [sum(x[i] * cmath.exp(-2j * math.pi * i * k / n) for i in range(n)) for k in range(n)]
    e, o = _fft(x[::2]), _fft(x[1::2])
    t = [cmath.exp(-2j * math.pi * k / n) * o[k] for k in range(n // 2)]
    return [a + b for a, b in zip(e, t)] + [a - b for a, b in zip(e, t)]


def _spectra(r, v):
    """The two banks per 18.75 Hz bin, the noise power of one bank per bin, and the bins that are not the same in both.

    What repeats with the ring is the same in both banks, so their difference is noise only.  Bins far above the noise
    around them hold something that changes during the run (EXP3312: noise at 8.7 kHz); they and their neighbours do not
    count.  The expectation of an exponential value is its median / ln 2; 14 times that is one false bin in 900 runs.
    """
    f = r["frames"]
    a, b = ([z / f for z in _fft(m)] for m in r["mean"][v])
    d = [abs(a[k] - b[k]) ** 2 for k in range(f // 2 + 1)]
    noise, bad = [0.0] * len(d), set()
    for k in range(1, len(d)):
        near = sorted(d[max(1, k - 64):k + 65])
        noise[k] = near[len(near) // 2] / math.log(2)
        if d[k] > 14 * noise[k]:
            bad.update(range(max(1, k - 3), min(len(d), k + 4)))
    for k in range(1, len(d)):  # what is left is not quite white: its mean, not its median (EXP3312: 10 to 25 % more)
        near = [d[j] for j in range(max(1, k - 64), min(len(d), k + 65)) if j not in bad]
        if near:
            noise[k] = max(noise[k], sum(near) / len(near))
    return a, b, [n / 2 for n in noise], bad


def folds(r):
    out, f = [], r["frames"]
    for v in (0, 1):
        a, b, noise, bad = _spectra(r, v)
        keep = [k for k in range(1, f // 2 + 1) if k not in bad]
        cross = {k: (1 if 2 * k == f else 2) * (a[k] * b[k].conjugate()).real for k in keep}
        whole, limit = sum(cross.values()), 5 * math.sqrt(sum(2 * noise[k] ** 2 for k in keep))
        bands = []
        for k in sorted(bad):
            if bands and k == bands[-1][1] + 1:
                bands[-1][1] = k
            else:
                bands.append([k, k])
        d = dict(v=v, rms=math.sqrt(max(0.0, whole)), limit=math.sqrt(limit), repeats=whole > limit, period=None, share={},
                 unstable=[(lo * 48000 / f, hi * 48000 / f) for lo, hi in bands], unclear=len(bad) > f // 20, sigma=5 * whole / limit)
        # a snapshot of the 1 kHz tone in the ring keeps at least 86 % of its power at 750..1256 Hz, also with 8 cuts; a flat
        # block has 2 % there.  None: nothing repeats.
        d["near_tone"] = sum(cross.get(k, 0.0) for k in range(40 * f // FMAX, 67 * f // FMAX + 1)) / whole if d["repeats"] else None
        d["kind"] = None if not d["repeats"] else "TONE" if f % 48 == 0 and d["near_tone"] >= 0.5 else "FROZEN TONE" if d["near_tone"] >= 0.5 else "NOT THE TONE" if d["near_tone"] < 0.2 else "MIXED"
        if d["repeats"]:
            d["period"] = f
            for n in [n for n in (1280, 640, 512, 480, 256, 240, 128, 64, 32, 16) if f % n == 0 and n < f]:
                d["share"][n] = sum(c for k, c in cross.items() if k % (f // n) == 0) / whole
                if d["share"][n] >= 0.8:
                    d["period"] = n
        out.append(d)
    return out


def _clean(a, b, bad):
    """The mean of both banks without the bins of `bad` and without the constant offset."""
    f = len(a)
    z = [0j if min(k, f - k) in bad or k == 0 else (a[k] + b[k]) / 2 for k in range(f)]
    return [x.real for x in _fft([x.conjugate() for x in z])]


def compare(r1, r2):
    f1, f2 = folds(r1), folds(r2)
    sides = [v for v in (0, 1) if f1[v]["repeats"] and f2[v]["repeats"] and not f1[v]["unclear"] and not f2[v]["unclear"]]
    if not sides or r1["frames"] != r2["frames"]:
        return dict(verdict="NOT COMPARABLE", shift=None, match=[])
    f = r1["frames"]
    x, y, p = {}, {}, {}
    for v in sides:
        s1, s2 = _spectra(r1, v), _spectra(r2, v)
        bad = s1[3] | s2[3]
        x[v], y[v] = _clean(s1[0], s1[1], bad) * 2, _clean(s2[0], s2[1], bad)
        p[v] = f1[v]["rms"] * f2[v]["rms"]
    score = [{v: sum(map(mul, x[v][s:s + f], y[v])) / f / p[v] for v in sides} for s in range(f)]
    shift = max(range(f), key=lambda s: sum(score[s].values()))
    each = [max(score[s][v] for s in range(f)) for v in sides]
    match = [score[shift][v] for v in sides]
    verdict = "SAME" if min(match) >= 0.7 else "DIFFERENT" if max(each) < 0.4 else "UNCLEAR"
    return dict(verdict=verdict, shift=shift, match=match)


def halves(r, ref=None):
    """A ring of two packets, each at its own device address: the 1 kHz amplitude of each half, and where the half
    without a tone lies in the 2560-frame block of `ref`.  The cut between the packets is searched: the capture starts
    anywhere in the ring."""
    f, h = r["frames"], r["frames"] // 2
    mean = [[(a + b) / 2 for a, b in zip(*r["mean"][v])] for v in (0, 1)]
    noise = [sum((a - b) ** 2 for a, b in zip(*r["mean"][v])) / 4 / f for v in (0, 1)]
    rot = [cmath.exp(-2j * math.pi * i / 48) for i in range(f)]  # both halves hold whole periods
    amp = {}
    for v in (0, 1):
        x = [m * w for m, w in zip(mean[v], rot)] * 2
        c = [0j]
        for z in x:
            c.append(c[-1] + z)
        amp[v] = [2 * abs(c[s + h] - c[s]) / h for s in range(f)]
    cut = max(range(f), key=lambda s: sum((amp[v][s] - amp[v][(s + h) % f]) / noise[v] ** 0.5 for v in (0, 1)))
    sides = []
    for v in (0, 1):
        d = dict(v=v, tone=amp[v][cut], other=amp[v][(cut + h) % f], sigma=math.sqrt(2 * noise[v] / h), block_at=None, match=None)
        if ref and ref["frames"] == FMAX and d["other"] < 0.05:
            y = _centred([mean[v][(cut + h + i) % f] for i in range(h)])
            s = _spectra(ref, v)
            x = _clean(s[0], s[1], s[3]) * 2
            c = [sum(map(mul, x[k:k + h], y)) for k in range(FMAX)]
            best = max(range(FMAX), key=lambda k: c[k])
            sd = math.sqrt(sum(z * z for k, z in enumerate(c) if k != best) / (FMAX - 1))
            d["match"] = c[best] / sd
            d["block_at"] = best if d["match"] >= 5 else None  # to some frames: as good as the cut
        sides.append(d)
    good, bad = [d["tone"] >= 0.15 for d in sides], [d["other"] >= 0.15 for d in sides]
    low = [d["other"] < 0.05 for d in sides]
    verdict = ("TONE IN BOTH HALVES" if all(good) and all(bad) else "TONE IN ONE HALF" if all(good) and all(low)
               else "NO TONE" if all(d["tone"] < 0.05 for d in sides) else "UNCLEAR")
    return dict(verdict=verdict, cut=cut, sides=sides)


def _centred(x):
    m = sum(x) / len(x)
    return [a - m for a in x]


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
            print("  %s: %.3f LSB rms (%.1f sigma), limit %.3f (5 sigma): %s" % (SIDES[d["v"]], d["rms"], d["sigma"], d["limit"],
                  "REPEATS every %d frames; share left: %s" % (d["period"], " ".join("%d=%.0f%%" % (n, 100 * s) for n, s in d["share"].items()))
                  if d["repeats"] else "NOTHING REPEATS"))
            if d["repeats"]:
                print("       %s: %.0f%% of it at 750-1256 Hz (a frozen 1 kHz tone: at least 86%%, a flat block: 2%%)" % (d["kind"], 100 * d["near_tone"]))
            if d["unstable"]:
                print("       not the same in both halves, left out: %s" % ", ".join("%.0f-%.0f Hz" % b for b in d["unstable"][:12]))
            if d["unclear"]:
                print("       UNCLEAR: more than a tenth of the spectrum changes during the run")
    two = [r for r in runs if r["frames"] == 960]
    if two:
        ref = next((r for r in runs if r["frames"] == FMAX), None)
        h = halves(two[0], ref)
        for d in h["sides"]:
            print("  %s: 1 kHz %.3f LSB in one half, %.3f in the other, one sigma %.3f (right data: 0.209)%s" % (
                  SIDES[d["v"]], d["tone"], d["other"], d["sigma"], "" if d["match"] is None else
                  "; other half %s the known block (%.1f sigma)" % ("is NOT found in" if d["block_at"] is None else "= frame %d of" % d["block_at"], d["match"])))
        print("RING HALVES: " + h["verdict"])
    elif len(names) == 2 and len(runs) == 2:
        c = compare(*runs)
        print("RING PATTERNS: %s%s" % (c["verdict"], "" if c["shift"] is None else ", shift %d frames, match %s" % (c["shift"], " ".join("%.2f" % m for m in c["match"]))))
    return 1 if bad else 0


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1:]))
