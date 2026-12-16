#!/bin/sh
# J313 (MacBook Air M1, 2020) Windows installer -- runs on a stock macOS with no Python,
# no Xcode tools and no Homebrew: only /bin/sh, curl, openssl, plutil, diskutil,
# hdiutil, ditto, awk, sed, iconv, od and other programs that ship with macOS.
#
# It lives at the root of a release bundle (drivers, boot images, WinPE and first-boot
# scripts, SHA256SUMS) and verifies that bundle before it uses any file from it.
#
#   sh j313-install.sh [--execute] [--confirm TOKEN] <phase> [options]
#
# install: the whole job on a Mac without Asahi yet (ISO -> USB -> Asahi installer with our
#          OS entry -> one reboot through 1TR -> WinPE installs Windows).
# guided:  the same on a Mac that already has an Asahi "UEFI environment only" entry.
# Single phases: plan | preflight | stage-esp | restore-esp | partition | windows-iso | media
#                | uninstall | editions (list an install.wim) | asahi-package
# Everything is a dry run unless --execute is given; every disk write also needs its
# exact token (--confirm TOKEN, or typed at the prompt in 'guided').
set -eu

BUNDLE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
EXECUTE=0
CONFIRM=
STATE_DIR="$HOME/Library/Application Support/j313-windows-installer"
WORK=${TMPDIR:-/tmp}/j313-install.$$
UA="Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.0 Safari/605.1.15"
MS_PAGE_EN=https://www.microsoft.com/en-us/software-download/windows11arm64
MS_TERMS=https://www.microsoft.com/en-us/legal/terms-of-use
USB_LABEL=J313WININST
TARGET_LABEL=WINDOWS
ESP_LABEL=WINESP
WINESP_MIB=512
MIN_WINDOWS_GIB=64
GIB=1073741824

mkdir -p "$WORK"
trap 'rm -rf "$WORK"' EXIT HUP INT TERM

say() { printf '%s\n' "$*"; }
refuse() { say "REFUSED: $*"; exit 2; }
sha256() { openssl dgst -sha256 -r "$1" | cut -d' ' -f1; }
upper() { tr '[:lower:]' '[:upper:]'; }
gib() { awk -v b="$1" -v g="$GIB" 'BEGIN{printf "%.2f", b/g}' </dev/null; }

# ask <prompt> <variable> <reason if no terminal>: read an answer from the terminal (works
# even when this script itself arrives on stdin, e.g. curl ... | sh)
ask() {
    ( : </dev/tty ) 2>/dev/null || refuse "$3"
    printf '%s' "$1" >/dev/tty
    IFS= read -r "$2" </dev/tty
}

# run <why> <command...>: print in a dry run, execute otherwise
run() {
    why=$1; shift
    if [ "$EXECUTE" = 1 ]; then
        say "  [execute] $*    # $why"
        "$@"
    else
        say "  [dry-run] $*    # $why"
    fi
}

# write_file <path> <why> < data
write_file() {
    if [ "$EXECUTE" = 1 ]; then
        mkdir -p "$(dirname -- "$1")"
        cat >"$1"
        say "  [execute] wrote $1    # $2"
    else
        cat >/dev/null
        say "  [dry-run] write $1    # $2"
    fi
}

need_token() {
    if [ "$EXECUTE" != 1 ]; then
        say "  (dry run: nothing written; to perform this step add: --execute --confirm $1)"
        return 0
    fi
    if [ "$GUIDED" = 1 ] && [ -z "$CONFIRM" ]; then
        say "  This step writes to disk. Type $1 to continue, anything else stops:"
        ask '  > ' CONFIRM "guided --execute needs a terminal to type each confirmation token"
    fi
    [ "$CONFIRM" = "$1" ] || refuse "refusing to write: this step needs --confirm $1"
    [ "$GUIDED" = 1 ] && CONFIRM= || true
}

# ------------------------------------------------------------------ bundle and host

verify_bundle() {
    [ -f "$BUNDLE/SHA256SUMS" ] || refuse "no SHA256SUMS next to $0; run the installer from its release bundle"
    count=0
    while IFS= read -r line; do
        digest=${line%%  *}
        rel=${line#*  }
        [ -f "$BUNDLE/$rel" ] || refuse "bundle file missing: $rel"
        [ "$(sha256 "$BUNDLE/$rel")" = "$digest" ] || refuse "bundle file changed: $rel"
        count=$((count + 1))
    done <"$BUNDLE/SHA256SUMS"
    say "  bundle verified ($count files)"
}

require_j313() {
    model=$(sysctl -n hw.model)
    target=$(ioreg -d2 -c IOPlatformExpertDevice | sed -n 's/.*"target-type" = <"\([^"]*\)">.*/\1/p' | head -n 1)
    [ "$model" = MacBookAir10,1 ] && [ "$target" = J313 ] ||
        refuse "this Mac is $model / ${target:-unknown target}; this step runs only on a MacBookAir10,1 / J313 (MacBook Air M1, 2020)"
    say "  host: $model / $target (J313 confirmed)"
}

pl() { plutil -extract "$1" raw -o - - 2>/dev/null; }   # read one value from a plist/JSON on stdin

# ------------------------------------------------------------------ preflight

DISK=disk0
ASAHI_ESP=
FREE_BYTES=0

preflight() {
    say "Phase D: preflight (read-only)"
    require_j313
    diskutil info -plist "$DISK" >"$WORK/disk.plist"
    disk_size=$(pl Size <"$WORK/disk.plist")
    diskutil list -plist "$DISK" >"$WORK/list.plist"
    n=$(pl AllDisksAndPartitions.0.Partitions <"$WORK/list.plist")
    : >"$WORK/parts"
    i=0
    while [ "$i" -lt "${n:-0}" ]; do
        id=$(pl "AllDisksAndPartitions.0.Partitions.$i.DeviceIdentifier" <"$WORK/list.plist")
        diskutil info -plist "$id" >"$WORK/p.plist"
        printf '%s\t%s\t%s\t%s\t%s\n' "$(pl PartitionMapPartitionOffset <"$WORK/p.plist")" \
            "$(pl Size <"$WORK/p.plist")" "$id" "$(pl Content <"$WORK/p.plist")" \
            "$(pl VolumeName <"$WORK/p.plist")" >>"$WORK/parts"
        i=$((i + 1))
    done
    sort -n "$WORK/parts" >"$WORK/parts.sorted"
    while IFS="$(printf '\t')" read -r off size id content name; do
        printf '  %-10s %-22s %8s GiB @ %8s GiB  %s\n' "$id" "$content" \
            "$(gib "$size")" "$(gib "$off")" "$name"
    done <"$WORK/parts.sorted"
    if awk -F'\t' 'toupper($5)=="WINDOWS" || toupper($5)=="WINESP" {f=1} END{exit !f}' "$WORK/parts.sorted"; then
        refuse "a WINDOWS or WINESP volume already exists; refusing to partition twice (re-deploy via the WinPE media instead)"
    fi
    esps=$(awk -F'\t' '$4=="EFI" && toupper(substr($5,1,6))=="EFI - " {print $3}' "$WORK/parts.sorted")
    [ "$(printf '%s\n' "$esps" | grep -c .)" = 1 ] ||
        refuse "expected exactly one Asahi ESP named 'EFI - <name>'; run the official Asahi installer (UEFI environment only) and finish it in 1TR first"
    ASAHI_ESP=$esps
    # the ESP must follow an APFS stub that is not the biggest APFS container, and be followed by free space
    result=$(awk -F'\t' -v esp="$ASAHI_ESP" -v disksize="$disk_size" '
        { off[NR]=$1; size[NR]=$2; id[NR]=$3; content[NR]=$4
          if ($4=="Apple_APFS" && $2>maxapfs) { maxapfs=$2; maxid=$3 }
          if ($3==esp) e=NR }
        END {
          if (e<2 || content[e-1]!="Apple_APFS") { print "nostub"; exit }
          if (id[e-1]==maxid) { print "stubismacos"; exit }
          end = off[e] + size[e]
          next_off = (e<NR) ? off[e+1] : disksize - 1048576
          printf "ok %s %.0f\n", id[e-1], next_off - end
        }' "$WORK/parts.sorted")
    case "$result" in
        nostub) refuse "the Asahi ESP is not preceded by its APFS stub container" ;;
        stubismacos) refuse "the APFS partition before the ESP is the largest container (macOS); layout not understood" ;;
    esac
    set -- $result
    stub=$2
    FREE_BYTES=$3
    say "  Asahi stub $stub, Asahi ESP $ASAHI_ESP"
    say "  free extent after the ESP: $(gib "$FREE_BYTES") GiB"
    [ "$FREE_BYTES" -ge $(( (WINESP_MIB * 1048576) + (MIN_WINDOWS_GIB * GIB) )) ] ||
        refuse "no free extent of at least WINESP + $MIN_WINDOWS_GIB GiB directly after the Asahi ESP; leave Windows space unpartitioned in the Asahi installer (do not resize APFS with Disk Utility)"
    say "  preflight PASS"
}

# ------------------------------------------------------------------ stage-esp

stage_esp() {
    esp=${1:-$ASAHI_ESP}
    say "Phase E: stage-esp (replace <Asahi ESP>/m1n1/boot.bin with the $PROFILE image)"
    case "$esp" in disk[0-9]*s[0-9]*) ;; *) refuse "--esp must look like diskXsY" ;; esac
    image="$BUNDLE/boot/$PROFILE/boot.bin"
    if [ ! -f "$image" ]; then
        [ "$PROFILE" = working-profile ] &&
            refuse "this bundle has no working-profile image (native SSD + GPU); it is built by the m1n1 standalone line and must have a hardware cold-boot verdict before a bundle carries it"
        refuse "the bundle has no boot/$PROFILE/boot.bin"
    fi
    require_j313
    want=$(sha256 "$image")
    need_token "WRITE-ESP-$esp"
    backup="/var/backups/m1n1-windows/$esp.boot.bin.original"
    run "mount the Asahi ESP" diskutil mount "$esp"
    if [ "$EXECUTE" = 1 ]; then
        mnt=$(diskutil info -plist "$esp" | pl MountPoint)
        [ -n "$mnt" ] && [ -f "$mnt/m1n1/boot.bin" ] || refuse "$esp has no m1n1/boot.bin: not the Asahi ESP"
        say "  current boot.bin $(sha256 "$mnt/m1n1/boot.bin")"
    else
        mnt="<ESP mount point>"
    fi
    if [ "$EXECUTE" != 1 ] || [ ! -f "$backup" ]; then
        run "keep the original Asahi stage 2 once" sudo mkdir -p /var/backups/m1n1-windows
        run "keep the original Asahi stage 2 once" sudo cp -p "$mnt/m1n1/boot.bin" "$backup"
    fi
    run "write through a temporary sibling" sudo cp "$image" "$mnt/m1n1/.boot.bin.new"
    if [ "$EXECUTE" = 1 ]; then
        [ "$(sha256 "$mnt/m1n1/.boot.bin.new")" = "$want" ] || refuse "temporary copy failed SHA-256 verification"
    fi
    run "atomic replace" sudo mv -f "$mnt/m1n1/.boot.bin.new" "$mnt/m1n1/boot.bin"
    run "flush" sync
    if [ "$EXECUTE" = 1 ]; then
        [ "$(sha256 "$mnt/m1n1/boot.bin")" = "$want" ] || refuse "installed image failed SHA-256 verification"
    fi
    say "  installed image sha256 $want"
    say "  rollback: sh $0 --execute --confirm RESTORE-ESP-$esp restore-esp --esp $esp"
}

restore_esp() {
    esp=$1
    require_j313
    backup="/var/backups/m1n1-windows/$esp.boot.bin.original"
    need_token "RESTORE-ESP-$esp"
    [ "$EXECUTE" != 1 ] || [ -f "$backup" ] || refuse "no backup at $backup"
    run "mount the Asahi ESP" diskutil mount "$esp"
    mnt="<ESP mount point>"
    [ "$EXECUTE" != 1 ] || mnt=$(diskutil info -plist "$esp" | pl MountPoint)
    run "restore the original Asahi stage 2" sudo cp "$backup" "$mnt/m1n1/boot.bin"
    run "flush" sync
}

# ------------------------------------------------------------------ partition

INSTALL_ID=

partition() {
    windows_gib=${1:-0}
    preflight
    say "Phase F: partition (only inside the free extent after the Asahi ESP)"
    available=$((FREE_BYTES - WINESP_MIB * 1048576))
    if [ "$windows_gib" -gt 0 ]; then windows=$((windows_gib * GIB)); else windows=$available; fi
    [ "$windows" -ge $((MIN_WINDOWS_GIB * GIB)) ] && [ "$windows" -le "$available" ] ||
        refuse "Windows size outside $MIN_WINDOWS_GIB GiB .. the free extent"
    [ -n "$INSTALL_ID" ] || INSTALL_ID=$(uuidgen | tr -d - | cut -c1-12 | upper)
    need_token "PARTITION-$DISK"
    run "Windows ESP placeholder; deploy.cmd reformats it and runs bcdboot" \
        sudo diskutil addPartition "$ASAHI_ESP" "MS-DOS FAT32" "$ESP_LABEL" "${WINESP_MIB}M"
    anchor="<identifier of the new WINESP partition>"
    if [ "$EXECUTE" = 1 ]; then
        anchor=$(diskutil list "$DISK" | awk -v l="$ESP_LABEL" '$0 ~ l {print $NF; exit}')
        [ -n "$anchor" ] || refuse "cannot find the new $ESP_LABEL partition"
    fi
    run "Windows target placeholder; deploy.cmd reformats it NTFS" \
        sudo diskutil addPartition "$anchor" ExFAT "$TARGET_LABEL" "$((windows / 1048576))M"
    for label in "$ESP_LABEL" "$TARGET_LABEL"; do
        printf 'J313 Windows target\r\nINSTALL_ID=%s\r\n' "$INSTALL_ID" |
            write_file "/Volumes/$label/J313-TARGET.txt" "deploy.cmd formats a volume only when this marker matches"
    done
    carry_wireless "/Volumes/$ESP_LABEL/j313-wireless"
    printf '{"install_id":"%s","disk":"%s","asahi_esp":"%s","windows_bytes":%s}\n' \
        "$INSTALL_ID" "$DISK" "$ASAHI_ESP" "$windows" | write_file "$STATE_DIR/receipt.json" "install receipt"
    say "  INSTALL_ID=$INSTALL_ID (media needs it: --install-id $INSTALL_ID)"
}

# ------------------------------------------------------------------ Wi-Fi / Bluetooth data of THIS machine
#
# The Wi-Fi/BT firmware is Apple's and is never redistributed: it is taken from this Mac's own macOS
# (/usr/share/firmware, layout and name grammar as in the Wi-Fi line's macos_firmware_extract.py) for
# its board only.  The device-unique data -- Wi-Fi MAC (/chosen mac-address-wifi0), Wi-Fi calibration
# (/arm-io/wlan wifi-calibration-msf), BT address (/chosen mac-address-bluetooth0) and the BT Taurus
# calibration (/arm-io/bluetooth bluetooth-taurus-calibration{,-bf}) -- is read from this Mac's device
# tree with ioreg, kept in 0600 files on this machine only (the Windows ESP placeholder on its own
# disk), and never printed: only lengths are shown.  working-profile.ps1 writes it to the driver
# Parameters and wipes the files.  CountryCode is optional (--country): AppleBcmWlan 0.1.72.0
# derives the country from nearby access points (802.11d, INF default AUTO; EXP3164).  Without
# --country the installer writes AUTO; an explicit two-letter code is written as given and wins
# over the derived one (EXP3164).

FW_ROOT=${J313_FW_ROOT:-/usr/share/firmware}
WLAN_CHIP=4378                 # J313 row of config/wireless-machines.json (chip_id 0x4378, board shikoku)
WLAN_BOARD_EXPECTED=shikoku
WLAN_VENDOR=${J313_WLAN_VENDOR:-u}     # NVRAM vendor the standing package was validated with (NVRAM-u, EXP2981)
BT_VENDOR=${J313_BT_VENDOR:-USI}
COUNTRY=
WIRELESS_DIR=

adt_prop() {   # adt_prop <node> <property> <outfile>: raw bytes of one device-tree property (never printed)
    ioreg -a -p IODeviceTree -r -n "$1" -d 1 2>/dev/null >"$WORK/adt-$1.plist" || return 1
    plutil -extract "0.$2" raw -o - "$WORK/adt-$1.plist" 2>/dev/null | base64 -D >"$3" 2>/dev/null || return 1
    [ -s "$3" ]
}

copy_inside() {   # copy_inside <dir> <name> <dest>: dereference a symlink chain that stays inside <dir>
    cur="$1/$2"; hops=0
    while [ -L "$cur" ]; do
        t=$(readlink "$cur")
        case "$t" in */*) refuse "firmware symlink leaves its directory: $2 -> $t" ;; esac
        hops=$((hops + 1)); [ "$hops" -le 8 ] || refuse "firmware symlink loop at $2"
        cur="$1/$t"
    done
    [ -f "$cur" ] || refuse "firmware entry is not a regular file: $2"
    cp "$cur" "$3"
}

wireless() {
    say "Phase X: Wi-Fi/BT firmware and per-machine data from this Mac's own macOS (nothing leaves this machine)"
    require_j313
    [ -n "$COUNTRY" ] || COUNTRY=AUTO
    printf '%s' "$COUNTRY" | grep -Eq '^([A-Z]{2}|AUTO)$' ||
        refuse "--country must be AUTO (the default: from nearby networks, EXP3164) or an ISO 3166 two-letter code such as FR"
    out="$WORK/wireless"; fwd="$out/firmware"; sec="$out/secret"
    mkdir -p "$fwd/wifi" "$fwd/bluetooth" "$sec"; chmod 700 "$sec"
    board=; ant=
    if adt_prop wlan module-instance "$WORK/board.bin"; then board=$(tr -d '\000' <"$WORK/board.bin"); fi
    if adt_prop wlan wifi-antenna-sku-info "$WORK/ant.bin"; then ant=$(tail -c +9 "$WORK/ant.bin" | head -c 8 | tr -d '\000'); fi
    [ "$board" = "$WLAN_BOARD_EXPECTED" ] || refuse "device-tree module-instance is '${board:-none}', expected $WLAN_BOARD_EXPECTED (J313)"
    printf '%s' "$ant" | grep -Eq '^[A-Z0-9]{1,4}$' || refuse "no antenna SKU in /arm-io/wlan wifi-antenna-sku-info"
    say "  board $board, antenna SKU $ant, chip $WLAN_CHIP, firmware root $FW_ROOT"
    nw=0; nvsel=; nvver=
    for dir in "$FW_ROOT"/wifi/C-${WLAN_CHIP}__s-*; do
        [ -d "$dir" ] || continue
        cd_=$(basename "$dir"); mkdir -p "$fwd/wifi/$cd_"
        for e in "$dir"/*; do
            n=$(basename "$e")
            case "$n" in
                P-"$board"[-_]*.txt|"$board".trx|"$board".clmb|"$board".txcb|"$board"-*.trx|"$board"-*.clmb|"$board"-*.txcb)
                    copy_inside "$dir" "$n" "$fwd/wifi/$cd_/$n"; nw=$((nw + 1)) ;;
                *) continue ;;
            esac
            case "$n" in
                P-"$board"-"$ant"_M-*_V-"$WLAN_VENDOR"__m-*.txt)
                    v=${n##*__m-}; v=${v%.txt}
                    if [ -z "$nvver" ] || [ "$(printf '%s\n%s\n' "$nvver" "$v" | sort -t. -k1,1n -k2,2n -k3,3n | tail -n 1)" = "$v" ]; then
                        nvver=$v; nvsel="$cd_\\$n"
                    fi ;;
            esac
        done
        [ -f "$fwd/wifi/$cd_/$board.trx" ] && trx="$cd_\\$board.trx"
        [ -f "$fwd/wifi/$cd_/$board-$ant.clmb" ] && clm="$cd_\\$board-$ant.clmb"
        [ -f "$fwd/wifi/$cd_/$board-$ant.txcb" ] && txc="$cd_\\$board-$ant.txcb"
    done
    [ "$nw" -gt 0 ] && [ -n "${trx:-}" ] || refuse "no Wi-Fi firmware for $board/$WLAN_CHIP under $FW_ROOT/wifi"
    [ -n "$nvsel" ] && [ -n "${clm:-}" ] && [ -n "${txc:-}" ] ||
        refuse "no NVRAM/CLM/TX-cap for antenna $ant vendor $WLAN_VENDOR (set J313_WLAN_VENDOR if this module is not USI)"
    btfw=; btptb=
    Board=$(printf '%s' "$board" | awk '{print toupper(substr($0,1,1)) substr($0,2)}')
    for e in "$FW_ROOT"/bluetooth/BCM${WLAN_CHIP}*_PCIE_*"$Board"*_"$BT_VENDOR"*; do
        [ -e "$e" ] || continue
        n=$(basename "$e"); copy_inside "$FW_ROOT/bluetooth" "$n" "$fwd/bluetooth/$n"
        case "$n" in *.bin) btfw=$n ;; *.ptb) btptb=$n ;; esac
    done
    [ -n "$btfw" ] && [ -n "$btptb" ] || refuse "no Bluetooth .bin/.ptb for $Board/$BT_VENDOR under $FW_ROOT/bluetooth"
    (cd "$fwd" && find . -type f | sort | while read -r f; do printf '%s  %s\n' "$(sha256 "$f")" "${f#./}"; done) >"$out/firmware-manifest.txt"
    say "  firmware: $(wc -l <"$out/firmware-manifest.txt" | tr -d ' ') files for $board (Wi-Fi $nw, Bluetooth 2), manifest with SHA-256"
    umask_old=$(umask); umask 077
    adt_prop chosen mac-address-wifi0 "$sec/wlan-mac.bin" || refuse "no /chosen mac-address-wifi0"
    adt_prop wlan wifi-calibration-msf "$sec/wlan-cal.bin" || refuse "no /arm-io/wlan wifi-calibration-msf"
    adt_prop chosen mac-address-bluetooth0 "$sec/bt-addr.bin" || refuse "no /chosen mac-address-bluetooth0"
    adt_prop bluetooth bluetooth-taurus-calibration "$sec/bt-cal.bin" || refuse "no bluetooth-taurus-calibration"
    adt_prop bluetooth bluetooth-taurus-calibration-bf "$sec/bt-cal-bf.bin" || refuse "no bluetooth-taurus-calibration-bf"
    umask "$umask_old"
    [ "$(wc -c <"$sec/wlan-mac.bin" | tr -d ' ')" = 6 ] && [ "$(wc -c <"$sec/bt-addr.bin" | tr -d ' ')" = 6 ] ||
        refuse "a MAC/BD address is not 6 bytes"
    for f in "$sec"/*; do say "  per-machine $(basename "$f"): $(wc -c <"$f" | tr -d ' ') bytes (content not shown)"; done
    printf 'BOARD=%s\r\nANTENNA=%s\r\nWLAN_FIRMWARE=%s\r\nWLAN_NVRAM=%s\r\nWLAN_CLM=%s\r\nWLAN_TXCAP=%s\r\nBT_FIRMWARE=%s\r\nBT_PTB=%s\r\nCOUNTRY=%s\r\n' \
        "$board" "$ant" "$trx" "$nvsel" "$clm" "$txc" "$btfw" "$btptb" "$COUNTRY" >"$out/wireless.cfg"
    say "  selection: $trx, $nvsel, $clm, $txc, $btfw, $btptb; country $COUNTRY"
    WIRELESS_DIR=$out
}

carry_wireless() {   # carry_wireless <dest dir on this machine's own disk>
    [ -n "$WIRELESS_DIR" ] || return 0
    if [ "$EXECUTE" = 1 ]; then
        mkdir -p "$1" && cp -R "$WIRELESS_DIR/." "$1/" && chmod 700 "$1/secret"
        say "  [execute] per-machine wireless data -> $1 (on this Mac's internal disk only)"
    else
        say "  [dry-run] copy the firmware selection + per-machine data -> $1 (this Mac's internal disk only)"
    fi
}

# ------------------------------------------------------------------ Windows ISO from Microsoft

LANG_LABEL=
ISO=
DOWNLOADS="$HOME/Downloads"
METHOD=browser          # manual by default (2026-12-16): you download the ISO from Microsoft's page yourself
ISO_SHA256=             # optional: the SHA-256 you copied from Microsoft's page (no page fetch then)
ACCEPT_TERMS=0
TIMEOUT_MIN=120

resolve_language() {
    v=$(printf '%s' "$1" | tr '[:upper:]' '[:lower:]')
    while IFS='|' read -r label locale aliases; do
        lower=$(printf '%s' "$label" | tr '[:upper:]' '[:lower:]')
        for a in "$lower" $aliases; do
            [ "$v" = "$a" ] && { LANG_LABEL=$label; LANG_LOCALE=$locale; return 0; }
        done
    done <<'EOF'
English|en-us|en en-us english
English International|en-gb|en-gb english-international
Arabic|ar-sa|ar
Bulgarian|bg-bg|bg
Czech|cs-cz|cs
Danish|da-dk|da
German|de-de|de
Greek|el-gr|el
Spanish|es-es|es es-es
Spanish (Mexico)|es-mx|es-mx
Estonian|et-ee|et
Finnish|fi-fi|fi
French Canadian|fr-ca|fr-ca
French|fr-fr|fr fr-fr
Hebrew|he-il|he
Croatian|hr-hr|hr
Hungarian|hu-hu|hu
Italian|it-it|it
Japanese|ja-jp|ja
Korean|ko-kr|ko
Lithuanian|lt-lt|lt
Latvian|lv-lv|lv
Norwegian|nb-no|nb no
Dutch|nl-nl|nl
Polish|pl-pl|pl
Brazilian Portuguese|pt-br|pt-br
Portuguese|pt-pt|pt pt-pt
Romanian|ro-ro|ro
Russian|ru-ru|ru ru-ru
Slovak|sk-sk|sk
Slovenian|sl-si|sl
Serbian Latin|sr-latn-rs|sr sr-latn
Swedish|sv-se|sv
Thai|th-th|th
Turkish|tr-tr|tr
Ukrainian|uk-ua|uk
Chinese Simplified|zh-cn|zh-cn zh-hans
Chinese Traditional|zh-tw|zh-tw zh-hant
EOF
    refuse "unknown language '$1' (use the name on Microsoft's page, e.g. Russian, or a code, e.g. ru)"
}

fetch() {   # fetch <url> [referer] -> stdout
    if [ -n "${2:-}" ]; then
        curl -fsS --proto =https --max-time 120 -A "$UA" -e "$2" "$1"
    else
        curl -fsS --proto =https --max-time 120 -A "$UA" "$1"
    fi
}

# published_hash <page.html> <label>: Microsoft's SHA-256 for "<label> 64-bit"
published_hash() {
    sed -E 's/<[^>]+>/\
/g' "$1" | awk -v want="$2 64-bit" '
        /Hash values for the ISO files/ { on=1 }
        { gsub(/&nbsp;|&#160;/, " "); gsub(/[ \t\r]+/, " "); gsub(/^ | $/, "") }
        on && $0 == want { look=2; next }
        look > 0 && $0 != "" { if ($0 ~ /^[0-9A-Fa-f]{64}$/) { print toupper($0); exit } ; look-- }'
}

ms_json_errors() {   # ms_json_errors <file>: refuse-or-fail on an Errors array
    key=$(pl Errors.0.Key <"$1" || true)
    [ -z "$key" ] || { say "  Microsoft returned error $key"; return 1; }
}

# api_link: sets ISO_URI, ISO_NAME, ISO_EXPIRES from the official page's own requests
api_link() {
    fetch "$MS_PAGE_EN" >"$WORK/page.html" || return 1
    edition=$(grep -o '<option value="[0-9]*">[^<]*' "$WORK/page.html" | grep -i 'multi-edition ISO for Arm64' |
        sed 's/.*value="\([0-9]*\)".*/\1/')
    [ "$(printf '%s\n' "$edition" | grep -c .)" = 1 ] || { say "  edition id not found on the page"; return 1; }
    endpoint=$(grep -o 'id="endpoint-svc"[^>]*value="https://[^"]*"' "$WORK/page.html" | sed 's/.*value="\([^"]*\)"/\1/')
    endpoint=${endpoint:-https://www.microsoft.com/software-download-connector/api/}
    script=$(grep -o 'src="[^"]*/sdsbase/[^"]*\.js"' "$WORK/page.html" | head -n 1 | sed 's/src="\(.*\)"/\1/')
    [ -n "$script" ] || { say "  download script not found on the page"; return 1; }
    case "$script" in /*) script="https://www.microsoft.com$script" ;; esac
    fetch "$script" "$MS_PAGE_EN" >"$WORK/sds.js" || return 1
    profile=$(grep -o 'profile\\x3d[0-9a-f]*' "$WORK/sds.js" | head -n 1 | sed 's/.*x3d//')
    instance=$(grep -o 'instanceId\\x3d[0-9a-f-]*' "$WORK/sds.js" | head -n 1 | sed 's/.*x3d//')
    [ -n "$profile" ] && [ -n "$instance" ] || { say "  profile/instance not found in the download script"; return 1; }
    session=$(uuidgen | tr '[:upper:]' '[:lower:]')
    fetch "https://ov-df.microsoft.com/mdt.js?instanceId=$instance&pageId=si&session_id=$session" "$MS_PAGE_EN" >/dev/null || return 1
    fetch "${endpoint}getskuinformationbyproductedition?profile=$profile&ProductEditionId=$edition&SKU=undefined&friendlyFileName=undefined&Locale=en-US&sessionID=$session" \
        "$MS_PAGE_EN" >"$WORK/skus.json" || return 1
    ms_json_errors "$WORK/skus.json" || return 1
    n=$(pl Skus <"$WORK/skus.json" || echo 0)
    sku=; product=; i=0
    while [ "$i" -lt "$n" ]; do
        if [ "$(pl "Skus.$i.Language" <"$WORK/skus.json")" = "$LANG_LABEL" ]; then
            sku=$(pl "Skus.$i.Id" <"$WORK/skus.json"); product=$(pl "Skus.$i.ProductDisplayName" <"$WORK/skus.json" || true)
        fi
        i=$((i + 1))
    done
    [ -n "$sku" ] || { say "  no SKU for $LANG_LABEL"; return 1; }
    say "  Microsoft SKU $sku: $product ($LANG_LABEL)"
    fetch "${endpoint}GetProductDownloadLinksBySku?profile=$profile&ProductEditionId=undefined&SKU=$sku&friendlyFileName=undefined&Locale=en-US&sessionID=$session" \
        "$MS_PAGE_EN" >"$WORK/links.json" || return 1
    ms_json_errors "$WORK/links.json" || return 1
    n=$(pl ProductDownloadOptions <"$WORK/links.json" || echo 0)
    ISO_URI=; i=0
    while [ "$i" -lt "$n" ]; do
        uri=$(pl "ProductDownloadOptions.$i.Uri" <"$WORK/links.json")
        case "$uri" in https://*) [ -z "$ISO_URI" ] && ISO_URI=$uri || { say "  more than one download option"; return 1; } ;; esac
        i=$((i + 1))
    done
    [ -n "$ISO_URI" ] || { say "  no download option"; return 1; }
    ISO_NAME=$(printf '%s' "${ISO_URI%%\?*}" | sed 's#.*/##')
    case "$(printf '%s' "$ISO_NAME" | tr '[:upper:]' '[:lower:]')" in
        *arm64*.iso) ;;
        *) say "  download option is not an Arm64 ISO: $ISO_NAME"; return 1 ;;
    esac
    ISO_EXPIRES=$(pl DownloadExpirationDatetime <"$WORK/links.json" || true)
}

terms() {
    say "  Microsoft states the download is governed by its Terms of Use: $MS_TERMS"
    say "  Windows itself is licensed by the Microsoft Software License Terms shown in Setup/OOBE."
    [ "$ACCEPT_TERMS" = 1 ] && return 0
    if [ "$EXECUTE" != 1 ] && [ "${LINKS_ONLY:-0}" != 1 ]; then
        say "  [dry-run] would ask you to read the terms and type ACCEPT"
        return 0
    fi
    ask "  Type ACCEPT if you have read and accept Microsoft's Terms of Use: " answer \
        "read the terms and pass --accept-microsoft-terms yourself (this script never sets it)"
    [ "$answer" = ACCEPT ] || refuse "Microsoft's terms were not accepted"
}

windows_iso() {
    say "Phase W: Windows 11 ARM64 ISO from Microsoft ($LANG_LABEL, method $METHOD)"
    page_local="https://www.microsoft.com/$LANG_LOCALE/software-download/windows11arm64"
    terms
    if [ "${LINKS_ONLY:-0}" = 1 ]; then
        say "  links-only probe: no ISO is downloaded and nothing is written"
        fetch "$MS_PAGE_EN" >"$WORK/hash.html" || { say "  H10 FAIL: page not reachable"; return 1; }
        expected=$(published_hash "$WORK/hash.html" "$LANG_LABEL")
        if api_link; then
            say "  file: $ISO_NAME  link: ${ISO_URI%%\?*}?<signed>"
            say "  valid until: ${ISO_EXPIRES:-unknown} UTC"
            say "  Microsoft-published SHA-256 ($LANG_LABEL 64-bit): ${expected:-NOT FOUND}"
            say "  H10 PASS: Microsoft answered the scripted session with one Arm64 ISO link"
            return 0
        fi
        say "  H10 FAIL: the installer would fall back to the browser path"
        return 1
    fi
    if [ "$METHOD" = browser ]; then
        say "  MANUAL STEP: download 'Windows 11 (multi-edition ISO for Arm64)' in $LANG_LABEL from"
        say "    $page_local"
        say "  then pass it with --iso <file> (and, to check without a network, --iso-sha256 <the hash Microsoft"
        say "  publishes for '$LANG_LABEL 64-bit' on the same page, section 'Verify your download')."
    fi
    if [ "$EXECUTE" != 1 ]; then
        if [ -n "$ISO_SHA256" ]; then
            say "  [dry-run] expected SHA-256 given on the command line (from Microsoft's page)"
        else
            say "  [dry-run] curl $MS_PAGE_EN    # Microsoft's published SHA-256 for $LANG_LABEL 64-bit"
        fi
        if [ -n "$ISO" ]; then :
        elif [ "$METHOD" = api ]; then
            say "  [dry-run] read edition id (multi-edition ISO for Arm64), endpoint and download script from the page"
            say "  [dry-run] new session id; register it as the page does (ov-df.microsoft.com/mdt.js)"
            say "  [dry-run] getskuinformationbyproductedition -> SKU for $LANG_LABEL"
            say "  [dry-run] GetProductDownloadLinksBySku -> one https Arm64 .iso link (valid 24 h)"
            say "  [dry-run] curl -fL -C - -o $DOWNLOADS/<Win11_..._Arm64.iso> <signed link>"
            say "  [dry-run] on a Microsoft refusal or an API change: fall back to the browser path"
        else
            say "  [dry-run] open $page_local; wait up to $TIMEOUT_MIN min for a new *Arm64*.iso in $DOWNLOADS"
        fi
        say "  [dry-run] the ISO's SHA-256 must equal Microsoft's published value; otherwise refuse"
        ISO=${ISO:-"<verified ISO>"}
        return 0
    fi
    if [ -n "$ISO_SHA256" ]; then
        printf '%s' "$ISO_SHA256" | grep -Eq '^[0-9A-Fa-f]{64}$' || refuse "--iso-sha256 must be 64 hex digits"
        expected=$(printf '%s' "$ISO_SHA256" | upper)
    else
        fetch "$MS_PAGE_EN" >"$WORK/hash.html" || refuse "cannot read Microsoft's page (or pass --iso-sha256 from it)"
        expected=$(published_hash "$WORK/hash.html" "$LANG_LABEL")
        [ -n "$expected" ] || refuse "Microsoft's page publishes no hash for '$LANG_LABEL 64-bit'"
    fi
    say "  Microsoft-published SHA-256 ($LANG_LABEL 64-bit): $expected"
    if [ -z "$ISO" ] && [ "$METHOD" = api ]; then
        if api_link; then
            ISO="$DOWNLOADS/$ISO_NAME"
            say "  link valid until ${ISO_EXPIRES:-unknown} UTC -> $ISO"
            say "  [execute] curl -fL -C - -o $ISO ${ISO_URI%%\?*}?<signed>"
            curl -fL --proto =https --retry 3 -C - -A "$UA" -o "$ISO" "$ISO_URI" || { say "  download failed"; ISO=; }
        fi
        [ -n "$ISO" ] || say "  scripted download failed; falling back to the official page in the browser"
    fi
    if [ -z "$ISO" ]; then
        stamp="$WORK/started"; : >"$stamp"
        run "official download page in your browser" open "$page_local"
        waited=0
        while :; do
            ready=$(find "$DOWNLOADS" -maxdepth 1 -iname '*arm64*.iso' -newer "$stamp" 2>/dev/null | tail -n 1)
            partial=$(find "$DOWNLOADS" -maxdepth 1 \( -name '*.download' -o -name '*.crdownload' -o -name '*.part' \) 2>/dev/null | head -n 1)
            [ -n "$ready" ] && [ -z "$partial" ] && { ISO=$ready; break; }
            [ "$waited" -lt $((TIMEOUT_MIN * 60)) ] || refuse "no finished Arm64 ISO appeared in $DOWNLOADS in time"
            sleep 10; waited=$((waited + 10))
        done
    fi
    actual=$(sha256 "$ISO" | upper)
    [ "$actual" = "$expected" ] || refuse "$ISO SHA-256 $actual != Microsoft's $expected; refusing to use it"
    say "  verified $ISO"
    printf '{"iso":"%s","language":"%s","sha256":"%s"}\n' "$ISO" "$LANG_LABEL" "$expected" |
        write_file "$STATE_DIR/windows-iso.json" "verified ISO for the media phase"
}

# ------------------------------------------------------------------ media

USB=
EDITION="Windows 11 Pro"
EDITION_INDEX=

wim_editions() {   # wim_editions <install.wim|esd>: "<index>\t<name>" lines from the WIM XML resource
    [ "$(head -c 8 "$1" | od -An -c | tr -d ' ')" = 'MSWIM\0\0\0' ] || refuse "$1 is not a WIM/ESD file"
    set -- "$1" $(od -An -t u8 -j 72 -N 16 "$1")
    size=$(($2 & 0x00FFFFFFFFFFFFFF))
    [ "$size" -gt 0 ] && [ "$size" -lt 67108864 ] || refuse "$1: implausible XML resource size"
    tail -c +$(($3 + 1)) "$1" | head -c "$size" | iconv -f UTF-16LE -t UTF-8 2>/dev/null |
        awk 'BEGIN{RS="<IMAGE INDEX=\""} NR>1 {split($0,a,"\""); if (match($0,/<NAME>[^<]*<\/NAME>/)) print a[1] "\t" substr($0,RSTART+6,RLENGTH-13)}'
}

media() {
    say "Phase G: media (erases one external USB disk; the internal disk is never touched)"
    case "$USB" in disk[0-9]*) ;; *) refuse "--usb must be a whole disk like disk4" ;; esac
    case "$USB" in disk*s*) refuse "--usb must be a whole disk like disk4" ;; esac
    printf '%s' "$INSTALL_ID" | grep -Eq '^[0-9A-F]{12}$' ||
        refuse "--install-id (12 hex digits printed by the partition phase) is required"
    diskutil info -plist "$USB" >"$WORK/usb.plist" || refuse "no disk $USB"
    internal=$(pl Internal <"$WORK/usb.plist"); removable=$(pl Removable <"$WORK/usb.plist")
    ejectable=$(pl Ejectable <"$WORK/usb.plist"); size=$(pl Size <"$WORK/usb.plist")
    [ "$internal" = false ] && { [ "$removable" = true ] || [ "$ejectable" = true ]; } ||
        refuse "$USB is internal or not removable; refusing to erase it"
    [ "$size" -le $((512 * GIB)) ] || refuse "$USB is larger than 512 GiB; refusing"
    say "  target USB $USB: $(pl MediaName <"$WORK/usb.plist") $((size / GIB)) GiB, external/removable"
    [ -n "$ISO" ] || refuse "no verified ISO (run windows-iso first or pass --iso)"
    need_token "ERASE-USB-$USB"
    run "mount the verified Windows ISO read-only" hdiutil attach -readonly -nobrowse -mountpoint /Volumes/J313ISO "$ISO"
    if [ -z "$EDITION_INDEX" ]; then
        if [ "$EXECUTE" = 1 ]; then
            wim=/Volumes/J313ISO/sources/install.wim
            [ -f "$wim" ] || wim=/Volumes/J313ISO/sources/install.esd
            wim_editions "$wim" >"$WORK/editions"
            EDITION_INDEX=$(awk -F'\t' -v e="$EDITION" '$2==e {print $1}' "$WORK/editions")
            [ "$(printf '%s\n' "$EDITION_INDEX" | grep -c .)" = 1 ] || {
                hdiutil detach /Volumes/J313ISO; refuse "edition '$EDITION' not found exactly once"; }
        else
            say "  [dry-run] resolve '$EDITION' to its image index from the ISO's install.wim XML"
            EDITION_INDEX="<index of $EDITION>"
        fi
    fi
    run "installer USB (exFAT: install.wim is larger than 4 GiB)" diskutil eraseDisk ExFAT "$USB_LABEL" GPT "$USB"
    run "copy every ISO file" ditto /Volumes/J313ISO/ "/Volumes/$USB_LABEL/"
    run "payload: drivers, boot images, scripts" ditto "$BUNDLE" "/Volumes/$USB_LABEL/j313/"
    printf 'set INSTALL_ID=%s\r\nset IMAGE_INDEX=%s\r\nset TARGET_LABEL=%s\r\nset ESP_LABEL=%s\r\n' \
        "$INSTALL_ID" "$EDITION_INDEX" "$TARGET_LABEL" "$ESP_LABEL" |
        write_file "/Volumes/$USB_LABEL/j313/deploy.cfg" "parameters for deploy.cmd"
    run "windowsPE pass runs j313\\deploy.cmd" cp "$BUNDLE/autounattend.xml" "/Volumes/$USB_LABEL/autounattend.xml"
    if [ "$EXECUTE" = 1 ]; then
        BUNDLE_SAVE=$BUNDLE; BUNDLE="/Volumes/$USB_LABEL/j313"; verify_bundle; BUNDLE=$BUNDLE_SAVE
    else
        say "  [dry-run] re-verify the payload on the USB against SHA256SUMS"
    fi
    run "unmount ISO" hdiutil detach /Volumes/J313ISO
    run "flush and eject" diskutil eject "$USB"
}

# ------------------------------------------------------------------ Asahi installer with our OS entry
#
# The official Asahi installer (github.com/AsahiLinux/asahi-installer, MIT; read 2026-11-11)
# installs whatever its installer_data.json describes: osinstall.py creates each listed
# partition after the APFS stub (format "fat" via newfs_msdos), copies a "source" tree from
# the OS package zip into it, and builds the stage-1 boot object from its own m1n1.bin with
# chainload=<ESP>;m1n1/boot.bin.  The official bootstrap fetches installer-<ver>.tar.gz from
# cdn.asahilinux.org/installer and runs install.sh with INSTALLER_DATA/REPO_BASE.  We do the
# same with our own installer_data.json, so Asahi itself lays down:
#   EFI     (ESP, FAT32, 500 MB): m1n1/boot.bin = our install-vehicle image
#   WINESP  (Basic Data, FAT32, 512 MiB): J313-TARGET.txt with INSTALL_ID
#   WINDOWS (Basic Data, FAT32, >= 64 GB, takes the size you choose): J313-TARGET.txt
# No code from the Asahi installer is copied here.  At the end Asahi shuts the Mac down for
# its 1TR "Finish Installation" step; after that the Mac boots our image directly.

ASAHI_DIR="$HOME/j313-windows/asahi"
ASAHI_CDN=https://cdn.asahilinux.org/installer
STUB_FW='"13.5"'    # G13 firmware ABI the AppleAgx driver and m1n1 target (V13_5)

asahi_package() {
    say "Phase A1: our OS entry for the Asahi installer (INSTALL_ID $INSTALL_ID)"
    image="$BUNDLE/boot/install-vehicle/boot.bin"
    [ -f "$image" ] || refuse "the bundle has no boot/install-vehicle/boot.bin"
    stage="$WORK/pkg"
    mkdir -p "$stage/esp/m1n1" "$stage/winesp" "$stage/windows"
    cp "$image" "$stage/esp/m1n1/boot.bin"
    if [ -n "$WIRELESS_DIR" ]; then mkdir -p "$stage/winesp/j313-wireless" && cp -R "$WIRELESS_DIR/." "$stage/winesp/j313-wireless/"; fi
    for d in winesp windows; do
        printf 'J313 Windows target\r\nINSTALL_ID=%s\r\n' "$INSTALL_ID" >"$stage/$d/J313-TARGET.txt"
    done
    cat >"$WORK/installer_data.json" <<JSON
{
  "os_list": [
    {
      "name": "Windows 11 for MacBook Air M1 (windows-on-m1 project)",
      "default_os_name": "Windows",
      "boot_object": "m1n1.bin",
      "next_object": "m1n1/boot.bin",
      "package": "j313-windows-$INSTALL_ID.zip",
      "supported_fw": [$STUB_FW],
      "partitions": [
        {"name": "EFI", "type": "EFI", "size": "500MB", "format": "fat", "source": "esp"},
        {"name": "WINESP", "type": "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7", "size": "512MiB", "format": "fat", "source": "winesp"},
        {"name": "WINDOWS", "type": "EBD0A0A2-B9E5-4433-87C0-68B6B72699C7", "size": "${MIN_WINDOWS_GIB}GiB", "format": "fat", "expand": true, "source": "windows"}
      ]
    }
  ]
}
JSON
    plutil -lint -s "$WORK/installer_data.json" >/dev/null 2>&1 || plutil -convert json -o /dev/null "$WORK/installer_data.json" ||
        refuse "generated installer_data.json is not valid JSON"
    (cd "$stage" && ditto -c -k --norsrc --noextattr --noqtn . "$WORK/j313-windows-$INSTALL_ID.zip")
    if [ "$EXECUTE" = 1 ]; then
        mkdir -p "$ASAHI_DIR/os"
        cp "$WORK/installer_data.json" "$ASAHI_DIR/installer_data.json"
        cp "$WORK/j313-windows-$INSTALL_ID.zip" "$ASAHI_DIR/os/"
        chmod 600 "$ASAHI_DIR/os/j313-windows-$INSTALL_ID.zip"   # carries this Mac's per-machine wireless data
        say "  [execute] wrote $ASAHI_DIR/installer_data.json and os/j313-windows-$INSTALL_ID.zip"
    else
        say "  [dry-run] write $ASAHI_DIR/installer_data.json and os/j313-windows-$INSTALL_ID.zip (boot.bin $(sha256 "$image" | cut -c1-16)...)"
    fi
}

asahi_run() {
    say "Phase A2: official Asahi installer with our OS entry (you answer its questions; it ends with a shutdown)"
    say "  In the Asahi installer:"
    say "    - 'Resize an existing partition' first if there is no free space (you choose the macOS size);"
    say "    - then 'Install an OS into free space' -> 'Windows 11 for MacBook Air M1 (windows-on-m1 project)';"
    say "    - the size you give is the Windows size (min $MIN_WINDOWS_GIB GiB); then enter your macOS password."
    say "  When it shuts down: wait 25 s, hold the power button until 'Loading startup options',"
    say "  choose 'Windows', complete 'Finish Installation' in 1TR. Keep the USB stick and keyboard plugged in:"
    say "  after 1TR the Mac boots our image, WinPE installs Windows unattended and powers off."
    need_token "RUN-ASAHI"
    run "make room for the Asahi installer" mkdir -p "$ASAHI_DIR/installer"
    if [ "$EXECUTE" = 1 ]; then
        ver=$(curl -fsS --proto =https "$ASAHI_CDN/latest") || refuse "cannot reach $ASAHI_CDN"
        printf '%s' "$ver" | grep -Eq '^[0-9A-Za-z._-]+$' || refuse "unexpected Asahi installer version '$ver'"
        say "  Asahi installer version $ver"
        curl -fL --proto =https -o "$ASAHI_DIR/installer/installer-$ver.tar.gz" "$ASAHI_CDN/installer-$ver.tar.gz"
        (cd "$ASAHI_DIR/installer" && tar xf "installer-$ver.tar.gz")
        cp "$ASAHI_DIR/installer_data.json" "$ASAHI_DIR/installer/installer_data.json"
        cd "$ASAHI_DIR/installer"
        say "  [execute] sudo ./install.sh (Asahi) with REPO_BASE=$ASAHI_DIR"
        exec env LC_ALL=en_US.UTF-8 LANG=en_US.UTF-8 REPO_BASE="$ASAHI_DIR" INSTALLER_BASE="$ASAHI_CDN" \
            caffeinate -dis sudo -E ./install.sh
    else
        say "  [dry-run] curl $ASAHI_CDN/latest; curl -o installer-<ver>.tar.gz; tar xf"
        say "  [dry-run] cd $ASAHI_DIR/installer && REPO_BASE=$ASAHI_DIR caffeinate -dis sudo -E ./install.sh"
    fi
}

install_all() {
    say "Full install (J313 macOS): Windows ISO -> USB stick -> Asahi installer with our OS entry -> one reboot via 1TR"
    verify_bundle
    require_j313
    diskutil list -plist "$DISK" >"$WORK/list.plist"
    n=$(pl AllDisksAndPartitions.0.Partitions <"$WORK/list.plist")
    i=0
    while [ "$i" -lt "${n:-0}" ]; do
        id=$(pl "AllDisksAndPartitions.0.Partitions.$i.DeviceIdentifier" <"$WORK/list.plist")
        name=$(diskutil info -plist "$id" | pl VolumeName || true)
        case "$(printf '%s' "$name" | tr '[:lower:]' '[:upper:]')" in
            WINDOWS*|WINESP*) refuse "a WINDOWS/WINESP volume already exists ($id); use the WinPE media to re-deploy" ;;
        esac
        i=$((i + 1))
    done
    [ -n "$INSTALL_ID" ] || INSTALL_ID=$(uuidgen | tr -d - | cut -c1-12 | upper)
    say "  INSTALL_ID=$INSTALL_ID"
    windows_iso
    media
    wireless
    asahi_package
    asahi_run
}

# ------------------------------------------------------------------ plan / uninstall

plan() {
    say "J313 Windows installer -- plan ($( [ "$EXECUTE" = 1 ] && echo EXECUTE || echo dry run ))"
    say "bundle: $BUNDLE"
    verify_bundle
    [ -f "$BUNDLE/release.txt" ] && sed 's/^/  /' "$BUNDLE/release.txt"
    say "Phases:"
    say "  install (no Asahi entry yet): W + G below, then A1 our OS entry for the Asahi installer,"
    say "    A2 the official Asahi installer with that entry (you answer it; it shuts down),"
    say "    then you finish its step in 1TR; the Mac boots our image and WinPE installs Windows."
    say "  guided (existing Asahi 'UEFI environment only' entry): D, E, F, W, G:"
    say "  D. preflight          J313 identity, Asahi stub + ESP, free extent after the ESP"
    say "  E. stage-esp          back up and replace <ESP>/m1n1/boot.bin"
    say "  F. partition          WINESP (FAT32 512 MiB) + WINDOWS (ExFAT placeholder) in the free extent"
    say "  W. windows-iso        Windows 11 Arm64 ISO from Microsoft in your language, hash-checked"
    say "  G. media              erase a USB stick; ISO + payload + autounattend.xml"
    say "  H. [J313 WinPE]       deploy.cmd: format the marked volumes, apply, bcdboot, testsigning; power off"
    say "  I. [J313 first boot]  SetupComplete: AppleInput (0/1/1), AppleAns 0.4.8.9 (BounceEnable=1); GPU + backlight copied only"
    say "  J. [blocked]          working-profile boot.bin (native SSD + GPU) does not exist yet"
}

uninstall() {
    say "Rollback / uninstall plan (printed only; this installer never runs it). All steps in macOS:"
    say "hold power -> Startup Options -> Macintosh HD. macOS and its Recovery are never modified."
    say "  - only bundle/USB written: rm -rf ~/j313-windows; reformat the stick"
    say "  - asahi-package written: rm -rf ~/j313-windows/asahi"
    say "  - Asahi installer ran (stub + ESP + WINESP + WINDOWS), with or without 1TR / Windows (back up Windows data first):"
    say "      diskutil eraseVolume free none <WINDOWS - ... id>; diskutil eraseVolume free none <WINESP - ... id>"
    say "      remove the Asahi stub + ESP with the Asahi uninstall procedure, then"
    say "      diskutil apfs resizeContainer <macOS container> 0   (the boot entry goes with the stub)"
    say "  - ESP swapped (working-profile or guided stage-esp): sh $0 --execute --confirm RESTORE-ESP-<esp> restore-esp --esp <esp>"
    say "      (one-time backup in /var/backups/m1n1-windows/<esp>.boot.bin.original)"
    say "  - GPU trouble: the arm is one-shot, the next boot has no GPU; pnputil /delete-driver <oemNN.inf> /uninstall in Windows"
    say "  - 0x7B after an image change: clear Services\\stornvme\\StartOverride and Services\\AppleAns\\StartOverride"
    say "      (AnsStartOverrideGuard does it at boot; offline from WinPE), or restore the previous ESP image"
    say "  receipts: $STATE_DIR/receipt.json (partition path), docs/installer/DESIGN.md section 10"
}

# ------------------------------------------------------------------ arguments

GUIDED=0
LINKS_ONLY=0
PHASE=
ESP_ARG=
WINDOWS_GIB=0
WIM_ARG=
PROFILE=install-vehicle
while [ "$#" -gt 0 ]; do
    case "$1" in
        --execute) EXECUTE=1; shift ;;
        --confirm) CONFIRM=${2:-}; shift 2 ;;
        --disk) DISK=${2:-}; shift 2 ;;
        --esp) ESP_ARG=${2:-}; shift 2 ;;
        --windows-gib) WINDOWS_GIB=${2:-0}; shift 2 ;;
        --install-id) INSTALL_ID=${2:-}; shift 2 ;;
        --language) resolve_language "${2:-}"; shift 2 ;;
        --accept-microsoft-terms) ACCEPT_TERMS=1; shift ;;
        --method) METHOD=${2:-}; shift 2 ;;
        --links-only) LINKS_ONLY=1; shift ;;
        --iso) ISO=${2:-}; shift 2 ;;
        --iso-sha256) ISO_SHA256=${2:-}; shift 2 ;;
        --downloads) DOWNLOADS=${2:-}; shift 2 ;;
        --timeout-min) TIMEOUT_MIN=${2:-}; shift 2 ;;
        --usb) USB=${2:-}; shift 2 ;;
        --edition) EDITION=${2:-}; shift 2 ;;
        --edition-index) EDITION_INDEX=${2:-}; shift 2 ;;
        --wim) WIM_ARG=${2:-}; shift 2 ;;
        --country) COUNTRY=$(printf '%s' "${2:-}" | tr '[:lower:]' '[:upper:]'); shift 2 ;;
        --profile) case "${2:-}" in install-vehicle|working-profile) PROFILE=$2 ;; *) refuse "--profile is install-vehicle or working-profile" ;; esac; shift 2 ;;
        plan|preflight|stage-esp|restore-esp|partition|windows-iso|media|guided|uninstall|editions|install|asahi-package|wireless) PHASE=$1; shift ;;
        -h|--help) sed -n '2,17p' "$0"; exit 0 ;;
        *) refuse "unknown argument: $1" ;;
    esac
done
case "$METHOD" in api|browser) ;; *) refuse "--method must be api or browser" ;; esac
case "$DISK" in disk[0-9]*) ;; *) refuse "--disk must look like disk0" ;; esac
case "$WINDOWS_GIB$TIMEOUT_MIN" in *[!0-9]*) refuse "sizes and timeouts are whole numbers" ;; esac

case "${PHASE:-plan}" in
    plan) plan ;;
    preflight) preflight ;;
    stage-esp) verify_bundle; [ -n "$ESP_ARG" ] || refuse "--esp diskXsY is required"; stage_esp "$ESP_ARG" ;;
    restore-esp) [ -n "$ESP_ARG" ] || refuse "--esp diskXsY is required"; restore_esp "$ESP_ARG" ;;
    partition) partition "$WINDOWS_GIB" ;;
    windows-iso) [ -n "$LANG_LABEL" ] || refuse "--language is required"; windows_iso ;;
    media) verify_bundle; media ;;
    guided)
        GUIDED=1
        [ -n "$LANG_LABEL" ] || refuse "--language is required"
        [ -n "$USB" ] || refuse "--usb diskN is required"
        say "Guided install (J313 macOS). Stops at the first refusal; after a partial run use the single phases."
        verify_bundle
        preflight
        stage_esp "$ASAHI_ESP"
        wireless
        partition "$WINDOWS_GIB"
        windows_iso
        media
        say ""
        say "Next, by hand: shut down, insert the USB stick, hold power -> Startup Options -> the Asahi entry."
        say "WinPE deploys unattended and powers off; remove the stick, power on, create your account in OOBE."
        ;;
    uninstall) uninstall ;;
    wireless) wireless ;;
    install)
        GUIDED=1
        [ -n "$LANG_LABEL" ] || refuse "--language is required"
        [ -n "$USB" ] || refuse "--usb diskN is required"
        install_all
        ;;
    asahi-package) verify_bundle; [ -n "$INSTALL_ID" ] || INSTALL_ID=000000000000; [ -z "$COUNTRY" ] || wireless; asahi_package ;;
    editions) [ -f "$WIM_ARG" ] || refuse "--wim <path to sources/install.wim or install.esd> is required"; wim_editions "$WIM_ARG" ;;
esac
