#!/bin/sh
# J313 (MacBook Air M1, 2020) Windows installer bootstrap.
#
# Needs nothing beyond a stock macOS: no Python, no git, no Xcode tools, no Homebrew.
# Run it on the J313 itself (the Asahi step, 1TR and the disk steps need that machine):
#
#   curl -fsSLO <release-url>/bootstrap.sh
#   sh bootstrap.sh --language Russian --usb disk4            # dry run: shows every step
#   sh bootstrap.sh --language Russian --usb disk4 --execute  # does it, asking at each write
#
# What it does with --execute:
#   1. downloads the release bundle (built and signed drivers, boot images, the installer
#      j313-install.sh, WinPE and first-boot scripts) and checks its SHA-256 pin, then
#      every file in the bundle's SHA256SUMS;
#   2. downloads Windows 11 Arm64 from Microsoft in your language (checked against
#      Microsoft's published hash) and writes the installer USB stick;
#   3. runs the official Asahi installer with our OS entry: it shrinks macOS (you choose the
#      size), creates the boot entry, the ESP with our boot.bin and the Windows partitions,
#      and shuts down. You finish its step in 1TR (hold the power button); the Mac then boots
#      straight into the unattended Windows install from the USB stick. One reboot in total.
#   (On a Mac that already has an Asahi "UEFI environment only" entry it uses that instead.)
#   Every write asks you to type its token.
set -eu

RELEASE_URL=${J313_RELEASE_URL:-}        # release bundle .tar.gz; none is published yet
RELEASE_SHA256=${J313_RELEASE_SHA256:-}  # its SHA-256, published with the release
DEST=${J313_DEST:-$HOME/j313-windows}

EXECUTE=0
BUNDLE=
PASS=

usage() {
    echo "usage: sh $0 --language <name|code> --usb diskN [--country XX|AUTO] [--edition NAME] [--bundle DIR] [--accept-microsoft-terms] [--method api|browser] [--execute]" >&2
    exit 2
}
quote() { printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"; }

while [ "$#" -gt 0 ]; do
    case "$1" in
        --execute) EXECUTE=1; shift ;;
        --bundle) [ "$#" -ge 2 ] || usage; BUNDLE=$2; shift 2 ;;
        --language|--usb|--edition|--method|--windows-gib|--country|--iso|--iso-sha256)
            [ "$#" -ge 2 ] || usage; PASS="$PASS $1 $(quote "$2")"; shift 2 ;;
        --accept-microsoft-terms) PASS="$PASS $1"; shift ;;
        -h|--help) sed -n '2,21p' "$0"; exit 0 ;;
        *) usage ;;
    esac
done
case "$PASS" in *--language*) ;; *) usage ;; esac
case "$PASS" in *--usb*) ;; *) usage ;; esac

say() { printf '%s\n' "$*"; }
refuse() { say "REFUSED: $*"; exit 2; }
sha256() { openssl dgst -sha256 -r "$1" | cut -d' ' -f1; }

say "J313 Windows installer bootstrap ($( [ "$EXECUTE" = 1 ] && echo EXECUTE || echo dry run ))"
[ "$(uname -s)" = Darwin ] || refuse "run this on macOS (on the J313 itself)"
[ "$(uname -m)" = arm64 ] || refuse "run this on an Apple Silicon Mac (the J313 itself)"
for tool in curl openssl plutil diskutil hdiutil ditto tar awk sed iconv od uuidgen; do
    command -v "$tool" >/dev/null 2>&1 || refuse "missing $tool, which ships with macOS; is this a damaged system?"
done
MODEL=$(sysctl -n hw.model)
say "  host: $MODEL"
[ "$MODEL" = MacBookAir10,1 ] || say "  note: not a J313; the disk steps will refuse (the dry run continues for review)"

# 1. release bundle ---------------------------------------------------------------
say "1. release bundle -> $DEST"
if [ -n "$BUNDLE" ]; then
    say "  local bundle: $BUNDLE"
elif [ -n "$RELEASE_URL" ]; then
    printf '%s' "$RELEASE_SHA256" | grep -Eq '^[0-9a-f]{64}$' || refuse "J313_RELEASE_SHA256 must pin the release archive"
    BUNDLE="$DEST/bundle"
    if [ "$EXECUTE" = 1 ]; then
        [ ! -e "$BUNDLE" ] || refuse "$BUNDLE already exists; move it away first"
        mkdir -p "$DEST"
        say "  [execute] curl -fL -o $DEST/release.tar.gz $RELEASE_URL"
        curl -fL --proto =https --retry 3 -o "$DEST/release.tar.gz" "$RELEASE_URL"
        [ "$(sha256 "$DEST/release.tar.gz")" = "$RELEASE_SHA256" ] || refuse "release archive SHA-256 mismatch"
        mkdir -p "$BUNDLE"
        tar -xzf "$DEST/release.tar.gz" -C "$BUNDLE"
    else
        say "  [dry-run] curl -fL -o $DEST/release.tar.gz $RELEASE_URL; SHA-256 must be $RELEASE_SHA256; unpack"
    fi
else
    say "  no release bundle is published yet: pass --bundle DIR (made on a development Mac with"
    say "  'python3 tools/installer/j313_installer.py --execute bundle --out DIR')"
    [ "$EXECUTE" = 0 ] || refuse "no release bundle source"
fi
INSTALLER="${BUNDLE:-<bundle>}/j313-install.sh"
if [ -f "$INSTALLER" ]; then
    sh "$INSTALLER" plan | sed -n '2,3p'
fi

# 2. choose the path ------------------------------------------------------------------
#   no Asahi entry yet  -> 'install': ISO + USB, then the official Asahi installer with our OS
#                          entry; one reboot through 1TR and WinPE installs Windows
#   Asahi UEFI-only entry present -> 'guided': replace its boot.bin, partition, ISO + USB
PHASE=install
if [ -f "$INSTALLER" ] && sh "$INSTALLER" preflight >/dev/null 2>&1; then
    PHASE=guided
fi
say "2. path: $PHASE"
if [ "$PHASE" = install ]; then
    say "  no Asahi 'UEFI environment only' entry found: the official Asahi installer will run last,"
    say "  with our 'Windows 11 for MacBook Air M1' entry; it creates the boot entry, the ESP with our"
    say "  boot.bin and the Windows partitions, then shuts down for its 1TR step (one reboot in total)."
fi

# 3. run ----------------------------------------------------------------------------
say "3. $PHASE"
if [ "$EXECUTE" = 1 ]; then
    eval "exec sh \"\$INSTALLER\" --execute $PHASE $PASS"
elif [ -f "$INSTALLER" ]; then
    eval "sh \"\$INSTALLER\" $PHASE $PASS" || true
else
    say "  [dry-run] sh $INSTALLER $PHASE$PASS"
fi
