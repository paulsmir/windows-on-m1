#!/usr/bin/env bash
# T6 (gpu-line-etw-provider-plan.md): collect the AppleAgx trace of one run.
#
# Usage: agx_etw_collect.sh install | start | stop DEST | fetch DEST | clean DEST
#   install  copy scripts/agx-etw/*.ps1 to the guest's script directory
#   start    start both sessions (refused while wpr records, while a session
#            exists, with a stale ETL, or with C: under 4 GiB + both ETLs);
#            AGX_ETW_KEYWORDS=0x3 adds the T8 Dispatch events (K1 run C)
#   stop     stop them; DEST/STOP.txt keeps the guest's file list and hashes
#   fetch    copy each listed ETL to DEST and verify its SHA-256 (DEST/FETCHED)
#   clean    delete the guest ETLs, only after a verified fetch and only when
#            the guest file still has the fetched hash
# Then, on the builder: agx_etl_dump.exe dump.txt agxkmd.etl agxumd.etl
# and here: tools/agx_etw_frame_budget.py dump.txt [--compare UMD.log].
#
# Environment: AGX_GUEST_SSH (ssh destination, required; scp paths use it);
# AGX_GUEST_SSH_CMD / AGX_GUEST_SCP_CMD: a wrapper that replaces "ssh <dest>"
# (it is given only the remote command, e.g. the bench's airssh) / "scp -q"
# (given the scp arguments, e.g. airscp); default plain ssh / scp. AGX_GUEST_ETW_DIR
# (guest ETL directory, default C:/agx-etw); AGX_ETW_DRY_RUN=1 prints the
# guest commands without running them. Run start/stop from this host's
# elevated guest SSH login, never from the GravityMark task (logman fails
# there: memory guest-etw-disk). Every step prints one AGX_ETW_* verdict line
# and exits non-zero on any failure.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
scripts="$here/../scripts/agx-etw"
guest_dir=${AGX_GUEST_ETW_DIR:-C:/agx-etw}
bin_dir="$guest_dir/bin"

die() { echo "AGX_ETW_FAIL $*"; exit 1; }

target() {
  [ -n "${AGX_GUEST_SSH:-}" ] || die "AGX_GUEST_SSH unset"
  printf '%s' "$AGX_GUEST_SSH"
}

gssh() { # remote command
  if [ -n "${AGX_GUEST_SSH_CMD:-}" ]; then
    "$AGX_GUEST_SSH_CMD" "$1"
  else
    ssh -o BatchMode=yes -o ConnectTimeout=15 "$(target)" "$1"
  fi
}

gscp() { # scp arguments
  if [ -n "${AGX_GUEST_SCP_CMD:-}" ]; then
    "$AGX_GUEST_SCP_CMD" "$@"
  else
    scp -q "$@"
  fi
}

guest_ps() { # script [args...]
  local script=$1; shift
  local cmd="powershell -NoProfile -ExecutionPolicy Bypass -File $bin_dir/$script -Dir $guest_dir $*"
  if [ "${AGX_ETW_DRY_RUN:-0}" = 1 ]; then
    echo "DRY ssh $(target) $cmd"
    return 0
  fi
  [ -n "${AGX_GUEST_SSH:-}" ] || die "AGX_GUEST_SSH unset"
  gssh "$cmd"
}

need_dest() {
  [ -n "${1:-}" ] || die "DEST missing"
  mkdir -p "$1"
}

step=${1:-}
case "$step" in
  install)
    t=$(target)
    if [ "${AGX_ETW_DRY_RUN:-0}" = 1 ]; then
      echo "DRY ssh $t mkdir $bin_dir"
      echo "DRY scp $scripts/agx-etw-*.ps1 $t:$bin_dir/"
      exit 0
    fi
    # The guest's OpenSSH shell is cmd.exe: a bare | would be cmd's pipe (EXP3176: "'Out-Null' is not
    # recognized"). No cmd metacharacter outside double quotes in any remote command.
    gssh "powershell -NoProfile -Command \"\$null = New-Item -ItemType Directory -Force -Path '$bin_dir'\""
    gscp "$scripts/agx-etw-start.ps1" "$scripts/agx-etw-stop.ps1" "$scripts/agx-etw-clean.ps1" "$t:$bin_dir/"
    echo "AGX_ETW_INSTALLED $bin_dir"
    ;;
  start)
    kw=${AGX_ETW_KEYWORDS:-0x1}
    case "$kw" in 0x1|0x3) ;; *) die "AGX_ETW_KEYWORDS must be 0x1 or 0x3" ;; esac
    out=$(guest_ps agx-etw-start.ps1 -Keywords "$kw") || { echo "$out"; die "start"; }
    echo "$out"
    [ "${AGX_ETW_DRY_RUN:-0}" = 1 ] && exit 0
    grep -q '^AGX_ETW_STARTED ' <<<"$out" || die "start: no AGX_ETW_STARTED"
    ;;
  stop)
    dest=${2:-}; need_dest "$dest"
    out=$(guest_ps agx-etw-stop.ps1) || { echo "$out"; die "stop"; }
    echo "$out"
    [ "${AGX_ETW_DRY_RUN:-0}" = 1 ] && exit 0
    grep -q '^AGX_ETW_STOPPED ' <<<"$out" || die "stop: no AGX_ETW_STOPPED"
    [ "$(grep -c '^AGX_ETW_FILE ' <<<"$out")" = 2 ] || die "stop: not two files"
    printf '%s\n' "$out" | tr -d '\r' > "$dest/STOP.txt"
    ;;
  fetch)
    dest=${2:-}; need_dest "$dest"
    [ -s "$dest/STOP.txt" ] || die "fetch: no $dest/STOP.txt"
    t=$(target)
    rm -f "$dest/FETCHED"
    while read -r tag name size hash; do
      [ "$tag" = AGX_ETW_FILE ] || continue
      want=${hash#sha256=}
      if [ "${AGX_ETW_DRY_RUN:-0}" = 1 ]; then
        echo "DRY scp $t:$guest_dir/$name $dest/$name"
        continue
      fi
      gscp "$t:$guest_dir/$name" "$dest/$name"
      got=$(shasum -a 256 "$dest/$name" | cut -d' ' -f1)
      [ "$got" = "$want" ] || die "fetch: $name sha256 $got != $want"
      echo "AGX_ETW_FETCHED $name $size sha256=$got"
    done < "$dest/STOP.txt"
    [ "${AGX_ETW_DRY_RUN:-0}" = 1 ] && exit 0
    [ "$(grep -c '^AGX_ETW_FILE ' "$dest/STOP.txt")" = 2 ] || die "fetch: STOP.txt lists no two files"
    cp "$dest/STOP.txt" "$dest/FETCHED"
    ;;
  clean)
    dest=${2:-}; need_dest "$dest"
    [ -s "$dest/FETCHED" ] || die "clean: no verified fetch in $dest"
    kmd=$(awk '$1 == "AGX_ETW_FILE" && $2 == "agxkmd.etl" {sub("sha256=", "", $4); print $4}' "$dest/FETCHED")
    umd=$(awk '$1 == "AGX_ETW_FILE" && $2 == "agxumd.etl" {sub("sha256=", "", $4); print $4}' "$dest/FETCHED")
    [ -n "$kmd" ] && [ -n "$umd" ] || die "clean: hashes missing"
    for f in agxkmd.etl agxumd.etl; do
      [ -s "$dest/$f" ] || die "clean: $dest/$f missing"
    done
    out=$(guest_ps agx-etw-clean.ps1 -KmdSha256 "$kmd" -UmdSha256 "$umd") || { echo "$out"; die "clean"; }
    echo "$out"
    [ "${AGX_ETW_DRY_RUN:-0}" = 1 ] && exit 0
    grep -q '^AGX_ETW_CLEANED ' <<<"$out" || die "clean: no AGX_ETW_CLEANED"
    ;;
  *)
    die "usage: $0 install|start|stop DEST|fetch DEST|clean DEST"
    ;;
esac
