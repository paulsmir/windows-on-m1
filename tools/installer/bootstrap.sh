#!/bin/sh
# J313 (MacBook Air M1) Windows installer bootstrap, run from macOS on the J313.
#
#   sh bootstrap.sh --language Russian --usb disk4 [--edition "Windows 11 Pro"] [--execute]
#
# Without --execute this prints every step and changes nothing (no clone, no download,
# no disk write).  With --execute it:
#   1. clones the project repository at a pinned commit (sources + installer);
#   2. fetches the release bundle (built, signed drivers + boot images) and checks its
#      SHA-256 pin, then every file in its SHA256SUMS;
#   3. if the Asahi UEFI-only boot entry is absent, offers to start the official Asahi
#      installer (you answer its prompts, then finish in 1TR and run this script again);
#   4. runs the guided installer: preflight, stage-esp, partition, Windows ISO in your
#      language downloaded from Microsoft by the official page's own requests (browser
#      fallback if Microsoft refuses; hash-checked against Microsoft's published value), installer USB.
#      Each disk write asks you to type its token.
set -eu

REPO_URL=${J313_REPO_URL:-https://github.com/paulsmir/windows-on-m1.git}
REPO_REF=${J313_REPO_REF:-}            # 40-hex commit; required with --execute
RELEASE_URL=${J313_RELEASE_URL:-}      # release bundle .tar.gz; none is published yet
RELEASE_SHA256=${J313_RELEASE_SHA256:-}
DEST=${J313_DEST:-$HOME/j313-windows}
ASAHI_URL=https://alx.sh

EXECUTE=0
LANGUAGE=
EDITION="Windows 11 Pro"
USB=
BUNDLE=
ACCEPT_TERMS=

usage() {
    echo "usage: sh $0 --language <name|code> --usb diskN [--edition NAME] [--bundle DIR] [--dest DIR] [--accept-microsoft-terms] [--execute]" >&2
    exit 2
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --execute) EXECUTE=1; shift ;;
        --language) [ "$#" -ge 2 ] || usage; LANGUAGE=$2; shift 2 ;;
        --edition) [ "$#" -ge 2 ] || usage; EDITION=$2; shift 2 ;;
        --usb) [ "$#" -ge 2 ] || usage; USB=$2; shift 2 ;;
        --bundle) [ "$#" -ge 2 ] || usage; BUNDLE=$2; shift 2 ;;
        --dest) [ "$#" -ge 2 ] || usage; DEST=$2; shift 2 ;;
        --accept-microsoft-terms) ACCEPT_TERMS=--accept-microsoft-terms; shift ;;
        -h|--help) usage ;;
        *) usage ;;
    esac
done
[ -n "$LANGUAGE" ] && [ -n "$USB" ] || usage
case "$USB" in disk[0-9]*) ;; *) usage ;; esac

say() { printf '%s\n' "$*"; }
run() {
    # run <why> <command...>: print in dry run, execute otherwise
    why=$1; shift
    if [ "$EXECUTE" = 1 ]; then
        say "  [execute] $*    # $why"
        "$@"
    else
        say "  [dry-run] $*    # $why"
    fi
}
refuse() { say "REFUSED: $*"; exit 2; }

say "J313 Windows installer bootstrap ($( [ "$EXECUTE" = 1 ] && echo EXECUTE || echo dry run ))"

# 0. host and tools -----------------------------------------------------------
[ "$(uname -s)" = Darwin ] || refuse "run this on macOS"
[ "$(uname -m)" = arm64 ] || refuse "run this on an Apple Silicon Mac"
for tool in git python3 curl shasum diskutil; do
    command -v "$tool" >/dev/null 2>&1 || refuse "missing $tool (install the Xcode Command Line Tools: xcode-select --install)"
done
MODEL=$(sysctl -n hw.model)
say "  host model: $MODEL"
[ "$MODEL" = MacBookAir10,1 ] || say "  note: not a J313; disk phases will refuse (dry run continues for review)"

# 1. repository at a pinned commit --------------------------------------------
say "1. repository $REPO_URL -> $DEST"
if [ "$EXECUTE" = 1 ]; then
    printf '%s' "$REPO_REF" | grep -Eq '^[0-9a-f]{40}$' || refuse "set J313_REPO_REF to the 40-hex commit to install from"
fi
if [ -d "$DEST/.git" ]; then
    say "  existing clone: $(git -C "$DEST" rev-parse HEAD)"
    if [ "$EXECUTE" = 1 ] && [ "$(git -C "$DEST" rev-parse HEAD)" != "$REPO_REF" ]; then
        refuse "$DEST is at another commit; move it away or set J313_DEST"
    fi
else
    [ ! -e "$DEST" ] || refuse "$DEST exists and is not a clone"
    run "sources and installer (no submodules needed)" git clone --filter=blob:none "$REPO_URL" "$DEST"
    run "pin the reviewed commit" git -C "$DEST" checkout --detach "${REPO_REF:-<J313_REPO_REF>}"
fi

# 2. release bundle (binaries) -------------------------------------------------
say "2. release bundle (built and signed drivers, boot images)"
if [ -n "$BUNDLE" ]; then
    [ -f "$BUNDLE/SHA256SUMS" ] || refuse "$BUNDLE has no SHA256SUMS"
    say "  local bundle: $BUNDLE"
elif [ -n "$RELEASE_URL" ]; then
    printf '%s' "$RELEASE_SHA256" | grep -Eq '^[0-9a-f]{64}$' || refuse "J313_RELEASE_SHA256 must pin the release archive"
    BUNDLE=$DEST/bundle
    run "download the release archive" curl -fL --proto =https -o "$DEST/release.tar.gz" "$RELEASE_URL"
    if [ "$EXECUTE" = 1 ]; then
        [ "$(shasum -a 256 "$DEST/release.tar.gz" | cut -d' ' -f1)" = "$RELEASE_SHA256" ] || refuse "release archive SHA-256 mismatch"
        mkdir -p "$BUNDLE"
    fi
    run "unpack" tar -xzf "$DEST/release.tar.gz" -C "$BUNDLE"
else
    say "  no release bundle is published yet (open decision); use --bundle DIR made by"
    say "  'python3 tools/installer/j313_installer.py --execute bundle --out DIR' on the development Mac"
    [ "$EXECUTE" = 0 ] || refuse "no release bundle source"
    BUNDLE="<bundle>"
fi
if [ "$EXECUTE" = 1 ]; then
    (cd "$BUNDLE" && shasum -a 256 -c SHA256SUMS >/dev/null) || refuse "bundle files do not match SHA256SUMS"
    say "  bundle verified"
fi

# 3. Asahi UEFI-only boot entry -------------------------------------------------
INSTALLER="$DEST/tools/installer/j313_installer.py"
say "3. Asahi UEFI-only boot entry (official Asahi installer + 1TR, needs your hands)"
if [ "$EXECUTE" = 1 ] && ! python3 "$INSTALLER" preflight >/dev/null 2>&1; then
    if python3 "$INSTALLER" preflight 2>&1 | grep -q "Asahi ESP"; then
        say "  No Asahi UEFI-only entry yet.  The official installer ($ASAHI_URL) will:"
        say "  resize macOS APFS (you choose the size), create the stub + ESP; choose 'UEFI environment only'"
        say "  and leave the Windows space unpartitioned.  Then shut down, hold power, pick the new entry,"
        say "  and complete 'Finish Installation' in 1TR.  Afterwards run this script again."
        printf '  Type ASAHI to start the official Asahi installer now: '
        read -r answer
        [ "$answer" = ASAHI ] || refuse "Asahi installer not started"
        curl -fsSL --proto =https "$ASAHI_URL" | sh
        exit 0
    fi
else
    say "  [dry-run] if preflight finds no Asahi ESP: explain, ask for ASAHI, run: curl $ASAHI_URL | sh; stop until 1TR is done"
fi

# 4. guided installer ------------------------------------------------------------
say "4. guided install"
set -- guided --bundle "$BUNDLE" --language "$LANGUAGE" --edition "$EDITION" --usb "$USB"
[ -z "$ACCEPT_TERMS" ] || set -- "$@" "$ACCEPT_TERMS"
if [ "$EXECUTE" = 1 ]; then
    exec python3 "$INSTALLER" --execute "$@"
else
    if [ -f "$INSTALLER" ]; then
        python3 "$INSTALLER" "$@" || true
    else
        say "  [dry-run] python3 $INSTALLER $*"
    fi
fi
