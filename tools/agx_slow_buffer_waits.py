#!/usr/bin/env python3
"""measure-slow-buffer-wait lines of a UMD trace, summed per buffer kind.

Each line is one pfnLockCb or paging-fence wait of 1 ms or more: {kind, site,
class, KiB, us, token, label as four little-endian ASCII words}. A label is cut
at 16 characters; '-' is a wait for no buffer in particular, or for one whose
creation was not complete.
"""
import argparse
from collections import defaultdict
import struct

KINDS = {1: 'lock', 2: 'paging'}


def parse(lines):
    for line in lines:
        if not line.startswith('measure-slow-buffer-wait '):
            continue
        words = [int(p, 16) for p in line.split()[1:] if '=' not in p]
        if len(words) != 10:
            raise ValueError('measure-slow-buffer-wait needs 10 values: ' + line.rstrip())
        label = struct.pack('<4I', *words[6:]).split(b'\0', 1)[0].decode('latin-1')
        yield dict(kind=KINDS.get(words[0], str(words[0])), site=words[1], cls=words[2], kib=words[3],
                   us=words[4], token=words[5], label=label or '-')


def table(rows):
    sums = defaultdict(list)
    for r in rows:
        sums[r['label'], r['cls'], r['kib'], r['kind'], r['site']].append(r['us'])
    return sorted(((*key, len(us), sum(us), max(us)) for key, us in sums.items()), key=lambda r: -r[6])


if __name__ == '__main__':
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('trace')
    with open(args.parse_args().trace, encoding='latin-1') as f:
        rows = table(parse(f))
    print(f"{'label':16} {'class':>5} {'KiB':>8} {'kind':6} {'site':>4} {'count':>6} {'ms':>9} {'max ms':>8}")
    for label, cls, kib, kind, site, count, us, top in rows:
        print(f'{label:16} {cls:5} {kib:8} {kind:6} {site:4} {count:6} {us / 1000:9.1f} {top / 1000:8.1f}')
