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
  FAIL          anything else (a differing byte outside the appended ranges, a different counter or multiset)
  INCONCLUSIVE  no item appended (A counter == B counter), the roles could not be found, or (windowed file) the
                params read on the CPU at record time differ from the GPU copy of the params CBV
Windowed files (v2, EXP3007 fix): a UAV is captured only in the windows k48 writes (counter words, slot words,
record vec4s up to the capacity); the comparisons then cover exactly those windows.
"""
import argparse
import struct
import sys

REC_VEC4 = 9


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
    if magic != 0x4734384B or ver not in (1, 2):
        raise ValueError("not a K48G v1/v2 file")
    o, regions = 16, []
    for _ in range(n):
        head = 24 if ver == 2 else 16
        if o + head > len(b):
            raise ValueError("truncated region header")
        kind, slot, sets, size = struct.unpack_from("<4I", b, o)
        o += 16
        base = 0
        if ver == 2:
            base = struct.unpack_from("<Q", b, o)[0]
            o += 8
        if o + sets * size > len(b):
            raise ValueError("truncated region data")
        data = [b[o + s * size:o + (s + 1) * size] for s in range(sets)]
        o += sets * size
        regions.append({"kind": kind, "slot": slot, "base": base, "data": data})
    return tag, regions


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


def verdict(path, params_slot=1, out=sys.stdout):
    try:
        tag, regions = load(path)
    except ValueError as e:
        print(f"K48_GATE_VERDICT INCONCLUSIVE ({e})", file=out)
        return "INCONCLUSIVE"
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
    v = "PASS_SORTED" if same else "FAIL"
    if not same and "records" in roles and "slots" in roles:
        float_only_report(uavs, roles, out)
    print(f"K48_GATE_VERDICT {v} (roles {sorted(roles)}{'' if same else ': appended items differ'})", file=out)
    return v


def _ulp(a, b):
    key = lambda x: x if x < 0x80000000 else 0x80000000 - x
    return abs(key(a) - key(b))


def float_only_report(uavs, roles, out):
    """Informational, after a FAIL (EXP3015): which record words differ once the appended items are matched by their
    other words, and by how many float ULP. The preregistered verdict is unchanged; this line says whether the
    difference is float rounding confined to some words (same items, same slots, same integer fields)."""
    import collections
    (rs, rr), (ss, sr) = roles["records"], roles["slots"]

    def rows(k):
        recs = uavs[rs].get(k, rr[0], rr[1]); slots = uavs[ss].get(k, sr[0], sr[1])
        n = (rr[1] - rr[0]) // rr[2]
        return [(struct.unpack_from("<I", slots, 4 * i)[0], struct.unpack_from("<36I", recs, 144 * i)) for i in range(n)]
    b, c = rows(1), rows(2)
    words = set()
    by_id = lambda r: collections.Counter((s, w[0]) for s, w in r)
    if by_id(b) != by_id(c):
        print("K48_GATE_FLOAT_ONLY False (the appended item ids or slots differ)", file=out)
        return
    # find the minimal set of differing word positions: compare unique-id items directly
    nb = collections.Counter(w[0] for _, w in b); nc = collections.Counter(w[0] for _, w in c)
    cb_ = {w[0]: (s, w) for s, w in b if nb[w[0]] == 1}; cc_ = {w[0]: (s, w) for s, w in c if nc[w[0]] == 1}
    ulps = collections.defaultdict(list)
    for k, (s, w) in cb_.items():   # ids appended once on both sides; repeated ids are covered by the masked multiset
        if k not in cc_:
            continue
        s2, w2 = cc_[k]
        for i in range(36):
            if w[i] != w2[i]:
                ulps[i].append(_ulp(w[i], w2[i]))
    words = set(ulps)
    masked = lambda r: collections.Counter((s,) + tuple(x for j, x in enumerate(w) if j not in words) for s, w in r)
    ok = masked(b) == masked(c)
    parts = " ".join(f"word{i}: {len(v)} items ulp p50 {sorted(v)[len(v) // 2]} max {max(v)}" for i, v in sorted(ulps.items()))
    print(f"K48_GATE_FLOAT_ONLY {ok} (every other word equal with these masked: {ok}; {parts})", file=out)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--params-slot", type=int, default=1)
    a = ap.parse_args(argv)
    return 0 if verdict(a.file, a.params_slot).startswith("PASS") else 1


if __name__ == "__main__":
    sys.exit(main())
