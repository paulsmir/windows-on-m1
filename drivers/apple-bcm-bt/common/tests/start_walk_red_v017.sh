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
# cross-review N1: the current module with the 0.0.18.0 (a547d97d0) D0Exit order (exit
# written before the chip stop) must fail on hangs in the stop (o14)
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -g -DSTART_GLUE_EXIT_BEFORE_STOP -I"$here" \
    "$here/../bcmbt_start.c" "$here/start_glue.c" "$here/test_start_walk.c" -o "$old/walk18"
if WALK_NO_I3=1 WALK_SEQ=14,14,14 "$old/walk18" 2> "$old/err"; then
    echo "UNEXPECTED: the 0.0.18.0 exit order passed a repeated hang in the chip stop"
    exit 1
fi
grep -q "FAIL .*I1" "$old/err" || { cat "$old/err"; exit 1; }
echo "RED as required (N1, 0.0.18.0 D0Exit order): $(cat "$old/err")"
# c2: the current module with the 0.0.22.0 start order (a shutdown notification does not
# stop a start) must fail on shutdowns during PnP start (o15): a false quarantine (I2)
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -g -DSTART_GLUE_NO_SHUTDOWN_GATE -I"$here" \
    "$here/../bcmbt_start.c" "$here/start_glue.c" "$here/test_start_walk.c" -o "$old/walk22"
if WALK_EARLY=1 WALK_DEPTH=4 "$old/walk22" 2> "$old/err"; then
    echo "UNEXPECTED: the 0.0.22.0 start order passed repeated shutdowns during PnP start"
    exit 1
fi
grep -q "FAIL .*I2" "$old/err" || { cat "$old/err"; exit 1; }
echo "RED as required (c2, 0.0.22.0 start order): $(cat "$old/err")"
