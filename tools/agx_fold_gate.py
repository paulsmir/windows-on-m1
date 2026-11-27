#!/usr/bin/env python3
"""M2 fold gate verdict: our compile with the address fold on (shadow) against the same compile with it off (ours).

The diagnostic build (APPLE_AGX_D3D12_SHADER_REPLACE_BUILD) run with APPLE_AGX_D3D12_FOLD_GATE=<16 hex hash>:<nth>:<dir>
compiles the named compute shader twice from the same translation: ours with the fold forced off, the shadow with it
forced on (agx_win32_address_fold.h, compile-twice rule included). At its nth dispatch the K48 gate machinery
(agx_d3d12_k48_gate.h, profile from APPLE_AGX_D3D12_GATE_PROFILE) runs both on identical inputs and writes
<dir>/k48gate.bin. Each of the two compiles writes measure-d3d12-fold-gate {hash hi, hash lo, mode (1 ours: fold off,
2 shadow: fold on), fold result (0 no candidate, 1 folded binary kept, 2 unfolded kept), binary fnv, bytes,
instructions}.

Rule (architect, fixed before the run):
  INCONCLUSIVE  no receipt for ours or the shadow of the file's shader, receipts of one role naming different
                binaries, ours not compiled unfolded (result != 0), the shadow's fold not kept (result != 1: the
                shadow is then our binary and the gate vacuous: "fold not kept"), equal binaries, or the underlying
                verdict INCONCLUSIVE
  PASS_EXACT / PASS_SORTED   the underlying verdict (agx_k48_gate.py for profiles 0 and 2, agx_trav_gate.py for 1)
  STOP          the underlying verdict is PASS_FLOAT: the fold moved float results (printed as FOLD_GATE STOP)
  FAIL          the underlying verdict is FAIL
Exit status 0 only for PASS_EXACT and PASS_SORTED.
"""
import argparse
import gzip
import io
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import agx_k48_gate as k48  # noqa: E402
import agx_trav_gate as trav  # noqa: E402

RECEIPT = "measure-d3d12-fold-gate"
MAIN, SHADOW = 1, 2


def receipts(lines):
    """[(hash lo, mode, result, fnv, bytes, instrs)] of the fold-gate receipts"""
    out = []
    for line in lines:
        fields = line.split()
        if not fields or fields[0] != RECEIPT:
            continue
        try:
            v = [int(x, 16) for x in fields[1:] if "=" not in x]
        except ValueError:
            continue
        if len(v) >= 7:
            out.append((v[1], v[2], v[3], v[4], v[5], v[6]))
    return out


def read_log(path):
    opener = gzip.open if str(path).endswith(".gz") else open
    with opener(path, "rt", errors="replace") as fh:
        return fh.read().splitlines()


def verdict(path, log, dump=None, launch_pos=None, params_slot=1, out=sys.stdout):
    def done(v, why=""):
        if v == "STOP":
            print(f"FOLD_GATE STOP ({why})", file=out)
        print(f"FOLD_GATE_VERDICT {v}{f' ({why})' if why else ''}", file=out)
        return v
    try:
        tag, _ = k48.load(path)
    except ValueError as e:
        return done("INCONCLUSIVE", str(e))
    profile = k48.load.meta["profile"]
    try:
        lines = read_log(log)
    except OSError as e:
        return done("INCONCLUSIVE", f"no UMD log ({e.strerror})")
    rows = [r for r in receipts(lines) if r[0] == tag]
    roles = {}
    for mode, name in ((MAIN, "ours"), (SHADOW, "shadow")):
        mine = {r[1:] for r in rows if r[1] == mode}
        if not mine:
            return done("INCONCLUSIVE", f"no {RECEIPT} receipt for {name} of {tag:08x}")
        if len({(r[2], r[3]) for r in mine}) != 1:
            return done("INCONCLUSIVE", f"{name} receipts name different binaries")
        roles[mode] = next(iter(mine))
    for mode, name in ((MAIN, "ours"), (SHADOW, "shadow")):
        _, result, fnv, size, instrs = roles[mode]
        print(f"FOLD_GATE_COMPILE {name} tag {tag:08x} fold-result {result} fnv {fnv:08x} bytes {size} "
              f"instrs {instrs}", file=out)
    if roles[MAIN][1] != 0:
        return done("INCONCLUSIVE", f"ours not compiled unfolded (fold result {roles[MAIN][1]})")
    if roles[SHADOW][1] != 1:
        return done("INCONCLUSIVE", "fold not kept")
    if roles[MAIN][2:4] == roles[SHADOW][2:4]:
        return done("INCONCLUSIVE", "shadow binary equals ours")
    inner = io.StringIO()
    if profile == 1:
        v = trav.verdict(path, dump, launch_pos, params_slot, out=inner)
    else:
        v = k48.verdict(path, params_slot, out=inner)
    out.write(inner.getvalue())
    if v in ("PASS_EXACT", "PASS_SORTED"):
        return done(v)
    if v == "PASS_FLOAT":
        return done("STOP", "PASS_FLOAT: the fold moved float results")
    if v == "FAIL":
        return done("FAIL")
    return done("INCONCLUSIVE", "gate verdict INCONCLUSIVE")


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("file", help="<dir>/k48gate.bin")
    ap.add_argument("--log", required=True, help="the run's UMD log (measure-d3d12-fold-gate)")
    ap.add_argument("--dump", help="traversal profile: the UMD log with measure-d3d12-launch (agx_trav_gate.py)")
    ap.add_argument("--launch-pos", type=int, help="traversal profile: the launch position the BEFORE names")
    ap.add_argument("--params-slot", type=int, default=1)
    a = ap.parse_args(argv)
    v = verdict(a.file, a.log, a.dump, a.launch_pos, a.params_slot, out=sys.stdout)
    return 0 if v in ("PASS_EXACT", "PASS_SORTED") else 1


if __name__ == "__main__":
    sys.exit(main())
