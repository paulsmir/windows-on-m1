#!/usr/bin/env python3
"""tracejudge.py "<TRACEGATE line>" <mode> (2026-12-16, architect trace-file rule 3): the chain-start decision.
mode standing  = the guest is on the STANDING package (APPL0002 OK, bound): the machine trace variable must be empty.
mode postroll  = the guest is a kit's post-rollback guest (base staged, not bound): the variable may still name the finished kit's
                 EXP<N>-Trace (the next kit's removal clears it) but never an EXP<N>b-Trace (a base restage must not set it).
Both modes: no C:\\ProgramData\\EXP*-Trace\\umd.log over 1 GiB. Prints TRACEGATE_PASS <why> or TRACEGATE_HOLD <why> (rc 1)."""
import re, sys
line, mode = sys.argv[1], sys.argv[2]
m = re.match(r'^TRACEGATE env=\[(.*?)\] appl0002=\[(.*?)\] drv=\[(.*?)\] big=\[(.*?)\] files=(\d+)$', line.strip())
if not m or mode not in ('standing', 'postroll'):
    print('TRACEGATE_HOLD unreadable line or mode'); sys.exit(1)
env, appl, drv, big, n = m.groups()
if big:
    print(f'TRACEGATE_HOLD trace file over 1 GiB: {big}'); sys.exit(1)
if mode == 'standing' and env:
    print(f'TRACEGATE_HOLD machine trace variable set on a standing boot: {env}'); sys.exit(1)
if mode == 'postroll' and re.search(r'EXP\d+b-Trace', env):
    print(f'TRACEGATE_HOLD a base restage set the trace variable: {env}'); sys.exit(1)
print(f'TRACEGATE_PASS mode={mode} env=[{env}] files={n}')
