#!/bin/bash
# tracetools-cases.sh (2026-12-16, architect trace rule 3 + the gshut watcher rule): bench-tool cases, adversarial, real code.
#  tracejudge.py: standing clean PASS; standing var set HOLD; standing big file HOLD; postroll own-trace var PASS; postroll base-restage
#  var (EXP<N>b-Trace) HOLD; postroll big HOLD; unreadable line HOLD; unknown mode HOLD; pending_delete cases (below).
#  gshut-v3.sh watcher block (extracted): a real watcher tree (parent, child loop, tail) stopped by exact PIDs, nothing left, a foreign
#  process survives; no watch.pid -> GSHUT_WATCH_NONE.
# Prints TRACETOOLS_CASES PASS n/n or FAIL.
set -u; S=$(cd "$(dirname "$0")" && pwd); n=0; p=0
tj(){ local want=$1 line=$2 mode=$3 o; n=$((n+1)); o=$(python3 -I "$S/tracejudge.py" "$line" "$mode" 2>&1 | tail -1); case "$o" in "$want"*) p=$((p+1));; *) echo "FAIL tracejudge [$mode] want $want got $o";; esac; }
OKL='appl0002=[OK/CM_PROB_NONE] drv=[30.0.3067.0]'; PRL='appl0002=[Error/CM_PROB_FAILED_INSTALL] drv=[]'
tj TRACEGATE_PASS "TRACEGATE env=[] $OKL big=[] files=0" standing
tj TRACEGATE_HOLD "TRACEGATE env=[C:\\ProgramData\\EXP3162b-Trace\\umd.log] $OKL big=[] files=1" standing
tj TRACEGATE_HOLD "TRACEGATE env=[] $OKL big=[EXP3160b-Trace:10500] files=1" standing
tj TRACEGATE_PASS "TRACEGATE env=[C:\\ProgramData\\EXP3176-Trace\\umd.log] $PRL big=[] files=1" postroll
tj TRACEGATE_HOLD "TRACEGATE env=[C:\\ProgramData\\EXP3176b-Trace\\umd.log] $PRL big=[] files=1" postroll
tj TRACEGATE_HOLD "TRACEGATE env=[] $PRL big=[EXP3176-Trace:1200] files=1" postroll
tj TRACEGATE_HOLD "garbage" standing
# pending_delete refinement (architect 2026-12-16): scheduled+var set HOLD; scheduled+C: low HOLD; scheduled PASS; not scheduled HOLD;
# a second big file not scheduled HOLD; postroll scheduled with own-trace var still HOLD (the variable must be empty).
P='pend=[EXP3174-Trace,EXP3179-Trace]'
tj TRACEGATE_HOLD "TRACEGATE env=[C:\\ProgramData\\EXP3180-Trace\\umd.log] $OKL big=[EXP3174-Trace:6379] files=1 $P cfree=22770" standing
tj TRACEGATE_HOLD "TRACEGATE env=[] $OKL big=[EXP3174-Trace:6379] files=1 $P cfree=5000" standing
tj "TRACEGATE_PASS mode=standing env=[] files=1 pending_delete=[EXP3174-Trace:6379] cfree=22770" "TRACEGATE env=[] $OKL big=[EXP3174-Trace:6379] files=1 $P cfree=22770" standing
tj TRACEGATE_HOLD "TRACEGATE env=[] $OKL big=[EXP3174-Trace:6379] files=1 pend=[EXP3179-Trace] cfree=22770" standing
tj TRACEGATE_HOLD "TRACEGATE env=[] $OKL big=[EXP3174-Trace:6379,EXP3175-Trace:1500] files=2 $P cfree=22770" standing
tj TRACEGATE_HOLD "TRACEGATE env=[C:\\ProgramData\\EXP3174-Trace\\umd.log] $PRL big=[EXP3174-Trace:6379] files=1 $P cfree=22770" postroll
tj "TRACEGATE_PASS mode=postroll env=[] files=1 pending_delete=" "TRACEGATE env=[] $PRL big=[EXP3174-Trace:1200] files=1 pend=[EXP3174-Trace] cfree=9000" postroll
tj TRACEGATE_HOLD "TRACEGATE env=[] $OKL big=[EXP3174-Trace:6379] files=1 pend=[] cfree=22770" standing
tj TRACEGATE_HOLD "TRACEGATE env=[] $OKL big=[] files=0" other
# nextkit3 trace-archive fix check (architect 2026-12-16 after EXP3175): a kit whose guest/trace-archive.ps1 has the old $null MoveFileEx is
# refused, the fixed one passes (the block extracted from nextkit3.sh, real code)
TA=$(mktemp -d /tmp/tafix.XXXXXX); mkdir -p "$TA/KIT-X/guest"; awk '/^for ta in/{f=1} f{print} f&&/TRACEARCH_FIX_OK/{exit}' "$S/nextkit3.sh" > "$TA/blk.sh"
printf '[K.M]::MoveFileEx($f,[NullString]::Value,4)\n' > "$TA/KIT-X/guest/trace-archive.ps1"; o=$(K=$TA/KIT-X KIT=KIT-X bash "$TA/blk.sh" 2>&1 | tail -1); n=$((n+1)); case "$o" in "TRACEARCH_FIX_OK KIT-X") p=$((p+1));; *) echo "FAIL tafix fixed [$o]";; esac
printf '[K.M]::MoveFileEx($f,$null,4)\n' > "$TA/KIT-X/guest/trace-archive.ps1"; o=$(K=$TA/KIT-X KIT=KIT-X bash "$TA/blk.sh" 2>&1 | tail -1); n=$((n+1)); case "$o" in "NEXTKIT_REFUSED "*) p=$((p+1));; *) echo "FAIL tafix old [$o]";; esac
rm -rf "${TA:?}"
# gshut-v3 watcher block
T=$(mktemp -d /tmp/gs3c.XXXXXX); D=$T/EXPX; mkdir -p "$D/evidence"; printf '#!/bin/bash\n( while :; do sleep 1; done ) & tail -f /dev/null & while :; do sleep 1; done\n' > "$T/wifi-watch.sh"
bash "$T/wifi-watch.sh" "$D" & echo $! > "$D/evidence/watch.pid"; sleep 1; sleep 300 & F=$!
awk '/^# v3: the boot/{f=1} f{print}' "$S/gshut-v3.sh" > "$T/blk.sh"
o=$( say(){ echo "$*"; }; . "$T/blk.sh" ); n=$((n+1))
left=$(ps -axo pid=,args= | awk -v d="$D" 'index($0,"wifi-watch.sh " d)' | wc -l | tr -d ' ')
case "$o" in "GSHUT_WATCH_STOPPED n="*) [ "$left" = 0 ] && kill -0 $F 2>/dev/null && p=$((p+1)) || echo "FAIL gshut left=$left foreign_alive=$(kill -0 $F 2>/dev/null && echo y)";; *) echo "FAIL gshut [$o]";; esac
kill $F 2>/dev/null; wait $F 2>/dev/null
D2=$T/EXPY; mkdir -p "$D2/evidence"; o=$( D=$D2; say(){ echo "$*"; }; . "$T/blk.sh" ); n=$((n+1)); case "$o" in "GSHUT_WATCH_NONE"*) p=$((p+1));; *) echo "FAIL gshut none [$o]";; esac
rm -rf "${T:?}"
[ "$p" = "$n" ] && { echo "TRACETOOLS_CASES PASS $p/$n"; exit 0; }; echo "TRACETOOLS_CASES FAIL $p/$n"; exit 1
