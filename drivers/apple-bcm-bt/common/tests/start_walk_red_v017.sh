#!/bin/sh
# Shows that the boot walk (test_start_walk.c) is RED on the 0.0.17.0 start module and
# driver order (48c620549, cross-review B1/B3): it must FAIL on invariant I1, even against
# that version's own limit (WALK_K=3), and print the failing boot sequence.
# Exit 0 = the walk failed on I1 as required; 1 = it unexpectedly passed.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(git -C "$here" rev-parse --show-toplevel)
old=$(mktemp -d "${TMPDIR:-/tmp}/bcmbt-v017.XXXXXXXX")
trap 'rm -rf "$old"' EXIT HUP INT TERM
for f in bcmbt_start.c bcmbt_start.h bcmbt_wire.h; do
    git -C "$root" show "48c620549:drivers/apple-bcm-bt/common/$f" > "$old/$f"
done
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -g -I"$old" -I"$here" \
    "$old/bcmbt_start.c" "$here/start_glue_v017.c" "$here/test_start_walk.c" -o "$old/walk"
for k in 2 3; do
    if WALK_K=$k WALK_DEPTH=5 "$old/walk" 2> "$old/err"; then
        echo "UNEXPECTED: the walk passed on 48c620549 with K=$k"
        exit 1
    fi
    grep -q "FAIL .*I1" "$old/err" || { cat "$old/err"; exit 1; }
    echo "RED as required (K=$k): $(cat "$old/err")"
done
# the cross-review's five-boot sequence (B3): crash after RUNNING, hang before READY, ...
if WALK_K=3 WALK_SEQ=6,2,6,2,6 "$old/walk" 2> "$old/err"; then
    echo "UNEXPECTED: the reviewer's sequence passed on 48c620549"
    exit 1
fi
grep -q "FAIL .*I1" "$old/err" || { cat "$old/err"; exit 1; }
echo "RED as required (reviewer's B3 sequence, K=3): $(cat "$old/err")"
