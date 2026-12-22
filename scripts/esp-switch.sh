#!/bin/sh
# Switch <ESP>/m1n1/boot.bin between images stored beside it. Made for recoveryOS Terminal: sh, cp, mv, cmp, ls, sync
# only, with cksum or shasum if cmp is missing (no python, no repository, no network). Lives on the ESP itself:
#   m1n1/boot.bin          what the machine boots
#   m1n1/boot.bin.bench    the image that was there before (Running proxy)
#   m1n1/boot-std.bin      standalone Windows
#   m1n1/boot-gpuoff.bin   standalone Windows, GPU driver held off
# usage: sh esp-switch.sh status|bench|std|gpuoff
set -u
DIR=${ESP_M1N1_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)}
case "${1:-status}" in
    status) want= ;;
    bench) want=boot.bin.bench ;;
    std) want=boot-std.bin ;;
    gpuoff) want=boot-gpuoff.bin ;;
    *) echo "usage: sh esp-switch.sh status|bench|std|gpuoff" >&2; exit 2 ;;
esac
[ -f "$DIR/boot.bin" ] || { echo "STOP: no boot.bin in $DIR" >&2; exit 1; }

# Which tools recoveryOS carries was not checked, so accept any one of three.
if command -v cmp >/dev/null 2>&1; then same() { cmp -s "$1" "$2"; }
elif command -v cksum >/dev/null 2>&1; then same() { [ "$(cksum < "$1")" = "$(cksum < "$2")" ]; }
elif command -v shasum >/dev/null 2>&1; then same() { [ "$(shasum -a 256 < "$1")" = "$(shasum -a 256 < "$2")" ]; }
else
    echo "STOP: no cmp, cksum or shasum here; boot.bin not touched. By hand:" >&2
    echo "  cp \"$DIR/${want:-boot.bin.bench}\" \"$DIR/boot.bin\"; sync" >&2
    exit 1
fi

current() {
    for name in boot.bin.bench boot-std.bin boot-gpuoff.bin; do
        if [ -f "$DIR/$name" ] && same "$DIR/$name" "$DIR/boot.bin"; then
            echo "boot.bin = $name"
            return
        fi
    done
    echo "boot.bin = UNKNOWN (matches none of the stored images)"
}

if [ -z "$want" ]; then
    ls -l "$DIR"
    current
    exit 0
fi
[ -s "$DIR/$want" ] || { echo "STOP: $want is missing or empty; boot.bin not touched" >&2; exit 1; }
# Never lose the only copy of the original: it has to be stored before anything else may be selected.
[ -s "$DIR/boot.bin.bench" ] || { echo "STOP: boot.bin.bench is missing; boot.bin not touched" >&2; exit 1; }
if ! cp "$DIR/$want" "$DIR/boot.new" || ! same "$DIR/$want" "$DIR/boot.new"; then
    rm -f "$DIR/boot.new"
    echo "STOP: the copy failed; boot.bin not touched" >&2
    exit 1
fi
sync
mv -f "$DIR/boot.new" "$DIR/boot.bin" || { echo "STOP: rename failed" >&2; exit 1; }
sync
same "$DIR/$want" "$DIR/boot.bin" || { echo "STOP: boot.bin differs from $want, run this again" >&2; exit 1; }
current
echo "DONE"
