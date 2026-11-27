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
  INCONCLUSIVE  no item appended (A counter == B counter) or the roles could not be found
"""
import argparse
import struct
import sys

REC_VEC4 = 9


def load(path):
    b = open(path, "rb").read()
    magic, ver, n, tag = struct.unpack_from("<4I", b)
    if magic != 0x4734384B or ver != 1:
        raise SystemExit("K48_GATE_VERDICT INCONCLUSIVE (not a K48G v1 file)")
    o, regions = 16, []
    for _ in range(n):
        kind, slot, sets, size = struct.unpack_from("<4I", b, o)
        o += 16
        data = [b[o + s * size:o + (s + 1) * size] for s in range(sets)]
        o += sets * size
        regions.append({"kind": kind, "slot": slot, "data": data})
    return tag, regions


def word(buf, i):
    return struct.unpack_from("<I", buf, 4 * i)[0] if 0 <= i and 4 * i + 4 <= len(buf) else None


def verdict(path, params_slot=1, out=sys.stdout):
    tag, regions = load(path)
    uavs = {r["slot"]: r["data"] for r in regions if r["kind"] == 0 and len(r["data"]) == 3}
    cbs = {r["slot"]: r["data"][0] for r in regions if r["kind"] == 1}
    print(f"K48_GATE tag {tag:08x} uavs {sorted(uavs)} cbvs {sorted(cbs)}", file=out)
    exact = all(d[1] == d[2] for d in uavs.values())
    p = cbs.get(params_slot)
    if p is None or len(p) < 13 * 4:
        print("K48_GATE_VERDICT INCONCLUSIVE (no params CBV)", file=out)
        return "INCONCLUSIVE"
    cb = [word(p, i) for i in range(13)]
    ctr_word = cb[12] + 55
    counter = [s for s, d in uavs.items() if word(d[0], ctr_word) is not None and word(d[0], ctr_word) != word(d[1], ctr_word)]
    if len(counter) != 1:
        print(f"K48_GATE_VERDICT INCONCLUSIVE (counter UAV not found: {counter}; exact {exact})", file=out)
        return "INCONCLUSIVE"
    cs = counter[0]
    c0, c1, c1s = (word(uavs[cs][k], ctr_word) for k in range(3))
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

    def items_of(buf, rng):
        lo, hi, step = rng
        return [buf[a:a + step] for a in range(lo, hi, step)] if hi <= len(buf) else None

    fits, why = {}, []
    for s, d in uavs.items():
        if d[1] == d[2]:
            continue
        fits[s] = [name for name, (lo, hi, _) in (("records", rec), ("slots", slot))
                   if hi <= len(d[1]) and d[1][:lo] == d[2][:lo] and d[1][hi:] == d[2][hi:]]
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
        pairs = lambda k: sorted(zip(items_of(uavs[ss][k], sr), items_of(uavs[rs][k], rr)))
        same = pairs(1) == pairs(2)
    else:
        same = all(sorted(items_of(uavs[s][1], rng)) == sorted(items_of(uavs[s][2], rng)) for s, rng in roles.values())
    v = "PASS_SORTED" if same else "FAIL"
    print(f"K48_GATE_VERDICT {v} (roles {sorted(roles)}{'' if same else ': appended items differ'})", file=out)
    return v


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--params-slot", type=int, default=1)
    a = ap.parse_args(argv)
    return 0 if verdict(a.file, a.params_slot).startswith("PASS") else 1


if __name__ == "__main__":
    sys.exit(main())
