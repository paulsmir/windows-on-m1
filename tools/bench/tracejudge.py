#!/usr/bin/env python3
"""tracejudge.py "<TRACEGATE line>" <mode> [cfree_min_mb] (2026-12-16, architect trace-file rule 3 + pending_delete refinement): the chain-start decision.
mode standing  = the guest is on the STANDING package (APPL0002 OK, bound): the machine trace variable must be empty.
mode postroll  = the guest is a kit's post-rollback guest (base staged, not bound): the variable may still name the finished kit's
                 EXP<N>-Trace (the next kit's removal clears it) but never an EXP<N>b-Trace (a base restage must not set it).
Both modes: no C:\\ProgramData\\EXP*-Trace\\umd.log over 1 GiB, except (architect 2026-12-16) a big file whose umd.log is in
PendingFileRenameOperations with an empty target (delete at the next boot; every kit boot reboots before its measured steps), and only
while the machine trace variable is empty and C: free >= cfree_min_mb (default 5120): PASS with note pending_delete=[name:MiB].
A big file not scheduled, a set variable or low C: still HOLD. Prints TRACEGATE_PASS <why> or TRACEGATE_HOLD <why> (rc 1)."""
import re, sys
line, mode = sys.argv[1], sys.argv[2]
cmin = int(sys.argv[3]) if len(sys.argv) > 3 else 5120
m = re.match(r'^TRACEGATE env=\[(.*?)\] appl0002=\[(.*?)\] drv=\[(.*?)\] big=\[(.*?)\] files=(\d+)(?: pend=\[(.*?)\] cfree=(\d+))?$', line.strip())
if not m or mode not in ('standing', 'postroll'):
    print('TRACEGATE_HOLD unreadable line or mode'); sys.exit(1)
env, appl, drv, big, n, pend, cfree = m.groups()
note = ''
if big:
    pset = set(filter(None, (pend or '').split(',')))
    names = [b.split(':')[0] for b in big.split(',')]
    unsched = [b for b, nm in zip(big.split(','), names) if nm not in pset]
    if unsched or cfree is None:
        print(f'TRACEGATE_HOLD trace file over 1 GiB not scheduled for delete: {",".join(unsched) or big}'); sys.exit(1)
    if env:
        print(f'TRACEGATE_HOLD trace file over 1 GiB pending delete but the machine trace variable is set: {env} big={big}'); sys.exit(1)
    if int(cfree) < cmin:
        print(f'TRACEGATE_HOLD trace file over 1 GiB pending delete but C: free {cfree} MB < {cmin} MB: big={big}'); sys.exit(1)
    note = f' pending_delete=[{big}] cfree={cfree}'
if mode == 'standing' and env:
    print(f'TRACEGATE_HOLD machine trace variable set on a standing boot: {env}'); sys.exit(1)
if mode == 'postroll' and re.search(r'EXP\d+b-Trace', env):
    print(f'TRACEGATE_HOLD a base restage set the trace variable: {env}'); sys.exit(1)
print(f'TRACEGATE_PASS mode={mode} env=[{env}] files={n}{note}')
