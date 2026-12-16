#!/bin/bash
# launch-kbd.sh: driver-line boots WITHOUT an AppleAgx package (keyboard/backlight/input work; architect 2026-11-15).
# Bench standard pair from BENCH-M1N1.json (hash-checked), ANS native, standard run_uefi.py, APPL0002 inert (basic
# display driver), no package build, no stage.
#   launch-kbd.sh start <N> <dir> <before-text>  -> LAUNCH_KBD_<N>_UP | LAUNCH_KBD_<N>_FAIL <step>
#       If a guest is up (e.g. the recovery guest): so_clear + ordered restart to the proxy first.
#       Appends the BEFORE entry (text + measured hashes) to EXPERIMENTS.md and pushes it before the boot.
#   launch-kbd.sh end <N> <dir> [<recover.sh>]   -> LAUNCH_KBD_<N>_ENDED (+ RECOVERY_DONE in <dir>/evidence/recover-atproxy.log)
#       so_clear, ordered restart to the proxy; with <recover.sh> an AT_PROXY visible recovery follows, so the
#       next launch-exp sees a recognised recovery log (avoids the EXACT_OWNER refusal of a launcher-owned guest).
# LK_PRE_UEFI=<python script>: read-only proxy step run between chainload and run_uefi (output evidence/pre-uefi.log).
set -u
BK=/Volumes/pwdev/public_windows/.local/scratchpad-tools-backup; T=$HOME/public_windows/.local/tandem
W=/Volumes/pwdev/public_windows/.worktrees/integration-ad04-windows-compiler; w=$HOME/public_windows/.worktrees/integration-ad04-windows-compiler
BENCHJ=/Volumes/pwdev/public_windows/.local/experiments/BENCH-M1N1.json
MODE=${1:?start|end}; N=${2:?N}; D=${3:?dir}; X=/Volumes/pwdev/public_windows/.local/experiments/$D
fail() { echo "LAUNCH_KBD_${N}_FAIL $1"; exit 1; }
ts() { date -u +%H:%M:%SZ; }
G() { perl -e 'alarm 60; exec @ARGV' "$T/airssh" -o ConnectTimeout=6 "$@" 2>/dev/null | tr -d '\r'; }
up() { [ "$(G 'echo up')" = up ]; }
. "$BK/so-clear.sh"
to_proxy() { # ordered restart of a running guest, wait for the proxy answer and the old run_uefi to exit
  local tag=$1; local out=$X/evidence/reset-$1.txt old
  old=$(pgrep -f 'run_uefi[A-Za-z0-9_]*\.py' | head -1)
  so_clear "pre-restart-$tag" || return 1
  rm -f "$out"; bash "$BK/reset-poller.sh" "$out" & local rp=$!
  G 'shutdown /r /t 3' >/dev/null; echo "RESTART_SENT $tag $(ts)"
  wait $rp; cat "$out"; grep -q PROXY_ANSWER_S "$out" || return 1
  for i in $(seq 1 60); do [ -z "$old" ] || ! kill -0 "$old" 2>/dev/null && break; sleep 1; done
  [ -z "$old" ] || ! kill -0 "$old" 2>/dev/null || { echo "OLD_RUN_UEFI_STILL_RUNNING $old"; return 1; }
}
mkdir -p "$X/evidence"
# L4(i) AppleAgx guard (architect 2026-11-18): LK_AGX_MODE standing|experiment|recovery (default standing),
# LK_AGX_RECORD (STANDING.json or the experiment's candidate JSON), LK_AGX_EXP (experiment id). Every live read
# rewrites the host-side last-known record; a proxy start decides on that record. Recovery mode never refuses.
AGXLK=/Volumes/pwdev/public_windows/.local/experiments/AGX-LAST-KNOWN.json
AGXREC_DEFAULT=/Volumes/pwdev/public_windows/.local/experiments/STANDING.json
agx_guard() { # <pre|post> <live|last-known>
  local rd=$X/evidence/agxpkg-$1.json args=()
  if [ "$2" = live ]; then G 'powershell -NoProfile -ExecutionPolicy Bypass -File C:\Users\<GUEST_USER>\w2-agxpkg.ps1' > "$rd" || return 1; args=(--read "$rd"); fi
  [ -n "${LK_AGX_EXP:-}" ] && args+=(--experiment "$LK_AGX_EXP" --ledger /Volumes/pwdev/public_windows/.worktrees/integration-ad04-windows-compiler/investigation/EXPERIMENTS.md)
  local out; out=$(python3 /Volumes/pwdev/public_windows/.worktrees/integration-ad04-windows-compiler/tools/agx_pkg_guard.py --mode "${LK_AGX_MODE:-standing}" --phase "$1" --pair "${M1SHA:0:8}+${MUSHA:0:8}" --last-known "$AGXLK" --record "${LK_AGX_RECORD:-$AGXREC_DEFAULT}" ${args[@]+"${args[@]}"}); local rc=$?
  echo "$out"; return $rc; }
if [ "$MODE" = start ]; then
  BT=${4:?before-text}; [ -s "$BT" ] || fail before-text-missing
  # rev2 (architect 2026-11-27, bench tooling correction): pwdev is a sparsebundle on the exFAT SSD, so df avail is the SSD free, not the
  # space inside the image. Two-part check: inside-image free >= 6144 MiB AND SSD free >= worst-case band growth + 1024 MiB.
  B_=/Volumes/SSD/pwdev.sparsebundle; LK_IN=${LK_IN_MIB:-$(df -m /Volumes/pwdev | awk 'NR==2{print $2-$3}')}; LK_SSD=${LK_SSD_MIB:-$(df -m /Volumes/SSD | awk 'NR==2{print $4}')}
  LK_NB=${LK_BANDS:-$(ls $B_/bands | wc -l | tr -d ' ')}; LK_MAXB=$(( $(plutil -extract size raw $B_/Info.plist) / 8388608 ))
  if [ -n "${LK_SHORT_MIB:-}" ]; then LK_SH=$LK_SHORT_MIB; else LK_SH=$(find $B_/bands -type f ! -name '._*' -exec stat -f %z {} + 2>/dev/null | awk '{d+=8388608-$1} END{printf "%d", d/1048576}'); fi
  LK_WG=$(( (LK_MAXB - LK_NB) * 8 + (LK_MAXB - LK_NB) * 128 / 1024 + LK_SH ))
  echo "LK_DISK inside_free_mib=$LK_IN ssd_free_mib=$LK_SSD worst_growth_mib=$LK_WG need_ssd_mib=$(( LK_WG + 1024 ))"
  [ "$LK_IN" -ge 6144 ] && [ "$LK_SSD" -ge $(( LK_WG + 1024 )) ] || fail mac-disk-below-floor
  # LK_PAIR="<m1n1> <sha256> <mu.fd> <sha256>" overrides the bench standard (launch-wifi.sh: integration images).
  if [ -n "${LK_PAIR:-}" ]; then
    read -r M1N1 M1SHA MU MUSHA <<< "$LK_PAIR"
    [ "$(shasum -a 256 "$M1N1" | cut -d' ' -f1)" = "$M1SHA" ] || fail pair-m1n1-hash
    [ "$(shasum -a 256 "$MU" | cut -d' ' -f1)" = "$MUSHA" ] || fail pair-mu-hash
  else
    read -r M1N1 M1SHA MU MUSHA < <(python3 - "$BENCHJ" <<'P'
import json,sys,hashlib
d=json.load(open(sys.argv[1])); a=d['accepted']; m=d['standard_mu']
for p,h in ((a['macho'],a['sha256']),(m['fd'],m['sha256'])):
    if hashlib.sha256(open(p,'rb').read()).hexdigest()!=h: sys.exit(1)
print(a['macho'],a['sha256'],m['fd'],m['sha256'])
P
) || fail bench-pair-hash
  fi
  # LK_ENV="WOM1_X=Y ...": extra launcher environment (WOM1_* only)
  for kv in ${LK_ENV:-}; do case "$kv" in WOM1_[A-Z0-9_]*=*) ;; *) fail "env-not-wom1-$kv";; esac; done
  [ -z "${LK_PROXYCLIENT:-}" ] || [ -f "$LK_PROXYCLIENT/m1n1/hv/__init__.py" ] || fail proxyclient-missing
  echo "PAIR m1n1 ${M1SHA:0:8} mu ${MUSHA:0:8} env [${LK_ENV:-}] proxyclient ${LK_PROXYCLIENT:-bench} $(ts)"
  # Bring the machine to the proxy: a running guest (recovery or an earlier launcher boot) is restarted in order.
  if up; then
    agx_guard pre live || fail "agx-guard-pre"
    to_proxy pre-boot || fail restart-to-proxy
  else
    agx_guard pre last-known || fail "agx-guard-pre-proxy"
    pgrep -f 'run_uefi[A-Za-z0-9_]*\.py' >/dev/null && fail "run_uefi-running-without-ssh"
    (cd /Volumes/pwdev/public_windows/m1n1_windows/proxyclient && M1N1DEVICE=$(ls /dev/cu.usbmodem*41 2>/dev/null | head -1) perl -e 'alarm 8; exec @ARGV' $HOME/public_windows/proxyenv/bin/python -c "from m1n1.setup import *; print('PROXY_OK')" 2>/dev/null) | grep -q PROXY_OK || fail not-at-proxy
  fi
  # Launcher (same environment as the launch-exp bench boots, without the package/stage steps)
  L=$X/${LK_NAME:-launch-kbd}$N.sh
  case "${LK_PCPU_PSTATE:-12}" in 7|8|9|10|11|12) ;; *)   echo "LAUNCH_KBD_FAIL LK_PCPU_PSTATE=${LK_PCPU_PSTATE:-} not 7..12"; exit 2;; esac   # 2026-11-20: experiment-local P-cluster ceiling, default 12 (standing)
  cat > "$L" <<EOF
#!/bin/bash
set -euo pipefail
b=$X
w=$w
echo "$MUSHA  $MU" | shasum -a 256 -c - >/dev/null
echo "$M1SHA  $M1N1" | shasum -a 256 -c - >/dev/null
if [ "\${AIR_SERIAL_LOCK_ACTIVE:-}" != 1 ]; then
 exec $HOME/public_windows/proxyenv/bin/python "\$w/scripts/air-serial-guard.py" --port /dev/cu.usbmodem<SERIAL>41 --port /dev/cu.usbmodem<SERIAL>43 -- "\$0"
fi
cd "\$w"
export M1N1_PROXYCLIENT=${LK_PROXYCLIENT:-/Volumes/pwdev/public_windows/.local/m1n1-wt-ans-direct-slc/proxyclient} LLDDIR=/tmp/agx-lld-dir/ M1N1DEVICE=/dev/cu.usbmodem<SERIAL>41 PYTHONUNBUFFERED=1
# lld-ensure (architect 2026-12-17, EXP3191): recreate /tmp/agx-lld-dir from the pinned ld.lld right before the chainload
bash /Volumes/pwdev/public_windows/.local/scratchpad-tools-backup/lld-ensure.sh /tmp/agx-lld-dir >> "\$b/evidence/lld-ensure.log" 2>&1 || { echo "LLD_ENSURE_FAIL before chainload (see \$b/evidence/lld-ensure.log)"; exit 7; }
$HOME/public_windows/proxyenv/bin/python "\$w/m1n1_windows/proxyclient/tools/chainload.py" $M1N1 > "\$b/full-chainload.log" 2>&1
${LK_PRE_UEFI:+$HOME/public_windows/proxyenv/bin/python -u $LK_PRE_UEFI > "\$b/evidence/pre-uefi.log" 2>&1 || echo PRE_UEFI_FAIL >> "\$b/evidence/pre-uefi.log"}
env ${LK_LEGACY_SWITCH-WOM1_ALLOW_LEGACY_LAUNCH_CONTRACT=1} ${LK_ENV:-} WOM1_ANS_CONTRACT=$HOME/public_windows/.worktrees/ans-native/config/j313-ans.json WOM1_CPPC=1 WOM1_DRAMCFG_FOLLOW_PSTATE=1 WOM1_AGX_G2_POWER_BROKER=1 WOM1_PCPU_PSTATE=${LK_PCPU_PSTATE:-12} $HOME/public_windows/proxyenv/bin/python -u "\$w/run_uefi.py" $MU --storage-mode ANS_NATIVE --ans-direct --ans-production-fd-sha256 $MUSHA --device "\$M1N1DEVICE" --display-mode physical --debug-mode off --low-mem --guest-ram-profile expanded --host-request "\$b/evidence/host-request.txt" --contract-output "\$b/contract.bin" > "\$b/full.log" 2>&1
EOF
  chmod +x "$L"; bash -n "$L" || fail launcher-syntax
  bash /Volumes/pwdev/public_windows/.local/scratchpad-tools-backup/lld-ensure.sh /tmp/agx-lld-dir >> "$X/evidence/lld-ensure.log" 2>&1 || fail lld-ensure   # 2026-12-17: recreate, not only check (EXP3191)
  # BEFORE entry (ledger, pushed before the boot)
  {
    cat "$BT"
    echo "- Launcher launch-kbd$N.sh sha256 $(shasum -a 256 "$L" | cut -c1-16) (launch-kbd.sh $(shasum -a 256 "$BK/launch-kbd.sh" | cut -c1-16)); m1n1 $M1SHA; Mu $MUSHA; run_uefi.py $(shasum -a 256 "$w/run_uefi.py" | cut -c1-16); no AppleAgx package (APPL0002 inert, basic display driver); integration HEAD $(git -C "$W" rev-parse --short HEAD)."
  } | bash "$BK/redact-filter.sh" > "$X/before.txt"
  ( cd "$W" && { echo; echo "EXP$N HARDWARE BEFORE $(date -u +%Y-%m-%dT%H:%M:%SZ):"; sed 's/^EXP[0-9]* //' "$X/before.txt"; } >> investigation/EXPERIMENTS.md \
    && git add investigation/EXPERIMENTS.md && git commit -q -m "EXP$N BEFORE" ) || fail ledger-commit
  bash "$BK/ledger-push.sh" | tail -1
  T0=$(date +%s); nohup bash "$L" > "$X/launcher.out" 2>&1 & echo "LAUNCHER_PID $! $(ts)"
  for i in $(seq 1 100); do sleep 3; up && break; done
  up || fail ssh-never-up
  echo "SSH_UP_S $(( $(date +%s) - T0 )) $(ts)"
  so_clear post-boot || fail startoverride
  agx_guard post live || fail "agx-guard-post"
  echo "GUEST $(G 'powershell -NoProfile -Command "(Get-PnpDevice -InstanceId ACPI\APPL0002\0).Status + \" gpu; \" + (Get-PnpDevice -InstanceId ACPI\APPL0005\0).Status + \" kbd; \" + (Get-PnpDevice -InstanceId ACPI\APPL0001\0).Status + \" input; \" + (Get-CimInstance Win32_VideoController | % Name) -join \",\""')"
  echo "LAUNCH_KBD_${N}_UP $(ts)"
elif [ "$MODE" = end ]; then
  RS=${4:-}
  up || fail guest-not-up
  to_proxy end || fail restart-to-proxy
  if [ -n "$RS" ]; then
    AGX_RECOVERY_ALLOW_AT_PROXY=1 perl -e 'alarm 1500; exec @ARGV' bash "$RS" > "$X/evidence/recover-atproxy.log" 2>&1
    tail -3 "$X/evidence/recover-atproxy.log"; grep -a -q '^RECOVERY_DONE' "$X/evidence/recover-atproxy.log" || fail recovery
  fi
  echo "LAUNCH_KBD_${N}_ENDED $(ts)"
else
  fail mode
fi
