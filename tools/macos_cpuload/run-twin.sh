#!/bin/bash
# SPDX-License-Identifier: MIT
# macOS twin of the Windows CPU check (PWR11 thermal policy; EXP2981 P-only block, architect order 2026-11-27).
#
# WHAT IT ANSWERS: does macOS reduce the P-cluster frequency during 600 s of 4-thread SHA256 (the load that ran
# 153 s above TCMz 110 under Windows with no hardware reaction), and when, at which thermal pressure?
#
# DECISION RULE (fixed before the run):
#   P-cluster frequency stays full (median of the last 300 s >= 97 % of the first 60 s) AND thermal pressure is
#   Nominal in every sample for the whole 600 s 4-thread block
#     => macOS does not throttle this load: our TZCP _PSV 110 is STRICTER than Apple.
#        Then: make the P zone inert for sustained CPU load (no passive trip on TCMz) and rely on the critical
#        trip only (_CRT on TCMz, PWR11 "Critical trip" paragraph). TZCE 108 stays (it never engaged).
#   Otherwise (frequency drops or pressure leaves Nominal)
#     => Apple throttles: the onset (elapsed seconds, pressure level, P frequency) is the Apple-way trip.
#        Then: set TZCP _PSV to the TCMz Windows reaches at that same elapsed second of the EXP2981 P-only curve.
#   The 8-thread block is recorded for comparison only (not gated; plan row B15).
#
# HOW TO RUN (the owner, in Terminal on the J313 booted into macOS, AC power, lid open, nothing else running):
#     sudo /path/to/run-twin.sh
#   sudo asks for the password itself; nothing here stores or passes one. No network, no download.
#   Takes about 55 min: 15 min idle, 10 min 4 threads, 15 min idle, 10 min 8 threads, summary.
#   Output: one folder next to this script, twin-<UTC>/, owned by the invoking user; SUMMARY.txt has the verdict.
#   Knobs (env): COOLDOWN_S (default 900), SECONDS_BLOCK (default 600).
set -u
COOLDOWN_S=${COOLDOWN_S:-900}
SECONDS_BLOCK=${SECONDS_BLOCK:-600}
HERE=$(cd "$(dirname "$0")" && pwd)

if [ "$(id -u)" != 0 ]; then
    echo "run it with sudo: sudo $0   (powermetrics needs root; sudo asks for the password itself)" >&2
    exit 1
fi
STAMP=$(date -u +%Y%m%dT%H%M%SZ)
OUT="$HERE/twin-$STAMP"
mkdir -p "$OUT" || exit 1
LOG="$OUT/run.log"
say() { echo "$(date -u +%Y-%m-%dT%H:%M:%SZ) $*" | tee -a "$LOG"; }

# ---- environment record
say "TWIN_START out=$OUT cooldown_s=$COOLDOWN_S seconds=$SECONDS_BLOCK"
{ sw_vers; sysctl hw.model hw.ncpu hw.perflevel0.logicalcpu hw.perflevel1.logicalcpu machdep.cpu.brand_string 2>/dev/null
  uptime; pmset -g batt; pmset -g therm; pmset -g; } > "$OUT/env.txt" 2>&1
pmset -g batt | grep -q "AC Power" || say "WARNING not on AC power (EXP2981 ran on AC)"
top -l 1 -n 15 -o cpu > "$OUT/top-before.txt" 2>&1

# ---- load generator: CommonCrypto tool if a compiler exists, else LibreSSL speed loop
IMPL=openssl
if xcode-select -p >/dev/null 2>&1 && /usr/bin/clang --version >/dev/null 2>&1; then
    if /usr/bin/clang -O2 -Wall -Wextra -o "$OUT/cpuload_mac" "$HERE/cpuload_mac.c" >> "$LOG" 2>&1; then
        IMPL=ccsha
    fi
fi
say "LOAD_IMPL $IMPL"

run_load() { # $1 threads, $2 tag
    if [ "$IMPL" = ccsha ]; then
        "$OUT/cpuload_mac" "$1" "$SECONDS_BLOCK" > "$OUT/load-$2.csv" 2>> "$OUT/load-$2.err"
    else
        # LibreSSL `speed` has no -seconds: repeat ~15 s runs. Each child reports
        #   "Got: +F:21:sha256:<16>:<64>:<256>:<1024>:<8192 bytes/s> from <child>"
        # (bytes per second per block size); the 8192-byte rate is the one comparable to 8 MiB hashing.
        echo "utc,proc,rate8192_bytes_s" > "$OUT/load-$2.csv"
        local end=$(( $(date +%s) + SECONDS_BLOCK ))
        while [ "$(date +%s)" -lt "$end" ]; do
            /usr/bin/openssl speed -elapsed -multi "$1" -evp sha256 2>&1 |
                awk -v t="$(date -u +%Y-%m-%dT%H:%M:%SZ)" '/\+F:[0-9]+:sha256:/ {
                    split($0, a, "from"); n = split(a[1], f, ":"); gsub(/ /, "", f[n]); gsub(/ /, "", a[2])
                    print t "," a[2] "," f[n] }' >> "$OUT/load-$2.csv"
        done
    fi
}

block() { # $1 threads, $2 tag
    say "COOLDOWN_START $2 ${COOLDOWN_S}s"
    sleep "$COOLDOWN_S"
    pmset -g therm > "$OUT/therm-before-$2.txt" 2>&1
    pmset -g thermlog > "$OUT/thermlog-$2.txt" 2>&1 &
    local tl=$!
    disown "$tl" 2>/dev/null
    powermetrics --samplers cpu_power,thermal -i 1000 -n $((SECONDS_BLOCK + 30)) -o "$OUT/powermetrics-$2.txt" > /dev/null 2>&1 &
    local pm=$!
    sleep 5
    say "LOAD_START $2 threads=$1"
    run_load "$1" "$2"
    say "LOAD_END $2"
    sleep 5
    kill "$tl" 2>/dev/null
    kill -INT "$pm" 2>/dev/null; wait "$pm" 2>/dev/null
    pmset -g therm > "$OUT/therm-after-$2.txt" 2>&1
}

block 4 p4
block 8 all8
top -l 1 -n 15 -o cpu > "$OUT/top-after.txt" 2>&1

# ---- summary + verdict (awk only: macOS without developer tools has no python)
summ() { # $1 tag
    local pm="$OUT/powermetrics-$1.txt"
    # per-sample P-cluster frequency (M1 label "P-Cluster HW active frequency: <n> MHz") and pressure level
    awk '/P[0-9]*-Cluster HW active frequency:/ {for (i=1;i<=NF;i++) if ($i ~ /^[0-9]+$/) {print $i; break}}' "$pm" > "$OUT/pfreq-$1.txt"
    awk -F': *' '/Current pressure level/ {print $2}' "$pm" > "$OUT/pressure-$1.txt"
    local n med_first med_last nonnom
    n=$(wc -l < "$OUT/pfreq-$1.txt" | tr -d ' ')
    med_first=$(head -n 65 "$OUT/pfreq-$1.txt" | tail -n 60 | sort -n | awk '{a[NR]=$1} END {print (NR ? a[int((NR+1)/2)] : 0)}')
    med_last=$(head -n $((SECONDS_BLOCK + 5)) "$OUT/pfreq-$1.txt" | tail -n 300 | sort -n | awk '{a[NR]=$1} END {print (NR ? a[int((NR+1)/2)] : 0)}')
    nonnom=$(grep -vc '^Nominal' "$OUT/pressure-$1.txt")
    local firstnon
    firstnon=$(grep -vn '^Nominal' "$OUT/pressure-$1.txt" | head -1)
    echo "$1: samples=$n pfreq_median_first60=${med_first}MHz pfreq_median_last300=${med_last}MHz non_nominal_samples=$nonnom first_non_nominal=${firstnon:-none}"
    if [ "$1" = p4 ]; then
        if [ "$n" -ge "$SECONDS_BLOCK" ] && [ "$med_first" -gt 0 ] && [ $((med_last * 100)) -ge $((med_first * 97)) ] && [ "$nonnom" = 0 ]; then
            echo "VERDICT p4: MACOS_NO_THROTTLE (full P frequency + Nominal for ${SECONDS_BLOCK} s) => TZCP 110 is stricter than Apple: P zone inert, _CRT only"
        else
            echo "VERDICT p4: MACOS_THROTTLES or INCOMPLETE (see first_non_nominal and pfreq-p4.txt) => copy the onset as the TZCP trip"
        fi
    fi
}
{ echo "macOS twin $STAMP impl=$IMPL"; summ p4; summ all8
  for t in p4 all8; do tail -n 1 "$OUT/load-$t.err" 2>/dev/null; done; } > "$OUT/SUMMARY.txt"
cat "$OUT/SUMMARY.txt" | tee -a "$LOG"
( cd "$OUT" && shasum -a 256 * 2>/dev/null | grep -v SHA256SUMS > SHA256SUMS )
[ -n "${SUDO_USER:-}" ] && chown -R "$SUDO_USER" "$OUT"
say "TWIN_DONE $OUT"
