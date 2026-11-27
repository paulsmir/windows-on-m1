#!/usr/bin/env python3
"""Field-by-field diff of render work items (TA / 3D) and their microsequence ops between two WIC1 captures whose
firmware layouts differ (ours: 13.5, V13_5 G13; macOS 15.7.8 path B).

Method (offset-free on the 15.7.8 side):
  1. The 13.5 field map comes from m1n1's construct definitions (cmdqueue.py WorkCommandTA / WorkCommand3D and
     microsequence.py Start/Finalize/Timestamp ops), flattened to (offset, size, name) by fieldmap(); it is cached as
     JSON so the diff itself does not need construct.
  2. Items of each side become columns: the u32 at word k over every captured item of that role. A column is Z (all
     zero), C (one non-zero value), P (pointer-shaped: kernel half or a 0x1x_xxxx_xxxx GPU VA) or V (varies).
  3. The two column sequences are aligned by a global alignment (Needleman-Wunsch) whose scores reward equal constants
     and equal classes; gaps are words present on one side only (layout inserts / removals).
  4. Every 13.5 field is then reported with its mapped 15.7.8 offset and both value sets, tagged
       SAME      identical value sets
       ADDR      both pointer-valued, different addresses (allocation, scene)
       PRESENCE  zero on one side, non-zero on the other
       VALUE     non-pointer values differ; 'const' when each side has one value, 'varies' otherwise
       LAYOUT    the field has no aligned 15.7.8 words
     plus the 15.7.8 words aligned to no 13.5 field (INSERT).
Microsequences: each side's sequence is split at the op headers of its firmware's op table (OPS_V13 / OPS_V15,
EXP3005 decode), ops are matched by name and order, and each op is aligned and diffed like a work item.
The tool prints classes only; it makes no claim about what an unknown field controls.
Usage:
  agx_wic_fielddiff.py --fieldmap MAP.json APPLE.wic OURS.wic [--key-ta X,Y] [--out report.txt]
  agx_wic_fielddiff.py --make-fieldmap MAP.json --m1n1 PROXYCLIENT_DIR      (needs construct)
"""
import argparse
import collections
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import agx_wic15 as w  # noqa: E402

# microsequence op tables: name -> (opcode, header variants). 13.5 from m1n1 microsequence.py; 15.7.8 from the EXP3005
# decode (StartVertex 0x05 ... RetireStamp 0x40000002, GPU-line confirmation 2026-11-27)
OPS_V13 = {"StartTA": 0x22, "FinalizeTA": 0x23, "Start3D": 0x24, "Finalize3D": 0x25, "Timestamp": 0x19,
           "Retire": 0x18}
OPS_V15 = {"StartTA": 0x05, "FinalizeTA": 0x06, "Start3D": 0x07, "Finalize3D": 0x08, "Timestamp": 0x03,
           "Retire": 0x02}
SEQ = {"TA": ("StartTA", "Timestamp", "Timestamp", "FinalizeTA", "Retire"),
       "3D": ("Start3D", "Timestamp", "Timestamp", "Finalize3D", "Retire")}
FIELDMAP_CLASSES = {"TA": "WorkCommandTA", "3D": "WorkCommand3D", "StartTA": "StartTACmd",
                    "FinalizeTA": "FinalizeTACmd", "Start3D": "Start3DCmd", "Finalize3D": "Finalize3DCmd",
                    "Timestamp": "TimestampCmd", "CL": "WorkCommandCP", "StartCompute": "StartComputeCmd",
                    "FinalizeCompute": "FinalizeComputeCmd"}


# ---------------------------------------------------------------- field map (m1n1 construct -> flat JSON)
def fieldmap(m1n1_dir, fwver="V13_5", gpu="G13"):
    os.environ["AGX_FWVER"], os.environ["AGX_GPU"] = fwver, gpu
    sys.path.insert(0, m1n1_dir)
    import construct as C
    from m1n1.constructutils import Ver, ConstructClass
    from m1n1.fw.agx import cmdqueue as cq
    from m1n1.fw.agx import microsequence as ms

    def walk(sc, off, prefix, out):
        if isinstance(sc, type) and issubclass(sc, ConstructClass):
            return walk(sc.subcon, off, prefix, out)
        if isinstance(sc, Ver):
            return walk(sc.subcon, off, prefix, out) if sc.vcheck(Ver._version) else 0
        if isinstance(sc, C.Renamed):
            return walk(sc.subcon, off, f"{prefix}.{sc.name}" if prefix else sc.name, out)
        if isinstance(sc, C.Struct):
            n = 0
            for s in sc.subcons:
                n += walk(s, off + n, prefix, out)
            return n
        if type(sc).__name__ in ("ROPointer", "Tell", "Computed"):
            return 0
        sz = sc.sizeof()
        if isinstance(sc, C.Array) or not hasattr(sc, "subcon") or type(sc).__name__ in (
                "Hex", "Const", "Default", "HexDump", "Padded", "Bytes", "FormatField", "Dec"):
            if hasattr(sc, "subcon") and type(sc).__name__ in ("Hex", "Default", "Dec") and \
                    isinstance(sc.subcon, (C.Struct, C.Renamed)):
                return walk(sc.subcon, off, prefix, out)
            out.append([off, sz, prefix])
            return sz
        return walk(sc.subcon, off, prefix, out)

    mods = {"WorkCommandTA": cq, "WorkCommand3D": cq, "WorkCommandCP": cq}
    res = {"fwver": fwver, "gpu": gpu, "source": "m1n1 proxyclient m1n1/fw/agx cmdqueue.py + microsequence.py"}
    for key, cls in FIELDMAP_CLASSES.items():
        out = []
        size = walk(getattr(mods.get(cls, ms), cls), 0, "", out)
        res[key] = {"class": cls, "size": size, "fields": out}
    return res


# ---------------------------------------------------------------- column model
K_HI = 0xffffffa0


def is_ptr64(v):
    hi = (v >> 32) & 0xffffffff
    if hi == K_HI and v & 0xffffffff:
        return True
    va = v & 0x0000ffffffffffff
    # GPU VA 0x1x_xxxx_xxxx; the low word must not be a small count, or a (counter, 0x10..0xff config word) pair
    # would read as a pointer
    return 0x10_0000_0000 <= va < 0x100_0000_0000 and (v & 0xffffffff) >= 0x10000


def column_class(vals):
    s = set(vals)
    if s == {0}:
        return ("Z", None)
    if len(s) == 1:
        return ("C", next(iter(s)))
    return ("V", None)


def columns(blobs, size, roles=None):
    """roles: optional per-blob function word_index -> role string of the 64-bit value at that word (pointer target)."""
    n = size // 4
    cols = []
    for k in range(n):
        vals = [struct.unpack_from("<I", b, 4 * k)[0] for b in blobs if len(b) >= 4 * k + 4]
        cls, v = column_class(vals)
        cols.append({"cls": cls, "v": v, "vals": vals})
    # pointer shape on 8-byte pairs (both orientations, 4-aligned: the work items carry pointers at 4 mod 8)
    for k in range(n - 1):
        pv = [(hi << 32) | lo for lo, hi in zip(cols[k]["vals"], cols[k + 1]["vals"])]
        if pv and all(x == 0 or is_ptr64(x) for x in pv) and any(pv):
            cols[k]["ptr"] = cols[k + 1]["ptrhi"] = True
    if roles:
        for k in range(n - 1):
            if not cols[k].get("ptr"):
                continue
            rs = collections.Counter(r for r in (f(k) for f in roles) if r)
            if rs:
                r, c = rs.most_common(1)[0]
                if c * 5 >= 4 * len(roles):
                    cols[k]["role"] = r
    return cols


def score(a, b):
    ca, cb = a["cls"], b["cls"]
    if ca == "Z" and cb == "Z":
        return 1.0
    if a.get("ptr") and b.get("ptr"):
        ra, rb = a.get("role"), b.get("role")
        if ra and rb:
            return 8.0 if ra == rb else -2.0
        return 3.0
    if a.get("ptrhi") and b.get("ptrhi"):
        return 3.0 if a["v"] == b["v"] else 1.5
    pa, pb = bool(a.get("ptr") or a.get("ptrhi")), bool(b.get("ptr") or b.get("ptrhi"))
    if pa != pb and "Z" not in (ca, cb):
        return -2.0
    if ca == "C" and cb == "C":
        return 4.0 if a["v"] == b["v"] else -0.5
    if ca == "V" and cb == "V":
        return 1.5
    if "Z" in (ca, cb):
        return -1.0
    return 0.0


GAP = -1.5


def align(ca, cb):
    """Global alignment of column lists; returns list of (i or None, j or None)."""
    n, m = len(ca), len(cb)
    s = [[0.0] * (m + 1) for _ in range(n + 1)]
    t = [[0] * (m + 1) for _ in range(n + 1)]
    for i in range(1, n + 1):
        s[i][0], t[i][0] = i * GAP, 1
    for j in range(1, m + 1):
        s[0][j], t[0][j] = j * GAP, 2
    for i in range(1, n + 1):
        si, si1, ti = s[i], s[i - 1], t[i]
        for j in range(1, m + 1):
            d = si1[j - 1] + score(ca[i - 1], cb[j - 1])
            u = si1[j] + GAP
            l = si[j - 1] + GAP
            if d >= u and d >= l:
                si[j], ti[j] = d, 0
            elif u >= l:
                si[j], ti[j] = u, 1
            else:
                si[j], ti[j] = l, 2
    out, i, j = [], n, m
    while i or j:
        k = t[i][j]
        if i and j and k == 0:
            out.append((i - 1, j - 1)); i, j = i - 1, j - 1
        elif i and (k == 1 or not j):
            out.append((i - 1, None)); i -= 1
        else:
            out.append((None, j - 1)); j -= 1
    return out[::-1]


# ---------------------------------------------------------------- field diff
def field_values(blobs, off, size):
    out = []
    for b in blobs:
        if len(b) < off + size:
            continue
        if size == 8:
            out.append(struct.unpack_from("<Q", b, off)[0])
        elif size == 4:
            out.append(struct.unpack_from("<I", b, off)[0])
        elif size == 2:
            out.append(struct.unpack_from("<H", b, off)[0])
        elif size == 1:
            out.append(b[off])
        else:
            out.append(b[off:off + size].hex())
    return out


def classify(va, vo, size):
    sa, so = set(va), set(vo)
    if not sa or not so:
        return "NODATA", ""
    if sa == so:
        return "SAME", ""
    if size in (4, 8) or isinstance(next(iter(sa)), int):
        nz = lambda s: {x for x in s if x}
        za, zo = not nz(sa), not nz(so)
        if za != zo:
            return "PRESENCE", "ours_zero" if zo else "apple_zero"
        if size == 8 and all(is_ptr64(x) for x in nz(sa) | nz(so)):
            return "ADDR", ""
    return "VALUE", "const" if len(sa) == 1 and len(so) == 1 else "varies"


def fmt_set(vals, size, limit=4):
    c = collections.Counter(vals)
    items = [f"{k:#x}" if isinstance(k, int) else k[:32] for k, _ in c.most_common(limit)]
    return "{" + ",".join(items) + ("" if len(c) <= limit else f",+{len(c) - limit}") + f"}}n{len(vals)}"


def diff_struct(name, fmap_entry, blobs_a, blobs_o, size_a, out, roles_a=None, roles_o=None):
    size_o = fmap_entry["size"]
    ca, co = columns(blobs_a, size_a, roles_a), columns(blobs_o, size_o, roles_o)
    al = align(ca, co)
    o2a = {j: i for i, j in al if j is not None and i is not None}
    rows = []
    covered_a = set()
    for off, size, fname in fmap_entry["fields"]:
        wo = list(range(off // 4, (off + size + 3) // 4))
        wa = [o2a.get(k) for k in wo]
        if off % 4:
            # byte-granular field: map through the containing word
            base = o2a.get(off // 4)
            aoff = base * 4 + off % 4 if base is not None else None
        else:
            aoff = wa[0] * 4 if wa and wa[0] is not None else None
        # contiguous: every word lands at aoff + 4t, or on an apple word the alignment left unpaired (a tie between
        # equal-class columns can put a gap inside a pointer pair)
        gaps_a = {i for i, j in al if j is None}
        contiguous = aoff is not None and all(
            x == aoff // 4 + t or (x is None and aoff // 4 + t in gaps_a) or
            (x is not None and aoff // 4 + t in gaps_a) for t, x in enumerate(wa))
        vo = field_values(blobs_o, off, size)
        if aoff is None or not contiguous:
            rows.append((fname, off, None, size, "LAYOUT", "", fmt_set(vo, size), ""))
            continue
        covered_a.update(range(aoff // 4, (aoff + size + 3) // 4))
        va = field_values(blobs_a, aoff, size)
        tag, sub = classify(va, vo, size)
        rows.append((fname, off, aoff, size, tag, sub, fmt_set(vo, size), fmt_set(va, size)))
        if tag == "ADDR" and size == 8:
            ra, ro = ca[aoff // 4].get("role"), co[off // 4].get("role")
            if ra or ro:
                r = rows.pop()
                rows.append(r[:4] + ("ADDR" if ra == ro else "TARGET", f"role ours={ro} apple={ra}") + r[6:])
    inserts = []
    run = []
    for i, j in al:
        if i is not None and j is None and i not in covered_a:
            run.append(i)
        elif run:
            inserts.append(run); run = []
    if run:
        inserts.append(run)
    print(f"== {name}: ours {size_o:#x} bytes, apple {size_a:#x} bytes, apple items {len(blobs_a)}, ours items "
          f"{len(blobs_o)}", file=out)
    for fname, off, aoff, size, tag, sub, so, sa in rows:
        if tag == "SAME" and not so.startswith("{0x0}"):
            print(f"  SAME     {off:#06x} -> {aoff:#06x} {fname} {so}", file=out)
        elif tag != "SAME":
            a = f"{aoff:#06x}" if aoff is not None else "  -   "
            print(f"  {tag:8s} {off:#06x} -> {a} {fname} {sub} ours={so} apple={sa}", file=out)
    for run in inserts:
        vals = [fmt_set(ca[i]["vals"], 4, 3) for i in run]
        nz = [f"+{4 * i:#05x}={v}" for i, v in zip(run, vals) if ca[i]["cls"] != "Z"]
        print(f"  INSERT   apple {4 * run[0]:#06x}..{4 * run[-1] + 3:#06x} ({4 * len(run)} bytes) "
              f"{' '.join(nz) if nz else 'all zero'}", file=out)
    return rows, inserts, al


# ---------------------------------------------------------------- items and microsequences
def detect_size(blobs, minimum=0x400):
    """Work-item size on a side whose layout is unknown: the smallest offset at which the next item's header (magic
    word and the context id word at +0xc) repeats in at least half of the captures."""
    best = None
    for off in range(minimum, 0x1000 - 0x10, 4):
        hit = sum(1 for b in blobs if len(b) >= off + 0x10 and b[off:off + 4] == b[0:4] and
                  b[off + 0xc:off + 0x10] == b[0xc:0x10] and b[off + 4:off + 8] != b[4:8])
        if hit * 2 >= len(blobs):
            best = off
            break
    return best


def split_ops(seq, ops, names):
    """Op start offsets for the expected op order; None when a header is missing. Headers: Start/Finalize are the bare
    opcode word, Timestamp is opcode | 0x80000000 (first) or the bare opcode (second), Retire opcode | 0x40000000."""
    want = []
    for idx, n in enumerate(names):
        code = ops[n]
        if n == "Retire":
            want.append(code | 0x40000000)
        elif n == "Timestamp":
            want.append(code | (0x80000000 if names[:idx].count("Timestamp") == 0 else 0))
        else:
            want.append(code)
    out, o = [], 0
    for k, hv in enumerate(want):
        found = None
        start = o if k == 0 else o + 0x20
        for p in range(start, len(seq) - 3, 4):
            if struct.unpack_from("<I", seq, p)[0] == hv:
                found = p
                break
        if found is None:
            return None
        out.append(found)
        o = found
    return out


def side_items(path, role, wisize=None):
    hdr, recs = w.read(path)
    w.set_ranges(hdr)
    rl = w.roles(hdr, w.groups(recs))
    rings = [r for r, v in rl.items() if v["role"] == role]
    out = []
    for (r, i), grp in w.groups(recs).items():
        if r not in rings:
            continue
        wi = [x for x in grp if x["kind"] == "WI" and x["va"] >= w.MIN_VA and
              (wisize is None or len(x["data"]) == wisize)]
        if not wi:
            continue
        subs = {x["va"]: x["data"] for x in grp if x["kind"] == "SUB"}
        msg = next((w.decode_msg(hdr, x["data"]) for x in grp if x["kind"] == "MSG"), None)
        out.append({"item": i, "wi": wi[0]["data"], "va": wi[0]["va"], "subs": subs,
                    "cq": msg["cq"] if msg else None})
    return hdr, out


def render_key(role, wi, ta_key_off=0x3d0, d3_key_off=0x78):
    """Scene key of an item at the 13.5 offset that the alignment found shared (both sides use the same offsets up to
    0x540 / 0x880): TA tiling x_max / y_max, 3D tile_count."""
    if role == "TA":
        return struct.unpack_from("<HH", wi, ta_key_off)
    return (struct.unpack_from("<Q", wi, d3_key_off)[0],)


def role_fn(item, size, a2o, wi_fields, seq_va):
    """Role of the 64-bit word at op word k: what it points at, in 13.5 terms (a2o maps this side's work-item byte offset
    to the 13.5 offset; identity on our side). Roles: WI+off, =field (equal to a work-item pointer field), CQ, MS+off."""
    wi, va = item["wi"], item["va"]
    fvals = {}
    for off, name in wi_fields:
        if off + 8 <= len(wi):
            v = struct.unpack_from("<Q", wi, off)[0]
            if v:
                fvals.setdefault(v, name)

    def f(blob):
        def g(k):
            if 4 * k + 8 > len(blob):
                return None
            v = struct.unpack_from("<Q", blob, 4 * k)[0]
            if not v:
                return None
            if item["cq"] and v == item["cq"]:
                return "CQ"
            if v in fvals:
                return "=" + fvals[v]
            if va <= v < va + size:
                o = a2o.get(v - va)
                return f"WI+{o:#x}" if o is not None else "WI+?"
            if seq_va <= v < seq_va + 0x800:
                return "MS"
            return None
        return g
    return f


def run(fm, apple, ours, out, key=None):
    for role in ("TA", "3D"):
        entry = fm[role]
        _, oi = side_items(ours, role, entry["size"])
        _, ai = side_items(apple, role)
        size_a = detect_size([x["wi"] for x in ai])
        if not size_a:
            print(f"== {role}: apple item size not detected", file=out)
            continue
        keys = collections.Counter(render_key(role, x["wi"]) for x in oi)
        keys_a = collections.Counter(render_key(role, x["wi"]) for x in ai)
        common = [k for k in keys if k in keys_a]
        k = key.get(role) if key else None
        if k is None:
            k = max(common, key=lambda c: min(keys[c], keys_a[c])) if common else None
        print(f"## {role} scene keys ours {dict(keys)} apple {dict(keys_a)} -> compare key {k}", file=out)
        sel_o = [x for x in oi if k is None or render_key(role, x["wi"]) == k]
        sel_a = [x for x in ai if k is None or render_key(role, x["wi"]) == k]
        rows, _, al = diff_struct(f"{role} work item", entry, [x["wi"][:size_a] for x in sel_a],
                                  [x["wi"] for x in sel_o], size_a, out)
        # byte-offset maps between the two work-item layouts (word granular)
        a2o = {}
        for i, j in al:
            if i is not None and j is not None:
                for d in range(4):
                    a2o[4 * i + d] = 4 * j + d
        o2o = {o: o for o in range(entry["size"])}
        ptr_fields = [(f[0], f[2]) for f in entry["fields"] if f[1] == 8]
        a_fields = [(r[2], r[0]) for r in rows if r[3] == 8 and r[2] is not None]
        mrow = next(r for r in rows if r[0] == "microsequence_ptr")
        moff_o, moff_a = mrow[1], mrow[2]
        seqs = {"apple": [], "ours": []}
        for side, its, moff, ops, amap, fields, isize in (
                ("apple", sel_a, moff_a, OPS_V15, a2o, a_fields, size_a),
                ("ours", sel_o, moff_o, OPS_V13, o2o, ptr_fields, entry["size"])):
            for x in its:
                p = struct.unpack_from("<Q", x["wi"], moff)[0]
                s = x["subs"].get(p)
                if s is None:
                    continue
                cuts = split_ops(s, ops, SEQ[role])
                if cuts:
                    seqs[side].append((s, cuts, role_fn(x, isize, amap, fields, p)))
        print(f"## {role} microsequences parsed: apple {len(seqs['apple'])} ours {len(seqs['ours'])}", file=out)
        if not seqs["apple"] or not seqs["ours"]:
            continue
        for k_op, opname in enumerate(SEQ[role]):
            ent = fm.get(opname)
            if opname == "Retire" or not ent:
                continue
            ba = [(s[c[k_op]:c[k_op + 1]], f) for s, c, f in seqs["apple"]]
            bo = [(s[c[k_op]:c[k_op + 1]], f) for s, c, f in seqs["ours"]]
            la = collections.Counter(len(b) for b, _ in ba).most_common(1)[0][0]
            lo = collections.Counter(len(b) for b, _ in bo).most_common(1)[0][0]
            ba = [(b, f) for b, f in ba if len(b) == la]
            bo = [(b, f) for b, f in bo if len(b) == lo]
            ent = dict(ent)
            ent["size"] = min(ent["size"], lo)
            ent["fields"] = [fl for fl in ent["fields"] if fl[0] + fl[1] <= lo]
            label = f"{role} op {k_op} {opname} (ours span {lo:#x}, apple span {la:#x})"
            diff_struct(label, ent, [b for b, _ in ba], [b for b, _ in bo], la, out,
                        roles_a=[f(b) for b, f in ba], roles_o=[f(b) for b, f in bo])


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("apple", nargs="?")
    ap.add_argument("ours", nargs="?")
    ap.add_argument("--fieldmap", required=True)
    ap.add_argument("--make-fieldmap", action="store_true")
    ap.add_argument("--m1n1")
    ap.add_argument("--key-ta")
    ap.add_argument("--key-3d")
    ap.add_argument("--out")
    a = ap.parse_args(argv)
    if a.make_fieldmap:
        json.dump(fieldmap(a.m1n1), open(a.fieldmap, "w"), indent=0)
        return 0
    fm = json.load(open(a.fieldmap))
    key = {}
    if a.key_ta:
        key["TA"] = tuple(int(x, 0) for x in a.key_ta.split(","))
    if a.key_3d:
        key["3D"] = (int(a.key_3d, 0),)
    out = open(a.out, "w") if a.out else sys.stdout
    run(fm, a.apple, a.ours, out, key)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
