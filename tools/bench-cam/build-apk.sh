#!/bin/bash
# Builds the bench-cam APK with the locally installed Android SDK only:
# javac -> d8 -> aapt2 link -> zipalign -> apksigner. No Gradle, no downloads.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
sdk="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$HOME/Library/Android/sdk}}"
common="$(git -C "$here" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)"
default_out="$here/build"
[ -n "$common" ] && default_out="$(dirname "$common")/.local/bench-cam/build"
out="${BENCH_CAM_BUILD_DIR:-$default_out}"

fail() { echo "build-apk: $*" >&2; exit 1; }

[ -d "$sdk" ] || fail "Android SDK not found (set ANDROID_SDK_ROOT)"
tools="$(ls -d "$sdk"/build-tools/* 2>/dev/null | sort -V | tail -1)"
[ -n "$tools" ] || fail "no build-tools in $sdk"
platform="$(ls -d "$sdk"/platforms/android-* 2>/dev/null | sort -V | tail -1)"
[ -f "$platform/android.jar" ] || fail "no platform android.jar in $sdk"

if [ -z "${JAVA_HOME:-}" ] || [ ! -x "$JAVA_HOME/bin/javac" ]; then
    for candidate in \
        "/Applications/Android Studio.app/Contents/jbr/Contents/Home" \
        "$(/usr/libexec/java_home 2>/dev/null || true)"; do
        if [ -n "$candidate" ] && [ -x "$candidate/bin/javac" ]; then
            JAVA_HOME="$candidate"
            break
        fi
    done
fi
[ -x "${JAVA_HOME:-}/bin/javac" ] || fail "no JDK found (set JAVA_HOME)"
export JAVA_HOME PATH="$JAVA_HOME/bin:$PATH"

keystore="${BENCH_CAM_KEYSTORE:-$HOME/.android/debug.keystore}"
if [ ! -f "$keystore" ]; then
    mkdir -p "$(dirname "$keystore")"
    keytool -genkeypair -keystore "$keystore" -storepass android -keypass android \
        -alias androiddebugkey -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=Android Debug,O=Android,C=US" >/dev/null
fi

rm -rf "$out"
mkdir -p "$out/classes" "$out/dex"

find "$here/app/src" -name '*.java' > "$out/sources.txt"
javac -nowarn -Xlint:-options -source 8 -target 8 \
    -bootclasspath "$platform/android.jar" \
    -d "$out/classes" @"$out/sources.txt"

find "$out/classes" -name '*.class' > "$out/classes.txt"
"$tools/d8" --release --min-api 28 --lib "$platform/android.jar" \
    --output "$out/dex" @"$out/classes.txt"

"$tools/aapt2" link -o "$out/unsigned.apk" -I "$platform/android.jar" \
    --manifest "$here/app/AndroidManifest.xml"
(cd "$out/dex" && zip -q -j ../unsigned.apk classes.dex)
"$tools/zipalign" -f 4 "$out/unsigned.apk" "$out/aligned.apk"
"$tools/apksigner" sign --ks "$keystore" --ks-pass pass:android --key-pass pass:android \
    --ks-key-alias androiddebugkey --out "$out/bench-cam.apk" "$out/aligned.apk"
"$tools/apksigner" verify "$out/bench-cam.apk"

echo "$out/bench-cam.apk"
shasum -a 256 "$out/bench-cam.apk" | cut -d' ' -f1
