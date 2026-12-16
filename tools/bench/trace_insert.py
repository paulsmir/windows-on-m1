#!/usr/bin/env python3
"""trace_insert.py <chain.sh> <N> standing|postroll (2026-12-16, architect trace-file rule 3): inserts the chain-start trace gate right
after the pre-kit net gate's C: free stop: tracegate.ps1 (pinned) read on the guest, judged by tracejudge.py (pinned) in the given mode
(standing = a STANDING-bound guest: no machine trace variable; postroll = a kit's post-rollback guest: the finished kit's own trace may
still be named, never an EXP<N>b-Trace). Any big (> 1 GiB) EXP*-Trace\\umd.log holds. Refuses an already-gated chain; one anchor."""
import sys
p, n, mode = sys.argv[1:4]
if mode not in ('standing', 'postroll'): sys.exit('TRACEINSERT_REFUSED mode')
t = open(p).read()
if 'tracegate.ps1' in t: sys.exit('TRACEINSERT_REFUSED chain already has a trace gate')
a = 'MB < 5120 (run guest-prune-staging.sh; stage floor 4 GiB, EXP3124)"; exit 3; }\n'
if t.count(a) != 1: sys.exit(f'TRACEINSERT_REFUSED anchor count {t.count(a)}')
g = ('[ "$(shasum -a 256 $S/tracegate.ps1 | cut -c1-64)" = ab215dc9e5d6bc55bb28d4cb6a70524642a743ec5c20abdee39cc60eb839c3d3 ] && [ "$(shasum -a 256 $S/tracejudge.py | cut -c1-64)" = 941effd5eb10b497a20c566f030d49f11c687b5e35c9b9a874b6f0f5b96da751 ] || { say "CHAIN' + n + '_HOLD trace gate tool hash"; exit 1; }\n'
     'perl -e \'alarm 60; exec @ARGV\' $T/airscp $S/tracegate.ps1 pavel@<GUEST_ADDR>:C:/Users/<GUEST_USER>/tracegate.ps1 </dev/null >/dev/null 2>&1; TGL=$(G \'powershell -NoProfile -ExecutionPolicy Bypass -File C:\\Users\\<GUEST_USER>\\tracegate.ps1\' | grep -a \'^TRACEGATE \' | tail -1)\n'
     'TGJ=$(python3 -I $S/tracejudge.py "$TGL" ' + mode + '); say "$TGL | $TGJ"; echo "$TGJ" | grep -q \'^TRACEGATE_PASS\' || { say "CHAIN' + n + '_HOLD trace gate (rule 3): $TGJ"; exit 3; }\n')
open(p, 'w').write(t.replace(a, a + g)); print(f'TRACEINSERT_OK {p} mode={mode}')
