#!/usr/bin/env python3
"""rstage_ours.py <tools dir> <umd.log[.gz]> [lo hi]      (gpu-gap-review, 2026-12-05, read-only)
Our side of the render-stage table (KIT-RSTAGE): per render job of the frame (R1 R3 R5 R7), on the firmware timebase,
from measure-gpu-stages {sequence, Start, End, TaStart, TaEnd} and measure-gpu-completion:
  wait      geometry start (TaStart) - End of the compute job just before it   (negative: it started while that ran)
  geometry  TaEnd - TaStart
  pixel     End - TaEnd            (and, when Start is fresh: gap = Start - TaEnd, pixel_own = End - Start)
  span      the KMD-bounded span of agx_gpu_frame_breakdown, for reference
Frames: presents whose jobs are C R C R C R C R (x1 or x2), benchmark seconds [lo, hi) after the anchor (the present
that opens the last >= 1 s present gap in the first 60 s), as gap_groups.py. Means in ms per frame.
FRESH check per render position: a stamp is fresh when it lies inside (previous job's End - 5 ms, this job's End].
The geometry-start stamp is written only with the kernel driver's device value Wom1TaStartTimestamps = 1; without it
the word repeats an old value and the row says STALE instead of printing numbers that mean nothing."""
import sys, bisect, gzip, statistics as st
sys.path.insert(0, sys.argv[1]); import agx_gpu_frame_breakdown as B
lo, hi = (float(sys.argv[3]), float(sys.argv[4])) if len(sys.argv) > 4 else (14.0, 84.0)
op = (lambda p: gzip.open(p, 'rt', errors='replace')) if sys.argv[2].endswith('.gz') else (lambda p: open(p, errors='replace'))
raw = [l.rstrip('\r\n') for l in op(sys.argv[2]) if l.startswith(('measure-gpu-', 'measure-d3d12-present'))]
pid, hz, jobs, q = B.parse(raw); B.timeline(jobs, hz)
ta_start = {}
for l in raw:
    if l.startswith('measure-gpu-stages ') and f' pid={pid} ' in l:
        w = [int(x, 16) for x in l.split()[1:] if '=' not in x]
        if len(w) == 10: ta_start[w[0] | w[1] << 32] = w[6] | w[7] << 32
bstart = q[0]
for a, b in zip(q, q[1:]):
    if a - q[0] > 60 * hz: break
    if b - a >= hz: bstart = a
by = sorted(jobs, key=lambda j: j['cmp']); keys = [j['cmp'] for j in by]
names = ['C0', 'R1', 'C2', 'R3', 'C4', 'R5', 'C6', 'R7']
acc = {n: {k: [] for k in ('wait', 'geometry', 'pixel', 'gap', 'pixel_own', 'span')} for n in names if n[0] == 'R'}
fresh = {n: [0, 0, 0] for n in acc}   # frames, fresh TaStart, fresh Start
nf = 0; ms = 1e3 / hz
for a, b in zip(q, q[1:]):
    if not (lo <= (a - bstart) / hz < hi): continue
    js = by[bisect.bisect_left(keys, a):bisect.bisect_left(keys, b)]
    if ''.join('R' if j['kind'] == B.RENDER else 'C' for j in js) not in ('CRCRCRCR', 'CRCRCRCRCRCRCRCR'): continue
    nf += len(js) // 8
    for i, j in enumerate(js):
        n = names[i % 8]
        if n[0] != 'R' or not j['end'] or j['status']: continue
        prev = js[i - 1]
        if not prev['end'] or prev['status']: continue
        f = fresh[n]; f[0] += 1
        ts = ta_start.get(j['seq'], 0); lo_w = prev['end'] - int(0.005 * hz)
        ok_ta = bool(ts) and lo_w < ts <= j['ta_end'] <= j['end']
        ok_st = bool(j['start']) and j['ta_end'] <= j['start'] <= j['end'] and j['start'] > lo_w
        f[1] += ok_ta; f[2] += ok_st
        r = acc[n]; r['span'].append(j['span'])
        if j['ta_end'] and prev['end'] - int(0.005 * hz) < j['ta_end'] <= j['end']:
            r['pixel'].append((j['end'] - j['ta_end']) * ms)
        if ok_ta:
            r['wait'].append((ts - prev['end']) * ms); r['geometry'].append((j['ta_end'] - ts) * ms)
        if ok_st:
            r['gap'].append((j['start'] - j['ta_end']) * ms); r['pixel_own'].append((j['end'] - j['start']) * ms)
print(f'RSTAGE_OURS window {lo:g}-{hi:g} s frames {nf} qpc_hz {hz}')
print('RSTAGE_OURS job n | wait geometry pixel span | early% | gap pixel_own | fresh geometry-start / pixel-start')
m = lambda v: f'{st.mean(v):+.3f}' if v else '   n/a'
for n, r in acc.items():
    f = fresh[n]
    if not f[0]: print('RSTAGE_OURS', n, 'no jobs'); continue
    state = 'FRESH' if f[1] >= 0.99 * f[0] else ('STALE' if f[1] <= 0.01 * f[0] else 'MIXED')
    early = f"{100 * sum(w < 0 for w in r['wait']) / len(r['wait']):5.1f}" if r['wait'] else '  n/a'
    print(f"RSTAGE_OURS {n} {f[0]:5d} | {m(r['wait'])} {m(r['geometry'])} {m(r['pixel'])} {m(r['span'])} | {early} | {m(r['gap'])} {m(r['pixel_own'])} | "
          f"{state} {f[1]}/{f[0]}  pixel-start {'FRESH' if f[2] >= 0.99 * f[0] else 'STALE' if f[2] <= 0.01 * f[0] else 'MIXED'} {f[2]}/{f[0]}")
