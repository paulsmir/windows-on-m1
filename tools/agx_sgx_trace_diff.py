#!/usr/bin/env python3
"""agx_sgx_trace_diff.py <hv.log> [--ours tools/agx_sgx_ours.json] [--win i=base[:size] ...]

Path B (GPU-PATH-B-QUESTIONS.md section 1): compare macOS's CPU-side writes into the /arm-io/sgx windows (the trace's
"SGXW t=<s> [cpuN][pc] win<i> +<off> = <val> w<bytes>" lines, trace_macos15_gpu.py SGXRec) and its read-back snapshots
("SGXR <tag> win<i>+<off>=<val> ...", hv_control.py sgxsnap) with ours (agx_sgx_ours.json).

Prints:
  SGXDIFF_WINDOWS            the window table used (from "SGXWIN <i> <base> <size>" lines if the trace has them, else --win,
                             else ours' table)
  SGXDIFF_MACOS_ONLY <abs> <win>+<off> n=<writes> first_t=<s> first=<v> last=<v> [values=...]   offsets macOS writes, we never
  SGXDIFF_VALUE <abs> ... macos_last=<v> ours=<v> [mask=<m>]   both write, final values differ (ours' mask applied: our RMW
                             sets only the mask bits, so only those are compared)
  SGXDIFF_OURS_ONLY <abs> ...  offsets we write and macOS never does
  SGXDIFF_SAME <abs> ...       both write the same final value
  SGXDIFF_MAILBOX macos=<n> ours=<class count>   protocol traffic (excluded from the comparison)
  SGXDIFF_ORDER <rank>:<abs>[:ours_t] ...   macOS's first-write order of every non-mailbox offset, with our t where we write it
  SGXDIFF_SNAPSHOT <abs> <tag>=<v> ... [CHANGED_SINCE_WRITE]   read-backs per tag; CHANGED when a later read differs from the
                             last written value (firmware or hardware rewrote it)
  SGXDIFF_SUMMARY macos_offsets=<n> macos_only=<n> value_diff=<n> ours_only=<n> same=<n> mailbox_writes=<n>
The candidate list for a single-variable experiment is MACOS_ONLY + VALUE, in ORDER.
"""
import argparse
import collections
import json
import os
import re
import sys

SGXW = re.compile(r'SGXW t=([0-9.]+) \S* ?win(\d+) \+(0x[0-9a-fA-F]+) = (0x[0-9a-fA-F]+) w(\d+)')
SGXR = re.compile(r'SGXR (\S+) ((?:win\d+\+0x[0-9a-fA-F]+=0x[0-9a-fA-F]+ ?)+)')
SGXWIN = re.compile(r'SGXWIN (\d+) (0x[0-9a-fA-F]+) (0x[0-9a-fA-F]+)')
PAIR = re.compile(r'win(\d+)\+(0x[0-9a-fA-F]+)=(0x[0-9a-fA-F]+)')
HERE = os.path.dirname(os.path.abspath(__file__))


def num(x):
    return None if x is None else int(x, 0) if isinstance(x, str) else int(x)


def load(log, ours_path, wins_arg):
    ours = json.load(open(ours_path))
    wins = {int(k): (num(v['base']), num(v.get('size', 0))) for k, v in ours['windows'].items()}
    text = open(log, 'rb').read().decode('utf-8', 'ignore')
    for a in wins_arg or []:
        i, rest = a.split('=', 1); base, _, size = rest.partition(':')
        wins[int(i)] = (int(base, 0), int(size, 0) if size else 0)
    src = 'ours/--win'
    traced = {int(i): (int(b, 16), int(s, 16)) for i, b, s in SGXWIN.findall(text)}
    if traced:
        wins.update(traced); src = 'trace SGXWIN'
    return ours, wins, src, text


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('log'); ap.add_argument('--ours', default=os.path.join(HERE, 'agx_sgx_ours.json'))
    ap.add_argument('--win', action='append')
    a = ap.parse_args(argv)
    ours, wins, src, text = load(a.log, a.ours, a.win)
    absaddr = lambda w, o: (wins[w][0] + o) if w in wins else None
    label = lambda w, o: 'win%d+%#x' % (w, o)
    print('SGXDIFF_WINDOWS (%s) %s' % (src, ' '.join('win%d=%#x+%#x' % (i, b, s) for i, (b, s) in sorted(wins.items()))))
    mail = {(int(w['win']), num(w['offset'])) for w in ours['writes'] if w.get('class') == 'mailbox'}
    ourw = {}
    for w in ours['writes']:
        if w.get('class') == 'mailbox':
            continue
        ourw[(int(w['win']), num(w['offset']))] = w
    mac = collections.OrderedDict(); mailn = 0
    for t, w, o, v, wd in SGXW.findall(text):
        key = (int(w), int(o, 16))
        if key in mail:
            mailn += 1; continue
        e = mac.setdefault(key, {'t': float(t), 'vals': [], 'w': int(wd)})
        e['vals'].append(int(v, 16))
    counts = collections.Counter()
    for key, e in mac.items():
        w, o = key; ab = absaddr(w, o); abs_s = '%#x' % ab if ab is not None else '?'
        vals = e['vals']; first, last = vals[0], vals[-1]
        distinct = list(dict.fromkeys(vals))
        tail = (' values=' + ','.join('%#x' % x for x in distinct[:8])) if len(distinct) > 1 else ''
        base = '%s %s n=%d first_t=%.6f first=%#x last=%#x' % (abs_s, label(w, o), len(vals), e['t'], first, last)
        if key not in ourw:
            counts['macos_only'] += 1; print('SGXDIFF_MACOS_ONLY ' + base + tail); continue
        ow = ourw[key]; ov = num(ow['value']); m = num(ow.get('mask'))
        same = (last & m) == (ov & m) if m is not None else last == ov
        if same:
            counts['same'] += 1; print('SGXDIFF_SAME %s ours=%#x%s' % (base, ov, ' mask=%#x' % m if m is not None else ''))
        else:
            counts['value_diff'] += 1
            print('SGXDIFF_VALUE %s macos_last=%#x ours=%#x%s' % (base, last, ov, ' mask=%#x' % m if m is not None else ''))
    for key, ow in ourw.items():
        if key not in mac:
            counts['ours_only'] += 1
            ab = absaddr(*key)
            print('SGXDIFF_OURS_ONLY %s %s ours=%#x t=%s (%s)' % ('%#x' % ab if ab is not None else '?', label(*key),
                                                                num(ow['value']), ow['t'], ow.get('source', '')[:80]))
    print('SGXDIFF_MAILBOX macos=%d ours=%s' % (mailn, 'per-message (INBOX0/INBOX1)'))
    print('SGXDIFF_ORDER ' + ' '.join('%d:%s%s' % (i + 1, label(*k), (':ours_t=%s' % ourw[k]['t']) if k in ourw else '')
                                      for i, k in enumerate(mac)))
    snaps = collections.OrderedDict()
    for tag, pairs in SGXR.findall(text):
        for w, o, v in PAIR.findall(pairs):
            snaps.setdefault((int(w), int(o, 16)), []).append((tag, int(v, 16)))
    for key, lst in snaps.items():
        last_w = mac[key]['vals'][-1] if key in mac else None
        changed = last_w is not None and any(v != last_w for _, v in lst)
        ab = absaddr(*key)
        print('SGXDIFF_SNAPSHOT %s %s %s%s' % ('%#x' % ab if ab is not None else '?', label(*key),
              ' '.join('%s=%#x' % tv for tv in lst), ' CHANGED_SINCE_WRITE(last_write=%#x)' % last_w if changed else ''))
    print('SGXDIFF_SUMMARY macos_offsets=%d macos_only=%d value_diff=%d ours_only=%d same=%d mailbox_writes=%d snapshots=%d' % (
        len(mac), counts['macos_only'], counts['value_diff'], counts['ours_only'], counts['same'], mailn, len(snaps)))


if __name__ == '__main__':
    main()
