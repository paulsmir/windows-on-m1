#!/bin/bash
# lld-ensure.sh [dir]: (re)create the chainload linker directory from the pinned source immediately before a launch / chainload
# (architect 2026-12-17 after EXP3191: /tmp/agx-lld-dir was emptied at 00:00 local between the chain start and the launch; the same
# tool loss as EXP2287). Verifies the source wrapper and the lld binary it execs against their pins, copies the wrapper into <dir>,
# verifies the copy and runs it once (--version). Prints LLD_ENSURE_OK <dir> wrapper=<sha16> lld=<sha16> or LLD_ENSURE_FAIL <why>;
# exit 0 / 1. Env (selftest only): LLD_SRC, LLD_SRC_PIN, LLD_BIN, LLD_BIN_PIN.
set -u
D=${1:-/tmp/agx-lld-dir}; D=${D%/}
SRC=${LLD_SRC:-/Volumes/pwdev/public_windows/.local/toolchain22/ld.lld}
SRC_PIN=${LLD_SRC_PIN:-972adadd02f6e694f0b15b18c73bd7a39c4c6769eb6e0a65e67ef84424625224}
BIN=${LLD_BIN:-/opt/homebrew/Cellar/lld/22.1.8/bin/ld.lld}
BIN_PIN=${LLD_BIN_PIN:-9d75dff771f74b4229bb9c38840456f58b0b21c922f9ef95f431d002aada159b}
f(){ echo "LLD_ENSURE_FAIL $*"; exit 1; }
h(){ shasum -a 256 "$1" 2>/dev/null | cut -c1-64; }
[ "$(h "$SRC")" = "$SRC_PIN" ] || f "source $SRC sha256 $(h "$SRC") != pin ${SRC_PIN:0:16}"
[ "$(h "$BIN")" = "$BIN_PIN" ] || f "lld binary $BIN sha256 $(h "$BIN") != pin ${BIN_PIN:0:16}"
mkdir -p "$D" || f "mkdir $D"
cp "$SRC" "$D/ld.lld.tmp.$$" && chmod 700 "$D/ld.lld.tmp.$$" && mv -f "$D/ld.lld.tmp.$$" "$D/ld.lld" || f "copy into $D"
[ "$(h "$D/ld.lld")" = "$SRC_PIN" ] || f "copy $D/ld.lld sha256 $(h "$D/ld.lld") != pin"
[ -x "$D/ld.lld" ] || f "$D/ld.lld not executable"
v=$("$D/ld.lld" --version 2>&1 | head -1); case "$v" in *LLD*) ;; *) f "$D/ld.lld --version: ${v:0:80}";; esac
echo "LLD_ENSURE_OK $D wrapper=${SRC_PIN:0:16} lld=${BIN_PIN:0:16} [$v]"
