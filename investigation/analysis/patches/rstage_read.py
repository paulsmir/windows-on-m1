#!/usr/bin/env python3
"""rstage_read.py <session out dir> [--lo 14 --hi 84] [--signature ccccccrccrcrrccr] [--groups C0:0-5,R1:6,...]
Read-only reader of one rstage.command session (gpu-gap-review, 2026-12-05).

T1-stage.csv[.gz] (stage tool): cb,<seq>,<start s>,<end s> and
  enc,<seq>,<idx>,<render|compute>,<dispatch type>,<t0>,<t1>,<t2>,<t3>,<cpu ref>,<gpu ref>
  render: t0 geometry start, t1 geometry end, t2 pixel start, t3 pixel end; compute: t0 start, t1 end. Ticks.
  Tick scale and offset are fitted per file: per command buffer, earliest tick against the buffer's start second and
  latest tick against its end second (least squares over all buffers). No unit is assumed.
Frames: command buffers whose encoder kinds equal the signature (GravityMark HD: six compute, render, two compute,
  render, compute, two render, two compute, render = the 21 encoders of the split capture without its 5 blits).
Window: benchmark seconds [lo, hi) after the anchor = start of the buffer that follows the last gap of >= 1 s between
  buffer starts in the first 60 s (the rule of gap_groups.py).
Per render encoder, means in ms per frame:
  wait      geometry start - end of the encoder just before it (negative: it started while that one ran)
  geometry  t1 - t0;   gap  t2 - t1;   pixel  t3 - t2;   whole  t3 - t0
  early %   share of frames with wait < 0;   overlap  mean of max(0, previous end - geometry start)
  pix_wait  pixel start - end of the encoder just before it
Per group: own = sum of (end - max(start, latest earlier end)) (the split capture's rule), span = last end - first start.
L1-calls.txt (call-list tool): pass descriptions (P), calls (C) and encoder summaries (E); encoder indices there count
  blits. F1/F2/S1/T1/L1 -out.txt: scores. The last line is SESSION VALID or SESSION INVALID with the reasons
  (MACOS-SESSION-PLAN-2026-12-05.md, section 9)."""
import sys, os, gzip, re, collections, statistics as st

LOAD = {0: 'dont_care', 1: 'load', 2: 'clear'}
STORE = {0: 'dont_care', 1: 'store', 2: 'resolve', 3: 'store+resolve', 4: 'unknown', 5: 'custom_depth_store'}
FMT = {10: 'R8Unorm', 23: 'R16Uint', 24: 'R16Sint', 25: 'R16Float', 55: 'R32Float', 63: 'RG16Uint', 64: 'RG16Sint',
       65: 'RG16Float', 70: 'RGBA8Unorm', 80: 'BGRA8Unorm', 81: 'BGRA8Unorm_sRGB', 90: 'RGB10A2Unorm', 92: 'RG11B10Float',
       110: 'RGBA16Unorm', 112: 'RGBA16Snorm', 113: 'RGBA16Uint', 114: 'RGBA16Sint', 115: 'RGBA16Float',
       125: 'RGBA32Float', 250: 'Depth16Unorm', 252: 'Depth32Float', 253: 'Stencil8', 255: 'Depth24Unorm_Stencil8',
       260: 'Depth32Float_Stencil8', 261: 'X32_Stencil8'}   # names from memory of the platform header: the number is printed too; check any that matters


def arg(name, default):
    return sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default


def opener(p):
    if not os.path.exists(p) and os.path.exists(p + '.gz'):
        p += '.gz'
    return gzip.open(p, 'rt', errors='replace') if p.endswith('.gz') else open(p, errors='replace')


def score(path):
    try:
        m = re.findall(r'Score: (\d+)', open(path, errors='replace').read())
        return int(m[-1]) if m else None
    except OSError:
        return None


def stage(path, sig, groups, lo, hi):
    head = ''; cb = {}; enc = collections.defaultdict(list)
    try:
        fh = opener(path)
    except OSError:
        print('STAGE_INVALID file missing', path); return None
    for l in fh:
        if l.startswith('#'):
            head = l.strip(); continue
        f = l.rstrip().split(',')
        if f[0] == 'cb':
            cb[int(f[1])] = (float(f[2]), float(f[3]))
        elif f[0] == 'enc':
            enc[int(f[1])].append((int(f[2]), f[3], int(f[4]), [int(x) for x in f[5:9]]))
    print('STAGE_HEADER', head)
    print('STAGE_ROWS command buffers', len(cb), 'with encoder rows', len(enc), 'encoder rows', sum(map(len, enc.values())))
    if 'stage_boundary=1' not in head:
        print('STAGE_INVALID stage sampling was off: no per-stage numbers in this file'); return None
    # Tick -> seconds, robust against stale samples: an encoder with no work writes no sample and its slots keep OLD ticks.
    # Stale ticks are always older, so the latest tick of a command buffer is a real sample: fit latest tick against the
    # buffer's end second by the medians of the lower and upper halves (in time order), then drop every sample that does
    # not fall inside its own command buffer's [start - 2 ms, end + 2 ms].
    pts = sorted((cb[s][1], max(t for _, kk, _, tt in es for t in (tt if kk == 'render' else tt[:2])))
                 for s, es in enc.items() if s in cb and any(any(tt) for _, _, _, tt in es))
    if len(pts) < 40:
        print('STAGE_INVALID too few resolved samples'); return None
    h = len(pts) // 2; lo_p, hi_p = pts[:h], pts[h:]
    my0, mx0 = st.median(y for y, _ in lo_p), st.median(x for _, x in lo_p)
    my1, mx1 = st.median(y for y, _ in hi_p), st.median(x for _, x in hi_p)
    k = (my1 - my0) / (mx1 - mx0); off = st.median(y - k * x for y, x in pts)
    sec = lambda t: k * t + off
    stale = 0
    for s, es in enc.items():
        if s not in cb: continue
        a0, b0 = cb[s][0] - 0.002, cb[s][1] + 0.002
        for e in es:
            for j, t in enumerate(e[3]):
                if t and not (a0 <= sec(t) <= b0): e[3][j] = 0; stale += 1
    res = sorted(abs(sec(x) - y) for y, x in pts)
    print(f'STAGE_TICKS seconds per tick {k:.6e} (1e-9 = nanoseconds) latest-sample-to-buffer-end residual median {res[len(res) // 2] * 1e6:.1f} us p99 {res[int(len(res) * .99)] * 1e6:.1f} us; stale samples dropped {stale}')
    seqs = sorted(cb)
    kinds = {s: ''.join('r' if kk == 'render' else 'c' for _, kk, _, _ in sorted(enc.get(s, []))) for s in seqs}
    print('STAGE_SIGNATURES', collections.Counter(kinds.values()).most_common(3), 'wanted', sig)
    fr = [s for s in seqs if kinds[s] == sig]
    if not fr:
        print('STAGE_INVALID no command buffer has the wanted encoder pattern'); return None
    starts = [cb[s][0] for s in fr]; anchor = starts[0]
    for a, b in zip(starts, starts[1:]):
        if a - starts[0] > 60: break
        if b - a >= 1.0: anchor = b
    win = [s for s in fr if lo <= cb[s][0] - anchor < hi]
    if len(win) < 100:
        print(f'STAGE_INVALID only {len(win)} frames in benchmark seconds {lo:g}-{hi:g}'); return None
    period = (cb[win[-1]][0] - cb[win[0]][0]) / (len(win) - 1) * 1e3
    bad = sum(1 for s in win for _, kk, _, tt in enc[s] if any(t == 0 for t in (tt if kk == 'render' else tt[:2])))
    print(f'STAGE_WINDOW benchmark seconds {lo:g}-{hi:g}: frames {len(win)} period {period:.3f} ms ({1000 / period:.2f} per second) encoder rows with an unresolved sample {bad}')
    acc = collections.defaultdict(lambda: collections.defaultdict(list)); gacc = collections.defaultdict(lambda: collections.defaultdict(list))
    dt = collections.defaultdict(collections.Counter); never = collections.Counter()
    for s in win:
        es = sorted(enc[s]); iv = []
        for i, kk, d, tt in es:
            a, b = (tt[0], tt[3]) if kk == 'render' else (tt[0], tt[1])
            iv.append((sec(a) if a else None, sec(b) if b else None))
            if kk == 'compute': dt[i][d] += 1
        for i, kk, d, tt in es:
            if kk != 'render' or not all(tt) or i == 0 or iv[i - 1][1] is None: continue
            t = [sec(x) for x in tt]; pe = iv[i - 1][1]; r = acc[i]
            r['wait'].append((t[0] - pe) * 1e3); r['geometry'].append((t[1] - t[0]) * 1e3); r['gap'].append((t[2] - t[1]) * 1e3)
            r['pixel'].append((t[3] - t[2]) * 1e3); r['whole'].append((t[3] - t[0]) * 1e3)
            r['overlap'].append(max(0.0, pe - t[0]) * 1e3); r['pix_wait'].append((t[2] - pe) * 1e3)
        latest = None; own = []
        for a, b in iv:
            if a is None or b is None: own.append(None); continue
            own.append(max(0.0, b - (a if latest is None else max(a, latest))) * 1e3); latest = b if latest is None else max(latest, b)
        for i, o in enumerate(own):
            if o is None: never[i] += 1
        for g, ix in groups.items():
            ok = [i for i in ix if i < len(own) and own[i] is not None]     # an encoder with no work has no sample: it counts as zero
            if not ok: continue
            gacc[g]['own'].append(sum(own[i] for i in ok)); gacc[g]['span'].append((max(iv[i][1] for i in ok) - min(iv[i][0] for i in ok)) * 1e3)
        okv = [(a, b) for a, b in iv if a is not None and b is not None]
        if okv:
            gacc['frame']['busy'].append((max(b for _, b in okv) - min(a for a, _ in okv)) * 1e3)
    name = {i: g + (chr(97 + ix.index(i)) if len(ix) > 1 else '') for g, ix in groups.items() for i in ix}
    print('RENDER pass enc n | wait geometry gap pixel whole | early% overlap pix_wait   (ms per frame, means)')
    for i in sorted(acc):
        r = acc[i]; n = len(r['wait']); m = lambda q: st.mean(r[q])
        print(f"RENDER {name.get(i, '?'):4s} {i:2d} {n:5d} | {m('wait'):+.3f} {m('geometry'):.3f} {m('gap'):+.3f} {m('pixel'):.3f} {m('whole'):.3f} | "
              f"{100 * sum(w < 0 for w in r['wait']) / n:5.1f} {m('overlap'):.3f} {m('pix_wait'):+.3f}")
    print("GROUP name n | own span   (own = time not covered by earlier encoders: the split capture's rule)")
    tot = 0
    for g in groups:
        if gacc[g]['own']:
            tot += st.mean(gacc[g]['own']); print(f"GROUP {g} {len(gacc[g]['own'])} | {st.mean(gacc[g]['own']):.3f} {st.mean(gacc[g]['span']):.3f}")
    if gacc['frame']['busy']:
        b = st.mean(gacc['frame']['busy'])
        print(f'GROUP sum-own {tot:.3f} first-start-to-last-end {b:.3f} period {period:.3f} outside {period - b:+.3f}')
    print('STAGE_UNSAMPLED encoder index: frames without a usable sample (an encoder with no work writes none; counted as zero):', dict(sorted(never.items())))
    print('DISPATCH_TYPE per compute encoder index (0 serial, 1 concurrent):', {i: dict(c) for i, c in sorted(dt.items())})
    return period


def calls(path):
    if not os.path.exists(path) and not os.path.exists(path + '.gz'):
        print('CALLS missing', path); return
    P = {}; C = collections.defaultdict(list); E = collections.defaultdict(list); head = []
    for l in opener(path):
        f = l.rstrip('\n').split(' ', 3)
        if l.startswith('#'): head.append(l.strip())
        elif f[0] == 'P' and len(f) == 4: P[(int(f[1]), int(f[2]))] = f[3]
        elif f[0] == 'C' and len(f) == 4: C[(int(f[1]), int(f[2]))].append(f[3])
        elif f[0] == 'E' and len(f) == 4: E[int(f[1])].append((int(f[2]), f[3]))
    for h in head: print('CALLS_HEADER', h)
    pat = lambda v: ''.join(e.split()[0][0] for _, e in sorted(v))
    sig = collections.Counter(pat(v) for v in E.values())
    print('CALLS_SIGNATURES (c compute, r render, b blit)', sig.most_common(3), 'command buffers', len(E))
    main = sig.most_common(1)[0][0] if sig else ''
    types = collections.defaultdict(collections.Counter); ncalls = collections.defaultdict(collections.Counter)
    for s, v in E.items():
        if pat(v) != main: continue
        for i, e in v:
            w = e.split(); types[i][(w[0], w[2])] += 1; ncalls[i][int(w[4])] += 1
    print('CALLS_ENCODERS index: (kind, dispatch type) x frames | calls per encoder x frames  (frames with the main pattern)')
    for i in sorted(types): print(f'  {i:2d}: {dict(types[i])} | {dict(ncalls[i].most_common(3))}')
    full = sorted({s for s, _ in list(P) + list(C)})
    print('CALLS_FULL command buffers logged in full:', full)
    att = re.compile(r'(\w+)\[(\d+)x(\d+) fmt (\d+) samples (\d+) load (\d+) store (\d+) level (\d+) slice (\d+) resolve (\d+)\]')
    for s in full[:1]:
        print(f'CALLS_FRAME command buffer {s}')
        for i in sorted({i for ss, i in list(P) + list(C) if ss == s}):
            if (s, i) in P:
                for n, w, h, fm, sa, lo_, stv, lv, sl, rs in att.findall(P[(s, i)]):
                    print(f'  enc {i:2d} PASS {n}: {w}x{h} {FMT.get(int(fm), "?")} (format {fm}) samples {sa} load {LOAD.get(int(lo_), lo_)} store {STORE.get(int(stv), stv)}'
                          f'{" resolve target" if rs == "1" else ""}{" level " + lv if lv != "0" else ""}{" slice " + sl if sl != "0" else ""}')
                print(f'  enc {i:2d} PASS {P[(s, i)].rsplit("]", 1)[-1].strip()}')
            kinds = collections.Counter(c.split()[0] for c in C.get((s, i), []))
            ex = [c for c in C.get((s, i), []) if not c.startswith(('render_pipeline', 'compute_pipeline'))]
            print(f'  enc {i:2d} CALLS {dict(kinds)}' + (f' | first: {ex[0]}' if ex else '') + (f' | last: {ex[-1]}' if len(ex) > 1 else ''))
            # every dispatch and draw in order, run-length encoded (identifies kernels by grid and threads per group)
            seq = []
            for c in ex:
                c = re.sub(r' offset \d+', '', c)
                if seq and seq[-1][0] == c: seq[-1][1] += 1
                else: seq.append([c, 1])
            if len(ex) > 2:
                print(f'  enc {i:2d} ORDER ' + ' ; '.join((f'{n} x ' if n > 1 else '') + c for c, n in seq))
    if len(full) > 1:
        idx = sorted({i for _, i in list(P) + list(C)})
        same = all([c.split()[0] for c in C.get((full[0], i), [])] == [c.split()[0] for c in C.get((s, i), [])] and
                   P.get((full[0], i)) == P.get((s, i)) for s in full[1:] for i in idx)
        print('CALLS_STABLE the command buffers logged in full have the same passes and call kinds per encoder:', same)


def main():
    d = sys.argv[1]; lo = float(arg('--lo', 14)); hi = float(arg('--hi', 84)); sig = arg('--signature', 'ccccccrccrcrrccr')
    gs = arg('--groups', 'C0:0-5,R1:6,C2:7-8,R3:9,C4:10,R5:11-12,C6:13-14,R7:15'); groups = collections.OrderedDict()
    for g in gs.split(','):
        n, r = g.split(':'); a, _, b = r.partition('-'); groups[n] = list(range(int(a), int(b or a) + 1))
    sc = {t: score(os.path.join(d, f'{t}-out.txt')) for t in ('F1', 'S1', 'T1', 'L1', 'F2')}
    print('SCORES', sc)
    period = stage(os.path.join(d, 'T1-stage.csv'), sig, groups, lo, hi)
    calls(os.path.join(d, 'L1-calls.txt'))
    v = []
    f1, f2 = sc['F1'], sc['F2']
    if not f1 or not f2: v.append('a plain run has no score')
    elif abs(f1 - f2) / f1 > 0.005: v.append(f'F1 and F2 differ by {100 * abs(f1 - f2) / f1:.2f} % (limit 0.5): drift')
    for t, lim in (('S1', 0.02), ('T1', 0.03), ('L1', 0.03)):
        if not sc[t]: v.append(f'{t} has no score (insertion refused or the run died)')
        elif f1 and (f1 - sc[t]) / f1 > lim: v.append(f'{t} score {sc[t]} is {100 * (f1 - sc[t]) / f1:.1f} % below F1 (limit {100 * lim:g})')
    if period is None: v.append('no stage table')
    for f in sorted(x for x in os.listdir(d) if x.startswith('therm-')):
        m = re.search(r'CPU_Speed_Limit\s*=\s*(\d+)', open(os.path.join(d, f), errors='replace').read())
        if m and int(m.group(1)) < 100: v.append(f'{f}: CPU speed limit {m.group(1)}')
    print('SESSION', 'VALID' if not v else 'INVALID: ' + '; '.join(v))


if __name__ == '__main__':
    main()
