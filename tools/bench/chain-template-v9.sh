#!/bin/bash
# chain3082.sh: KIT-K48SO-8729d2a8e part SO (diagnostic package AGX-K48MUT-8729d2a8e-signed 30.0.3016.0) EXP3082 on the EXP3081-l1cse2 guest (left up by its rollback, 3022 bound).
# At SIGAT (template v7 2026-12-07: SIGAT/KSAMP/KSTART are UTC epoch seconds, midnight-safe): the Defender pre-series step (owner decision 2026-12-03), then the AppX/MoUsoCoreWorker quiet loop, then hostsuites7 three NONE +
# MoUsoCoreWorker=0 at KSAMP, kit at KSTART (EXP3079 lesson: the manual update right after a boot was overtaken by WU 11 min later; run it last).
# v2 2026-12-04: WUSTATE check (owner WU-off) before the quiet loop, HOLD unless NoAutoUpdate=1 (WU_EXPECT_OFF=0 skips, only before the apply). lastknown_fresh3 vs EXP3081-l1cse2 (live); diskgate2, diskwatch3, defwatch2 + defjudge, v857watch, hostsuitewatch7.
# v3 2026-12-04 (architect ruling after EXP3090 HOLD #2): SIGUPD_SKIP=1 + SIGUPD_SKIP_WHY skips the Defender step (definitions already fresh); DEFJUDGE stays.
# v5 2026-12-04 (architect rule after chain3096/3097 HOLDs): lastknown_fresh5.py (v3 + host-mtime + content rule for a live session; no guest time). v4 rejected.
# v6 2026-12-05: lastknown_fresh6 (fresh5 + the FULLLOG_GSHUT end source; chain3109 HOLD).
# v9 template 2026-12-17 (architect after EXP3191): lld-ensure.sh right before the kit run line; the kit launcher runs it again right before the chainload.
# v8 template 2026-12-09 (architect ruling after CHAIN3157_HOLD): lastknown_fresh7 (v6 + midnight-safe start/end stamps).
S=/private/tmp/claude-502/-Volumes-pwdev-public-windows/8fb8f1f9-56dc-46ab-b494-4d6264dd5576/scratchpad; E7=/Volumes/pwdev/public_windows/.local/experiments; T=$HOME/public_windows/.local/tandem
export HS_ROOT=${HS_ROOT:-$$}   # hostsuites7: this chain's descendants and its process group are ours (EXP3068 / architect 2026-12-03)
K=$E7/KIT-K48SO-8729d2a8e; P=$E7/AGX-K48MUT-8729d2a8e-signed
G(){ perl -e 'alarm 120; exec @ARGV' $T/airssh -o ConnectTimeout=8 "$@" </dev/null 2>/dev/null | tr -d '\r'; }
say(){ echo "$(date -u +%T)Z $*"; }
[ "$(shasum -a 256 $K/SHA256SUMS | cut -c1-64)" = 0c1c92a05c0738667805246bd59e3e1f4dbbca9eb906cf62d3a93cdf612b1787 ] && [ "$(shasum -a 256 $P/SHA256SUMS | cut -c1-64)" = bd0cc042bb394dad7614e724e704f64a5cad8a8a461a0c82fa9b5f61f3f1a621 ] || { echo "CHAIN3082_HOLD SHA256SUMS hash"; exit 1; }
( cd $K && shasum -a 256 -c SHA256SUMS >/dev/null 2>&1 ) && ( cd $P && shasum -a 256 -c SHA256SUMS >/dev/null 2>&1 ) || { echo "CHAIN3082_HOLD file hashes"; exit 1; }
[ "$(shasum -a 256 $S/hostsuites7.sh | cut -c1-64)" = 9dfa863c41dda187bf52f72dcb4fc8089f15cffbc4505e5f978ca859ff261555 ] && [ "$(shasum -a 256 $S/hostsuitewatch7.sh | cut -c1-64)" = f51face196db803487c1e51b915243431f475086027a07dc53c3cb0782f3ea8f ] || { echo "CHAIN3082_HOLD hostsuites7 hash"; exit 1; }
[ "$(shasum -a 256 $S/sigupdate-step.sh | cut -c1-16)" = 79c855b0ad4cfd98 ] && [ "$(shasum -a 256 $S/w2-sigupdate.ps1 | cut -c1-16)" = b0b5aeeb5361c648 ] || { echo "CHAIN3082_HOLD step script hash"; exit 1; }
[ "$(shasum -a 256 $S/lastknown_fresh7.py | cut -c1-16)" = 8908aa8bf4a2eaa9 ] || { echo "CHAIN3082_HOLD lastknown_fresh7.py hash"; exit 1; }
SP=$(python3 -I -c 'import json; d=json.load(open("/Volumes/pwdev/public_windows/.local/experiments/STANDING.json")); print(d["standing_pair"]["m1n1"]["sha256"][:8]+"+"+d["standing_pair"]["mu"]["sha256"][:8])'); say "STANDING_PAIR $SP"; [ "$SP" = 23e826a5+170a91b4 ] || { say "CHAIN3082_HOLD standing pair is not 23e826a5+170a91b4"; exit 1; }
DW=$E7/EXP3082-k48so/evidence; mkdir -p $DW
LF=$(python3 -I $S/lastknown_fresh7.py $E7/AGX-LAST-KNOWN.json $E7/EXP3081-l1cse2); echo "$(date -u +%T)Z $LF"; echo "$LF" | grep -q 'LASTKNOWN_FRESH PASS' || { echo "CHAIN3082_HOLD last-known record not from the previous guest session"; exit 1; }
DG=$(bash $S/diskgate2.sh) || { echo "CHAIN3082_HOLD $DG"; exit 1; }; echo "$(date -u +%T)Z $DG"
case "${SIGAT:-}${KSAMP:-}${KSTART:-}" in *[!0-9]*|"") say "CHAIN3082_HOLD SIGAT/KSAMP/KSTART must be epoch seconds (template v7, 2026-12-07)"; exit 1;; esac; [ ${#SIGAT} = 10 ] && [ ${#KSAMP} = 10 ] && [ ${#KSTART} = 10 ] || { say "CHAIN3082_HOLD SIGAT/KSAMP/KSTART not 10-digit epoch seconds"; exit 1; }
say "EPOCH_WAITS SIGAT=$(date -u -r $SIGAT +%T)Z KSAMP=$(date -u -r $KSAMP +%T)Z KSTART=$(date -u -r $KSTART +%T)Z"; while [ "$(date -u +%s)" -lt "$SIGAT" ]; do sleep 5; done
if [ "${SIGUPD_SKIP:-0}" = 1 ]; then say "SIGUPD_SKIPPED_BY_KNOB ${SIGUPD_SKIP_WHY:?SIGUPD_SKIP_WHY (why + when definitions were last updated) required}"; else bash $S/sigupdate-step.sh $DW; fi
[ "$(shasum -a 256 $S/w2-wustate.ps1 | cut -c1-16)" = e25b015af7f4d6e7 ] || { say "CHAIN3082_HOLD w2-wustate.ps1 hash"; exit 1; }
perl -e 'alarm 60; exec @ARGV' $T/airscp $S/w2-wustate.ps1 <GUEST_USER>@<GUEST_ADDR>:C:/Users/<GUEST_USER>/w2-wustate.ps1 </dev/null >/dev/null 2>&1
WUS=$(G 'powershell -NoProfile -ExecutionPolicy Bypass -File C:\Users\<GUEST_USER>\w2-wustate.ps1' | grep -a 'WUSTATE_REG .*\\AU '); say "WUSTATE ${WUS:-AU_KEY_UNREAD}"
[ "${WU_EXPECT_OFF:-1}" = 1 ] && ! echo "$WUS" | grep -a -q 'NoAutoUpdate=1' && { say "CHAIN3082_HOLD WU automatic updates not OFF (expected NoAutoUpdate=1; silent re-enable?)"; exit 3; }
perl -e 'alarm 60; exec @ARGV' $T/airscp $S/appxcheck3.ps1 <GUEST_USER>@<GUEST_ADDR>:C:/Users/<GUEST_USER>/appxcheck3.ps1 </dev/null >/dev/null 2>&1
PRS=$(bash $S/presence.sh | tail -1); echo "$(date -u +%T)Z PRESENCE $PRS"; echo "$PRS" | grep -q PRESENCE_CLEAR || { echo "CHAIN3082_HOLD presence"; exit 3; }
for i in $(seq 1 11); do A=$(G 'powershell -NoProfile -ExecutionPolicy Bypass -File C:\Users\<GUEST_USER>\appxcheck3.ps1' | grep -a '^APPXCHECK'); W=$(G 'tasklist /FI "IMAGENAME eq MoUsoCoreWorker.exe" /NH' | grep -a -c -i MoUsoCoreWorker); echo "$(date -u +%T)Z try=$i $A mousocore=$W"; echo "$A" | grep -q 'busy=0' && [ "$W" = 0 ] && break; [ $i = 11 ] && { echo "$A" | grep -q 'busy=0' || { echo "CHAIN3082_HOLD AppX busy"; exit 3; }; echo "$(date -u +%T)Z PREKIT_QUIET MoUsoCoreWorker still running after 10 min - kit quiet gate decides (recorded)"; }; sleep 60; done
perl -e 'alarm 60; exec @ARGV' $T/airscp $S/defwatch2.ps1 <GUEST_USER>@<GUEST_ADDR>:C:/Users/<GUEST_USER>/defwatch.ps1 </dev/null >/dev/null 2>&1
bash $S/defwatch.sh $DW/defwatch.log & DFP=$!
bash $S/hostsuitewatch7.sh $DW/hostsuites.log & HSW=$!
bash $S/diskwatch3.sh $DW/diskwatch.log $DW/gate/run.log & DWW=$!
( until [ -f $E7/EXP3082-k48so/full.log ]; do sleep 2; done; sleep 20; bash $S/v857watch.sh $E7/EXP3082-k48so/full.log $DW/v857gate.log ) & VWP=$!
echo "$(date -u +%T)Z CHAIN3082_START"
[ -f "$P/SHA256SUMS" ] || { echo "CHAIN_HOLD CAND_DIR=$P is not a package dir"; exit 1; }; echo "$(date -u +%T)Z CAND_DIR=$P"
[ -n "${KSAMP:-}" ] && [ -n "${KSTART:-}" ] || { kill $DFP $DWW $VWP $HSW 2>/dev/null; say "CHAIN3082_HOLD KSAMP/KSTART (epoch) not set"; exit 1; }; [ "$(date -u +%s)" -lt "$KSAMP" ] || say "LATE bridge finished after the sample time $KSAMP (samples taken now)"; while [ "$(date -u +%s)" -lt "$KSAMP" ]; do sleep 5; done
n=0; for i in 1 2 3; do r=$(bash $S/hostsuites7.sh | tr '\n' ';'); WU=$(G 'tasklist /FI "IMAGENAME eq MoUsoCoreWorker.exe" /NH' | grep -a -c -i MoUsoCoreWorker); say "HOSTSUITES7 ${r:-NONE} guest_MoUsoCoreWorker=$WU"; [ -z "$r" ] && [ "$WU" = 0 ] && n=$((n+1)); [ $i -lt 3 ] && sleep 15; done; [ $n = 3 ] || { kill $DFP $DWW $VWP $HSW 2>/dev/null; say "CHAIN3082_HOLD host jobs or guest WU worker seen in the three samples"; exit 3; }
while [ "$(date -u +%s)" -lt "$KSTART" ]; do sleep 1; done; say "KIT_LAUNCH_ACTUAL (planned $(date -u -r $KSTART +%T)Z)"
r=$(bash $S/lld-ensure.sh /tmp/agx-lld-dir 2>&1 | tail -1); say "$r"; case "$r" in LLD_ENSURE_OK*) ;; *) kill $DFP $DWW $VWP $HSW 2>/dev/null; say "CHAIN3082_HOLD lld-ensure failed before the kit (guest left running, no kit)"; exit 3;; esac   # v9 2026-12-17 (architect after EXP3191)
K48CUT_PART=SO CAND_DIR=$P bash $K/k48-boot.sh 3082 3081 EXP3081-l1cse2 $S/bef3082body.txt; RC=$?
kill -9 $DFP $DWW $VWP $HSW 2>/dev/null; echo "$(date -u +%T)Z $(tail -1 $DW/v857gate.log 2>/dev/null)"; echo "$(date -u +%T)Z DW_BREACH_LINES $(grep -a -c BREACH $DW/diskwatch.log)"; tail -1 $DW/diskwatch.log | sed "s/^/$(date -u +%T)Z DISK_END /"
python3 -I $S/defjudge.py $DW/defwatch.log $DW/gate/run.log 2>&1 | sed "s/^/$(date -u +%T)Z /"
perl -e 'alarm 60; exec @ARGV' $T/airscp $S/pendingcheck.ps1 <GUEST_USER>@<GUEST_ADDR>:C:/Users/<GUEST_USER>/pendingcheck.ps1 </dev/null >/dev/null 2>&1; echo "$(date -u +%T)Z POST_KIT $(G 'powershell -NoProfile -ExecutionPolicy Bypass -File C:\Users\<GUEST_USER>\pendingcheck.ps1' | grep -a PENDING | cut -c1-260)"
echo "$(date -u +%T)Z HOSTSUITES_SAMPLES $(grep -c . $DW/hostsuites.log) nonnone=$(grep -v -c NONE $DW/hostsuites.log)"
echo "$(date -u +%T)Z CHAIN3082_END rc=$RC"
