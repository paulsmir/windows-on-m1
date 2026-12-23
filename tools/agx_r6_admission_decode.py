#!/usr/bin/env python3
"""Decode measure-d3d12-r6-admission (UMD R6-ADMIT receipt) and apply the OV6C verdict rule.

The UMD log prints every value as an 8-digit hex word; this tool prints decimal.
Each block of eight rows (positions 0-7 of the render-after-compute batches of one
ExecuteCommandLists) is cumulative; the last complete block of the log is the run total.

v2 rows (36 words, first word 2): version, position, executions, renders, ten real-prelude
buckets, ten no-prelude buckets, eight PF1 seal-cause combinations and four argument-range
states, the last two only for renders refused with 13 (FOLDED).
  buckets: admitted, r9 prelude, r10 vertex, r11 unplaced, r6 foreign, r1 unknown barriers,
           r2 not-after-compute, r12 global-uav, r13 folded, other
  seal bits: 1 compute writes the args BO, 2 the count BO, 4 a bound target (per BO)
  args: disjoint, overlap (exact OV6 ranges: the compute may write the arg/count bytes),
        unplaced, none (no indirect ranges)
v3 rows (24 words, first word 3; the UMD log drops a row above 32 words, so v2 never appeared): v2
without seal and args, which are their own row measure-d3d12-r6-seal (3, position, seal, args),
printed only for a position with folded renders. With the R5 overlap (Wom1Ov5TaWaiver, or
APPLE_AGX_D3D12_EXPAND_BEFORE=1) each position also has measure-d3d12-ta-proof (28 words): 1,
position, executions, renders, count of each refusal reason 0-15 of the exact proof
(agx_d3d12_ta_proof.h), the last conflicting pair as {heap id, offset / 256, bytes, flags} of the
vertex side, then of the compute side. The admission row is the verdict before the change, the
proof row the one the winsys uses.
v1 rows (15 words, EXP2974 package 2975): position, executions, renders, six + six buckets
(admitted, r9, r10, r11, r6, other).

Verdict on position 2 (GravityMark R6), architect rules 2026-11-26:
  admitted > 50 %                                  -> WAIVER_AB_BEHIND_EXP2293_GATE
  admitted 0 %, reason 9 dominant                  -> UNROLL_R6_STREAM_BEFORE_C5
  reason 13 dominant (v2), args overlap 0 and unplaced 0 among them
                                                   -> FOLDED_NO_ARGS_DEPENDENCY_UNROLL_VALID
  reason 13 dominant (v2), args overlap > 50 % of them
                                                   -> FOLDED_REAL_ARGS_NO_UNROLL
  reason 13 dominant (v2), anything else           -> FOLDED_UNDECIDED (report seal/args mix)
  v1 log, "other" dominant                         -> NEITHER_V1_OTHER (13 not separable)
  anything else                                    -> NEITHER
  no rows                                          -> NO_RECEIPT (exit 2)
Usage: agx_r6_admission_decode.py UMD.log [--position 2]
"""
import argparse
import re
import sys

TAG = 'measure-d3d12-r6-admission'
SEAL_TAG = 'measure-d3d12-r6-seal'
PROOF_TAG = 'measure-d3d12-ta-proof'
PROOF_REASONS = {0: 'free', 1: 'r1_not_followed', 2: 'r2_not_after_compute', 6: 'r6_driver_launch', 9: 'r9_prelude',
                 10: 'r10_conflict', 11: 'r11_unplaced', 13: 'r13_folded', 14: 'r14_behind_expansion',
                 15: 'r15_active_command'}
V1_BUCKETS = ('admitted', 'r9_prelude', 'r10_vertex', 'r11_unplaced', 'r6_foreign', 'other')
V2_BUCKETS = ('admitted', 'r9_prelude', 'r10_vertex', 'r11_unplaced', 'r6_foreign', 'r1_unknown',
              'r2_not_after_compute', 'r12_global_uav', 'r13_folded', 'other')
SEALS = ('none', 'args', 'count', 'args+count', 'target', 'args+target', 'count+target', 'all')
ARGS = ('disjoint', 'overlap', 'unplaced', 'none')


def parse(values):
    """-> dict(version, position, executions, renders, real, nopre, seal, args) or None"""
    if len(values) == 36 and values[0] == 2:
        return {'version': 2, 'position': values[1], 'executions': values[2], 'renders': values[3],
                'real': values[4:14], 'nopre': values[14:24], 'seal': values[24:32], 'args': values[32:36]}
    if len(values) == 24 and values[0] == 3:
        return {'version': 3, 'position': values[1], 'executions': values[2], 'renders': values[3],
                'real': values[4:14], 'nopre': values[14:24], 'seal': [0] * 8, 'args': [0] * 4}
    if len(values) == 15:
        return {'version': 1, 'position': values[0], 'executions': values[1], 'renders': values[2],
                'real': values[3:9], 'nopre': values[9:15], 'seal': None, 'args': None}
    return None


def rows(lines):
    """admission rows; a seal or proof row belongs to the admission row directly before it"""
    row = None
    for line in lines:
        tag = line.split(' ', 1)[0]
        if tag not in (TAG, SEAL_TAG, PROOF_TAG) or 'qpc=' not in line:
            continue
        values = [int(x, 16) for x in re.findall(r'\b[0-9a-f]{8}\b', line.split('qpc=', 1)[1])]
        if tag == TAG:
            row = parse(values)
            if row:
                yield row
        elif row and row['version'] == 3 and values[1:2] == [row['position']]:
            if tag == SEAL_TAG and len(values) == 14 and values[0] == 3:
                row['seal'], row['args'] = values[2:10], values[10:14]
            elif tag == PROOF_TAG and len(values) == 28 and values[0] == 1:
                row['proof'], row['pair'] = values[4:20], values[20:28]


def last_block(lines):
    block, last = {}, None
    for r in rows(lines):
        if r['position'] == 0:
            block = {}
        block[r['position']] = r
        if len(block) == 8:
            last = block  # the last position's seal and proof rows still follow
    return last


def share(counts, index):
    total = sum(counts)
    return (counts[index] / total) if total else 0.0


def verdict(row):
    real = row['real']
    total = sum(real)
    if not total:
        return 'NO_RENDERS_AT_POSITION', 0.0
    admitted = share(real, 0)
    if admitted > 0.50:
        return 'WAIVER_AB_BEHIND_EXP2293_GATE', admitted
    dominant = max(range(1, len(real)), key=lambda i: real[i])
    names = V2_BUCKETS if row['version'] >= 2 else V1_BUCKETS
    if real[0] == 0 and names[dominant] == 'r9_prelude':
        return 'UNROLL_R6_STREAM_BEFORE_C5', admitted
    if row['version'] >= 2 and names[dominant] == 'r13_folded':
        args = row['args']
        folded = sum(args)
        if folded and args[1] == 0 and args[2] == 0:
            return 'FOLDED_NO_ARGS_DEPENDENCY_UNROLL_VALID', admitted
        if folded and args[1] / folded > 0.50:
            return 'FOLDED_REAL_ARGS_NO_UNROLL', admitted
        return 'FOLDED_UNDECIDED', admitted
    if row['version'] == 1 and names[dominant] == 'other':
        return 'NEITHER_V1_OTHER', admitted
    return 'NEITHER', admitted


def fmt(names, counts):
    return ' '.join(f'{n}={c}' for n, c in zip(names, counts) if c)


def report(block, position, out=sys.stdout):
    if not block:
        print('R6_ADMIT NO_RECEIPT (no complete measure-d3d12-r6-admission block)', file=out)
        return 'NO_RECEIPT'
    first = block[0]
    names = V2_BUCKETS if first['version'] >= 2 else V1_BUCKETS
    print(f"R6_ADMIT v{first['version']} executions={first['executions']} renders={first['renders']} (decimal)",
          file=out)
    for p in range(8):
        r = block[p]
        if not sum(r['real']):
            continue
        line = (f"  pos{p} real[{fmt(names, r['real'])}] noprelude[{fmt(names, r['nopre'])}] "
                f"admitted={share(r['real'], 0):.3f}")
        if r['seal'] is not None and sum(r['seal']):
            line += f" folded_seal[{fmt(SEALS, r['seal'])}] folded_args[{fmt(ARGS, r['args'])}]"
        print(line, file=out)
        if sum(r.get('proof', ())):
            line = f"  pos{p} proof[" + ' '.join(f"{PROOF_REASONS.get(i, f'r{i}')}={c}"
                                                 for i, c in enumerate(r['proof']) if c) + ']'
            if any(r['pair']):
                v, c = r['pair'][:4], r['pair'][4:]
                line += (f' last_conflict vertex heap={v[0]:08x} at256={v[1]} bytes={v[2]} flags={v[3]:x}'
                         f' compute heap={c[0]:08x} at256={c[1]} bytes={c[2]} flags={c[3]:x}')
            print(line, file=out)
    name, admitted = verdict(block[position])
    print(f'R6_ADMIT_VERDICT {name} position={position} admitted={admitted:.3f}', file=out)
    return name


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('log')
    ap.add_argument('--position', type=int, default=2)
    a = ap.parse_args(argv)
    with open(a.log, errors='replace') as f:
        name = report(last_block(f), a.position)
    return 2 if name == 'NO_RECEIPT' else 0


if __name__ == '__main__':
    raise SystemExit(main())
