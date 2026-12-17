#!/usr/bin/env python3
"""Compare the D3D12 JFLOOR probe step with its Metal twin and apply the fixed reading rule.

Inputs: the probe's stdout (JFLOOR_SHAPE lines + AGX_D3D12_JFLOOR) and tools/macos/jfloor_metal's stdout
(JFLOOR_SHAPE lines + METAL_JFLOOR); optionally a second D3D12 output from the other image of the tun-agx-full
pair (--pair, e.g. tun-agx-full when the first is instr-v6b).

Per shape: ours minus Apple of
  span   one job's GPU time inside the job (D3D12: firmware compute End-Start, render End-max(Start, prev End);
         Metal: GPUEndTime-GPUStartTime of a serial pass)        -> fixed per-job cost INSIDE the job (row 1)
  period End(i)-End(i-1) back to back                             -> span + the between-job path (row 3)

Reading rule (fixed 2026-11-26 before either run; T = 20 us, ~0.16 ms/frame at GravityMark's 8 jobs):
  NEITHER          every span excess < T: no per-job floor explains the row-1 intercepts (0.2-0.85 ms per job);
                   they scale with job content (codegen, memory paths) -> look at content, not job setup.
  FIRMWARE_JOB     the excess is concentrated by kind or structure and does not move across the tun-agx-full pair:
                   CDM barrier (ours D2B-D2N minus Apple's) >= T, or render floor (R1 span excess >= T with D1 < T),
                   or indirect prelude (ours EI-R1 minus Apple's) >= T  -> kick shape / JobMeta / CDM barrier.
  SGX_POWER_ON     a common excess (D1, R1 and EI span excess all >= T) that moves across the tun-agx-full pair
                   (|delta| >= T or >= 30 %) -> SGX power-on state. Without --pair a common excess reads
                   COMMON_UNATTRIBUTED (needs the pair).
  BETWEEN_JOBS     period excess >= T with span excess < T: the cost is the KMD/firmware path between jobs (row 3).
Shapes marked SUBMIT_BOUND have a CPU-limited period; their period is reported but not used for BETWEEN_JOBS.
v2 (2026-11-27): the render span is stale in the D3D12 firmware stamps, so when both outputs carry a JFLOOR_LADDER
line (render ladder L1K..L8K, intercept of period(m) = the fixed per-render-job cost) the render floor is
ours_intercept - apple_intercept and replaces the R1 span excess in the FIRMWARE_JOB rule. A ladder with fewer than
two valid rungs or r2 < 0.98 is not used (printed as LADDER_INVALID).
v2.2 group sweep (rule fixed 2026-11-27 before either run): GS1024/GS256/GS64/GS32, 1M threads, trivial work;
JFLOOR_SWEEP per_group_ns = slope of compute span vs group count. explained_ms = (ours - Apple) per_group_ns x
GM_GROUPS_PER_FRAME (>= 57000: 55107 direct groups in the EXP2310 frame census + k48's 1748 indirect; a lower bound).
  LAUNCH_FORM_OWNS   explained >= 0.5 ms: the per-group launch form owns the ~1 ms compute residual
  LAUNCH_FORM_NOT    explained < 0.1 ms: it does not; the residual is per-thread after all
  LAUNCH_FORM_PART   in between
  SWEEP_INVALID      fewer than 3 points or r2 < 0.95 on either side
Usage: agx_jfloor_compare.py OURS.txt METAL.txt [--pair OURS2.txt]
"""
import argparse
import re
import sys

SHAPES = ('D1', 'D2N', 'D2B', 'R1', 'R1B', 'EI', 'EIB')
LADDER_SHAPES = ('L1K', 'L2K', 'L4K', 'L8K')
SWEEP_SHAPES = ('GS1024', 'GS256', 'GS64', 'GS32')
GM_GROUPS_PER_FRAME = 57000
T_US = 20.0
LINE = re.compile(r'^JFLOOR_SHAPE (\S+) n (\d+) period_us (\S+) p10 (\S+) p90 (\S+) span_us (\S+) gap_us (\S+) '
                  r'ta_us (\S+) pre_us (\S+) submit_us (\S+) lost (\d+)(.*)$')
LADDER = re.compile(r'^JFLOOR_LADDER rungs (\d+) intercept_us (\S+) slope_us_per_kinst (\S+) r2 (\S+)')
SWEEP = re.compile(r'^JFLOOR_SWEEP points (\d+) per_group_ns (\S+) intercept_us (\S+) r2 (\S+)')


def load(path):
    out, status = {}, None
    ladder = None
    with open(path, errors='replace') as handle:
        text = handle.read().splitlines()
    for line in text:
        line = line.strip()
        m = LINE.match(line)
        if m:
            out[m.group(1)] = {'n': int(m.group(2)), 'period': float(m.group(3)), 'span': float(m.group(6)),
                               'gap': float(m.group(7)), 'ta': float(m.group(8)), 'pre': float(m.group(9)),
                               'submit': float(m.group(10)), 'lost': int(m.group(11)),
                               'bound': 'SUBMIT_BOUND' in m.group(12)}
        elif SWEEP.match(line):
            m = SWEEP.match(line)
            out['_sweep'] = {'points': int(m.group(1)), 'per_group_ns': float(m.group(2)), 'intercept': float(m.group(3)),
                             'r2': float(m.group(4))}
        elif LADDER.match(line):
            m = LADDER.match(line)
            ladder = {'rungs': int(m.group(1)), 'intercept': float(m.group(2)), 'slope': float(m.group(3)),
                      'r2': float(m.group(4))}
        elif line.startswith(('AGX_D3D12_JFLOOR:', 'METAL_JFLOOR:')):
            status = line.split()[1]
    if ladder is not None:
        out['_ladder'] = ladder
    return out, status


def sweep_verdict(ours, apple):
    """-> (verdict, delta_ns_per_group, explained_ms)"""
    so, sa = ours.get('_sweep'), apple.get('_sweep')
    if not so or not sa or so['points'] < 3 or sa['points'] < 3 or so['r2'] < 0.95 or sa['r2'] < 0.95:
        return 'SWEEP_INVALID', None, None
    delta = so['per_group_ns'] - sa['per_group_ns']
    ms = delta * GM_GROUPS_PER_FRAME / 1e6
    v = 'LAUNCH_FORM_OWNS' if ms >= 0.5 else 'LAUNCH_FORM_NOT' if ms < 0.1 else 'LAUNCH_FORM_PART'
    return v, delta, ms


def ladder_ok(d):
    lad = d.get('_ladder')
    return lad is not None and lad['rungs'] >= 2 and lad['r2'] >= 0.98 and lad['intercept'] > -1.0


def ok(v):
    return v is not None and v >= 0.0


def classify(ours, apple, pair=None):
    """-> (verdict, details dict)"""
    ex = {s: ours[s]['span'] - apple[s]['span'] for s in SHAPES
          if s in ours and s in apple and ok(ours[s]['span']) and ok(apple[s]['span'])}
    pex = {s: ours[s]['period'] - apple[s]['period'] for s in SHAPES
           if s in ours and s in apple and ok(ours[s]['period']) and ok(apple[s]['period'])
           and not ours[s]['bound']}
    d = {'span_excess': ex, 'period_excess': pex}
    if not all(s in ex for s in ('D1', 'R1', 'EI')):
        return 'INCOMPLETE', d
    barrier = (ours['D2B']['span'] - ours['D2N']['span']) - (apple['D2B']['span'] - apple['D2N']['span']) \
        if all(s in ex for s in ('D2B', 'D2N')) else None
    prelude = (ours['EI']['span'] - ours['R1']['span']) - (apple['EI']['span'] - apple['R1']['span'])
    d.update(barrier_excess=barrier, prelude_excess=prelude)
    render_floor = None
    if ladder_ok(ours) and ladder_ok(apple):
        render_floor = ours['_ladder']['intercept'] - apple['_ladder']['intercept']
        d['render_floor_excess'] = render_floor
    elif '_ladder' in ours or '_ladder' in apple:
        d['ladder_invalid'] = True
    moved = None
    if pair:
        deltas = {s: pair[s]['span'] - ours[s]['span'] for s in ('D1', 'R1', 'EI')
                  if s in pair and ok(pair[s]['span'])}
        d['pair_delta'] = deltas
        moved = any(abs(v) >= T_US or (ours[s]['span'] > 0 and abs(v) / ours[s]['span'] >= 0.30)
                    for s, v in deltas.items())
    if render_floor is not None:   # D3D12 render spans are stale: renders enter only through the ladder intercept
        common = ex['D1'] >= T_US and render_floor >= T_US
        judged = [v for k, v in ex.items() if k in ('D1', 'D2N', 'D2B')] + [render_floor]
    else:
        common = all(ex[s] >= T_US for s in ('D1', 'R1', 'EI'))
        judged = list(ex.values())
    if common and moved:
        return 'SGX_POWER_ON', d
    render_rule = (render_floor >= T_US and ex['D1'] < T_US) if render_floor is not None \
        else (ex['R1'] >= T_US and ex['D1'] < T_US)
    structural = (barrier is not None and barrier >= T_US) or render_rule or prelude >= T_US
    if structural and not moved:
        return 'FIRMWARE_JOB', d
    if common:
        return 'COMMON_UNATTRIBUTED' if pair is None else 'COMMON_NOT_SGX', d
    if all(v < T_US for v in judged):
        if any(v >= T_US for v in pex.values()):
            return 'BETWEEN_JOBS', d
        return 'NEITHER', d
    return 'MIXED', d


def report(ours, apple, pair, out=sys.stdout):
    print('shape   ours_span  apple_span  excess   ours_period  apple_period  excess', file=out)
    for s in SHAPES + LADDER_SHAPES + SWEEP_SHAPES:
        if s not in ours or s not in apple:
            continue
        o, a = ours[s], apple[s]
        print(f"{s:5s} {o['span']:10.2f} {a['span']:11.2f} {o['span'] - a['span']:+8.2f}   {o['period']:10.2f}"
              f"{'*' if o['bound'] else ' '} {a['period']:11.2f}{'*' if a['bound'] else ' '} "
              f"{o['period'] - a['period']:+8.2f}", file=out)
    verdict, d = classify(ours, apple, pair)
    if d.get('barrier_excess') is not None:
        print(f"cdm_barrier_excess_us {d['barrier_excess']:+.2f}", file=out)
    if 'prelude_excess' in d:
        print(f"indirect_prelude_excess_us {d['prelude_excess']:+.2f}", file=out)
    if 'render_floor_excess' in d:
        print(f"render_floor_excess_us {d['render_floor_excess']:+.2f} (ladder intercepts ours "
              f"{ours['_ladder']['intercept']:.2f} apple {apple['_ladder']['intercept']:.2f})", file=out)
    elif d.get('ladder_invalid'):
        print('LADDER_INVALID (fewer than 2 valid rungs, r2 < 0.98 or one side missing): render floor from R1 span',
              file=out)
    if '_sweep' in ours or '_sweep' in apple:
        sv, sd, sm = sweep_verdict(ours, apple)
        print(f"GROUP_SWEEP_VERDICT {sv}" + (f" ours-apple {sd:+.3f} ns/group x {GM_GROUPS_PER_FRAME} groups/frame = "
                                             f"{sm:+.3f} ms" if sd is not None else ""), file=out)
    if 'pair_delta' in d:
        print('pair_span_delta_us ' + ' '.join(f'{k}={v:+.2f}' for k, v in d['pair_delta'].items()), file=out)
    print(f'JFLOOR_VERDICT {verdict} (T={T_US:.0f} us; * = SUBMIT_BOUND)', file=out)
    return verdict


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('ours')
    ap.add_argument('metal')
    ap.add_argument('--pair')
    a = ap.parse_args(argv)
    ours, so = load(a.ours)
    apple, sa = load(a.metal)
    pair = load(a.pair)[0] if a.pair else None
    if so != 'PASS' or sa != 'PASS':
        print(f'JFLOOR_VERDICT INVALID (ours {so}, metal {sa})')
        return 2
    report(ours, apple, pair)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
