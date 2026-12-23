#!/usr/bin/env python3
"""Read an in-run variant comparison (agx_win32_shader_ab.h): the GPU time of the job that holds the tested kernel, by the
variant the frame ran.

Usage: agx_ab_read.py DUMP.txt[.gz] --kernel 7aa43c6c=A,Acopy,L1,L2a,L12,PAD,L4,m183 [--kernel ...] [--window 5 165]
                      [--known 7aa43c6c:m183:-0.39:0.10] [--csv frames.csv] [--stats 7aa43c6c]
DUMP is the text dump of a trace with keywords 0x3 (KMD JobDone, UMD FrameMark, Dispatch, Submit).

Kit form: agx_ab_read.py DUMP --list LIST --umd UMD_LOG [--gates FILE], runs under python3 -I. LIST is the driver's list file; its
comment lines carry the rest: "#name TAG INDEX NAME", "#control TAG NAME MIN_MS", "#known TAG:NAME:MS:TOLERANCE",
"#window FROM TO", "#stats TAG",
"# gate TAG INDEX exact|float" (the verdict class each variant needs; every variant has one). The *.agxr files lie next to LIST. FILE has a line "TAG INDEX VERDICT" per gated variant.
Every line then starts with AB_ and the last one is AB_RESULT VALID <kernels> or AB_RESULT VOID <reasons>.
  AB_REFUSED <kernel> <name>: the driver did not take this variant and ran its own code in the variant's frames. The
                              variant has no result (AB_NOT_MEASURED); the others stand, unless it is the A copy or a control
  AB_OWN <kernel> SAME | OTHER: the driver's own compile against the A copy's file, byte count and hash
  AB_CONTROL <kernel> <name> <d> +- <e> OK | FAIL    the known slower variant must show: d >= MIN_MS and d > 5 e

Per kernel: every launch of a frame must name one variant and lie in one job, else the frame is dropped (counted). The
variant of each frame must equal the registered order, else AB_FAIL order. Blocks of 2n consecutive frames (one row of the
order and its mirror) give one difference to variant 0 per variant, so a linear drift cancels; a block with a missing frame
is dropped whole, so every variant has the same number of frames. Estimate = 10 % trimmed mean over the blocks,
error = its winsorized standard error.
--stats TAG (APPLE_AGX_D3D12_AB_STATS=1): also the 3D time (firmware geometry end to 3D end) of the first three render jobs
after TAG's job, with the pixel statistic on (A, Acopy) and off (off, offcopy) in the order of 4; frames without exactly
four render jobs before the next frame's TAG job are dropped.
Fixed verdict lines:
  AB_NOISE <kernel> <d> +- <e> OK | FAIL    variant 1 is the A copy: FAIL when |d| > 2.5 e, and then nothing of this kernel counts
  AB_KNOWN <kernel> <name> <d> +- <e> OK | FAIL    --known: |d - expected| <= 2 sqrt(e^2 + tolerance^2)
"""
import argparse
import bisect
import os
import pathlib
import collections
import csv
import io
import math
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))     # python3 -I leaves it out
import agx_ab_blob as blob
import agx_etw_frame_budget as etw
import agx_etw_schema as schema


def order(n, frame):
    """agx_ab_variant() of agx_win32_shader_ab.h (tests/test_agx_shader_ab.py compares them)."""
    j, block = frame % n, frame // n
    row = block // 2 % (n // 2) + (n // 2 if block & 1 else 0)
    w = 0 if j == 0 else (j + 1) // 2 if j & 1 else n - j // 2
    return (w + row) % n


def estimate(d, trim=0.1):
    d = sorted(d)
    n, k = len(d), int(len(d) * trim)
    if n < 8:
        return float('nan'), float('nan')
    core = d[k:n - k]
    wins = [core[0]] * k + core + [core[-1]] * k
    mean = sum(wins) / n
    sd = math.sqrt(sum((x - mean) ** 2 for x in wins) / (n - 1))
    return sum(core) / len(core), sd / ((1 - 2 * trim) * math.sqrt(n))


def blocks(frames, n):
    """frames {number: (variant, ms)} -> [(first frame, [mean ms per variant])] of complete 2n-frame blocks."""
    out = []
    if not frames:
        return out
    for b in range(min(frames) // (2 * n), max(frames) // (2 * n) + 1):
        want = range(b * 2 * n, (b + 1) * 2 * n)
        if any(f not in frames for f in want):
            continue
        sums = [0.0] * n
        for f in want:
            sums[frames[f][0]] += frames[f][1] / 2
        out.append((b * 2 * n, sums))
    return out


def collect(events, tags):
    """(per tag {frame: (variant, ms, qpc)}, dropped {tag: Counter}, frequency) of the process with the tested dispatches."""
    pids = collections.Counter(p for _, name, p, f in events if name == schema.DISPATCH_EVENT and f['Split'] >> 8 & 0xff)
    if not pids:
        raise SystemExit('AB_FAIL no dispatch names a variant')
    pid = pids.most_common(1)[0][0]
    _, umd_qpc, _ = etw.submit_join(events, pid)
    fence_at = {q: fence for fence, q in umd_qpc.items()}
    # every compute submit, also those outside the proven part of the join (fence None): leaving them out would give a
    # dispatch at the edge of the trace to a later frame's job
    owners = sorted((f['Qpc'], f['Recorded'], fence_at.get(f['Qpc'])) for _, name, p, f in events
                    if p == pid and name == schema.SUBMIT_EVENT and f['Kind'] == schema.SUBMIT_KIND_COMPUTE and
                    not f['Status'] & etw.JOIN_HRESULT_FAILED)
    keys = [o[0] for o in owners]
    jobs = {f['Fence']: f for _, name, _, f in events if name == schema.JOB_DONE_EVENT and f['ProcessId'] == pid}
    hz = next(iter(jobs.values()))['QpcFrequency']
    launches = {t: collections.OrderedDict() for t in tags}
    last, high = {}, {}
    for d in sorted((f for _, name, p, f in events if p == pid and name == schema.DISPATCH_EVENT), key=lambda f: f['Sequence']):
        tag, word = d['ShaderHash'], d['Split']
        if tag not in launches or not word >> 8 & 0xff:
            continue
        low = word >> 16
        if tag in last and low < last[tag] and last[tag] - low > 0x8000:
            high[tag] = high.get(tag, 0) + 0x10000      # the event carries 16 bits of the frame number
        last[tag] = low
        launches[tag].setdefault(low + high.get(tag, 0), []).append(d)
    out, dropped = {}, {}
    for tag, frames in launches.items():
        out[tag], dropped[tag] = {}, collections.Counter()
        for frame, ds in frames.items():
            fences = set()
            for d in ds:
                i = bisect.bisect_left(keys, d['Qpc'])
                while i < len(owners) and owners[i][1] < d['Sequence']:
                    i += 1
                fences.add(owners[i][2] if i < len(owners) else None)
            variants = {(d['Split'] >> 8 & 0xff) - 1 for d in ds}
            job = jobs.get(next(iter(fences))) if len(fences) == 1 else None    # fence None: no job
            ms = etw._block_ms(job) if job else None
            if len(variants) != 1:
                dropped[tag]['several_variants'] += 1
            elif len(fences) != 1:
                dropped[tag]['several_jobs'] += 1
            elif ms is None:
                dropped[tag]['no_time'] += 1
            else:
                out[tag][frame] = (variants.pop(), ms, ds[0]['Qpc'], job['Fence'])
    return out, dropped, hz, pid


def renders(events, tag, jobs_of):
    """{'R1' | 'R3' | 'R5': {frame: (variant of 4, 3D ms, qpc)}} for the frames of tag; jobs_of {frame: (fence, qpc)}."""
    fences = {f['Fence']: f for _, name, _, f in events if name == schema.JOB_DONE_EVENT and
              f['JobInfo'] & schema.JOB_INFO_UMD_BATCH}
    pid = fences[next(iter(jobs_of.values()))[0]]['ProcessId']
    order_ = sorted(k for k, f in fences.items() if f['ProcessId'] == pid)
    out = {'R1': {}, 'R3': {}, 'R5': {}}
    for frame, (fence, qpc) in jobs_of.items():
        if frame + 1 not in jobs_of:
            continue
        inner = order_[bisect.bisect_right(order_, fence):bisect.bisect_left(order_, jobs_of[frame + 1][0])]
        rs = [fences[k] for k in inner if not fences[k]['JobInfo'] & schema.JOB_INFO_COMPUTE]
        if len(rs) != 4 or any(r['Completion'] or not r['FirmwareStamps'] & etw.FW_STAMP_3D or
                               not 0 < r['FwTaEnd'] <= r['FwStamp3dEnd'] for r in rs):
            continue
        for name, r in zip(out, rs):
            out[name][frame] = (order(4, frame), (r['FwStamp3dEnd'] - r['FwTaEnd']) * 1e3 / r['QpcFrequency'], qpc)
    return out


def report(tag, names, frames, hz, window, known, out, keep_est=None):
    n = len(names)
    wrong = [f for f, r in frames.items() if r[0] != order(n, f)]
    if wrong or not frames:
        print('AB_FAIL order %s: %d of %d frames ran another variant than registered' % (tag, len(wrong), len(frames)), file=out)
        return False
    t0 = min(r[2] for r in frames.values())
    sec = lambda f: (frames[f][2] - t0) / hz
    keep = {f: r[:2] for f, r in frames.items() if window[0] <= sec(f) < window[1]}
    bs = blocks(keep, n)
    print('AB %s: %d frames, %d complete blocks, %d frames per variant, A %.4f ms' % (
        tag, len(keep), len(bs), 2 * len(bs), sum(s[0] for _, s in bs) / max(1, len(bs))), file=out)
    if len(bs) < 8:
        print('AB_FAIL %s: fewer than 8 complete blocks' % tag, file=out)
        return False
    ok, est = True, {}
    for v in range(1, n):
        est[names[v]] = d, e = estimate([s[v] - s[0] for _, s in bs])
        parts = []
        for lo in range(int(window[0]) // 10 * 10, int(min(window[1], 1 + max(map(sec, keep)))), 10):
            part = [s[v] - s[0] for f, s in bs if lo <= sec(f) < lo + 10]
            parts.append('%+.3f' % (sum(part) / len(part)) if part else '-')
        print('  %-8s %+.4f +- %.4f   per 10 s: %s' % (names[v], d, e, ' '.join(parts)), file=out)
    if keep_est is not None:
        keep_est.update({(tag, k): x for k, x in est.items()})
    d, e = est[names[1]]
    ok = abs(d) <= 2.5 * e
    print('AB_NOISE %s %+.4f +- %.4f %s' % (tag, d, e, 'OK' if ok else 'FAIL'), file=out)
    for name, expected, tolerance in known:
        d, e = est[name]
        good = abs(d - expected) <= 2 * math.hypot(e, tolerance)
        print('AB_KNOWN %s %s %+.4f +- %.4f expected %+.4f +- %.4f %s' % (tag, name, d, e, expected, tolerance,
                                                                         'OK' if good else 'FAIL'), file=out)
        ok = ok and good
    return ok


GATE_CLASS = {'image': ('PASS_EXACT',), 'exact': ('PASS_EXACT', 'PASS_SORTED'), 'float': ('PASS_EXACT', 'PASS_SORTED', 'PASS_FLOAT_OPSCALE')}


def kit_args(path):
    """LIST -> (reader arguments, {tag: {index: file or None}}, names, [(tag, name, min ms)], {(tag, index): gate class})."""
    names, files, args, control, need = {}, {}, [], [], {}
    for line in pathlib.Path(path).read_text().splitlines():
        w = line.split()
        if not w:
            continue
        if w[0] == '#name':
            names.setdefault(w[1], {})[int(w[2])] = w[3]
        elif w[:2] == ['#', 'gate']:
            need[w[2], int(w[3])] = w[4]
        elif w[0] == '#control':
            control.append((w[1], w[2], float(w[3])))
        elif w[0] in ('#known', '#stats'):
            args += ['--' + w[0][1:], w[1]]
        elif w[0] == '#window':
            args += ['--window', w[1], w[2]]
        elif w[0][0] != '#':
            local = None if w[2] == '-' else os.path.join(os.path.dirname(os.path.abspath(path)), w[2].replace('\\', '/').split('/')[-1])
            files.setdefault(w[0][8:], {})[int(w[1])] = local
    for tag, fs in files.items():
        if sorted(names.get(tag, {})) != sorted(fs):
            raise SystemExit('AB_RESULT VOID list_names_%s' % tag)
        if any(need.get((tag, i)) not in GATE_CLASS for i, p in fs.items() if p):
            raise SystemExit('AB_RESULT VOID list_gates_%s' % tag)
        args += ['--kernel', tag + '=' + ','.join(names[tag][i] for i in sorted(fs))]
    return args, files, names, control, need


def kit_receipts(umd, files, names, pid, out):
    """The files of the list the driver took, in the traced process -> (reasons against the run, {(tag, name)} refused)."""
    setup, seen, why, own, refused = None, {}, [], {}, set()
    with etw.open_dump(umd) as f:
        for line in f:
            if not line.startswith('measure-d3d12-ab-') or 'pid=%d ' % pid not in line:
                continue
            v = [int(x, 16) for x in line.split(' qpc=')[1].split()[1:]]
            if line.startswith('measure-d3d12-ab-setup '):
                setup = v[0]
            elif line.startswith('measure-d3d12-ab-own '):
                own.setdefault(v[0], v[1:3])
            elif line.startswith('measure-d3d12-ab-variant '):
                old = seen.get((v[0], v[1]))
                if not old or old[0] == 1:      # one refusal of several pipelines is a refusal
                    seen[v[0], v[1]] = v[2:6]
    if setup != 1:
        return ['setup_state_%s' % setup], refused
    for tag, fs in files.items():
        for i, path in fs.items():
            if path is None:
                continue
            data = pathlib.Path(path).read_bytes()
            code = data[64 if data[4] == 2 else 32:]
            got = seen.get((int(tag, 16), i))
            if not got or got[0] != 1:
                print('AB_REFUSED %s %s: %s' % (tag, names[tag][i], 'no receipt' if not got else 'state %d' % got[0]), file=out)
                refused.add((tag, names[tag][i]))
                if not got or i == 1:       # no receipt: unknown what ran; without the A copy the noise is unknown
                    why.append('refused_%s_%s' % (tag, names[tag][i]))
            elif got[2:] != [len(code), blob.fnv(code)]:
                print('AB_REFUSED %s %s: another binary than the file' % (tag, names[tag][i]), file=out)
                why.append('binary_%s_%s' % (tag, names[tag][i]))
            if i == 1 and int(tag, 16) in own:
                print('AB_OWN %s %s' % (tag, 'SAME' if own[int(tag, 16)] == [len(code), blob.fnv(code)] else 'OTHER'), file=out)
    return why, refused


def kit(a, out):
    """The kit form -> exit code; the last line is AB_RESULT."""
    lines = io.StringIO()
    args, files, names, control, need = kit_args(a.list)
    why, est, refused = [], {}, set()
    try:
        if main([a.dump] + args + (['--csv', a.csv] if a.csv else []), lines, est):
            why.append('reader')
    except SystemExit as e:
        print(e, file=lines)
        why.append('reader')
    if 'pid' in est:
        bad, refused = kit_receipts(a.umd, files, names, est['pid'], out)
        why += bad
    if not a.gates:
        why.append('no_gate_results')
    else:
        verdict = {(w[0], int(w[1])): w[2] for w in map(str.split, pathlib.Path(a.gates).read_text().splitlines()) if len(w) >= 3}
        for tag, fs in files.items():
            for i, path in fs.items():
                if path is None:
                    continue
                v = verdict.get((tag, i), 'MISSING')
                print('AB_GATE %s %s %s' % (tag, names[tag][i], v), file=out)
                if v not in GATE_CLASS[need[tag, i]] and (tag, names[tag][i]) not in refused:
                    why.append('gate_%s_%s' % (tag, names[tag][i]))
    current = None
    for line in lines.getvalue().splitlines():
        head = line.split()
        if line.startswith('AB ') and ': ' in line and head[1].endswith(':'):
            current = head[1][:-1]
        if line.startswith('  ') and head and (current, head[0]) in refused:
            line = 'AB_NOT_MEASURED %s %s: these frames ran the driver\'s own code' % (current, head[0])
        print(line if line.startswith('AB_') else 'AB_ ' + line.strip(), file=out)
    for tag, name, least in control:
        d, e = est.get((tag, name), (float('nan'),) * 2)
        good = d >= least and d > 5 * e and (tag, name) not in refused
        print('AB_CONTROL %s %s %+.4f +- %.4f %s' % (tag, name, d, e, 'OK' if good else 'FAIL'), file=out)
        if not good:
            why.append('control_%s' % tag)
    for tag in files:
        if tag not in [c[0] for c in control]:
            why.append('no_control_%s' % tag)
    print('AB_RESULT ' + ('VOID ' + ','.join(why) if why else 'VALID ' + ','.join(files)), file=out)
    return 1 if why else 0


def main(argv=None, out=sys.stdout, est=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dump')
    ap.add_argument('--kernel', action='append', default=[])
    ap.add_argument('--list')
    ap.add_argument('--umd')
    ap.add_argument('--gates')
    ap.add_argument('--window', nargs=2, type=float, default=(5.0, 165.0))
    ap.add_argument('--known', action='append', default=[])
    ap.add_argument('--csv')
    ap.add_argument('--stats')
    a = ap.parse_args(argv)
    if a.list:
        if a.kernel or not a.umd:
            ap.error('--list needs --umd and no --kernel')
        return kit(a, out)
    if not a.kernel:
        ap.error('--kernel or --list')
    names = {}
    for k in a.kernel:
        tag, _, rest = k.partition('=')
        names[int(tag, 16)] = rest.split(',')
        if len(names[int(tag, 16)]) not in (2, 4, 6, 8):
            ap.error('a kernel has 2, 4, 6 or 8 variants')
    known = collections.defaultdict(list)
    for k in a.known:
        tag, name, expected, tolerance = k.split(':')
        if name not in names.get(int(tag, 16), ()):
            ap.error('--known names an unknown variant')
        known[int(tag, 16)].append((name, float(expected), float(tolerance)))
    with etw.open_dump(a.dump) as f:
        events = etw.read_dump(f)
    frames, dropped, hz, pid = collect(events, set(names))
    if est is not None:
        est['pid'] = pid
    ok = True
    for tag, ns in names.items():
        print('AB %08x dropped %s' % (tag, dict(dropped[tag])), file=out)
        ok = report('%08x' % tag, ns, frames[tag], hz, a.window, known[tag], out, est) and ok
    if a.stats:
        tag = int(a.stats, 16)
        if not frames.get(tag):
            raise SystemExit('AB_FAIL --stats names a kernel without frames')
        for name, fr in renders(events, tag, {f: (r[3], r[2]) for f, r in frames[tag].items()}).items():
            report(name + '-3D', ['A', 'Acopy', 'off', 'offcopy'], fr, hz, a.window, (), out)     # judged on its own lines
    if a.csv:
        with open(a.csv, 'w', newline='') as f:
            w = csv.writer(f)
            w.writerow(['kernel', 'frame', 'variant', 'ms', 'qpc'])
            for tag in names:
                for fr, (v, ms, q, _) in sorted(frames[tag].items()):
                    w.writerow(['%08x' % tag, fr, names[tag][v], '%.6f' % ms, q])
    print('AB_VERDICT', 'PASS' if ok else 'FAIL', file=out)
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
