#!/usr/bin/env python3
"""Load-address dependency chains in an AGX main program (applegpu disassembly), ours against Apple's.

For every device_load, its CHAIN DEPTH is the length of the longest path of dependent operations from a value produced
by an earlier load (device_load or threadgroup_load) to this load's address operands (base pair and index): 0 = the
address is a loaded value used directly, None = the address does not depend on any loaded value in this program. Every
instruction that defines a register counts as one operation on the path (ALU, mov, convert, get_sr is never on a path:
it reads no register). Control (if_*, else_*, pop_exec, while_*, jmp_*, wait, barriers, stop) neither defines nor uses
data registers here. Registers are counted in 32-bit units (rNl / rNh = rN; rA_rB... = each of them). Uniforms are never
load-derived (preamble values are once per workgroup and outside this model).

Per program: loads, dependent loads (depth not None), SUM of depths, the depth histogram, and SITES = the distinct
operations lying on some load-to-address path. EXP3023 M2 priced one added dependent operation on 30 load-address paths
of Apple's k48 at +0.094 ms per dispatch (~3.1 us per unit of summed depth per dispatch); the predicted gap of ours vs
Apple's is excess SUM x that price x dispatches per frame. Static model: a loop body is counted once (loop-carried
dependencies are not followed), so in-loop paths are under-weighted; the tool prints the in-loop share it can see
(between a backward branch target and the branch).

Usage:
  agx_load_chain.py analyze FILE.s [--main-after-stop]        one listing (applegpu text)
  agx_load_chain.py compare OURS.s APPLE.s --dispatches N [--price-us 3.13]
  agx_load_chain.py mesa-to-applegpu OURS-cost-fixture.txt OUT.s   re-disassemble our SELECTED MAIN bytes with applegpu
"""
import argparse
import contextlib
import io
import re
import sys

APPLEGPU = "/Volumes/pwdev/public_windows/.local/reference/applegpu"
CONTROL = re.compile(r"^(if_|else_|pop_exec|while_|jmp_|wait|threadgroup_barrier|barrier|stop|trap|nop|call|ret)")
NO_DEF = re.compile(r"^(device_store|threadgroup_store|uniform_store|stack_store|image_write|atomic|device_atomic)")
LOADS = ("device_load", "threadgroup_load")
REG = re.compile(r"\b(r\d+(?:[lh])?(?:_r\d+(?:[lh])?)*)")
LINE = re.compile(r"^\s*([0-9a-f]+):\s+([0-9a-f]+)\s+(\S+)\s*(.*)$")
PRICE_US = 0.094e3 / 30  # EXP3023 M2: +0.094 ms for +1 dependent op on 30 of Apple's k48 load-address paths


def regs(token):
    """'r4_r5_r6_r7' -> [4, 5, 6, 7]; 'r9l' -> [9]; 'r9l_r9h' -> [9]."""
    out = []
    for part in token.split("_"):
        m = re.match(r"r(\d+)", part)
        if m and int(m.group(1)) not in out:
            out.append(int(m.group(1)))
    return out


def parse(text, main_after_stop=False):
    ins = []
    seen_stop = False
    for l in text.splitlines():
        m = LINE.match(l)
        if not m:
            continue
        addr, op, rest = int(m.group(1), 16), m.group(3), m.group(4)
        if main_after_stop and not seen_stop:
            if op == "stop":
                seen_stop = True
            continue
        ins.append((addr, op, [x.strip() for x in rest.split(",")]))
    return ins


def operand_regs(ops):
    out = []
    for o in ops:
        o = o.split()[0] if o else o
        for t in REG.findall(o):
            out.append(regs(t))
    return out


def loops(ins):
    """(start, end) index ranges of backward branches (applegpu prints targets as absolute or relative; we use the
    instruction order: a jmp/while whose target address is <= its own)."""
    addr_index = {a: i for i, (a, _, _) in enumerate(ins)}
    out = []
    for i, (a, op, ops) in enumerate(ins):
        if op.startswith(("jmp_", "while_")):
            tgt = None
            for o in ops:
                m = re.search(r"\b(0x[0-9a-fA-F]+)\s*$", o)   # applegpu prints absolute targets
                if m:
                    v = int(m.group(1), 16)
                    if v in addr_index and v <= a:
                        tgt = addr_index[v]
            if tgt is not None:
                out.append((tgt, i))
    return out


def analyze(ins):
    depth = {}        # reg -> depth (int) for load-derived values
    definer = {}      # reg -> instruction index of its last definition
    srcs_of = {}      # instruction index -> list of (reg) sources that were load-derived
    loads = []        # (index, depth or None, address regs)
    for i, (a, op, ops) in enumerate(ins):
        if CONTROL.match(op):
            continue
        if op in LOADS:
            if op == "device_load":
                # device_load <mask-ish>, <type>, <comps>, DEST, BASE, INDEX, ...
                rs = [regs(t) for o in ops[3:6] for t in REG.findall(o.split()[0] if o else "")]
                dest = regs(REG.findall(ops[3])[0]) if len(ops) > 3 and REG.findall(ops[3]) else []
                addr = [r for o in ops[4:6] for t in REG.findall(o.split()[0] if o else "") for r in regs(t)]
            else:  # threadgroup_load <type>, <comps>, DEST, ADDR, OFFSET
                dest = regs(REG.findall(ops[2])[0]) if len(ops) > 2 and REG.findall(ops[2]) else []
                addr = [r for o in ops[3:5] for t in REG.findall(o.split()[0] if o else "") for r in regs(t)]
            ds = [depth[r] for r in addr if r in depth]
            d = max(ds) if ds else None
            if op == "device_load":
                loads.append((i, d, addr))
            for r in dest:
                depth[r] = 0
                definer[r] = i
            srcs_of[i] = [r for r in addr if r in depth]
            continue
        if NO_DEF.match(op):
            continue
        rs = operand_regs(ops)
        if not rs:
            continue
        dest, src = rs[0], [r for g in rs[1:] for r in g]
        ld = [depth[r] for r in src if r in depth]
        srcs_of[i] = [r for r in src if r in depth]
        for r in dest:
            if ld:
                depth[r] = 1 + max(ld)
                definer[r] = i
            else:
                depth.pop(r, None)
                definer[r] = i
    # sites: operations on some load -> address path (backward slice through load-derived defs, stopping at loads)
    sites = set()
    for i, d, addr in loads:
        if d is None or d == 0:
            continue
        work = [r for r in addr]
        seen = set()
        # walk backward from this load using the last definer before it
        for r in work:
            j = last_def_before(ins, r, i)
            stack = [j] if j is not None else []
            while stack:
                k = stack.pop()
                if k in seen or k is None:
                    continue
                seen.add(k)
                if ins[k][1] in LOADS:
                    continue
                sites.add(k)
                for s in srcs_of.get(k, []):
                    stack.append(last_def_before(ins, s, k))
    return loads, sites


_def_cache = {}


def last_def_before(ins, reg, idx):
    key = (id(ins), reg)
    if key not in _def_cache:
        lst = []
        for i, (a, op, ops) in enumerate(ins):
            if CONTROL.match(op) or NO_DEF.match(op):
                continue
            if op == "device_load":
                d = regs(REG.findall(ops[3])[0]) if len(ops) > 3 and REG.findall(ops[3]) else []
            elif op == "threadgroup_load":
                d = regs(REG.findall(ops[2])[0]) if len(ops) > 2 and REG.findall(ops[2]) else []
            else:
                rs = operand_regs(ops)
                d = rs[0] if rs else []
            if reg in d:
                lst.append(i)
        _def_cache[key] = lst
    lst = [i for i in _def_cache[key] if i < idx]
    return lst[-1] if lst else None


def summary(ins, name):
    loads, sites = analyze(ins)
    ds = [d for _, d, _ in loads if d is not None]
    hist = {}
    for d in ds:
        hist[d] = hist.get(d, 0) + 1
    lp = loops(ins)
    in_loop = sum(1 for i, d, _ in loads if any(s <= i <= e for s, e in lp))
    in_loop_sum = sum(d for i, d, _ in loads if d is not None and any(s <= i <= e for s, e in lp))
    return {"name": name, "instrs": len(ins), "loads": len(loads), "dependent": len(ds), "sum": sum(ds),
            "max": max(ds) if ds else 0, "hist": dict(sorted(hist.items())), "sites": len(sites),
            "loop_loads": in_loop, "loop_sum": in_loop_sum, "loops": len(lp)}


def fmt(s):
    return (f"{s['name']}: instrs {s['instrs']} device_loads {s['loads']} dependent {s['dependent']} chain_sum {s['sum']} "
            f"max {s['max']} sites {s['sites']} hist {s['hist']} | loops {s['loops']} loop_loads {s['loop_loads']} "
            f"loop_chain_sum {s['loop_sum']}")


COMPS = {"x": 1, "xy": 2, "xyz": 3, "xyzw": 4}


def forms(ins):
    """Form map of the device_loads inside the loop body (MT site map): per load its address, components (words loaded),
    base kind (U = uniform pair, R = GPR pair), index kind (imm = immediate, reg = register) and chain depth."""
    loads, _ = analyze(ins)
    depth = {i: d for i, d, _ in loads}
    lp = loops(ins)
    rows = []
    for i, (a, op, ops) in enumerate(ins):
        if op != "device_load" or not any(s <= i <= e for s, e in lp):
            continue
        comps = ops[2] if len(ops) > 2 else "?"
        base = ops[4].split()[0] if len(ops) > 4 and ops[4] else "?"
        idx = ops[5].split()[0] if len(ops) > 5 and ops[5] else "?"
        rows.append({"addr": a, "comps": comps, "words": COMPS.get(comps, 0), "base": "U" if base.startswith("u") else "R",
                     "index": "imm" if re.match(r"^-?\d+$", idx) else "reg", "depth": depth.get(i)})
    return rows


def form_summary(rows):
    k = lambda r: f"{r['base']}+{r['index']} {r['comps']}"
    c = {}
    for r in rows:
        c[k(r)] = c.get(k(r), 0) + 1
    return {"loads": len(rows), "words": sum(r["words"] for r in rows), "single_word": sum(r["words"] == 1 for r in rows),
            "gpr_imm": sum(r["base"] == "R" and r["index"] == "imm" for r in rows),
            "depth_sum": sum(r["depth"] or 0 for r in rows), "forms": dict(sorted(c.items()))}


def mesa_to_applegpu(src, out):
    sys.path.insert(0, APPLEGPU)
    import disassemble  # noqa: E402
    disassemble.STOP_ON_STOP = False
    t = open(src, errors="replace").read()
    main = t.split("SELECTED MAIN BEGIN")[1].split("SELECTED MAIN END")[0]
    b = b"".join(bytes.fromhex(m.group(2)) for l in main.splitlines() for m in [re.match(r"^\s*([0-9a-f]+):\s+([0-9a-f]+)\s", l)] if m)
    f = io.StringIO()
    with contextlib.redirect_stdout(f):
        disassemble.disassemble(b)
    open(out, "w").write(f.getvalue())
    return f.getvalue().count("\n")


def main(argv=None):
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    a1 = sub.add_parser("analyze"); a1.add_argument("file"); a1.add_argument("--main-after-stop", action="store_true")
    a2 = sub.add_parser("compare"); a2.add_argument("ours"); a2.add_argument("apple")
    a2.add_argument("--dispatches", type=float, required=True, help="dispatches per frame")
    a2.add_argument("--price-us", type=float, default=PRICE_US)
    a3 = sub.add_parser("mesa-to-applegpu"); a3.add_argument("src"); a3.add_argument("out")
    a4 = sub.add_parser("forms", help="loop-body load form map, ours against Apple's (MT site map)")
    a4.add_argument("ours"); a4.add_argument("apple")
    a = ap.parse_args(argv)
    if a.cmd == "forms":
        for name, ins in (("ours", parse(open(a.ours).read())), ("apple", parse(open(a.apple).read(), main_after_stop=True))):
            rows = forms(ins)
            for r in rows:
                print(f"LOAD_FORM {name} {r['addr']:#06x} {r['base']}+{r['index']} {r['comps']} words {r['words']} depth {r['depth']}")
            s = form_summary(rows)
            print(f"LOAD_FORMS {name} loads {s['loads']} words {s['words']} single_word {s['single_word']} gpr_imm {s['gpr_imm']} "
                  f"depth_sum {s['depth_sum']} forms {s['forms']}")
        return 0
    if a.cmd == "mesa-to-applegpu":
        print(f"LOAD_CHAIN_DISASM {mesa_to_applegpu(a.src, a.out)} instructions -> {a.out}")
        return 0
    if a.cmd == "analyze":
        print("LOAD_CHAIN " + fmt(summary(parse(open(a.file).read(), a.main_after_stop), a.file)))
        return 0
    o = summary(parse(open(a.ours).read()), "ours")
    p = summary(parse(open(a.apple).read(), main_after_stop=True), "apple")
    print("LOAD_CHAIN " + fmt(o)); print("LOAD_CHAIN " + fmt(p))
    ex, exs = o["sum"] - p["sum"], o["sites"] - p["sites"]
    print(f"LOAD_CHAIN_EXCESS chain_sum {ex:+d} sites {exs:+d} loop_chain_sum {o['loop_sum'] - p['loop_sum']:+d} "
          f"-> predicted {ex * a.price_us * a.dispatches / 1000:+.4f} ms per frame at {a.price_us:.2f} us per unit x "
          f"{a.dispatches:g} dispatches (static, loop body once)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
