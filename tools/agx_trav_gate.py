#!/usr/bin/env python3
"""Traversal (7aa43c6c <-> Apple m183) transplant output gate verdict: profile 1 of agx_d3d12_k48_gate.h (file v3).

The file holds, for one GravityMark traversal launch on identical real inputs: A (the views before), B (after OUR
pipeline), C (after the transplant, run on A restored); params = b1 words cb0..cb5 read on the CPU (kind 3) and the GPU
copy of the b1 CBV (kind 1). UAV slot s = Metal buffer s + 2: 2 records (u8), 3 ids (u10), 4 leaves (u12), 5 leaf
counter (u14), 6 flags + record counter (u16). Store sites and windows: agx_d3d12_trav_gate_windows.h.

Rule (architect, approved 2026-11-27; fixed before the run):
  1 launch class   the compared launch must be the one the BEFORE names: --launch-pos P (its position among the
                   traversal launches of its frame) with --dump LOG (measure-d3d12-launch + measure-d3d12-present of the
                   same run). The gated launch (seq = nth in the file) must be at position P, its dumped b1 words and
                   workgroups must equal the file's; otherwise INCONCLUSIVE (with the reason). Settled before any timing.
  2 bounds         the gate refuses (state 3 reason 7) when a core window lies outside its view: the transplant is
                   valid only on in-bounds data (Apple's kernel has no bounds checks; ours guards exactly those words).
                   Here every core window must be captured, else INCONCLUSIVE.
  3 byte-exact     the leaf counter u14[cb5+8], the record counter u16[cb5+31] and the flags u16[cb5] of B and C; and
                   every captured byte outside the append ranges (whole views when they fit the cap, else the role
                   windows plus 4096-byte margins). Any difference: FAIL.
  4 overflow       a flag bit 4 (leaves) or 128 (records) newly set (B or C vs A): the surviving records are
                   scheduling-dependent in both kernels, so no record comparison is strict: INCONCLUSIVE (overflow),
                   after rule 3 (different counters or flags are FAIL whatever the overflow, because demand is
                   deterministic). Timing is never read from a run where an observed launch overflowed
                   (agx_k48_timing.py --per-launch, measure-d3d12-trav-observe).
  5 append sets    records: the tuples (64-byte u8 record i, u10 word cb4 + i) for slots i in [c0, min(c1, cb1)), sorted;
                   leaves: the 16-byte u12 records j in [l0, min(l1, cb0)), sorted. Equal sets: PASS_SORTED (PASS_EXACT
                   when every captured byte is equal). Records differing only in float words (vec4 1..3 = words
                   4..15, the float3x4 transform rows), the integer words (vec4 0) and the id word equal, keys paired
                   exactly (a key group > 1 by minimum-cost assignment): PASS_FLOAT_OPSCALE when every differing word
                   has the same class and |b - c| <= C * depth * ulp(operand scale), C_ROT 16 / C_TRN 80 (float_records; revised
                   2026-11-28 after EXP3034 T1/T2, TRK49-T1-T2-GATE-ANALYSIS.md: the relative 1e-4 bound failed on
                   cancellation results that are within 1 ulp of their operands). A sign difference is OUTSIDE only
                   when |b - c| also exceeds that bound (architect 2026-12-05 after EXP3103: a +4.56e-08 / -1.12e-08
                   rotation entry, 0.48 ulp of its operand scale at a zero crossing, was ranked as a hazard); within
                   the bound it is judged like any other word. Leaves are integers: any difference FAIL.
  6 nothing appended (both counters unchanged): INCONCLUSIVE.
  Slot map check: OUR run (A -> B) may change u14 only at cb5+8, u16 only at cb5 and cb5+31, and the append windows only
  inside the appended ranges; otherwise the slot map does not hold for this launch: INCONCLUSIVE (slot map).
MT0 instrument arm (--instrument 16,17; architect 2026-12-02): before rule 3 the counter words u16[cb5+16] (lane-trips
  of the loop) and u16[cb5+17] (lanes entering it) are read as C - A (mod 2^32) and masked (C := B there); every other
  word keeps the rules above, so PASS = the instrument left the outputs unchanged and FAIL = the instrument is wrong.
  B != A at a counter word: INSTRUMENT_WRONG. A count >= 2^31, trips < entries, or trips without an entry: INVALID.
  No entry and no trip is a zero count (TRAV_GATE_LOOP lanes 0; the output rules give the verdict). cb5 != 0: INVALID
  (the blob's atomics use the immediate words 16 / 17). --free-words 16,17 on an uninstrumented file proves A == B == C.
"""
import argparse
import collections
import itertools
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # kits run tools with python3 -I (no script dir on sys.path)
import agx_k48_gate as g  # noqa: E402


def open_log(path):
    """Text reader for a UMD log kept plain or gzip-compressed (the bench compresses old kits' logs losslessly): PATH itself
    when it exists (gzip by its magic, else plain), else PATH.gz. Raises FileNotFoundError naming PATH when neither exists."""
    import gzip
    if not os.path.exists(path) and os.path.exists(path + ".gz"):
        path = path + ".gz"
    with open(path, "rb") as fh:
        gz = fh.read(2) == b"\x1f\x8b"
    return gzip.open(path, "rt", errors="ignore") if gz else open(path, errors="ignore")

SLOT = {"records": 2, "ids": 3, "leaves": 4, "leafctr": 5, "flags": 6}
PARAM_WORDS = 6
FLAG_LEAF, FLAG_REC = 4, 128
REC_BYTES, LEAF_BYTES = 64, 16
REC_FLOATS = list(range(4, 16))
REC_INTS = [0, 1, 2, 3]


def core_windows(cb):
    """[lo, hi) bytes per role slot (agx_trav_gate_window, without the view clip)."""
    return {SLOT["records"]: (16 * cb[3], 16 * cb[3] + 64 * cb[1]), SLOT["ids"]: (4 * cb[4], 4 * cb[4] + 4 * cb[1]),
            SLOT["leaves"]: (0, 16 * cb[0]), SLOT["leafctr"]: (4 * cb[5] + 32, 4 * cb[5] + 36),
            SLOT["flags"]: (4 * cb[5], 4 * cb[5] + 128)}


def parse_launches(lines, tag):
    """(launches, presents): launches = dicts in log order; presents = header QPCs of measure-d3d12-present."""
    launches, presents = [], []
    for l in lines:
        if l.startswith("measure-d3d12-present "):
            q = next((f for f in l.split() if f.startswith("qpc=")), None)
            if q:
                presents.append(int(q[4:]))
        elif l.startswith("measure-d3d12-launch "):
            p = l.split()
            q = next((f for f in p if f.startswith("qpc=")), None)
            w = [int(x, 16) for x in p[6:]]
            if q is None or len(w) != 15 or w[0] != tag:
                continue
            launches.append({"qpc": int(q[4:]), "pso": w[1], "seq": w[2], "groups": tuple(w[3:6]), "readable": w[6],
                             "cb": tuple(w[7:13]), "guard5": w[13], "guard6": w[14]})
    return launches, presents


def positions(launches, presents):
    """position of each launch in its pipeline's per-frame cycle. GM (EXP3022 off1, 4169 presents): 3612 presents carry
    5 traversal launches (one direct 16x1x1, four indirect), 522 carry 10 (two cycles between two present records), 35
    none. The period P is the arm's cycle (r2 rule below); position = index since the last present
    modulo P; a present whose count is not a multiple of P gives its launches position None (excluded and counted)."""
    import bisect
    ps = sorted(presents)
    groups = collections.defaultdict(list)
    for x in launches:
        x["frame"] = bisect.bisect_right(ps, x["qpc"])
        groups[(x["pso"], x["frame"])].append(x)
    counts = collections.Counter(len(v) for v in groups.values())
    # r2 (KIT-TRAVCUT2, after the EXP3070 pos-2 rule defect): the period is the arm's own cycle, derived from the data:
    # the smallest observed nonzero count c such that >= 95 % of the presents carry a multiple of c launches. EXP3070:
    # full arms 5:92 % 10:8 % (mode 5), cut arms 10:65 % 5:35 % (mode 10, one cycle per GM frame, two frames per present);
    # the mode alone gave period 10 on the cut arms and mapped only the first cycle of a two-cycle present to P.
    n = sum(counts.values())
    period, share = 0, 0.0
    for c in sorted(counts):
        sh = sum(v for k, v in counts.items() if k % c == 0) / n
        if sh >= 0.95:
            period, share = c, sh
            break
    positions.period = period
    positions.share = share
    positions.mode = counts.most_common(1)[0][0] if counts else 0
    positions.excluded = 0
    for v in groups.values():
        ok = period and len(v) % period == 0
        for i, x in enumerate(v):
            x["pos"] = i % period if ok else None
            positions.excluded += 0 if ok else 1
    return launches


def launch_classes(launches, out):
    """K48... per position: launches, distinct workgroup counts and b1 tuples (for the BEFORE and the timing split)"""
    by = collections.defaultdict(list)
    for x in launches:
        if x["pos"] is not None:
            by[x["pos"]].append(x)
    print(f"TRAV_LAUNCH_PERIOD {getattr(positions, 'period', 0)} excluded {getattr(positions, 'excluded', 0)} "
          f"(launches in presents whose count is not a multiple of the period)", file=out)
    for p in sorted(by):
        xs = by[p]
        groups = collections.Counter(x["groups"] for x in xs)
        cbs = collections.Counter(x["cb"] for x in xs)
        cb5 = sorted({x["cb"][5] for x in xs})
        print(f"TRAV_LAUNCH_CLASS pos {p} launches {len(xs)} groups {dict(groups.most_common(3))} b1_tuples {len(cbs)} "
              f"top {cbs.most_common(1)[0][0] if cbs else None} cb5 {cb5[:4]}{'...' if len(cb5) > 4 else ''}", file=out)
    return by


def check_launch(path_dump, meta, tag, cb, launch_pos, out):
    try:
        with open_log(path_dump) as fh:
            lines = [l.rstrip("\r\n") for l in fh]
    except OSError as e:
        return f"launch dump unreadable ({e.strerror})"
    launches, presents = parse_launches(lines, tag)
    if not launches:
        return "no measure-d3d12-launch records for the gated tag"
    positions(launches, presents)
    launch_classes(launches, out)
    hit = [x for x in launches if x["seq"] == meta["nth"]]
    if len({x["pso"] for x in hit}) != 1 or len(hit) != 1:
        return f"gated launch seq {meta['nth']} not unique in the dump ({len(hit)} records)"
    x = hit[0]
    print(f"TRAV_GATED_LAUNCH seq {x['seq']} pos {x['pos']} frame {x['frame']} groups {x['groups']} cb {x['cb']}",
          file=out)
    if not x["readable"]:
        return "gated launch b1 not CPU-readable at record time"
    if x["pos"] != launch_pos:
        return f"gated launch is at position {x['pos']}, the rule names {launch_pos}"
    if tuple(cb) != x["cb"]:
        return f"gated launch b1 {x['cb']} differs from the file's params {tuple(cb)}"
    if x["groups"] != (meta["x"], meta["y"], meta["z"]):
        return f"gated launch workgroups {x['groups']} differ from the file's {(meta['x'], meta['y'], meta['z'])}"
    return None


def verdict(path, dump=None, launch_pos=None, params_slot=1, out=sys.stdout, instrument_words=None, free=None):
    """instrument_words: MT0 arm ({'trips': 16, 'entries': 17}, offsets from cb5 in the flags view, slot 6). The MT0
    blob indexes its atomics with the immediates 16 / 17, so the arm is valid only for cb5 == 0 (every traversal launch of
    EXP3048 had cb5 = 0); the counts are read and the declared words masked by agx_k48_gate.instrument before any rule.
    free: offsets from cb5 for the free-word proof on an uninstrumented file (A == B == C at those words)."""
    def done(v, why=""):
        print(f"TRAV_GATE_VERDICT {v}{f' ({why})' if why else ''}", file=out)
        return v
    try:
        tag, regions = g.load(path)
    except ValueError as e:
        return done("INCONCLUSIVE", str(e))
    meta = g.load.meta
    if meta["profile"] != 1:
        return done("INCONCLUSIVE", f"not a traversal gate file (profile {meta['profile']})")
    cpu = next((r["data"][0] for r in regions if r["kind"] == 3), None)
    gpu = next((r["data"][0] for r in regions if r["kind"] == 1 and r["slot"] == params_slot), None)
    if cpu is None or len(cpu) < 4 * PARAM_WORDS:
        return done("INCONCLUSIVE", "no params read on the CPU")
    cb = [g.word(cpu, i) for i in range(PARAM_WORDS)]
    if gpu is None or [g.word(gpu, i) for i in range(PARAM_WORDS)] != cb:
        return done("INCONCLUSIVE", "params read on the CPU differ from the GPU copy of b1 (windows invalid)")
    print(f"TRAV_GATE tag {tag:08x} nth {meta['nth']} groups {meta['x']},{meta['y']},{meta['z']} cb {cb}", file=out)
    if dump is None or launch_pos is None:
        return done("INCONCLUSIVE", "launch class not settled (--dump and --launch-pos are required)")
    why = check_launch(dump, meta, tag, cb, launch_pos, out)
    if why:
        return done("INCONCLUSIVE", why)
    uavs = {}
    for r in regions:
        if r["kind"] == 0 and len(r["data"]) == 3:
            uavs.setdefault(r["slot"], g.View()).win.append((r["base"], r["data"]))
    core = core_windows(cb)
    for s, (lo, hi) in core.items():
        if lo < hi and (s not in uavs or uavs[s].get(0, lo, hi) is None):
            return done("INCONCLUSIVE", f"core window of slot {s} not captured")
    if free:
        if g.free_words(uavs[SLOT["flags"]], [cb[5] + w for w in free], out, "TRAV_GATE"):
            return done("FAIL", "free-word proof")
    if instrument_words:
        if cb[5] != 0:
            return done("INVALID", f"MT0 counters are the absolute words {sorted(instrument_words.values())}: cb5 must be "
                                   f"0, the file has {cb[5]}")
        st, res = g.instrument(uavs[SLOT["flags"]], {n: cb[5] + w for n, w in instrument_words.items()}, out, "TRAV_GATE")
        why = res if st else g.loop_counts(res, out, "TRAV_GATE")
        if st or why:
            return done(st or "INVALID", why)
    w5, w6 = cb[5] + 8, cb[5]
    lc = [uavs[SLOT["leafctr"]].word(k, w5) for k in range(3)]
    rc = [uavs[SLOT["flags"]].word(k, w6 + 31) for k in range(3)]
    fl = [uavs[SLOT["flags"]].word(k, w6) for k in range(3)]
    print(f"TRAV_GATE_COUNTERS records {rc} (cap {cb[1]}) leaves {lc} (cap {cb[0]}) flags {[hex(f) for f in fl]}",
          file=out)
    if lc[1] != lc[2] or rc[1] != rc[2] or fl[1] != fl[2]:
        return done("FAIL", "counter or flag words differ")
    r0, r1 = rc[0], min(rc[1], cb[1])
    l0, l1 = lc[0], min(lc[1], cb[0])
    append = {SLOT["records"]: (16 * cb[3] + REC_BYTES * r0, 16 * cb[3] + REC_BYTES * max(r1, r0)),
              SLOT["ids"]: (4 * (cb[4] + r0), 4 * (cb[4] + max(r1, r0))),
              SLOT["leaves"]: (LEAF_BYTES * l0, LEAF_BYTES * max(l1, l0))}
    allowed_ours = {SLOT["leafctr"]: [(4 * w5, 4 * w5 + 4)], SLOT["flags"]: [(4 * w6, 4 * w6 + 4),
                                                                           (4 * (w6 + 31), 4 * (w6 + 31) + 4)]}
    for s, rng in append.items():
        allowed_ours[s] = [rng]

    def changed_outside(k_from, k_to, allowed):
        bad = []
        for s, v in uavs.items():
            for base, d in v.win:
                a, b = d[k_from], d[k_to]
                if a == b:
                    continue
                for i in range(0, len(a), 4):
                    if a[i:i + 4] != b[i:i + 4]:
                        off = base + i
                        if not any(lo <= off < hi for lo, hi in allowed.get(s, [])):
                            bad.append((s, off))
                            break
        return bad
    bad = changed_outside(0, 1, allowed_ours)
    if bad:
        return done("INCONCLUSIVE", f"slot map: our run changed bytes outside its store sites at {bad[:4]}")
    bad = changed_outside(1, 2, {s: [rng] for s, rng in append.items()})
    if bad:
        return done("FAIL", f"bytes outside the append ranges differ at {bad[:4]}")
    if r1 <= r0 and l1 <= l0 and rc[1] == rc[0] and lc[1] == lc[0]:
        return done("INCONCLUSIVE", "nothing appended")
    new = ((fl[1] & ~fl[0]) | (fl[2] & ~fl[0])) & (FLAG_LEAF | FLAG_REC)
    if new:
        return done("INCONCLUSIVE", f"overflow: flag {new:#x} newly set; surviving records are scheduling-dependent")
    exact = all(d[1] == d[2] for v in uavs.values() for _, d in v.win)
    if exact:
        return done("PASS_EXACT")
    leaves = lambda k: sorted(uavs[SLOT["leaves"]].get(k, LEAF_BYTES * j, LEAF_BYTES * (j + 1)) for j in range(l0, l1))
    if leaves(1) != leaves(2):
        return done("FAIL", "leaf records differ")

    def recs(k):
        out_ = []
        for i in range(r0, r1):
            rec = uavs[SLOT["records"]].get(k, 16 * cb[3] + REC_BYTES * i, 16 * cb[3] + REC_BYTES * (i + 1))
            out_.append((rec, uavs[SLOT["ids"]].word(k, cb[4] + i)))
        return out_
    b, c = recs(1), recs(2)
    if sorted(b) == sorted(c):
        return done("PASS_SORTED", f"records {r1 - r0} leaves {l1 - l0}")
    ok, note = float_records(b, c, out)
    return done("PASS_FLOAT_OPSCALE", f"records {r1 - r0} leaves {l1 - l0}") if ok else done("FAIL", f"records differ ({note})")


# Registered per-level constants (TRK49-T1-T2-GATE-ANALYSIS.md section 5b, derived from the code forms, safety factor 2):
# one composition step of a rotation entry is a 3-term dot product, 3 roundings fused (mul + 2 fma) vs 5 unfused (3 mul +
# 2 add); each <= 0.5 ulp of a partial sum <= the row 2-norm <= sqrt(3) * max|entry| (<= 2 ulp(scale)): worst case
# (3 + 5) * 0.5 * 2 = 8 ulp(scale). A translation is a 4-term sum (3 products + the parent translation), 4 vs 6 roundings,
# partial sums <= 4.5 S_t (<= 8 ulp(S_t)): (4 + 6) * 0.5 * 8 = 40 ulp(S_t). Registered = 2 x worst case, per depth level.
C_ROT, C_TRN = 16, 80


def _f32ulp(x):
    """spacing of float32 at |x| (2^(e-23) for |x| in [2^e, 2^(e+1)); the smallest normal spacing below)"""
    x = abs(x)
    return 2.0 ** (max(math.frexp(x)[1] - 1, -126) - 23) if x else 2.0 ** -149


def _assign(vb, vc, cost):
    """minimum-cost pairing of two equal-size lists (exhaustive up to 7, greedy above); the identity for size 1"""
    n = len(vb)
    if n == 1:
        return [(vb[0], vc[0])]
    if n <= 7:
        best = min(itertools.permutations(range(n)), key=lambda p: sum(cost(vb[i], vc[p[i]]) for i in range(n)))
        return [(vb[i], vc[best[i]]) for i in range(n)]
    rem, out_ = list(vc), []
    for fb in vb:
        k = min(range(len(rem)), key=lambda i: cost(fb, rem[i]))
        out_.append((fb, rem.pop(k)))
    return out_


def float_records(b, c, out):
    """Rule 5 float bound, operand scale (TRK49-T1-T2-GATE-ANALYSIS.md section 5, registered before the next run).
    Records keyed by (id word, integer words 0..3) must pair (exact key; a group > 1 by minimum-cost assignment, counted).
    The 12 float words are a float3x4 (rows r = words 4+4r..7+4r: cols 0..2 rotation, col 3 translation). Each differing
    word: same class, and |b - c| <= C * d * ulp(scale) (a sign difference counts only above that bound) (C_ROT 16 for cols 0..2, C_TRN 80 for col 3) with d = max(1, word2 >> 16) (composition depth) and
    scale = max(1, max |rotation entries of that row in b and c|) for cols 0..2, S_t = max |translation| over all records
    of b and c for col 3. The relative-1e-4 count of the PASS_FLOAT bound is printed for information only."""
    def group(rows):
        gr = collections.defaultdict(list)
        for rec, ident in rows:
            w = struct.unpack("<16I", rec)
            gr[(ident,) + tuple(w[j] for j in REC_INTS)].append(tuple(w[j] for j in REC_FLOATS))
        return gr
    gb, gc = group(b), group(c)
    if {k: len(v) for k, v in gb.items()} != {k: len(v) for k, v in gc.items()}:
        print("TRAV_GATE_FLOAT_DIST not computed (an id or integer word differs)", file=out)
        return False, "id or integer word differs"
    fv = lambda u: g._f(u) if g._fclass(u) == "num" else 0.0
    s_t = max([abs(fv(f[4 * r + 3])) for gr in (gb, gc) for v in gr.values() for f in v for r in range(3)] or [0.0])
    cost = lambda fb, fc: sum(abs(fv(x) - fv(y)) for x, y in zip(fb, fc))
    bad, rel_info, ulps, scaled = collections.Counter(), collections.Counter(), collections.defaultdict(list), []
    multi = 0
    for k, vb in gb.items():
        if len(vb) > 1:
            multi += 1
        depth = max(1, k[3] >> 16)
        for fb, fc in _assign(sorted(vb), sorted(gc[k]), cost):
            for j, (x, y) in enumerate(zip(fb, fc)):
                if x == y:
                    continue
                w = REC_FLOATS[j]
                cx, cy = g._fclass(x), g._fclass(y)
                if cx != cy or "nan" in (cx, cy) or "inf" in (cx, cy):
                    bad[f"w{w} class"] += 1
                    continue
                a, d = g._f(x), g._f(y)
                row, col = divmod(j, 4)
                if col < 3:
                    scale = max([1.0] + [abs(fv(f[4 * row + q])) for f in (fb, fc) for q in range(3)])
                else:
                    scale = s_t
                e = abs(a - d) / _f32ulp(scale)
                bound = (C_ROT if col < 3 else C_TRN) * depth
                if cx == "num" and (a < 0) != (d < 0) and e > bound:
                    bad[f"w{w} sign"] += 1
                    continue
                scaled.append(e)
                ulps[w].append(g._ulp(x, y))
                if abs(a - d) / max(abs(a), abs(d), g.FLOAT_ABS_FLOOR) > g.FLOAT_REL:
                    rel_info[f"w{w}"] += 1
                if e > bound:
                    bad[f"w{w} opscale"] += 1
    scaled.sort()
    q = lambda p: scaled[min(len(scaled) - 1, int(p * len(scaled)))] if scaled else 0
    print(f"TRAV_GATE_FLOAT_DIST {' '.join(f'w{w} n{len(u)} ulpmax {max(u)}' for w, u in sorted(ulps.items()))}"
          f"{' OUTSIDE ' + ','.join(f'{k}x{n}' for k, n in sorted(bad.items())) if bad else ''}", file=out)
    print(f"TRAV_GATE_OPSCALE S_t {s_t:.6g} ulps-of-operand-scale p50 {q(.5):.2f} p99 {q(.99):.2f} max {q(1):.2f} "
          f"key-groups>1 {multi} rel>1e-4 (info) {sum(rel_info.values())}", file=out)
    return not bad, ",".join(sorted(bad))


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--dump", help="the run's UMD log (measure-d3d12-launch, measure-d3d12-present)")
    ap.add_argument("--launch-pos", type=int, help="the launch position the BEFORE names")
    ap.add_argument("--params-slot", type=int, default=1)
    ap.add_argument("--instrument", metavar="TRIPS,ENTRIES",
                    help="MT0 arm: cb5-relative words of the trip / entry counters (MT0 traversal: 16,17; needs cb5 = 0)")
    ap.add_argument("--free-words", metavar="W,W", help="uninstrumented file: prove these cb5-relative flags words untouched")
    a = ap.parse_args(argv)
    iw = dict(zip(("trips", "entries"), map(int, a.instrument.split(",")))) if a.instrument else None
    fw = [int(x) for x in a.free_words.split(",")] if a.free_words else None
    return 0 if verdict(a.file, a.dump, a.launch_pos, a.params_slot, instrument_words=iw,
                        free=fw).startswith("PASS") else 1


if __name__ == "__main__":
    sys.exit(main())
