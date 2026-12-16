#!/usr/bin/env python3
"""Join line 2's Apple per-dispatch table (EXP3161 Table B CSV) to ours.

Usage:
  agx_dispatch_join.py APPLE.csv OURS.csv [--map MAP.csv] [--out JOINED.csv]

APPLE.csv: shader-ab-EXP3161-tableB-exploratory.csv form (group, enc, disp,
library, kind, groups, threads, d1_own_ms, cal_prop_ms, ...; '#' lines are
comments).
OURS.csv: agx_etw_frame_budget.py DUMP.txt --group-table OURS.csv
--calibrate UNSPLIT.txt --groups C0=134,... (group, group_position,
shader_hash, kind, groups, threads, own_ms, cal_prop_ms).

The key is (group, position in group). Both sides number a group's dispatches
in submission order: Apple by (encoder, dispatch), ours by QPC. A pair joins
only if all of these hold:
- the threadgroup size is equal;
- the kind (d direct / i indirect) is equal;
- direct grids are equal (an indirect grid lives in a GPU buffer on both
  sides, 0x0x0).
Function identity is the Apple library id <-> our DXBC shader hash. The two
hash different texts (MSL source FNV-1a, DXBC), so they never compare equal.
The position join derives the pairing and requires it to be one-to-one over
every pair of every group. A --map file (apple_id,our_hash lines from MSL ->
kernel matching) must agree with it.

Both cal_prop columns use the same proportional method: own x (unsplit /
split total) of the calibration unit. Apple's unit is the Metal encoder.
Ours is the compute run between render jobs. Both totals include compute that
no dispatch owns.

Prints the per-(group, function) aggregate in the EXP3161 layout, then one
verdict line: DISPATCH_JOIN_OK or DISPATCH_JOIN_FAIL <reasons>.
Exit codes: 0 OK, 1 FAIL, 2 unreadable input.
"""
import argparse
import csv
import sys

APPLE_NEED = ('group', 'enc', 'disp', 'library', 'kind', 'groups', 'threads', 'd1_own_ms', 'cal_prop_ms')
OURS_NEED = ('group', 'group_position', 'shader_hash', 'kind', 'groups', 'threads', 'own_ms', 'cal_prop_ms')
JOINED = ['group', 'position', 'apple_enc', 'apple_disp', 'apple_id', 'our_hash', 'kind', 'apple_groups',
          'our_groups', 'threads', 'apple_own_ms', 'apple_cal_prop_ms', 'our_own_ms', 'our_cal_prop_ms',
          'delta_ms', 'ratio']


class InputError(Exception):
    pass


def read_csv(path, need):
    with open(path, newline='') as handle:
        rows = list(csv.DictReader(line for line in handle if not line.startswith('#')))
    if not rows:
        raise InputError('%s: no rows' % path)
    missing = [c for c in need if c not in rows[0]]
    if missing:
        raise InputError('%s: missing columns %s' % (path, ','.join(missing)))
    return rows


def by_group(apple, ours):
    a, o = {}, {}
    for r in sorted(apple, key=lambda r: (r['group'], int(r['enc']), int(r['disp']))):
        a.setdefault(r['group'], []).append(r)
    for r in ours:
        if r['group'] == '':
            raise InputError('our table has no group names (run --group-table with --groups %s)' %
                             ','.join('%s=%d' % (g, len(v)) for g, v in sorted(a.items())))
        o.setdefault(r['group'], []).append(r)
    for v in o.values():
        v.sort(key=lambda r: int(r['group_position']))
    return a, o


def join(apple, ours, pairs_map=None):
    """(ok, problems, joined rows, aggregate rows)."""
    a, o = by_group(apple, ours)
    problems, joined = [], []
    if sorted(a) != sorted(o):
        problems.append('groups differ: apple %s ours %s' % (','.join(sorted(a)), ','.join(sorted(o))))
    fwd, back = {}, {}
    mismatched = 0
    for g in sorted(set(a) & set(o)):
        if len(a[g]) != len(o[g]):
            problems.append('%s: %d apple dispatches, %d ours' % (g, len(a[g]), len(o[g])))
            continue
        for k, (x, y) in enumerate(zip(a[g], o[g])):
            bad = []
            if x['threads'] != y['threads']:
                bad.append('threads %s/%s' % (x['threads'], y['threads']))
            if x['kind'] != y['kind']:
                bad.append('kind %s/%s' % (x['kind'], y['kind']))
            elif x['kind'] == 'd' and x['groups'] != y['groups']:
                bad.append('grid %s/%s' % (x['groups'], y['groups']))
            if bad:
                mismatched += 1
                if mismatched <= 8:
                    problems.append('%s position %d: %s' % (g, k, ', '.join(bad)))
                continue
            fwd.setdefault(x['library'], set()).add(y['shader_hash'])
            back.setdefault(y['shader_hash'], set()).add(x['library'])
            if not y['cal_prop_ms']:
                problems.append('%s position %d: our cal_prop_ms is empty (no --calibrate run)' % (g, k))
                return False, problems, [], []
            ap, op = float(x['cal_prop_ms']), float(y['cal_prop_ms'])
            joined.append(dict(group=g, position=k, apple_enc=x['enc'], apple_disp=x['disp'],
                               apple_id=x['library'], our_hash=y['shader_hash'], kind=x['kind'],
                               apple_groups=x['groups'], our_groups=y['groups'], threads=x['threads'],
                               apple_own_ms=x['d1_own_ms'], apple_cal_prop_ms=x['cal_prop_ms'],
                               our_own_ms=y['own_ms'], our_cal_prop_ms=y['cal_prop_ms'],
                               delta_ms='%.5f' % (op - ap), ratio='%.3f' % (op / ap) if ap else ''))
    if mismatched > 8:
        problems.append('... %d mismatched positions in all' % mismatched)
    many = sorted(k for k, v in fwd.items() if len(v) > 1)
    if many:
        problems.append('apple ids with several of our hashes: %s' % ','.join(many[:6]))
    shared = sorted(k for k, v in back.items() if len(v) > 1)
    if shared:
        problems.append('our hashes with several apple ids: %s' % ','.join(shared[:6]))
    for apple_id, our_hash in (pairs_map or {}).items():
        if apple_id in fwd and fwd[apple_id] != {our_hash}:
            problems.append('map %s=%s, position join gives %s' % (apple_id, our_hash,
                                                                  ','.join(sorted(fwd[apple_id]))))
    return not problems, problems, joined, aggregate(joined)


def aggregate(joined):
    agg = {}
    for r in joined:
        e = agg.setdefault((r['group'], r['apple_id']), dict(group=r['group'], apple_id=r['apple_id'],
                                                            our_hash=r['our_hash'], count=0, grids={},
                                                            apple=0.0, ours=0.0))
        e['count'] += 1
        grid = '%s / %s' % (r['apple_groups'], r['threads'])
        e['grids'][grid] = e['grids'].get(grid, 0) + 1
        e['apple'] += float(r['apple_cal_prop_ms'])
        e['ours'] += float(r['our_cal_prop_ms'])
    return sorted(agg.values(), key=lambda e: (e['group'], -e['apple'], e['apple_id']))


def parse_exclude(text):
    """'C0:9:4-9,C2:13:4-9' -> {(group, enc, disp)}: Apple dispatches with no Windows
    Dispatch event, listed from evidence (never derived from the data being joined)."""
    out = set()
    for part in text.split(','):
        try:
            group, enc, span = part.split(':')
            lo, _, hi = span.partition('-')
            for d in range(int(lo), int(hi or lo) + 1):
                out.add((group, str(int(enc)), str(d)))
        except ValueError:
            raise InputError('bad --apple-exclude entry %r (want GROUP:ENC:DISP[-DISP])' % part)
    return out


def exclude(apple, keys):
    """(kept rows, excluded rows); every listed key must exist in the Apple table."""
    have = {(r['group'], r['enc'], r['disp']) for r in apple}
    missing = sorted(keys - have)
    if missing:
        raise InputError('--apple-exclude names absent Apple dispatches: %s' % missing[:6])
    out = [r for r in apple if (r['group'], r['enc'], r['disp']) in keys]
    return [r for r in apple if (r['group'], r['enc'], r['disp']) not in keys], out


def grid_text(grids):
    return '; '.join('%s x%d' % (g, n) if n > 1 else g for g, n in sorted(grids.items(), key=lambda x: -x[1]))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('apple')
    parser.add_argument('ours')
    parser.add_argument('--map', help='apple_id,our_hash lines to check the position join against')
    parser.add_argument('--out', help='write the joined per-dispatch CSV here')
    parser.add_argument('--apple-exclude', help='GROUP:ENC:DISP[-DISP],... Apple dispatches with no Windows '
                        'Dispatch event (evidence-listed); the verdict becomes PROVISIONAL and their cost is printed')
    args = parser.parse_args()
    dropped = []
    try:
        apple = read_csv(args.apple, APPLE_NEED)
        ours = read_csv(args.ours, OURS_NEED)
        if args.apple_exclude:
            apple, dropped = exclude(apple, parse_exclude(args.apple_exclude))
        pairs = None
        if args.map:
            with open(args.map, newline='') as handle:
                pairs = {r[0]: r[1] for r in csv.reader(handle) if r and not r[0].startswith('#')}
        ok, problems, joined, agg = join(apple, ours, pairs)
    except (InputError, ValueError, KeyError) as error:
        print('agx_dispatch_join: %s' % error, file=sys.stderr)
        return 2
    if args.out:
        with open(args.out, 'w', newline='') as out:
            writer = csv.DictWriter(out, fieldnames=JOINED)
            writer.writeheader()
            writer.writerows(joined)
    print('| group | apple function id | our shader hash | count | grids (groups / threads) x n '
          '| apple cal prop ms | ours cal prop ms | ours - apple ms |')
    print('|---|---|---|---|---|---|---|---|')
    for e in agg:
        print('| %s | %s | %s | %d | %s | %.4f | %.4f | %+.4f |' % (
            e['group'], e['apple_id'], e['our_hash'], e['count'], grid_text(e['grids']), e['apple'],
            e['ours'], e['ours'] - e['apple']))
    for g in sorted({e['group'] for e in agg}):
        ap = sum(e['apple'] for e in agg if e['group'] == g)
        op = sum(e['ours'] for e in agg if e['group'] == g)
        print('GROUP %s apple %.3f ours %.3f delta %+.3f ms' % (g, ap, op, op - ap))
    for r in dropped:
        print('EXCLUDED %s enc %s disp %s %s %s / %s apple cal prop %s ms' % (
            r['group'], r['enc'], r['disp'], r['kind'], r['groups'], r['threads'], r['cal_prop_ms']))
    for g in sorted({r['group'] for r in dropped}):
        print('EXCLUDED_TOTAL %s %d dispatches apple cal prop %.4f ms' % (
            g, sum(1 for r in dropped if r['group'] == g),
            sum(float(r['cal_prop_ms']) for r in dropped if r['group'] == g)))
    verdict = 'DISPATCH_JOIN_OK' if ok else 'DISPATCH_JOIN_FAIL ' + '; '.join(problems)
    print(('PROVISIONAL ' if dropped and ok else '') + verdict)
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
