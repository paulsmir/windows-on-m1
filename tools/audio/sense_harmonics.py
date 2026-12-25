#!/usr/bin/env python3
"""sense_harmonics.py <raw.txt> [<raw2.txt> ...]: which part makes the harmonics (sheet S-HARM).

Input: the text of `reg query HKLM\\SYSTEM\\CurrentControlSet\\Services\\AppleAudio\\Parameters`, saved after the stream.
SpkSenseRcpt v4 (AppleAudio 0.1.12.30) has harmonics 2..10 of the V and I sense of both amplifiers.  A harmonic of the
amplifier's output drives a current through the speaker, so V and I both show it; one that only the V sense makes is not
in the current.  Prints amplitude (LSB peak) and phase to the tone, the verdict per side and, given several runs, the
gain and the law of growth from each to the next.  v3 is read too, without a verdict on the source.
"""
import cmath
import math
import struct
import sys

import ring_pattern

SIDES = ("left", "right")
HARMONICS = range(2, 11)


def read(text):
    b = ring_pattern.sense(text)
    n = struct.unpack_from("<2I", b, 1288)
    if not all(n):
        raise ValueError("no coherent sums")
    vch = tuple(b[1108:1110])
    ich = tuple(c for c in range(4) if c not in vch)
    k = 2 / struct.unpack_from("<I", b, 8)[0] / 256

    def pair(o, step):  # the two banks, as A e^(i phase) of A cos(w t + phase)
        z = [complex(c, -s) * k / n[i] for i in (0, 1) for c, s in (struct.unpack_from("<2q", b, o + i * step),)]
        return (z[0] + z[1]) / 2, abs(z[0] - z[1]) / 2
    bins = {(c, 1): pair(1296 + 16 * c, 64) for c in range(4)}
    blocks = [(vch, 1424)] + ([(ich, 2000)] if len(b) >= 2576 else [])
    for chans, base in blocks:
        for v, c in enumerate(chans):
            for h in HARMONICS:
                bins[c, h] = pair(base + 144 * v + 16 * (h - 2), 288)
    noise = {}
    for c in range(4):
        x = [e for (ch, _), (_, e) in bins.items() if ch == c]
        noise[c] = math.sqrt(sum(e * e for e in x) / len(x))
    return dict(v=vch, i=ich, seconds=sum(n) * 0.05, noise=noise, tone={c: bins[c, 1][0] for c in range(4)},
                harm={key: z for key, (z, _) in bins.items() if key[1] > 1})


def relative(r, c, h):
    """Harmonic h of channel c, its phase counted from the tone: the start of the capture drops out."""
    return r["harm"][c, h] * cmath.exp(-1j * h * cmath.phase(r["tone"][c]))


def limit(tone, noise):
    """Largest harmonic of a clean side: 1 % of the tone, but never inside the noise."""
    return max(0.01 * tone, 5 * noise)


def below(tone, noise):
    """The verdict on a side with nothing over the limit: clean only if 1 % would have been seen."""
    return "CLEAN" if 5 * noise <= 0.01 * tone else "UNCLEAR"


def source(r):
    """Per side.  The strongest V harmonic h over the limit decides: the output would drive |V_h| x |I_1| / |V_1|."""
    out = []
    for v, i in zip(r["v"], r["i"]):
        tv, ti, nv, ni = abs(r["tone"][v]), abs(r["tone"][i]), r["noise"][v], r["noise"][i]
        h = max(HARMONICS, key=lambda k: abs(r["harm"][v, k]))
        d = dict(limit=limit(tv, nv), h=h, v=abs(r["harm"][v, h]), i=None, expected=None)
        if (i, 2) not in r["harm"]:
            d["verdict"] = "CURRENT NOT RECORDED" if d["v"] > d["limit"] else below(tv, nv)
            out.append(d)
            continue
        if d["v"] <= d["limit"]:
            h = max(HARMONICS, key=lambda k: abs(r["harm"][i, k]))
            d.update(h=h, i=abs(r["harm"][i, h]))
            d["verdict"] = "ONLY IN THE CURRENT" if d["i"] > limit(ti, ni) else \
                "CLEAN" if below(tv, nv) == below(ti, ni) == "CLEAN" else "UNCLEAR"
            out.append(d)
            continue
        got, want = abs(r["harm"][i, h]), d["v"] * ti / tv
        d.update(i=got, expected=want)
        if got > 0.5 * want and got > 5 * ni:
            d["verdict"] = "IN THE OUTPUT"
        elif got + 2 * ni < 0.2 * want:
            d["verdict"] = "ONLY IN THE V SENSE"
        else:
            d["verdict"] = "UNCLEAR"
        out.append(d)
    return out


def growth(low, high, c, h):
    """Exponent of harmonic h against the tone, and its error: 0 a fixed size, 1 a share of the tone, 2 its square."""
    a, b = abs(low["harm"][c, h]), abs(high["harm"][c, h])
    span = math.log(abs(high["tone"][c]) / abs(low["tone"][c]))
    return math.log(b / a) / span, math.hypot(low["noise"][c] / a, high["noise"][c] / b) / abs(span)


def gain(low, high, c, db):
    """How far the reading of channel c is from growing by exactly `db`, and the error, both as a fraction."""
    a, b = abs(low["tone"][c]), abs(high["tone"][c])
    return b / a / 10 ** (db / 20) - 1, math.hypot(low["noise"][c] / a, high["noise"][c] / b)


def main(names):
    runs = []
    for name in names:
        with open(name, errors="replace") as f:
            r = read(f.read())
        runs.append(r)
        print("%s: %.0f s" % (name, r["seconds"]))
        for side, d, v, i in zip(SIDES, source(r), r["v"], r["i"]):
            for what, c in (("V", v), ("I", i)):
                line = "  %-5s %s tone %.4f, noise %.4f" % (side, what, abs(r["tone"][c]), r["noise"][c])
                for h in HARMONICS:
                    if (c, h) in r["harm"]:
                        z = relative(r, c, h)
                        line += " | h%d %.4f" % (h, abs(z)) + (" @%+.0f" % math.degrees(cmath.phase(z)) if abs(z) > 5 * r["noise"][c] else "")
                print(line)
            print("  %-5s limit %.4f; h%d V %.4f%s: %s" % (side, d["limit"], d["h"], d["v"], "" if d["expected"] is None else
                  ", I %.4f, from the output it would be %.4f" % (d["i"], d["expected"]), d["verdict"]))
    for a, b, na, nb in zip(runs, runs[1:], names, names[1:]):
        db = 5 * round(4 * math.log10(abs(b["tone"][b["v"][1]]) / abs(a["tone"][a["v"][1]])))
        print("%s -> %s: %+d dB" % (na, nb, db))
        if not db:
            continue
        for c, what in enumerate(("L I", "L V", "R I", "R V")):
            print("  %s gain error %+.2f %% +-%.2f" % ((what,) + tuple(100 * x for x in gain(a, b, c, db))), end="")
            for h in HARMONICS:
                if all((c, h) in x["harm"] and abs(x["harm"][c, h]) > 3 * x["noise"][c] for x in (a, b)):
                    print(" | h%d grows with power %.2f +-%.2f" % ((h,) + growth(a, b, c, h)), end="")
            print()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]) if len(sys.argv) > 1 else print(__doc__) or 2)
