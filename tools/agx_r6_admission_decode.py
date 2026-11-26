#!/usr/bin/env python3
"""Decode measure-d3d12-r6-admission (UMD R6-ADMIT receipt) and apply the OV6C verdict rule.

Each block of eight rows (positions 0-7 of the render-after-compute batches of one
ExecuteCommandLists) is cumulative; the last complete block of the log is the run total.
Row values: position, executions, renders, then six buckets with the render's real
prelude flag and six as if it had no prelude: 0 admitted, 9 CDM prelude, 10 vertex-stage
conflict, 11 unplaceable, 6 non-draw work since the compute, other.

Verdict rule (architect order 2026-11-26), on position 2 (GravityMark R6):
  admitted 0 % and reason 9 the dominant refusal -> UNROLL_R6_STREAM_BEFORE_C5
  admitted > 50 %                               -> WAIVER_AB_BEHIND_EXP2293_GATE
                                                   (repeat the three-launch reset check)
  anything else                                 -> NEITHER (report the buckets)
No rows -> NO_RECEIPT (tracker off: APPLE_AGX_D3D12_JOB_BARRIERS=1 and measuring are needed).

Usage: agx_r6_admission_decode.py UMD.log [--position 2]
"""
import argparse
import re
import sys

TAG = 'measure-d3d12-r6-admission'
BUCKETS = ('admitted', 'r9_prelude', 'r10_vertex', 'r11_unplaced', 'r6_foreign', 'other')


def rows(lines):
    for line in lines:
        if line.startswith(TAG + ' ') and 'qpc=' in line:
            values = [int(x, 16) for x in re.findall(r'\b[0-9a-f]{8}\b', line.split('qpc=', 1)[1])]
            if len(values) == 15:
                yield values


def last_block(lines):
    block, last = {}, None
    for v in rows(lines):
        if v[0] == 0:
            block = {}
        block[v[0]] = v
        if len(block) == 8:
            last = dict(block)
    return last


def share(counts, index):
    total = sum(counts)
    return (counts[index] / total) if total else 0.0


def verdict(row):
    real = row[3:9]
    total = sum(real)
    if not total:
        return 'NO_RENDERS_AT_POSITION', 0.0
    admitted = share(real, 0)
    refusals = real[1:]
    dominant = max(range(len(refusals)), key=lambda i: refusals[i]) + 1
    if real[0] == 0 and dominant == 1:
        return 'UNROLL_R6_STREAM_BEFORE_C5', admitted
    if admitted > 0.50:
        return 'WAIVER_AB_BEHIND_EXP2293_GATE', admitted
    return 'NEITHER', admitted


def report(block, position, out=sys.stdout):
    if not block:
        print('R6_ADMIT NO_RECEIPT (no complete measure-d3d12-r6-admission block)', file=out)
        return 'NO_RECEIPT'
    any_row = block[0]
    print(f'R6_ADMIT executions={any_row[1]} renders={any_row[2]}', file=out)
    for p in range(8):
        v = block[p]
        real, nopre = v[3:9], v[9:15]
        if not sum(real):
            continue
        r = ' '.join(f'{n}={c}' for n, c in zip(BUCKETS, real))
        n = ' '.join(f'{n}={c}' for n, c in zip(BUCKETS, nopre))
        print(f'  pos{p} real[{r}] noprelude[{n}] admitted={share(real, 0):.3f} '
              f'noprelude_admitted={share(nopre, 0):.3f}', file=out)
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
    return 0 if name not in ('NO_RECEIPT',) else 2


if __name__ == '__main__':
    raise SystemExit(main())
