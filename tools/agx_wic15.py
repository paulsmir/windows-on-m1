#!/usr/bin/env python3
"""GPU-line decoder for WIC1 work-item captures (macOS 15.7.8 path B, trace_macos15_workitems.py) and for our own
receipt-only dumps written in the same WIC1 format. Layout-independent by design: the 15.7.8 CommandQueueInfo and work
item layouts are unknown, so everything below is either read from the v15 ring message (R, EXP2965 rings) or derived
without trusting offsets.

Known (R, EXP2965 agxring-scene-ch01..12 under v4c's v15 table):
  ring message (0x18 bytes): u64 0 | u64 cmdqueue VA @+8 | u32 pipe type @+0x10 (0 TA, 1 3D, 2 compute) |
                             u32 queue << 16 | seq16 @+0x14
  rings 1..12 = groups TA/3D/CL (group = (ring-1)//3); doorbell = pipe | group << 2; GravityMark = group 2 (rings 7/8/9,
  kicks 0x08 TA and 0x0a CL; the 3D ring is fed without a 3D kick); compositor = group 0 (kick 0x00).

Derived per capture:
  roles       ring -> TA / 3D / CL by majority pipe type of its messages (cross-checked with (ring-1) % 3)
  pairs       TA item <-> 3D item of the same render: the 3D item within +-PAIR_WINDOW_US with the largest shared set of
              firmware-object pointers (render context, buffer manager, scene objects), nearest in time on a tie
  positions   frame = TA kicks (0x08) separated by gaps > FRAME_GAP_US; a TA item gets the ordinal of the newest TA kick at or
              before its capture time; ordinals 0..4 of a 5-TA frame are labelled R1 R3 R5 R7 e17 (Apple encoder order,
              EXP2915: 5 vertex kicks per frame), 0..3 of a 4-TA frame (ours) R1 R3 R5 R7, otherwise pos<k>
  microseq    a SUB blob whose u32 words parse as AGX microsequence op headers (opcode = low 6 bits of the low byte, Asahi
              fw/microseq.rs + m1n1 microsequence.py op set); the op list is reported per item
  stable      per position, the non-pointer non-zero u32 values that are identical in every item of that position
              (configuration words: core masks, utile/ppp config, sizes); diff = values present on one side only,
              offset-free because the two layouts differ
Usage:
  agx_wic15.py MACOS.wic [--ours OURS.wic] [--json out.json]
"""
import argparse
import collections
import json
import struct
import sys

REC = struct.Struct("<4sHHIQQI")
K_LO, K_HI = 0xffffffa0_00000000, 0xffffffaf_ffffffff
PIPES = {0: "TA", 1: "3D", 2: "CL"}
FRAME_GAP_US = 4000
PAIR_WINDOW_US = 50000
PAIR_NEAR_US = 2000
APPLE5 = ("R1", "R3", "R5", "R7", "e17")
# opcode -> name (Asahi fw/microseq.rs OpCode; m1n1 fw/agx/microsequence.py magics)
OPS = {0x01: "WaitForIdle", 0x02: "WaitForIdle2", 0x18: "RetireStamp", 0x19: "Timestamp", 0x22: "StartVertex",
       0x23: "FinalizeVertex", 0x24: "StartFragment", 0x25: "FinalizeFragment", 0x26: "StartBlit", 0x27: "FinalizeBlit",
       0x29: "StartCompute", 0x2a: "FinalizeCompute", 0x2b: "Jump"}
# small-integer opcodes of m1n1's parser (0x03, 0x0e-0x11, 0x16, 0x17, 0x1f, 0x2c) are left out: as bare words they are
# indistinguishable from counts, so the scan would report noise


RANGES = [(K_LO, K_HI)]   # firmware-object VA ranges; a WIC1 header may replace them ("va_ranges": [[lo, hi], ...]),
                          # as our dump does (render template objects at 0x15_0380_0000, apple_agx_render_template.h)


MIN_VA = 1 << 32   # no firmware object lives below 4 GiB on either side; EXP2987's dump carried a queue object at GpuVa 0
                   # (range 0..), which made small integers look like pointers (KMD fix: render_wic_dump.h skips such objects)


def kva(v):
    return v >= MIN_VA and any(lo <= v <= hi for lo, hi in RANGES)


def set_ranges(hdr):
    global RANGES
    RANGES = [tuple(int(x, 0) if isinstance(x, str) else x for x in r) for r in hdr.get("va_ranges", [])] or [(K_LO, K_HI)]


def read(path):
    with open(path, "rb") as fh:
        b = fh.read()
    if b[:4] != b"WIC1":
        raise ValueError("not a WIC1 file")
    ver, jl, _flags = struct.unpack_from("<III", b, 4)
    hdr = json.loads(b[16:16 + jl])
    hdr["_file_version"] = ver
    o, recs = 16 + jl, []
    while o + REC.size <= len(b):
        kind, ring, fl, item, t_us, va, n = REC.unpack_from(b, o)
        o += REC.size
        data = b[o:o + n]
        o += n
        if len(data) != n:
            raise ValueError(f"truncated record at {o:#x}")
        recs.append({"kind": kind.decode().strip(), "ring": ring, "flags": fl, "item": item, "t_us": t_us, "va": va,
                     "data": data})
    return hdr, recs


def decode_msg_v15(data):
    if len(data) < 0x18:
        return None
    z, cq, pipe, qs = struct.unpack_from("<QQII", data, 0)
    return {"zero": z, "cq": cq, "pipe": pipe, "queue": qs >> 16, "seq": qs & 0xffff}


def decode_msg_v13(data):
    """Our G13 V13_5 run message (apple_agx_g13_codec.c AppleAgxG13EncodeRunCommand): queue type @0, cmdqueue @4,
    head @12, event @16, new_queue @20, timestamp @24."""
    if len(data) < 0x30:
        return None
    pipe, cq, head, event, new = struct.unpack_from("<IQIII", data, 0)
    return {"zero": 0, "cq": cq, "pipe": pipe, "queue": None, "seq": head, "event": event, "new_queue": new}


def decode_msg(hdr, data):
    return decode_msg_v13(data) if hdr.get("msg_layout") == "v13" else decode_msg_v15(data)


def kicks(recs):
    out = []
    for r in recs:
        if r["kind"] == "KSEQ":
            d = r["data"]
            out += [struct.unpack_from("<IB", d, i) for i in range(0, len(d) - 4, 5)]
    return sorted(out)


def groups(recs):
    g = collections.OrderedDict()
    for r in recs:
        if r["kind"] not in ("KSEQ",):
            g.setdefault((r["ring"], r["item"]), []).append(r)
    return g


def words(blob, size=4):
    fmt = "<I" if size == 4 else "<Q"
    return [struct.unpack_from(fmt, blob, o)[0] for o in range(0, len(blob) - size + 1, size)]


def pointers(blob):
    return {v for v in words(blob, 8) if kva(v)}


def microseq_ops(blob, limit=0x200):
    """Op list if the blob looks like a microsequence: >= 3 known op headers, at least one Start*; else None."""
    ops = []
    for o, w in enumerate(words(blob[:limit])):
        code = w & 0x3f
        # headers are small constants: opcode in the low byte, args only in a few high bits (RetireStamp 0x40000000,
        # Timestamp 1 << 31, WaitForIdle pipe << 8 with pipe 1 / 1 << 8 / 1 << 15)
        if code in OPS and w in (code, code | 0x40000000, code | 0x80000000, code | 0x100, code | 0x10000,
                                 code | 0x800000):
            ops.append((o * 4, OPS[code]))
    names = [n for _, n in ops]
    paired = any(n.startswith("Start") and ("Finalize" + n[5:]) in names[i + 1:] for i, n in enumerate(names))
    return ops if len(ops) >= 3 and paired else None


def roles(hdr, items):
    votes = collections.defaultdict(collections.Counter)
    for (ring, _), grp in items.items():
        for r in grp:
            if r["kind"] == "MSG":
                m = decode_msg(hdr, r["data"])
                if m:
                    votes[ring][m["pipe"]] += 1
    out = {}
    for ring, c in votes.items():
        pipe = c.most_common(1)[0][0]
        out[ring] = {"role": PIPES.get(pipe, f"pipe{pipe}"), "group": (ring - 1) // 3 if ring >= 1 else None,
                     "index_agrees": ring >= 1 and (ring - 1) % 3 == pipe, "messages": sum(c.values())}
    return out


def item_view(hdr, grp):
    wi = next((r for r in grp if r["kind"] == "WI" and r["va"] >= MIN_VA), None)
    subs = [r for r in grp if r["kind"] == "SUB" and r["va"] >= MIN_VA]
    msg = next((decode_msg(hdr, r["data"]) for r in grp if r["kind"] == "MSG"), None)
    ptrs = pointers(wi["data"]) if wi else set()
    for s in subs:
        ptrs |= pointers(s["data"])
    # EXP2992: only pointees can be microsequences (a work item's own bytes may embed an unrelated compute sidecar
    # microsequence, the TA-ring barrier); scan each pointee at full length (the KMD captures them up to 0x800)
    seqs = [m for m in (microseq_ops(s["data"], limit=len(s["data"])) for s in subs) if m]
    vals = {w for w in words(wi["data"]) if w and not kva(w)} if wi else set()
    return {"t_us": grp[0]["t_us"], "msg": msg, "wi_va": wi["va"] if wi else None, "ptrs": ptrs, "microseqs": seqs,
            "microseq": seqs[0] if seqs else None, "values": vals}


ROLE_PAIR = {"TA": "Vertex", "3D": "Fragment", "CL": "Compute"}


def role_microseq(view, role):
    """The item's microsequence of its own pipe: TA a StartVertex..FinalizeVertex pair, 3D StartFragment..
    FinalizeFragment, CL StartCompute..FinalizeCompute (EXP2987: a compute sequence must not count as render)."""
    kind = ROLE_PAIR.get(role)
    for seq in view["microseqs"]:
        names = [n for _, n in seq]
        if kind and "Start" + kind in names and "Finalize" + kind in names[names.index("Start" + kind) + 1:]:
            return seq
    return None


def frames(kk, kick=0x08, period=None):
    """[(t_us, ordinal, frame_size, frame_id)] for every TA kick.
    Apple (period None): frames are TA-kick bursts separated by gaps > FRAME_GAP_US (EXP2915: macOS submits a frame in
    a burst). Ours (period P, header frame_period): GPU-bound back-to-back frames have no gap, so the frame is P
    consecutive TA kicks and the phase is the one whose preceding gap is the largest (median): the gap before R1 holds
    the frame-first compute C0, the longest job of the frame."""
    ts = [t for t, k in kk if k == kick]
    if period:
        if len(ts) < 2 * period:
            return []
        gaps = [ts[i] - ts[i - 1] for i in range(1, len(ts))]
        med = lambda v: sorted(v)[len(v) // 2] if v else 0
        phase = max(range(period), key=lambda ph: med([gaps[i - 1] for i in range(1, len(ts)) if i % period == ph]))
        return [(t, (i - phase) % period, period, (i - phase) // period) for i, t in enumerate(ts) if i >= phase]
    out, cur, fid = [], [], 0
    for t in ts:
        if cur and t - cur[-1] > FRAME_GAP_US:
            out += [(x, i, len(cur), fid) for i, x in enumerate(cur)]
            cur, fid = [], fid + 1
        cur.append(t)
    out += [(x, i, len(cur), fid) for i, x in enumerate(cur)]
    return out


def label(ordinal, size):
    """Apple frames carry 5 TA jobs (R1 R3 R5 R7 e17, EXP2915); ours carry 4 renders (CRCRCRCR: R1 R3 R5 R7)."""
    if size in (4, 5):
        return APPLE5[ordinal]
    return f"pos{ordinal}"


def analyse(hdr, recs):
    set_ranges(hdr)
    items = groups(recs)
    rl = roles(hdr, items)
    views = {k: item_view(hdr, g) for k, g in items.items()}
    fr = frames(kicks(recs), hdr.get("ta_kick", 0x08), hdr.get("frame_period"))
    ft = [x[0] for x in fr]
    ta = [(k, v) for k, v in views.items() if rl.get(k[0], {}).get("role") == "TA"]
    d3 = [(k, v) for k, v in views.items() if rl.get(k[0], {}).get("role") == "3D"]
    cl = [(k, v) for k, v in views.items() if rl.get(k[0], {}).get("role") == "CL"]
    pos, fid = {}, {}
    for k, v in ta:
        i = max((j for j, t in enumerate(ft) if t <= v["t_us"]), default=None)
        pos[k] = label(fr[i][1], fr[i][2]) if i is not None else "unframed"
        if i is not None:
            fid[k] = fr[i][3]
    # compute items: the position of the render they precede (frame C0 R1 C2 R3 C4 R5 C6 R7; Apple's several compute
    # encoders per gap share one label)
    for k, v in cl:
        j = min((j for j, t in enumerate(ft) if t >= v["t_us"]), default=None)
        if j is not None:
            o = fr[j][1]
            pos[k] = f"C{2 * o}" if fr[j][2] in (4, 5) else f"Cpos{o}"
    pairs, used = [], set()
    for k, v in sorted(ta, key=lambda kv: kv[1]["t_us"]):
        # either order (our KMD publishes the 3D run message ~0.7 ms before the TA one, EXP2987). First the nearest 3D
        # item within PAIR_NEAR_US (one job's two publishes); else the most shared firmware-object pointers within
        # PAIR_WINDOW_US, nearest in time on a tie (shared pointers alone are too few: R3 shares none, EXP2987)
        near = [(abs(v3["t_us"] - v["t_us"]), k3) for k3, v3 in d3
                if k3 not in used and abs(v3["t_us"] - v["t_us"]) <= PAIR_NEAR_US]
        best, score = (min(near)[1], len(v["ptrs"] & views[min(near)[1]]["ptrs"])) if near else (None, 0)
        bdt = None
        for k3, v3 in ([] if near else d3):
            dt = abs(v3["t_us"] - v["t_us"])
            if k3 in used or dt > PAIR_WINDOW_US:
                continue
            sc = len(v["ptrs"] & v3["ptrs"])
            if sc > score or (sc == score and sc > 0 and bdt is not None and dt < bdt):
                best, score, bdt = k3, sc, dt
        if best is not None:
            used.add(best)
            pos[best] = pos[k]
        pairs.append((k, best, score))
    stable = {}
    for p in sorted(set(pos.values())):
        for role in ("TA", "3D", "CL"):
            vs = [views[k]["values"] for k in pos if pos[k] == p and rl[k[0]]["role"] == role]
            if vs:
                stable[(p, role)] = set.intersection(*vs) if len(vs) > 1 else vs[0]
    ms = collections.Counter()
    ms_frames = collections.defaultdict(set)   # (position, role) -> frame ids whose item carries a microsequence
    for k, v in views.items():
        seq = role_microseq(v, rl[k[0]]["role"])
        if seq:
            ms[(pos.get(k, "?"), rl[k[0]]["role"], tuple(n for _, n in seq))] += 1
            f = fid.get(k)
            if f is None and k in pos:   # a 3D item takes its TA partner's frame
                f = next((fid.get(ta) for ta, b, _ in pairs if b == k), None)
            if f is not None:
                ms_frames[(pos.get(k), rl[k[0]]["role"])].add(f)
    low_subs = sum(1 for r in recs if r["kind"] == "SUB" and r["va"] < MIN_VA)
    # complete frames: R1 R3 R5 R7 each present as a TA item paired with a 3D item (the WICDUMP pass criterion)
    have = collections.defaultdict(set)
    for k, b, _ in pairs:
        if b is not None and k in fid:
            have[fid[k]].add(pos[k])
    complete = sum(1 for f in have.values() if {"R1", "R3", "R5", "R7"} <= f)
    return {"roles": rl, "positions": pos, "pairs": pairs, "stable": stable, "microseq": ms,
            "frames": sum(1 for x in fr if x[1] == 0), "complete_frames": complete,
            "ms_frames": {k: len(v) for k, v in ms_frames.items()}, "low_subs": low_subs}


CHECK_FRAMES = 32


def check(a, out=sys.stdout):
    """WICDUMP pass predicates (architect 2026-11-27, fixed before the re-dump boot): complete R1-R7 TA+3D frames >= 32;
    render microsequence (a Start*/Finalize* pair, microseq_ops) for R5 and R7, TA and 3D, in >= 32 frames each; 0 SUB
    records resolved below 4 GiB. Returns True when all hold."""
    ok = a["complete_frames"] >= CHECK_FRAMES
    print(f"WIC_CHECK complete_frames {a['complete_frames']} (need >= {CHECK_FRAMES}) {'OK' if ok else 'FAIL'}", file=out)
    for p in ("R5", "R7"):
        for role in ("TA", "3D"):
            n = a["ms_frames"].get((p, role), 0)
            good = n >= CHECK_FRAMES
            ok &= good
            print(f"WIC_CHECK render_microseq {p} {role} frames {n} (need >= {CHECK_FRAMES}) {'OK' if good else 'FAIL'}", file=out)
    good = a["low_subs"] == 0
    ok &= good
    print(f"WIC_CHECK low_subs {a['low_subs']} (need 0) {'OK' if good else 'FAIL'}", file=out)
    print(f"WIC_CHECK_VERDICT {'PASS' if ok else 'FAIL'}", file=out)
    return ok


def report(a, ours=None, out=sys.stdout):
    for ring, r in sorted(a["roles"].items()):
        print(f"ring {ring}: {r['role']} group {r['group']} index_agrees={r['index_agrees']} messages={r['messages']}",
              file=out)
    paired = sum(1 for _, b, _ in a["pairs"] if b is not None)
    print(f"frames {a['frames']} ta_items {len(a['pairs'])} paired_with_3d {paired} "
          f"complete_frames {a['complete_frames']}", file=out)
    for (p, role, seq), n in sorted(a["microseq"].items()):
        print(f"microseq {p} {role} x{n}: {' '.join(seq)}", file=out)
    if ours is not None:
        for key in sorted(set(a["stable"]) | set(ours["stable"])):
            m, o = a["stable"].get(key, set()), ours["stable"].get(key, set())
            print(f"WIC_DIFF {key[0]} {key[1]} macos_only={sorted(hex(x) for x in m - o)[:24]} "
                  f"ours_only={sorted(hex(x) for x in o - m)[:24]} common={len(m & o)}", file=out)
        for p in ("R5", "R7"):
            for role in ("TA", "3D"):
                mm = [s for (pp, rr, s) in a["microseq"] if pp == p and rr == role]
                oo = [s for (pp, rr, s) in ours["microseq"] if pp == p and rr == role]
                if mm or oo:
                    print(f"WIC_MICROSEQ {p} {role} macos={len(mm[0]) if mm else '-'} ops ours={len(oo[0]) if oo else '-'} "
                          f"ops same={bool(mm and oo and mm[0] == oo[0])}", file=out)


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("macos")
    ap.add_argument("--ours")
    ap.add_argument("--json")
    ap.add_argument("--check", action="store_true", help="WICDUMP pass predicates; exit 1 on FAIL")
    a = ap.parse_args(argv)
    am = analyse(*read(a.macos))
    ao = analyse(*read(a.ours)) if a.ours else None
    report(am, ao)
    if a.check and not check(am):
        return 1
    if a.json:
        json.dump({"roles": am["roles"], "positions": {f"{k[0]}:{k[1]}": v for k, v in am["positions"].items()},
                   "microseq": [[list(k), n] for k, n in am["microseq"].items()]}, open(a.json, "w"), indent=1)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
