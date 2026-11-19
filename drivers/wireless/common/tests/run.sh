#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build=$(mktemp -d "${TMPDIR:-/tmp}/bcm-fw.XXXXXXXX")
trap 'rm -rf "$build"' EXIT HUP INT TERM
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../bcm_fw.c" "$here/../bcm_chips.c" "$here/test_bcm_fw.c" -o "$build/test_bcm_fw"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../bcm_bp.c" "$here/../bcm_fw.c" "$here/../bcm_chips.c" "$here/test_bcm_bp.c" -o "$build/test_bcm_bp"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../bcm_msgbuf.c" "$here/test_bcm_msgbuf.c" -o "$build/test_bcm_msgbuf"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../bcm_iovar.c" "$here/test_bcm_iovar.c" -o "$build/test_bcm_iovar"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../bcm_escan.c" "$here/../bcm_join.c" "$here/test_bcm_escan.c" -o "$build/test_bcm_escan"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../bcm_flow.c" "$here/../bcm_pktid.c" "$here/../bcm_frame.c" "$here/../bcm_msgbuf.c" \
    "$here/test_bcm_w4.c" -o "$build/test_bcm_w4"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../bcm_reg.c" "$here/../bcm_iovar.c" "$here/test_bcm_reg.c" -o "$build/test_bcm_reg"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../bcm_join.c" "$here/test_bcm_join.c" -o "$build/test_bcm_join"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../bcm_join.c" "$here/../bcm_sae.c" "$here/test_bcm_sae.c" -o "$build/test_bcm_sae"
"$build/test_bcm_msgbuf"
"$build/test_bcm_reg"
"$build/test_bcm_join"
"$build/test_bcm_sae"
"$build/test_bcm_w4"
"$build/test_bcm_iovar"
"$build/test_bcm_escan"
"$build/test_bcm_bp"
# a hang is a failure, not a wait
"$build/test_bcm_fw" &
pid=$!
( sleep 20; kill -9 "$pid" 2>/dev/null ) &
watchdog=$!
status=0
wait "$pid" || status=$?
kill "$watchdog" 2>/dev/null || true
exit "$status"
