#!/usr/bin/env python3
"""chainlint.py <chainNNNN.sh>: static checks for a bench chain before launch (2026-11-28, after EXP3035 abort1 / EXP3032 / chain3033 draft).
Checks: (1) a top-level variable assigned more than once (P= reused -> CAND_DIR became a presence string);
(2) every pinned 64-hex hash equals the current sha256 of the file it guards ($K/SHA256SUMS, $P/SHA256SUMS);
(3) the kit boot script's evidence dir (D=EXP$N-<x>) equals the dir the chain's watchers use;
(4) the boot call's N / prevN / body file agree with the chain number and the body file exists and names the same run line;
(5) bash -n; (6) every $S/$S2 path in chain+kit scripts exists; (11) lld-ensure before the kit run line and before every chainload; (9) one lastknown_fresh5/6 version, pin = file. Prints CHAINLINT PASS or one FAIL line per problem."""
import re, subprocess, sys, hashlib, os
p = sys.argv[1]; src = open(p).read(); fails = []
S = os.path.dirname(os.path.abspath(p))
n = re.search(r'chain(\d+)', os.path.basename(p)).group(1)
assign = {}
for ln in src.splitlines():
    for m in re.finditer(r'(?:^|;\s*|\s)([A-Z][A-Z0-9_]*)=(?!=)', ln):
        if ln.lstrip().startswith('#'): continue
        assign.setdefault(m.group(1), []).append(ln.strip()[:80])
env = {'S': S, 'E7': '/Volumes/pwdev/public_windows/.local/experiments'}
for var in ('K', 'P', 'PR', 'PG', 'M0'):
    m = re.search(rf'(?:^|;\s*){var}=(\$E7/[^\s;]+)', src, re.M)
    if m: env[var] = m.group(1).replace('$E7', env['E7'])
for v, ls in assign.items():
    if v in ('K', 'P', 'DW', 'S', 'E7', 'T', 'DG', 'RC') and len(ls) > 1:
        fails.append(f'REASSIGN {v}: ' + ' || '.join(ls))
for m in re.finditer(r'shasum -a 256 \$(\w+)/(\S+?) \| cut -c1-64\)" = ([0-9a-f]{64})', src):
    var, f, h = m.groups(); path = os.path.join(env.get(var, '?'), f)
    try: cur = hashlib.sha256(open(path, 'rb').read()).hexdigest()
    except OSError: fails.append(f'PIN {var}/{f}: file missing ({path})'); continue
    if cur != h: fails.append(f'PIN {var}/{f}: pinned {h[:8]} current {cur[:8]}')
bm = re.search(r'bash \$K/([\w-]+\.sh) (\d+) (\d+[A-Z]?) (\S+) \$S/(\S+?\.txt)', src)
rm_ = re.search(r'bash \$S/run(\d+)\.sh', src)   # 2026-12-03: runner-shape chains (proof/lever boots via runNNNN.sh -> l1guard*)
if not bm and rm_:
    if rm_.group(1) != n: fails.append(f'RUNCALL N {rm_.group(1)} != chain {n}')
elif not bm: fails.append('BOOTCALL not found')
else:
    boot, bn, pn, pd, body = bm.groups()
    if bn != n: fails.append(f'BOOTCALL N {bn} != chain {n}')
    bp = os.path.join(env.get('K', '?'), boot)
    try:
        dm = re.search(r'D=EXP\$N-([\w]+)', open(bp).read())
        d = f'EXP{n}-{dm.group(1)}' if dm else None
        if d and d not in src: fails.append(f'EVIDENCE dir {d} (from {boot}) not used by the chain watchers')
    except OSError: fails.append(f'BOOT script missing {bp}')
    bf = os.path.join(S, body)
    if not os.path.exists(bf): fails.append(f'BODY missing {body}')
    else:
        bt = open(bf).read()
        if f'{boot} {bn} {pn} {pd}' not in bt and f'{boot.split("-")[0]}' in bt and f' {bn} {pn} {pd}' not in bt:
            fails.append(f'BODY run line does not name "{bn} {pn} {pd}"')
# (6) every $S/ and $S2/ path named by the chain or the kit scripts exists (EXP3048 abort1: purged $S/cache1a -> copy-base-check)
S2D = '/private/tmp/claude-502/-Volumes-pwdev-public-windows/8c9ead37-29d6-4c63-9bb0-35c6eb850f40/scratchpad'
srcs = [src]
kd = env.get('K')
if kd and os.path.isdir(kd):
    for f in os.listdir(kd):
        if f.endswith(('.sh', '.py')):
            try: srcs.append(open(os.path.join(kd, f), errors='replace').read())
            except OSError: pass
# transitive (2026-12-03): gwf/guest_wifi_find.py was named only by wfup.sh, which the kit calls as $BK/wfup.sh (BK set in kitlib.sh);
# its scratchpad purge after EXP3042 went unseen until EXP3062. Resolve VAR=/abs assignments, follow $VAR/<x>.sh|.py 3 levels, and
# report every $VAR/<path> that does not exist (S and S2 keep their fixed values).
VARS = {'S': S, 'S2': S2D}
def harvest(t):
    for v, val in re.findall(r'(?:^|[\s;(])([A-Z][A-Z0-9_]*)=(/[A-Za-z0-9_./-]+)', t, re.M):
        if v not in ('S', 'S2'): VARS.setdefault(v, val.rstrip('/'))
for t in srcs: harvest(t)
seen = set(); refs = set()
for _ in range(4):
    new_files = []
    for t in srcs:
        for v, rest in re.findall(r'\$\{?([A-Z][A-Z0-9_]*)\}?/([A-Za-z0-9_./-]+)(?![A-Za-z0-9_./$-])', t):
            if v in VARS: refs.add((v, rest.rstrip('.')))
    for v, rest in sorted(refs):
        fp = VARS[v] + '/' + rest
        if fp in seen or not rest.endswith(('.sh', '.py')): continue
        seen.add(fp)
        try: new_files.append(open(fp, errors='replace').read())
        except OSError: pass
    for t in new_files: harvest(t)
    srcs += new_files
for v, rest in sorted(refs):
    if v in ('S', 'S2'): continue
    fp = VARS[v] + '/' + rest
    if v not in ('BK', 'T', 'K', 'P', 'PR', 'PG', 'M0') or '$' in rest or not rest.endswith(('.sh', '.py', '.ps1', '.exe')): continue  # tool dirs only; E/X/B are per-run
    if not os.path.exists(fp): fails.append(f'PATH missing ${v}/{rest} ({fp})')
for r in sorted({m for t in srcs for m in re.findall(r'\$S2?/[A-Za-z0-9_./-]+(?![A-Za-z0-9_./-]|\$)', t)}):
    rp = r.replace('$S2/', S2D + '/', 1) if r.startswith('$S2/') else r.replace('$S/', S + '/', 1)
    rp = rp.rstrip('.')
    if '$' in rp[1:] or rp.endswith('/'): continue
    if re.search(r'>>?\s*' + re.escape(r) + r'(?![A-Za-z0-9_./-])', src): continue   # written by the chain itself (redirect target)
    if not os.path.exists(rp): fails.append(f'PATH missing {r} (scratchpad purge? restore from .local/scratchpad-tools-backup)')
# (10) 2026-12-07 EXP3136 GATE_BOOT_FAIL launch: launch-wifi-hr.sh calls launch-kbd-hr.sh by an ABSOLUTE literal path, which the
#      $VAR scan never saw; the nightly /tmp purge removed it. Follow absolute .sh/.py/.ps1/.exe paths under /private/tmp and
#      /Volumes/pwdev transitively (6 levels) and report every one that does not exist.
ABS = re.compile(r'(/(?:private/tmp|Volumes/pwdev)/[A-Za-z0-9_./-]+?\.(?:sh|py|ps1|exe))(?![A-Za-z0-9_])')
aseen = set(); afront = list(srcs)
for _ in range(6):
    nxt = []
    for t in afront:
        for ap in set(ABS.findall(t)):
            if ap in aseen: continue
            aseen.add(ap)
            if not os.path.exists(ap): fails.append(f'ABSPATH missing {ap} (scratchpad purge? restore from .local/scratchpad-tools-backup)'); continue
            if ap.endswith(('.sh', '.py')):
                try: nxt.append(open(ap, errors='replace').read())
                except OSError: pass
    afront = nxt
# (11) 2026-12-17 (architect after EXP3191: /tmp/agx-lld-dir emptied at local midnight between the chain start and the launch):
# every kit run line is directly preceded by an lld-ensure.sh line that HOLDs unless LLD_ENSURE_OK, and every script reached from the
# chain that runs chainload.py calls lld-ensure.sh on an earlier line.
_L = src.splitlines()
_runs = [i for i, x in enumerate(_L) if not x.lstrip().startswith('#') and re.search(r'CAND_DIR=\$P\S* .*bash \$K/[\w-]+\.sh ', x)]
if not _runs: fails.append('LLD_ENSURE no kit run line found')
for i in _runs:
    prev = _L[i - 1] if i else ''
    if '$S/lld-ensure.sh' not in prev or 'LLD_ENSURE_OK' not in prev or 'exit' not in prev:
        fails.append(f'LLD_ENSURE the kit run line (line {i + 1}) is not directly preceded by the lld-ensure.sh HOLD line')
for x in srcs:
    xl = [l for l in x.splitlines() if not l.lstrip().startswith('#')]
    ci = next((j for j, l in enumerate(xl) if re.search(r'python\S*"?\s+"?\S*chainload\.py', l)), None)
    if ci is not None and not any('lld-ensure.sh' in l for l in xl[:ci]):
        fails.append('LLD_ENSURE a script reached from the chain runs chainload.py without an earlier lld-ensure.sh: ' + xl[ci].strip()[:80])
# (7) 2026-12-03: unfilled placeholders (__NAME__) and pins that are not 64 hex chars are failures (chain3079 draft: __KITSUM__ passed check 2)
for m in sorted(set(re.findall(r'__[A-Z0-9_]+__', src))): fails.append(f'PLACEHOLDER {m} not filled')
for m in re.finditer(r'shasum -a 256 \S+ \| cut -c1-64\)" = (\S+) \]', src):
    if not re.fullmatch(r'[0-9a-f]{64}', m.group(1)): fails.append(f'PIN not 64-hex: {m.group(1)[:20]}')
for need, why in (('presence.sh', 'presence check before the kit'), ('MoUsoCoreWorker', 'WU-orchestrator pre-kit quiet check (EXP3034 T3)'), ('diskgate2.sh', 'diskgate2 before the boot')):
    if not any(need in x for x in srcs): fails.append(f'MISSING {need}: {why}')   # chain or any script it calls
# (8) 2026-12-03 EXP3080: run the kit's offline candidate gate on the real package (selftests do not; the kit refused its own candidate at launch)
kd, pd = env.get('K'), env.get('P')
dg = os.path.join(kd, 'tools', 'agx_diag_absent.py') if kd else None
calls = [m.group(1).split() for x in srcs for m in re.finditer(r'agx_diag_absent\.py" "\$CAND_DIR"((?: --[a-z-]+ [A-Za-z0-9_-]+)*)', x)]
if dg and pd and os.path.exists(dg) and os.path.isdir(pd) and calls:   # the kit boot script's exact call (args such as --expect k48-replace)
    d = subprocess.run(['python3', '-I', dg, pd] + calls[0], capture_output=True, text=True)
    out = (d.stdout + d.stderr).strip().splitlines()
    if d.returncode or not any('DIAG_CHECK PASS' in x for x in out): fails.append('CAND_DIAG ' + ' | '.join(out)[:200])
# (9) 2026-12-05 chain3109 HOLD: the last-known gate. Every call uses one version (fresh5 or fresh6), never fresh3/fresh4, and its 16-hex pin
#     equals the current sha256 of that file in the chain's $S.
lk = sorted(set(re.findall(r'lastknown_fresh(\d)\.py \$E7', src)))
if not lk: fails.append('LASTKNOWN no lastknown_fresh call in the chain')
elif len(lk) > 1 or lk[0] not in ('5', '6', '7'): fails.append(f'LASTKNOWN versions {lk} (one of fresh5 / fresh6 / fresh7 required)')   # fresh7 2026-12-09 (CHAIN3157_HOLD ruling)
else:
    f = os.path.join(S, f'lastknown_fresh{lk[0]}.py'); pins = re.findall(r'shasum -a 256 \$S/lastknown_fresh' + lk[0] + r'\.py \| cut -c1-16\)" = ([0-9a-f]{16})', src)
    if not pins: fails.append(f'LASTKNOWN fresh{lk[0]} called without a hash pin')
    elif not os.path.exists(f) or any(hashlib.sha256(open(f, 'rb').read()).hexdigest()[:16] != x for x in pins): fails.append(f'LASTKNOWN fresh{lk[0]} pin {pins} != current file')
r = subprocess.run(['bash', '-n', p], capture_output=True, text=True)
if r.returncode: fails.append('BASH -n: ' + r.stderr.strip()[:120])
print('\n'.join('CHAINLINT FAIL ' + f for f in fails) if fails else f'CHAINLINT PASS {os.path.basename(p)}')
sys.exit(1 if fails else 0)
