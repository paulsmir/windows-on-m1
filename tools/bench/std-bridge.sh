#!/bin/bash
# std-bridge.sh <N> <ND> <before-text> (2026-12-16, architect after the EXP3177 KIT_CWD HOLD): the std bridge start step with a cwd check.
# Refuses when called from a cwd under .local/experiments/KIT-* or .local/k48-cuts (hostsuites7 CWDCHK would flag the launcher's
# air-serial-guard, which inherits the cwd, and hold the next arm); then runs std-l1prod.sh 92e3ba4d from $HOME (neutral cwd).
set -u; S=$(cd "$(dirname "$0")" && pwd)
case "$PWD/" in */.local/experiments/KIT-*|*/.local/k48-cuts*) echo "STD_BRIDGE_REFUSED cwd $PWD is under a kit dir"; exit 1;; esac
[ "$(shasum -a 256 "$S/std-l1prod.sh" | cut -c1-8)" = 92e3ba4d ] || { echo "STD_BRIDGE_REFUSED std-l1prod.sh is not 92e3ba4d"; exit 1; }
cd "$HOME" || exit 1; echo "STD_BRIDGE_CWD $PWD"; exec bash "$S/std-l1prod.sh" "$@"
