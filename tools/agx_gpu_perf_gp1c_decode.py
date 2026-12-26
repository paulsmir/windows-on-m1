#!/usr/bin/env python3
"""Decode the GP1c receipts (render_gpu_perf_hist.h, version 1).

  hist <Wom1GpuPerfHist.bin> [--since earlier.bin]   temp x target and power x target tables (ms per cell, counts),
                                                     per-row share of time at target 6, and the first rows where
                                                     the target leaves 6
  live <Wom1FastDieLive.bin>                         the ring of live fast-die words, oldest to newest

Ticks follow GP1: the interval since the previous job-completion sample goes to that sample's cell; gaps > 50 ms add
no time. --since subtracts an earlier snapshot of the same boot (one run's table)."""
import argparse
import struct
import sys

TB, PB, ST, RING = 32, 21, 7, 16
HDR = struct.Struct('<6I2Q')
HIST_SIZE = HDR.size + TB * ST * 8 + TB * ST * 4 + PB * ST * 8 + PB * ST * 4
HIST_SIZE += (-HIST_SIZE) % 8
LIVE_HDR = struct.Struct('<4I')
ENTRY = struct.Struct('<Q6I10I')
LIVE_SIZE = LIVE_HDR.size + RING * ENTRY.size
A_NAMES = ('A.release', 'A.target', 'A.offset', 'A.temp_c', 'A.actual', 'A.target_pstate')
G_NAMES = ('G.flag', 'G.target', 'G.release', 'G.analog_offset', 'G.target_delta', 'G.kp', 'G.ki', 'G.control',
           'G.transfer', 'G.override')
FLOAT_G = {'G.kp', 'G.ki', 'G.control'}


def temp_label(i):
    return '<40' if i == 0 else '>=100' if i == TB - 1 else '%d-%d' % (40 + 2 * (i - 1), 41 + 2 * (i - 1))


def power_label(i):
    return '>=10W' if i == PB - 1 else '%.1f-%.1fW' % (i * 0.5, i * 0.5 + 0.5)


def decode_hist(blob):
    if len(blob) < HIST_SIZE:
        raise ValueError('Wom1GpuPerfHist too short: %d bytes (want %d)' % (len(blob), HIST_SIZE))
    v = HDR.unpack_from(blob, 0)
    if v[0] != 1 or v[1] != HIST_SIZE:
        raise ValueError('unsupported Wom1GpuPerfHist version %d size %d (want 1/%d)' % (v[0], v[1], HIST_SIZE))
    o = HDR.size
    def grab(fmt, n, rows):
        nonlocal o
        flat = struct.unpack_from('<%d%s' % (rows * ST, fmt), blob, o); o += struct.calcsize('<%d%s' % (rows * ST, fmt))
        return [list(flat[r * ST:(r + 1) * ST]) for r in range(rows)]
    tt = grab('Q', 8, TB); tc = grab('I', 4, TB); pt = grab('Q', 8, PB); pc = grab('I', 4, PB)
    return dict(samples=v[2], invalid=v[3], gaps=v[4], freq=v[6], temp_ticks=tt, temp_count=tc, power_ticks=pt,
                power_count=pc)


def since(later, earlier):
    if earlier['samples'] > later['samples']:
        raise ValueError('the earlier snapshot has more samples (another boot?)')
    d = dict(later)
    for k in ('samples', 'invalid', 'gaps'):
        d[k] = later[k] - earlier[k]
    for k in ('temp_ticks', 'temp_count', 'power_ticks', 'power_count'):
        d[k] = [[a - b for a, b in zip(ra, rb)] for ra, rb in zip(later[k], earlier[k])]
    return d


def table(d, kind, min_ms=200.0):
    """rows: (label, total_ms, [ms per target 0..6], share_t6) for rows with time."""
    ticks = d['%s_ticks' % kind]; lab = temp_label if kind == 'temp' else power_label
    f = d['freq'] or 1
    rows = []
    for i, r in enumerate(ticks):
        ms = [t * 1000.0 / f for t in r]; tot = sum(ms)
        if tot > 0:
            rows.append((lab(i), tot, ms, (ms[6] / tot) if tot else 0.0, i))
    first_drop = next((r[0] for r in rows if r[1] >= min_ms and r[3] < 0.80), None)
    return rows, first_drop


def report_hist(d):
    out = ['Wom1GpuPerfHist v1: %d samples, %d gaps, %d invalid' % (d['samples'], d['gaps'], d['invalid'])]
    for kind in ('temp', 'power'):
        rows, drop = table(d, kind)
        out.append('%s x target (ms; t1..t6; share t6):' % kind)
        for lab, tot, ms, s6, _ in rows:
            out.append('  %-12s %9.1f ms | %s | t6 %.3f' % (lab, tot, ' '.join('%.0f' % x for x in ms[1:]), s6))
        out.append('%s_first_row_t6_below_0.80 (>=200 ms): %s' % (kind, drop or 'none'))
    return '\n'.join(out)


def decode_live(blob):
    if len(blob) < LIVE_SIZE:
        raise ValueError('Wom1FastDieLive too short: %d bytes (want %d)' % (len(blob), LIVE_SIZE))
    ver, size, count, invalid = LIVE_HDR.unpack_from(blob, 0)
    if ver != 1 or size != LIVE_SIZE:
        raise ValueError('unsupported Wom1FastDieLive version %d size %d (want 1/%d)' % (ver, size, LIVE_SIZE))
    entries = []
    for k in range(min(count, RING)):
        i = (count - min(count, RING) + k) % RING
        e = ENTRY.unpack_from(blob, LIVE_HDR.size + i * ENTRY.size)
        entries.append(dict(qpc=e[0], **{n: e[1 + j] for j, n in enumerate(A_NAMES)},
                            **{n: e[7 + j] for j, n in enumerate(G_NAMES)}))
    return dict(count=count, invalid=invalid, entries=entries)


def fmt_live_entry(e):
    parts = ['qpc=%d' % e['qpc']]
    for n in A_NAMES + G_NAMES:
        v = e[n]
        if n in FLOAT_G:
            parts.append('%s=%.4g' % (n, struct.unpack('<f', struct.pack('<I', v))[0]))
        elif n in ('A.offset', 'G.analog_offset'):
            parts.append('%s=%d' % (n, struct.unpack('<i', struct.pack('<I', v))[0]))
        else:
            parts.append('%s=%d' % (n, v))
    return ' '.join(parts)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('kind', choices=('hist', 'live'))
    ap.add_argument('path')
    ap.add_argument('--since')
    a = ap.parse_args(argv)
    blob = open(a.path, 'rb').read()
    if a.kind == 'hist':
        d = decode_hist(blob)
        if a.since:
            d = since(d, decode_hist(open(a.since, 'rb').read()))
        print(report_hist(d))
    else:
        L = decode_live(blob)
        print('Wom1FastDieLive v1: %d records, %d invalid' % (L['count'], L['invalid']))
        for e in L['entries']:
            print('  ' + fmt_live_entry(e))
    return 0


if __name__ == '__main__':
    sys.exit(main())
