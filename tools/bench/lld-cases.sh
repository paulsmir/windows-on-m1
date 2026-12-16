#!/bin/bash
# lld-cases.sh <scratchpad dir> (architect 2026-12-17 after EXP3191): cases for lld-ensure.sh, its place in chain-template-v9.sh and
# in the launch-kbd(-hr).sh launchers, and chainlint rule 11. Never touches /tmp/agx-lld-dir (all runs use a temp dir).
# Prints LLD_CASES_OK <n> or LLD_CASES_FAIL <why>.
set -u; S=${1:?scratchpad}; BK=/Volumes/pwdev/public_windows/.local/scratchpad-tools-backup; LE=$BK/lld-ensure.sh
T=$(mktemp -d "$S/lldcases.XXXXXX"); n=0
f(){ echo "LLD_CASES_FAIL $*"; exit 1; }; ok(){ n=$((n+1)); echo "CASE_OK $n $*"; }
PIN=$(sed -n 's/^SRC_PIN=\${LLD_SRC_PIN:-\([0-9a-f]\{64\}\)}$/\1/p' "$LE")
[ ${#PIN} = 64 ] || f "no source pin in lld-ensure.sh"
# 1 empty (missing) dir is recreated, the copy equals the pin
o=$(bash "$LE" "$T/d1"); case "$o" in LLD_ENSURE_OK*) ;; *) f "empty dir: $o";; esac
[ "$(shasum -a 256 "$T/d1/ld.lld" | cut -c1-64)" = "$PIN" ] || f "copy != pin"; ok "missing dir recreated, copy == pin"
# 2 a wrong ld.lld in the dir is replaced
mkdir -p "$T/d2"; printf '#!/bin/sh\necho fake\n' > "$T/d2/ld.lld"; chmod +x "$T/d2/ld.lld"
o=$(bash "$LE" "$T/d2"); case "$o" in LLD_ENSURE_OK*) ;; *) f "wrong file: $o";; esac
[ "$(shasum -a 256 "$T/d2/ld.lld" | cut -c1-64)" = "$PIN" ] || f "wrong file not replaced"; ok "a wrong ld.lld is replaced"
# 3 a source that differs from the pin fails, rc 1, and the dir is not written
sed 's/22.1.8/22.1.7/' /Volumes/pwdev/public_windows/.local/toolchain22/ld.lld > "$T/src-bad"
o=$(LLD_SRC="$T/src-bad" bash "$LE" "$T/d3"); rc=$?; [ $rc = 1 ] && case "$o" in "LLD_ENSURE_FAIL source"*) true;; *) false;; esac && [ ! -e "$T/d3/ld.lld" ] || f "bad source: rc=$rc $o"; ok "source != pin -> LLD_ENSURE_FAIL, nothing written"
# 4 an lld binary that differs from its pin fails
o=$(LLD_BIN_PIN=0000000000000000000000000000000000000000000000000000000000000000 bash "$LE" "$T/d4"); rc=$?
[ $rc = 1 ] && case "$o" in "LLD_ENSURE_FAIL lld binary"*) true;; *) false;; esac || f "bad bin pin: rc=$rc $o"; ok "lld binary != pin -> LLD_ENSURE_FAIL"
# 5 midnight: the dir is emptied between the chain start and the launch; the template's line right before the run line restores it
TL=$(grep -a -B1 'CAND_DIR=\$P bash \$K/k48-boot.sh 3082' "$S/chain-template-v9.sh" | head -1)
case "$TL" in *'$S/lld-ensure.sh'*LLD_ENSURE_OK*exit*) ;; *) f "template v9: no lld-ensure HOLD line directly before the run line";; esac
mkdir -p "$T/d5"; bash "$LE" "$T/d5" >/dev/null; rm -r "$T/d5"   # chain start had it; local midnight empties it
cat > "$T/c5.sh" <<C5
S=$S; DFP= DWW= VWP= HSW=; say(){ echo "SAY \$*"; }
$(echo "$TL" | sed "s#/tmp/agx-lld-dir#$T/d5#")
"$T/d5/ld.lld" --version | head -1
C5
o=$(bash "$T/c5.sh" 2>&1); echo "$o" | grep -q '^SAY LLD_ENSURE_OK' && echo "$o" | grep -q 'LLD' && ! echo "$o" | grep -q HOLD || f "midnight chain case: $o"
ok "dir emptied between chain start and launch: the v9 line restores it before the run line"
# 6 the same with a bad source HOLDs before the kit
o=$(LLD_SRC="$T/src-bad" bash "$T/c5.sh" 2>&1); echo "$o" | grep -q 'CHAIN3082_HOLD lld-ensure' || f "bad source must HOLD: $o"; ok "bad source -> CHAIN_HOLD before the kit"
# 7 both launchers run lld-ensure on the line right before chainload.py and recreate the dir before the BEFORE entry
for L in "$BK/launch-kbd-hr.sh" "$BK/launch-kbd.sh"; do
  grep -a -B1 'proxyclient/tools/chainload.py" \$M1N1' "$L" | head -1 | grep -q 'lld-ensure.sh /tmp/agx-lld-dir' || f "$L: chainload not directly preceded by lld-ensure"
  grep -a -q 'lld-ensure.sh /tmp/agx-lld-dir >> "\$X/evidence/lld-ensure.log" 2>&1 || fail lld-ensure' "$L" || f "$L: start check not lld-ensure"
  ! grep -a -q 'fail lld-missing' "$L" || f "$L: old presence-only check left"; done
cmp -s "$BK/launch-kbd-hr.sh" "$S/launch-kbd-hr.sh" || f "scratchpad launch-kbd-hr.sh differs from the backup copy"; ok "launchers: lld-ensure right before chainload.py"
# 8 the generated launcher line (rendered) restores an emptied dir before chainload
GL=$(grep -a 'lld-ensure.sh /tmp/agx-lld-dir >> "\\\$b/evidence/lld-ensure.log"' "$BK/launch-kbd-hr.sh" | head -1 | sed 's/\\\$/$/g')
[ -n "$GL" ] || f "no generated-launcher lld line"; mkdir -p "$T/b8/evidence"
o=$(b="$T/b8"; eval "$(echo "$GL" | sed "s#/tmp/agx-lld-dir#$T/d8#")"; echo "rc=$?"); [ -x "$T/d8/ld.lld" ] && grep -q LLD_ENSURE_OK "$T/b8/evidence/lld-ensure.log" || f "generated launcher line: $o"
ok "generated launcher line recreates the dir and logs LLD_ENSURE_OK"
# 9 chainlint rule 11: a v8 chain (no lld line) FAILs; a v9 chain has no LLD_ENSURE failure; removing its line FAILs again
o=$(python3 "$S/chainlint.py" "$S/chain3191.sh"); echo "$o" | grep -q 'CHAINLINT FAIL LLD_ENSURE the kit run line' || f "chainlint must fail the v8 chain3191: $o"
V9=${LLD_CASES_V9_CHAIN:-}; if [ -n "$V9" ]; then
  o=$(python3 "$S/chainlint.py" "$V9"); ! echo "$o" | grep -q LLD_ENSURE || f "v9 chain has LLD_ENSURE failures: $o"
  c=$S/chain$(basename "$V9" .sh | tr -dc 0-9)9.sh; grep -v 'lld-ensure.sh /tmp/agx-lld-dir' "$V9" > "$c"
  o=$(python3 "$S/chainlint.py" "$c"); rm -f "$c"; echo "$o" | grep -q 'CHAINLINT FAIL LLD_ENSURE the kit run line' || f "v9 chain without the line must fail: $o"
  ok "chainlint 11: v8 FAIL, v9 no LLD_ENSURE failure, v9 minus the line FAIL"
else ok "chainlint 11: v8 chain FAILs (no v9 chain given)"; fi
rm -r "$T"; echo "LLD_CASES_OK $n"
