#!/usr/bin/env python3
"""Verdict of the PASS-JOIN pixel probe: verdict.py <evidence dir> (see docs/superpowers/plans/2026-12-29-pass-join.md).

PASS needs all of: both arms ran every case and the probe itself says PASS (one pass per draw leaves the same bytes);
every case has the same hash in both arms; the receipt shows a joined pass of every kind in NEEDED with the switch on, all
READ_CUTS reads of a bound depth ended one, a stencil clear became the clear value of a pass with draws, and none of it
happens with the switches off.
Exit 0 PASS, 1 FAIL (wrong pixels or a switch that does not switch), 2 INVALID (evidence missing).
"""
from pathlib import Path
import re
import sys

CASES = ('rgba', 'bgra-depth', 'msaa4', 'msaa4-depth', 'two-targets', 'float-and-rgba', 'clears', 'reads', 'triangles',
         'triangles-srgb', 'msaa4-srgb', 'msaa4-depth-srgb', 'depth-reads', 'queries', 'stencil-clears')
LINEAR, SRGB = (0x54, 0x69), (0x15a, 0x15d)  # pipe_format of RGBA8 and BGRA8
READ_CUTS = 8  # one per block of the case depth-reads, by slot and through a table by turns
# name: (how many, test of a joined row): row = size, samples, targets, depth, view that opened the pass, cause
NEEDED = {
    '4 samples, opened by the linear view': (1, lambda r: r['samples'] == 4 and r['view'] in LINEAR),
    '4 samples, opened by the sRGB view': (1, lambda r: r['samples'] == 4 and r['view'] in SRGB),
    'two targets': (1, lambda r: r['targets'] == 2),
    'a depth buffer': (1, lambda r: r['depth'] and r['cause'] != 'Joined views: read'),
    'triangles, opened by the linear view': (1, lambda r: r['width'] == 1024 and r['view'] in LINEAR),
    'triangles, opened by the sRGB view': (1, lambda r: r['width'] == 1024 and r['view'] in SRGB),
    'ended by a clear': (1, lambda r: r['cause'] == 'Joined views: clear'),
    'ended by a read of its depth': (READ_CUTS, lambda r: r['cause'] == 'Joined views: read' and r['depth']),
}
ROW = re.compile(r'^measure-d3d12-pass-end hr=0x00000000 .*?qpc=(\d+)((?: [0-9a-f]{8})+)\s*$')
DONE = re.compile(r'^measure-gpu-completion hr=0x00000000 .*?qpc=\d+ ([0-9a-f]+) ([0-9a-f]+)(?: [0-9a-f]+){5} ([0-9a-f]+) ([0-9a-f]+) ')
TVB = re.compile(r'^measure-gpu-tvb hr=0x00000000 .*?qpc=\d+ ([0-9a-f]{8}) ([0-9a-f]{8}) ([0-9a-f]{8}) [0-9a-f]{8}\s*$')


def read(path):
    return path.read_bytes().replace(b'\0', b'').decode('utf-8', 'replace').replace('\r', '').splitlines()


def arm(folder, tag):
    out = {}
    for line in read(folder / f'tool-{tag}-std.txt'):
        if m := re.match(r'PASSJOIN_CASE (\S+) hr=0x([0-9a-f]{8}) wrong=(\d+) filled=(\d+) hash=([0-9a-f]{16})$', line):
            out[m[1]] = (m[2] == '00000000' and m[3] == '0' and m[4] != '0', m[5])
        if m := re.match(r'AGX_D3D12_PASSJOIN: (\w+)(.*)$', line):
            out['step'] = 'PLANTED' if 'planted' in m[2] else m[1]
    log = read(folder / f'tool-{tag}-umd.log')
    rows, first = [], None
    for m in filter(None, map(ROW.match, log)):
        first = first or int(m[1])
        rows.append(pass_end([int(v, 16) for v in m[2].split()]))
    return out, rows, partial_renders(log, first)


def pass_end(v):
    """agx_win32_pass_end.h: 13 values, two per colour target (their number is in value 4), the changes of the view"""
    if len(v) < 5 or len(v) != 14 + 2 * (v[4] >> 24):
        return None
    cause = b''.join(w.to_bytes(4, 'little') for w in v[5:11]).rstrip(b'\0').decode('ascii', 'replace')
    return {'joins': v[-1], 'stencil': v[0] > 0 and v[2] & 3 == 2, 'width': v[1] & 0xffff, 'samples': v[4] & 0xff, 'targets': v[4] >> 24, 'depth': v[11] != 0,
            'view': v[14] & 0xffff if v[4] >> 24 else 0, 'cause': cause}


def partial_renders(log, first):
    """The driver counts them since its start, and a new program is also told of older jobs: only what came after the last
    job submitted before this run's first pass counts. A pass of another program in the same time counts too."""
    sent = {(m[1], m[2]): int(m[4] + m[3].zfill(8), 16) for m in map(DONE.match, log) if m}
    counts = [(sent.get((m[1], m[2])), int(m[3], 16)) for m in map(TVB.match, log) if m]
    if not counts or first is None:
        return 0
    before = [n for at, n in counts if at is not None and at < first]
    return max(n for _, n in counts) - (max(before) if before else counts[0][1])


def verdict(folder):
    try:
        arms = {name: arm(folder, 'pj-' + name) for name in ('on', 'off')}
    except FileNotFoundError as e:
        return 2, [f'missing {Path(e.filename).name}']
    text, wrong, invalid = [], [], []
    if any(None in rows for _, rows, _ in arms.values()):
        return 2, ['a pass-end row has another length: the installed driver has no PASS-JOIN, or the log is cut']
    for name, (cases, rows, overflow) in arms.items():
        text.append(f'{name}: step {cases.get("step")} passes {len(rows)} joined passes {sum(r['joins'] > 0 for r in rows)} '
                    f'changes of view {sum(r['joins'] for r in rows)} partial renders {overflow}')
        missing = [c for c in CASES if c not in cases]
        if missing or 'step' not in cases:
            invalid.append(f'{name}: no result of {" ".join(missing) or "the step"}')
        wrong += [f'{name}: {c} differs from one pass per draw' for c in CASES if c in cases and not cases[c][0]]
        if cases.get('step', 'PASS') != 'PASS':
            wrong.append(f'{name}: the step says {cases["step"]}')
        if not rows:
            invalid.append(f'{name}: no measure-d3d12-pass-end row')
    on, off = arms['on'], arms['off']
    wrong += [f'{c}: hash {on[0][c][1]} on, {off[0][c][1]} off' for c in CASES if c in on[0] and c in off[0] and on[0][c][1] != off[0][c][1]]
    joined = [r for r in on[1] if r['joins']]
    for name, (least, test) in NEEDED.items():
        if on[1] and (found := sum(map(test, joined))) < least:
            wrong.append(f'on: {found} joined passes with: {name}; needed {least}, so its pixels prove nothing')
    if on[1] and not any(r['stencil'] for r in on[1]):
        wrong.append('on: no pass with draws holds a stencil clear')
    if any(r['stencil'] for r in off[1]):
        wrong.append('off: a pass with draws holds a stencil clear')
    if any(r['joins'] for r in off[1]):
        wrong.append('off: a pass holds two views')
    if not on[2]:
        text.append('note: no partial render was hit in this run, that path stays unproven')
    return (1 if wrong else 2 if invalid else 0), text + wrong + invalid


if __name__ == '__main__':
    code, lines = verdict(Path(sys.argv[1]))
    print('\n'.join(lines))
    print('PASSJOIN_VERDICT ' + ('PASS', 'FAIL', 'INVALID')[code])
    sys.exit(code)
