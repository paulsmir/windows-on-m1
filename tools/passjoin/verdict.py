#!/usr/bin/env python3
"""Verdict of the PASS-JOIN pixel probe: verdict.py <evidence dir> (see docs/superpowers/plans/2026-12-29-pass-join.md).

PASS needs all of: both arms ran every case and the probe itself says PASS (one pass per draw leaves the same bytes);
every case has the same hash in both arms; the receipt shows passes with joined views with the switch on and none with it off.
Exit 0 PASS, 1 FAIL (wrong pixels or a switch that does not switch), 2 INVALID (evidence missing).
"""
from pathlib import Path
import re
import sys

CASES = ('rgba', 'bgra-depth', 'msaa4', 'msaa4-depth', 'two-targets', 'float-and-rgba', 'clears', 'reads', 'triangles')
ROW = re.compile(r'^measure-d3d12-pass-end hr=0x00000000 .*?qpc=\d+((?: [0-9a-f]{8})+)\s*$')
TVB = re.compile(r'^measure-gpu-tvb hr=0x00000000 .*?qpc=\d+ [0-9a-f]{8} [0-9a-f]{8} ([0-9a-f]{8}) [0-9a-f]{8}\s*$')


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
    # agx_win32_pass_end.h: 13 values, two per colour target (their number is in value 4), the changes of the view
    values = [[int(v, 16) for v in m[1].split()] for line in log if (m := ROW.match(line))]
    rows = [v[-1] if len(v) > 4 and len(v) == 14 + 2 * (v[4] >> 24) else None for v in values]
    overflow = [int(m[1], 16) for line in log if (m := TVB.match(line))]
    return out, rows, max(overflow, default=0) - min(overflow, default=0)


def verdict(folder):
    try:
        arms = {name: arm(folder, 'pj-' + name) for name in ('on', 'off')}
    except FileNotFoundError as e:
        return 2, [f'missing {Path(e.filename).name}']
    text, wrong, invalid = [], [], []
    if any(None in rows for _, rows, _ in arms.values()):
        return 2, ['a pass-end row has another length: the installed driver has no PASS-JOIN, or the log is cut']
    for name, (cases, rows, overflow) in arms.items():
        text.append(f'{name}: step {cases.get("step")} passes {len(rows)} joined passes {sum(r > 0 for r in rows)} '
                    f'changes of view {sum(rows)} partial renders {overflow}')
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
    if on[1] and not sum(on[1]):
        wrong.append('on: no pass holds two views, the pixels prove nothing')
    if sum(off[1]):
        wrong.append('off: a pass holds two views')
    if not on[2]:
        text.append('note: no partial render was hit, that path stays unproven')
    return (1 if wrong else 2 if invalid else 0), text + wrong + invalid


if __name__ == '__main__':
    code, lines = verdict(Path(sys.argv[1]))
    print('\n'.join(lines))
    print('PASSJOIN_VERDICT ' + ('PASS', 'FAIL', 'INVALID')[code])
    sys.exit(code)
