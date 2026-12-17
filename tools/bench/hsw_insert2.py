#!/usr/bin/env python3
"""hsw_insert2.py <chain.sh> <N> [V=11] (2026-12-06, v2: the report-only watcher version is an argument, default v11): add hostsuitewatch<V> report-only next to v7 (pinned; killed at every chain exit; counts on the
end line) to a genchain v6 chain - the generic half of prmpatch.py, now part of nextkit. Refuses if already present."""
import sys, hashlib
p, n = sys.argv[1], sys.argv[2]; v = sys.argv[3] if len(sys.argv) > 3 else '11'; d = p.rsplit('/', 1)[0] if '/' in p else '.'
t = open(p).read()
if any(f'hostsuitewatch{x}.sh' in t for x in range(8, 20)): sys.exit('HSWINSERT_REFUSED watcher already present')
h = lambda f: hashlib.sha256(open(f'{d}/{f}', 'rb').read()).hexdigest()
a = 'bash $S/hostsuitewatch7.sh $DW/hostsuites.log & HSW=$!\n'
assert t.count(a) == 1, 'hsw7'
t = t.replace(a, a + f'[ "$(shasum -a 256 $S/hostsuites{v}.sh | cut -c1-64)" = {h(f"hostsuites{v}.sh")} ] && [ "$(shasum -a 256 $S/hostsuitewatch{v}.sh | cut -c1-64)" = {h(f"hostsuitewatch{v}.sh")} ] || {{ say "CHAIN{n}_HOLD hostsuites{v} hash"; exit 1; }}\n'
                      f'bash $S/hostsuitewatch{v}.sh $DW/hostsuites{v}.log & HSW9=$!   # v{v} report-only next to v7 (architect 2026-12-06)\n')
assert t.count('$HSW 2>/dev/null') == (5 if '$S/lld-ensure.sh' in t else 4), 'kill sites'   # template v9 (2026-12-17) adds the lld-ensure HOLD kill site
t = t.replace('$HSW 2>/dev/null', '$HSW $HSW9 2>/dev/null')
e = 'echo "$(date -u +%T)Z HOSTSUITES_SAMPLES $(grep -c . $DW/hostsuites.log) nonnone=$(grep -v -c NONE $DW/hostsuites.log)"'
assert t.count(e) == 1, 'end line'
t = t.replace(e, f'echo "$(date -u +%T)Z HOSTSUITES_SAMPLES $(grep -c . $DW/hostsuites.log) nonnone=$(grep -v -c NONE $DW/hostsuites.log) | V{v} $(grep -c . $DW/hostsuites{v}.log 2>/dev/null) nonnone=$(grep -v -c \' HOST_SUITES NONE\' $DW/hostsuites{v}.log 2>/dev/null)"')
open(p, 'w').write(t); print(f'HSWINSERT_OK {p}')
