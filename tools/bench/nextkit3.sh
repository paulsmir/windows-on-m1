#!/bin/bash
# nextkit3.sh (2026-12-16, architect trace-file rule 3): nextkit2.sh + the chain-start trace gate (trace_insert.py, TRACE_MODE =
#  standing | postroll, required) right after the net gate. Everything else as nextkit2.
# nextkit2.sh (v2 2026-12-06: KIT_ENV='VAR=v ...' goes onto the run line and into the addendum Run line, from EXP3131's COMBO_REROLL=0
#  hand edit; report-only watcher via hsw_insert2.py, default v11). Was: nextkit.sh <N> <prevN> <prevDir> <KIT> <PKG> <boot.sh> <label> <netgate line> (2026-12-06): one pass of the per-kit prep the bench
# repeated for EXP3112-3122: genchain v6 -> netgate_insert -> bash -n -> kit/package seal re-verify -> verified-copy selftest ->
# SELFTEST_FROM="<id + time>" skips the selftest when only N / prev change (re-chain of an unchanged, already selftested kit).
# body = kit BEFORE + standard addendum (edit the addendum by hand if the kit has device values) -> arm<N>.sh -> chainlint -> backup -> hashes.
set -u; N=$1; PN=$2; PD=$3; KIT=$4; PKG=$5; BOOT=$6; LABEL=$7; NG=$8
S=$(cd "$(dirname "$0")" && pwd); E7=/Volumes/pwdev/public_windows/.local/experiments; B=/Volumes/pwdev/public_windows/.local/scratchpad-tools-backup
K=$E7/$KIT; P=$E7/$PKG; cd $S || exit 1
KS=$(shasum -a 256 $K/SHA256SUMS | cut -c1-64); PS=$(shasum -a 256 $P/SHA256SUMS | cut -c1-64)
echo "SEAL kit $KS bad=$(cd $K && shasum -a 256 -c SHA256SUMS 2>/dev/null | grep -v -c ': OK$') pyc=$(find $K -name '*.pyc' | wc -l | tr -d ' ') pkg $PS bad=$(cd $P && shasum -a 256 -c SHA256SUMS 2>/dev/null | grep -v -c ': OK$')"
# architect 2026-12-16 (after EXP3175): every kit copy of guest/trace-archive.ps1 carries the MoveFileEx NULL-target fix ([NullString]::Value;
# PowerShell turns $null into "" -> error 3, EXP3174 / EXP3175); a kit without the fix, or with the old $null call, is refused.
for ta in $(find "$K" -name 'trace-archive.ps1' -path '*/guest/*'); do grep -q -F 'MoveFileEx($f,[NullString]::Value,4)' "$ta" && ! grep -q -F 'MoveFileEx($f,$null' "$ta" \
  || { echo "NEXTKIT_REFUSED $ta lacks the MoveFileEx [NullString]::Value fix"; exit 2; }; done; echo "TRACEARCH_FIX_OK $KIT"
# architect 2026-12-17 (after EXP3181: KIT-ONE's BASE_PREV check_installed call had no --version, defaulted to BASE.env's 3061 and the
# DEVIATION path removed the bound STANDING 3079 -> guest bugcheck): a kit with any non-comment check_installed.py call without --version
# is refused.
for cf in $(grep -l 'check_installed.py' "$K"/*.sh 2>/dev/null); do grep 'check_installed.py.*--mode' "$cf" | grep -v '^[[:space:]]*#' | grep -v -q -- '--version' \
  && { echo "NEXTKIT_REFUSED $cf has a check_installed.py call without --version (EXP3181)"; exit 2; }; done; echo "BASECHECK_VERSION_OK $KIT"
python3 genchain.py --n $N --prev-n $PN --prev-dir $PD --kit $KIT --kit-sum $KS --pkg $PKG --pkg-sum $PS --boot $BOOT --template ${TEMPLATE:-chain-template-v7.sh} --desc "$LABEL; post-rollback guest, pre-kit net gate" || exit 2
python3 netgate_insert.py chain$N.sh $N "$NG" || exit 2; python3 -I trace_insert.py chain$N.sh $N "${TRACE_MODE:?TRACE_MODE standing|postroll}" || exit 2; python3 hsw_insert2.py chain$N.sh $N ${HSW_V:-11} || exit 2; if [ -n "${KIT_ENV:-}" ]; then python3 -I - chain$N.sh "$BOOT" "$KIT_ENV" <<'PY2' || exit 2
import sys; p, boot, env = sys.argv[1:4]; t = open(p).read(); o = f'CAND_DIR=$P bash $K/{boot} '
assert t.count(o) == 1, 'KIT_ENV: run line not found exactly once'; open(p, 'w').write(t.replace(o, f'CAND_DIR=$P {env} bash $K/{boot} ')); print('KIT_ENV_OK', env)
PY2
fi; bash -n chain$N.sh || exit 2   # C: stop is in netgate_insert v2; v9 watcher via hsw_insert
cp $(ls $K/BEFORE-*.txt | head -1) bef${N}body.txt; chmod u+w bef${N}body.txt
cat >> bef${N}body.txt <<ADD

BENCH ADDENDUM (EXP$N):
- Kit $KIT SHA256SUMS $KS (bench re-verify bad 0, no .pyc); selftest on a hash-verified writable copy (result in the start report; rerun after the chain end if a kit ends during it). Candidate $PKG, SHA256SUMS $PS. Run: CAND_DIR=<experiments>/$PKG ${KIT_ENV:+$KIT_ENV }$BOOT $N $PN $PD (chain$N, genchain v6 + netgate_insert.py, no bridge).
- Guest: the $PD guest after its rollback. Pre-kit net gate: exactly "$NG" at chain start and right before the kit launch; anything else = HOLD, no kit, guest left running. Network loss mid-kit = STOP, guest left running, architect told. Pre-arm copy test (copytest.sh: two 14,291,968-byte copies, each <= 20 s).
- Leftovers: postchain.sh / leftcheck.sh at the chain end before any next start. Times per the 2026-12-06 standard; settle window from settlewin2.sh; per-arm host table (armhost.py). Wi-Fi: not connected (driver scan returns 0 BSS). Standing item, not judged.
ADD
sed -e "s/^# arm[0-9]*\.sh: .*/# arm$N.sh: $KIT EXP$N on the live $PD guest (no bridge). Waits to ARM_AT, refuses on a foreign host suite or a changed chain, then runs chain$N.sh./" -e "s/chain[0-9][0-9][0-9][0-9]\.sh/chain$N.sh/g" -e "s/ARM[0-9][0-9][0-9][0-9]_/ARM${N}_/g" ${ARMTPL:-arm-template-v2.sh} > arm$N.sh; bash -n arm$N.sh || exit 2
if [ -n "${SELFTEST_FROM:-}" ]; then echo "SELFTEST_REUSED $SELFTEST_FROM (kit unchanged: re-chain only)"; else
C=$S/st-$N; rm -rf $C; cp -Rp $K $C && chmod -R u+w $C
(cd $C && echo "COPY bad=$(shasum -a 256 -c SHA256SUMS 2>/dev/null | grep -v -c ': OK$')" && bash selftest/run-selftest.sh > $S/st$N.out 2>&1; echo "rc=$? after bad=$(shasum -a 256 -c SHA256SUMS 2>/dev/null | grep -v -c ': OK$') $(date -u +%T)" >> $S/st$N.out)
grep -a 'SELFTEST_\|^rc=' $S/st$N.out | tail -2
fi
python3 chainlint.py chain$N.sh | tail -1
cp -p chain$N.sh bef${N}body.txt arm$N.sh $B/; shasum -a 256 chain$N.sh bef${N}body.txt arm$N.sh
