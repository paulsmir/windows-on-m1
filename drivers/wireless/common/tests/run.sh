#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
build=$(mktemp -d "${TMPDIR:-/tmp}/bcm-fw.XXXXXXXX")
trap 'rm -rf "$build"' EXIT HUP INT TERM
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -pedantic -Wconversion -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$here/../bcm_fw.c" "$here/test_bcm_fw.c" -o "$build/test_bcm_fw"
"$build/test_bcm_fw"
