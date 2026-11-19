#!/bin/sh
# Host tests of the OS-independent Bluetooth code (drivers/apple-bcm-bt/common).
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build=$(mktemp -d "${TMPDIR:-/tmp}/bcmbt.XXXXXXXX")
trap 'rm -rf "$build"' EXIT HUP INT TERM
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -Wno-gnu-zero-variadic-macro-arguments -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    "$here/../bcmbt_ring.c" "$here/../bcmbt_hci.c" "$here/../bcmbt_boot.c" "$here/test_bcmbt.c" \
    -o "$build/test_bcmbt"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    "$here/../bcmbt_policy.c" "$here/../bcmbt_conn.c" "$here/../bcmbt_hci.c" "$here/test_policy.c" -o "$build/test_policy"
"$build/test_policy"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    "$here/../bcmbt_cmdlog.c" "$here/../bcmbt_hci.c" "$here/test_cmdlog.c" -o "$build/test_cmdlog"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    "$here/../bcmbt_caps.c" "$here/../bcmbt_hci.c" "$here/test_caps.c" -o "$build/test_caps"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    "$here/../bcmbt_lescan.c" "$here/test_lescan.c" -o "$build/test_lescan"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    "$here/../bcmbt_start.c" "$here/test_start.c" -o "$build/test_start"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    "$here/../bcmbt_start.c" "$here/start_glue.c" "$here/test_start_walk.c" -o "$build/test_start_walk"
"$build/test_caps"
"$build/test_cmdlog"
"$build/test_lescan"
"$build/test_start"
"$build/test_start_walk"
WALK_EARLY=1 WALK_DEPTH=5 "$build/test_start_walk"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    "$here/../bcmbt_timing.c" "$here/test_timing.c" -o "$build/test_timing"
"$build/test_timing"
# the same walk must be RED on 0.0.17.0 (cross-review B1/B3); skipped outside a git checkout
if git -C "$here" cat-file -e 48c620549 2>/dev/null; then sh "$here/start_walk_red_v017.sh"; fi
"$build/test_bcmbt" &
pid=$!
( sleep 30; kill -9 "$pid" 2>/dev/null ) &
watchdog=$!
status=0
wait "$pid" || status=$?
kill "$watchdog" 2>/dev/null || true
exit "$status"
