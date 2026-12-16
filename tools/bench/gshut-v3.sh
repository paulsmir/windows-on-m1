#!/bin/bash
# gshut-v3.sh <N> <EXP dir> (v3 2026-12-16, architect after the EXP3177 leftovers: also stops the boot's wifi-watch.sh tree, read
# from <dir>/evidence/watch.pid (the launcher writes it), by exact PIDs: the watch pid, its children and grandchildren, each checked
# to name wifi-watch.sh or tail with <dir>; prints GSHUT_WATCH_STOPPED n=<k> or GSHUT_WATCH_NONE / GSHUT_WATCH_LEFT (exit 5).
# Was gshut-v2.sh <N> <EXP dir> (2026-12-05, architect standing practice after chain3109 HOLD): clean bench shutdown of the live guest of
# EXP<N> that WRITES the session end stamp the last-known gate reads, and fails loudly if the stamp does not read back.
# 1. find the run_uefi pid whose args name <EXP dir>/ (refuse if none or more than one); 2. shutdown /s /t 5 over SSH;
# 3. wait (max 600 s) for that pid to exit; 4. write "LAUNCH_WIFI_<N>_ENDED hh:mm:ssZ" to <dir>/evidence/gshut-ended.out + the GSHUT lines;
# 5. read back and require exactly one ENDED line for <N> there; else GSHUT_STAMP_FAIL (exit 4). Optional AT=hh:mm:ss waits first.
set -u; N=${1:?N}; D=${2:?EXP dir}; D=${D%/}; T=$HOME/public_windows/.local/tandem; O=$D/evidence/gshut-ended.out
say(){ echo "$(date -u +%T)Z $*" | tee -a "$O"; }
[ -d "$D/evidence" ] || { echo "GSHUT_REFUSED no $D/evidence"; exit 1; }
P=$(ps -axo pid=,args= | grep 'run_uefi[.]py' | grep -F "$D/" | awk '{print $1}')
[ "$(echo "$P" | grep -c .)" = 1 ] || { echo "GSHUT_REFUSED run_uefi for $D/: [$P]"; exit 1; }
if [ -n "${AT:-}" ]; then t=$(date -j -u -f '%Y-%m-%d %H:%M:%S' "$(date -u +%F) $AT" +%s); while [ $(date +%s) -lt $t ]; do sleep 5; done; fi
say "GSHUT_SEND pid=$P"; perl -e 'alarm 60; exec @ARGV' $T/airssh -o ConnectTimeout=8 'shutdown /s /t 5' </dev/null 2>&1 | tr -d '\r'
for i in $(seq 1 120); do kill -0 $P 2>/dev/null || break; sleep 5; done
kill -0 $P 2>/dev/null && { say "GSHUT_LAUNCHER_STILL_ALIVE pid=$P after 600 s (no stamp written)"; exit 3; }
E=$(date -u +%T); say "GSHUT_LAUNCHER_ENDED pid=$P"; echo "LAUNCH_WIFI_${N}_ENDED ${E}Z (gshut-v2, run_uefi pid $P)" >> "$O"
n=$(grep -c "^LAUNCH_WIFI_${N}_ENDED ${E}Z" "$O"); [ "$n" = 1 ] && say "GSHUT_STAMP_OK LAUNCH_WIFI_${N}_ENDED ${E}Z" || { say "GSHUT_STAMP_FAIL count=$n in $O"; exit 4; }
# v3: the boot's watcher tree (wifi-watch.sh <dir> and its tail), exact PIDs only
WP=$(tr -dc '0-9' < "$D/evidence/watch.pid" 2>/dev/null)
if [ -z "$WP" ] || ! kill -0 "$WP" 2>/dev/null; then say "GSHUT_WATCH_NONE (watch.pid ${WP:-absent} not running)"; exit 0; fi
tree(){ local p c; for p in "$@"; do echo "$p"; c=$(ps -axo pid=,ppid= | awk -v q="$p" '$2==q{print $1}' | tr '\n' ' '); [ -n "$c" ] && tree $c; done; }
L=$(tree "$WP" | tr '\n' ' '); k=0; for p in $L; do a=$(ps -o args= -p "$p" 2>/dev/null)
  case "$a" in *wifi-watch.sh*"$D"*|tail*|sleep*) kill "$p" 2>/dev/null && k=$((k+1));; *) say "GSHUT_WATCH_SKIP pid=$p not a watcher of $D: [$(echo "$a" | cut -c1-80)]";; esac; done
sleep 2; left=""; for p in $L; do kill -0 "$p" 2>/dev/null && left="$left $p"; done   # the list taken BEFORE the kills (children reparent to 1)
[ -z "$left" ] && say "GSHUT_WATCH_STOPPED n=$k (watch.pid $WP)" || { say "GSHUT_WATCH_LEFT pids=[$left]"; exit 5; }
