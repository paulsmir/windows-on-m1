#!/usr/bin/env python3
"""K48 transplant output gate verdict (agx_d3d12_k48_gate.h writes <dir>/k48gate.bin).

The file holds, for one GravityMark k48 dispatch on identical real inputs: A (every bound view before the
dispatch), B (the UAVs after OUR pipeline) and C (the UAVs after the transplant, run on A restored).
k48 appends items: an atomic counter word (params[12] + 55) gives each item n a 9-vec4 record at vec4 index
params[4] + 9 n and a slot word at params[6] + n; params = the CBV in --params-slot (default 1: our b1 = Metal
buffer(1) = Apple's u2_u3). Append order depends on atomics, so the verdict compares the appended items as a sorted
multiset and every other byte exactly.

Verdict (fixed before the run):
  PASS_EXACT    every UAV of B equals C byte for byte, and the dispatch appended at least one item
  PASS_SORTED   counter words equal; the appended (slot, record) pairs of B and C are the same multiset; every byte
                outside the appended ranges equal; at least one item appended
  PASS_FLOAT    (architect ruling 2026-11-27, registered before the K48W2 repeat) counter words equal; the appended items
                pair up with the same slots and every integer record word equal (sorted-set form as in PASS_SORTED);
                every float record word equal in sign and class (no NaN / Inf / zero-vs-nonzero mismatch) and within
                relative error 1e-4 (|a - b| / max(|a|, |b|, 1e-30)); every byte outside the appended ranges equal
  FAIL          anything else (a differing byte outside the appended ranges, a different counter or multiset)
  INCONCLUSIVE  no item appended (A counter == B counter), the roles could not be found, or (windowed file) the
                params read on the CPU at record time differ from the GPU copy of the params CBV
Windowed files (v2, EXP3007 fix): a UAV is captured only in the windows k48 writes (counter words, slot words,
record vec4s up to the capacity); the comparisons then cover exactly those windows.
Float record words (FLOAT_WORDS, from our NIR of a8260e4297efffb3, the nine record vec4 stores): w8 = (|c - p| - r) * s
(fmul), w9 = clamped fade from w8 (fadd), w12-w23 = the item's matrix rows (bcsel of a loaded or fadd-computed float),
w24-w35 = scaled rows (fmul / fneg). Integer words: w0-w3 (the loaded item record, w0 its id), w4-w7 (shared load,
counter phi, iadd), w10-w11 (constant 0). Every run prints K48_GATE_FLOAT_DIST: per differing float word the share of
items differing and p50 / p99 / max in ULP and relative error.
"""
import argparse
import struct
import sys

REC_VEC4 = 9
FLOAT_WORDS = frozenset([8, 9] + list(range(12, 36)))
FLOAT_REL = 1e-4
FLOAT_ABS_FLOOR = 1e-30


def load(path):
    """Regions of a K48G file: v1 (whole views) or v2 (u64 window base per region; kind 3 = params read on the CPU)."""
    """Raises ValueError with the reason when the file is missing, empty, foreign or truncated (EXP3007: no file)."""
    try:
        with open(path, "rb") as fh:
            b = fh.read()
    except OSError as e:
        raise ValueError(f"no gate file ({e.strerror})") from None
    if len(b) < 16:
        raise ValueError(f"gate file has {len(b)} bytes")
    magic, ver, n, tag = struct.unpack_from("<4I", b)
    if magic != 0x4734384B or ver not in (1, 2, 3, 4):
        raise ValueError("not a K48G v1/v2/v3/v4 file")
    o, regions = 16, []
    if ver >= 3:   # profile, nth, x, y, z (agx_d3d12_k48_gate.h, traversal gate)
        if len(b) < 36:
            raise ValueError("truncated v3 header")
        load.meta = dict(zip(("profile", "nth", "x", "y", "z"), struct.unpack_from("<5I", b, 16)))
        o = 36
    else:
        load.meta = {"profile": 0, "nth": 0, "x": 0, "y": 0, "z": 0}
    for _ in range(n):
        head = 24 if ver >= 2 else 16
        if o + head > len(b):
            raise ValueError("truncated region header")
        kind, slot, sets, size = struct.unpack_from("<4I", b, o)
        o += 16
        base = 0
        if ver >= 2:
            base = struct.unpack_from("<Q", b, o)[0]
            o += 8
        shape = None
        if kind == 4:   # an image view (v4): level, first layer, layers, width, height, texel bytes, pipe format
            if o + 28 > len(b):
                raise ValueError("truncated image header")
            shape = dict(zip(("level", "first", "layers", "width", "height", "block", "format"), struct.unpack_from("<7I", b, o)))
            o += 28
            if size != shape["layers"] * shape["width"] * shape["height"] * shape["block"]:
                raise ValueError("image size does not match its shape")
        if o + sets * size > len(b):
            raise ValueError("truncated region data")
        data = [b[o + s * size:o + (s + 1) * size] for s in range(sets)]
        o += sets * size
        regions.append({"kind": kind, "slot": slot, "base": base, "data": data, **({"shape": shape} if shape else {})})
    return tag, regions


def images_equal(regions):
    """The buffer verdicts do not look at image views (kind 4): their files may pass only when these are equal."""
    return all(r["data"][1] == r["data"][2] for r in regions if r["kind"] == 4)


def word(buf, i):
    return struct.unpack_from("<I", buf, 4 * i)[0] if 0 <= i and 4 * i + 4 <= len(buf) else None


class View:
    """One UAV slot: its captured windows (base, [A, B, C]); byte offsets are relative to the view start."""

    def __init__(self):
        self.win = []

    def get(self, k, lo, hi):
        for base, d in self.win:
            if base <= lo and hi <= base + len(d[k]):
                return d[k][lo - base:hi - base]
        return None

    def word(self, k, i):
        w = self.get(k, 4 * i, 4 * i + 4)
        return struct.unpack("<I", w)[0] if w is not None else None


M32 = 0xFFFFFFFF
INSTRUMENT_LIMIT = 1 << 31   # a 32-bit counter readout at or above 2^31 is refused (wrap guard, MT0)


def free_words(view, words, out, prefix):
    """Free-word proof on an UNINSTRUMENTED gate file: every declared word captured and equal before, after ours and
    after the transplant (neither kernel writes it). Returns None (proved) or the reason."""
    for w in words:
        v = [view.word(k, w) for k in range(3)]
        if None in v:
            why = f"word {w} not captured"
        elif not v[0] == v[1] == v[2]:
            why = f"word {w} changed: {v}"
        else:
            continue
        print(f"{prefix}_FREE_WORDS FAIL ({why})", file=out)
        return why
    print(f"{prefix}_FREE_WORDS PASS words {list(words)} equal in A, B and C", file=out)
    return None


def instrument(view, words, out, prefix):
    """MT0 instrument readout (instrumented arm only; the timing tool refuses that arm for D).
    words = {name: word index in this view}. Rules: every declared word captured; B == A there (our kernel never
    writes it, else the slot map is wrong: INSTRUMENT_WRONG); count = (C - A) mod 2^32; a count >= 2^31 is refused
    (INVALID, wrap guard). Then C's declared words are set to B's, so every gate rule after this runs on all words
    except the declared ones (gate FAIL then = the instrument changed the kernel's behaviour).
    Returns (None, counts) or (state, reason) with state INVALID / INSTRUMENT_WRONG."""
    vals = {}
    for n, w in words.items():
        v = [view.word(k, w) for k in range(3)]
        if None in v:
            return "INVALID", f"instrument word {n} ({w}) not captured"
        if v[0] != v[1]:
            return "INSTRUMENT_WRONG", f"our run changed instrument word {n} ({w}): {v[0]} -> {v[1]}"
        vals[n] = v
    counts = {n: (v[2] - v[0]) & M32 for n, v in vals.items()}
    print(f"{prefix}_INSTRUMENT " + " ".join(f"{n} {c} (word {words[n]})" for n, c in counts.items())
          + f" limit {INSTRUMENT_LIMIT} width 32", file=out)
    big = [n for n, c in counts.items() if c >= INSTRUMENT_LIMIT]
    if big:
        return "INVALID", f"count at or above 2^31 (wrap guard): {big}"
    for w in words.values():
        for base, d in view.win:
            lo = 4 * w - base
            if 0 <= lo and lo + 4 <= len(d[2]):
                d[2] = d[2][:lo] + d[1][lo:lo + 4] + d[2][lo + 4:]
    return None, counts


def loop_counts(counts, out, prefix):
    """trips / entries consistency: every lane that enters runs the loop head at least once, so trips >= entries.
    trips = entries = 0 is a valid zero count (no lane entered: the class runs no loop trip; architect 2026-12-02 T4: the
    gate then gives its output verdict, the same reading as the MT0 summary's VALID_ZERO, instead of INVALID). Trips without
    an entry are INVALID."""
    t, e = counts["trips"], counts["entries"]
    if e == 0 and t == 0:
        print(f"{prefix}_LOOP lanes 0 lane_trips 0 (no lane entered the loop: zero count)", file=out)
        return None
    if e == 0:
        return f"trips {t} with no entry (wrap or a wrong counter)"
    if t < e:
        return f"trips {t} < entries {e} (wrap or a wrong counter)"
    print(f"{prefix}_LOOP lanes {e} lane_trips {t} mean_trips_per_lane {t / e:.4f}", file=out)
    return None


def verdict(path, params_slot=1, out=sys.stdout, instrument_words=None, free=None):
    """instrument_words: MT0 arm, word offsets from cb[12] in the counter UAV ({'trips': 16, 'entries': 17});
    free: word offsets from cb[12] for the free-word proof on an uninstrumented file."""
    try:
        tag, regions = load(path)
    except ValueError as e:
        print(f"K48_GATE_VERDICT INCONCLUSIVE ({e})", file=out)
        return "INCONCLUSIVE"
    if not images_equal(regions):
        print("K48_GATE_VERDICT FAIL (an image view differs)", file=out)
        return "FAIL"
    uavs = {}
    for r in regions:
        if r["kind"] == 0 and len(r["data"]) == 3:
            uavs.setdefault(r["slot"], View()).win.append((r["base"], r["data"]))
    cbs = {r["slot"]: r["data"][0] for r in regions if r["kind"] == 1}
    cpu = next((r["data"][0] for r in regions if r["kind"] == 3), None)
    windowed = any(base or len(v.win) > 1 for v in uavs.values() for base, _ in v.win)
    print(f"K48_GATE tag {tag:08x} uavs {sorted(uavs)} cbvs {sorted(cbs)} windowed {windowed}", file=out)
    exact = all(d[1] == d[2] for v in uavs.values() for _, d in v.win)
    p = cbs.get(params_slot)
    if p is None or len(p) < 13 * 4:
        print("K48_GATE_VERDICT INCONCLUSIVE (no params CBV)", file=out)
        return "INCONCLUSIVE"
    cb = [word(p, i) for i in range(13)]
    if cpu is not None and [word(cpu, i) for i in range(13)] != cb:
        print("K48_GATE_VERDICT INCONCLUSIVE (params read on the CPU differ from the CBV at dispatch: windows invalid)",
              file=out)
        return "INCONCLUSIVE"
    ctr_word = cb[12] + 55
    counter = [s for s, v in uavs.items() if v.word(0, ctr_word) is not None and v.word(0, ctr_word) != v.word(1, ctr_word)]
    if len(counter) > 1:
        # EXP3015: cb[6] = cb[12] = 0 puts the counter word inside the slot range, so a slots UAV changes there too.
        # The counter UAV is the one whose A -> B changes stay on k48's counter / flag words (cb[12], cb[12] + 55).
        def only_counter_words(v):
            for base, d in v.win:
                for k in range(0, len(d[0]) - 3, 4):
                    if d[0][k:k + 4] != d[1][k:k + 4] and (base + k) // 4 not in (cb[12], ctr_word):
                        return False
            return True
        narrowed = [s for s in counter if only_counter_words(uavs[s])]
        print(f"K48_GATE_COUNTER candidates {counter} -> counter/flag-only {narrowed}", file=out)
        counter = narrowed
    if len(counter) != 1:
        print(f"K48_GATE_VERDICT INCONCLUSIVE (counter UAV not found: {counter}; exact {exact})", file=out)
        return "INCONCLUSIVE"
    cs = counter[0]
    if free:
        if free_words(uavs[cs], [cb[12] + w for w in free], out, "K48_GATE"):
            print("K48_GATE_VERDICT FAIL (free-word proof)", file=out)
            return "FAIL"
    if instrument_words:
        st, res = instrument(uavs[cs], {n: cb[12] + w for n, w in instrument_words.items()}, out, "K48_GATE")
        why = res if st else loop_counts(res, out, "K48_GATE")
        if st or why:
            print(f"K48_GATE_VERDICT {st or 'INVALID'} ({why})", file=out)
            return st or "INVALID"
        exact = all(d[1] == d[2] for v in uavs.values() for _, d in v.win)
    c0, c1, c1s = (uavs[cs].word(k, ctr_word) for k in range(3))
    items = c1 - c0
    print(f"K48_GATE_ITEMS slot {cs} before {c0} ours {c1} transplant {c1s} capacity {cb[0]}", file=out)
    if items <= 0:
        print("K48_GATE_VERDICT INCONCLUSIVE (nothing appended)", file=out)
        return "INCONCLUSIVE"
    if exact:
        print("K48_GATE_VERDICT PASS_EXACT", file=out)
        return "PASS_EXACT"
    if c1s != c1:
        print("K48_GATE_VERDICT FAIL (counter differs)", file=out)
        return "FAIL"
    n0, n1 = c0, min(c1, cb[0]) if cb[0] else c1        # items past the capacity are not written
    rec = (16 * (cb[4] + REC_VEC4 * n0), 16 * (cb[4] + REC_VEC4 * n1), 16 * REC_VEC4)
    slot = (4 * (cb[6] + n0), 4 * (cb[6] + n1), 4)

    def items_of(view, k, rng):
        lo, hi, step = rng
        buf = view.get(k, lo, hi)
        return [buf[a:a + step] for a in range(0, hi - lo, step)] if buf is not None else None

    def fits_window(base, d, lo, hi):
        n = len(d[1])
        a, b = min(max(lo - base, 0), n), min(max(hi - base, 0), n)
        return d[1][:a] == d[2][:a] and d[1][b:] == d[2][b:]

    fits, why = {}, []
    for s, v in uavs.items():
        diff = [(base, d) for base, d in v.win if d[1] != d[2]]
        if not diff:
            continue
        fits[s] = [name for name, (lo, hi, _) in (("records", rec), ("slots", slot))
                   if v.get(1, lo, hi) is not None and all(fits_window(base, d, lo, hi) for base, d in diff)]
        if not fits[s]:
            why.append(f"slot {s} differs outside the appended ranges")
    if why:
        print(f"K48_GATE_VERDICT FAIL ({'; '.join(why)})", file=out)
        return "FAIL"
    roles = None
    for order in (("records", "slots"), ("slots", "records")):   # distinct roles for the differing UAVs
        taken, ok = {}, True
        for s in sorted(fits):
            name = next((n for n in order if n in fits[s] and n not in taken), None)
            if name is None:
                ok = False
                break
            taken[name] = (s, rec if name == "records" else slot)
        if ok:
            roles = taken
            break
    if roles is None:
        print(f"K48_GATE_VERDICT FAIL (differing UAVs {sorted(fits)} do not map to the two append ranges)", file=out)
        return "FAIL"
    if "records" in roles and "slots" in roles:
        (rs, rr), (ss, sr) = roles["records"], roles["slots"]
        pairs = lambda k: sorted(zip(items_of(uavs[ss], k, sr), items_of(uavs[rs], k, rr)))
        same = pairs(1) == pairs(2)
    else:
        same = all(sorted(items_of(uavs[s], 1, rng)) == sorted(items_of(uavs[s], 2, rng)) for s, rng in roles.values())
    v, note = ("PASS_SORTED", "") if same else ("FAIL", ": appended items differ")
    if "records" in roles and "slots" in roles:
        fv, fnote = float_gate(uavs, roles, out)
        if not same and fv:
            v, note = "PASS_FLOAT", ": float words within the PASS_FLOAT bound"
        elif not same:
            note += f" ({fnote})"
    print(f"K48_GATE_VERDICT {v} (roles {sorted(roles)}{note})", file=out)
    return v


def _ulp(a, b):
    key = lambda x: x if x < 0x80000000 else 0x80000000 - x
    return abs(key(a) - key(b))


def _fclass(u):
    e, m = (u >> 23) & 0xff, u & 0x7fffff
    if e == 0xff:
        return "nan" if m else "inf"
    return "zero" if e == 0 and m == 0 else "num"


def _f(u):
    return struct.unpack("<f", struct.pack("<I", u))[0]


def float_gate(uavs, roles, out):
    """PASS_FLOAT check and the float distribution (printed on every run). Items are paired by (slot, integer words):
    that multiset must be equal; inside a group of equal keys the float vectors are paired in sorted order. Returns
    (within_bound, reason)."""
    import collections
    (rs, rr), (ss, sr) = roles["records"], roles["slots"]
    ints = [i for i in range(4 * REC_VEC4) if i not in FLOAT_WORDS]
    flts = sorted(FLOAT_WORDS)

    def rows(k):
        recs = uavs[rs].get(k, rr[0], rr[1]); slots = uavs[ss].get(k, sr[0], sr[1])
        n = (rr[1] - rr[0]) // rr[2]
        g = collections.defaultdict(list)
        for i in range(n):
            w = struct.unpack_from("<36I", recs, 144 * i)
            g[(struct.unpack_from("<I", slots, 4 * i)[0],) + tuple(w[j] for j in ints)].append(tuple(w[j] for j in flts))
        return g
    b, c = rows(1), rows(2)
    total = sum(len(v) for v in b.values())
    if {k: len(v) for k, v in b.items()} != {k: len(v) for k, v in c.items()}:
        print("K48_GATE_FLOAT_DIST not computed (the items differ in slot or an integer word)", file=out)
        return False, "slot or integer word differs"
    ulps, rels, bad = collections.defaultdict(list), collections.defaultdict(list), collections.Counter()
    for k, vb in b.items():
        for fb, fc in zip(sorted(vb), sorted(c[k])):
            for j, (x, y) in enumerate(zip(fb, fc)):
                if x == y:
                    continue
                w = flts[j]
                cx, cy = _fclass(x), _fclass(y)
                if cx != cy or "nan" in (cx, cy) or "inf" in (cx, cy):
                    bad[f"w{w} class {cx}/{cy}"] += 1
                    continue
                a, d = _f(x), _f(y)
                if cx == "num" and (a < 0) != (d < 0):
                    bad[f"w{w} sign"] += 1
                    continue
                r = abs(a - d) / max(abs(a), abs(d), FLOAT_ABS_FLOOR)
                ulps[w].append(_ulp(x, y)); rels[w].append(r)
                if r > FLOAT_REL:
                    bad[f"w{w} rel>{FLOAT_REL:g}"] += 1
    q = lambda v, p: v[min(len(v) - 1, int(p * len(v)))]
    parts = []
    for w in sorted(ulps):
        u, r = sorted(ulps[w]), sorted(rels[w])
        parts.append(f"w{w} {len(u)}/{total} ({100.0 * len(u) / max(total, 1):.1f}%) ulp p50 {q(u, .5)} p99 {q(u, .99)} "
                     f"max {u[-1]} rel p50 {q(r, .5):.3g} p99 {q(r, .99):.3g} max {r[-1]:.3g}")
    print(f"K48_GATE_FLOAT_DIST items {total} {'; '.join(parts) if parts else 'no float word differs'}"
          f"{'; OUTSIDE ' + ', '.join(f'{k} x{n}' for k, n in sorted(bad.items())) if bad else ''}", file=out)
    return not bad, ", ".join(sorted(bad)) if bad else ""


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--params-slot", type=int, default=1)
    ap.add_argument("--instrument", metavar="TRIPS,ENTRIES",
                    help="MT0 arm: word offsets from cb[12] of the trip / entry counters (MT0-k48: 16,17)")
    ap.add_argument("--free-words", metavar="W,W", help="uninstrumented file: prove these cb[12]-relative words untouched")
    a = ap.parse_args(argv)
    iw = dict(zip(("trips", "entries"), map(int, a.instrument.split(",")))) if a.instrument else None
    fw = [int(x) for x in a.free_words.split(",")] if a.free_words else None
    return 0 if verdict(a.file, a.params_slot, instrument_words=iw, free=fw).startswith("PASS") else 1


if __name__ == "__main__":
    sys.exit(main())
