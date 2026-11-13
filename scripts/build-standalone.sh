#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
DRY_RUN=${BUILD_STANDALONE_DRY_RUN:-0}
BUILD_TARGET=RELEASE
M1N1_RELEASE=1
PROFILE=release
ARTIFACT_PROFILE=release
MANIFEST_DIRTY=
CHECK_PYTHON=0
DISPLAY=physical
DEBUG=off
M1N1_DIAG=
APPLE_INPUT=on
AGX_G2_PROFILE=0
AGX_AML_VERIFIED=0
VALIDATED_DARWIN_CLANG='Homebrew clang version 22.1.8'
# F1: build the m1n1 stages from an exported commit of any m1n1 worktree (for
# example the bench line) instead of the m1n1_windows gitlink.
M1N1_SOURCE=
M1N1_SOURCE_REV=
M1N1_DRIVERS=
M1N1_VERSION_TAG_REQUEST=
BENCH_M1N1_FLAGS=0
MU_PROFILE=default
LAUNCH_PLATFORM=legacy
FIRMWARE=
FIRMWARE_SHA256=
# The s2v3 bench line (EXP2392 m1n1-build-info.json make_flags).
BENCH_MAKE_FLAGS='AGX_LOCAL_RESERVE_V2=1 IOMFB_FULL_OWNER=1 AGX_BROKER_LOCK_SPLIT=1 AGX_SCANOUT_TWO_LAYERS=1'
# Mu defines of the GPU + ANS-direct firmware (MUANSCPPC002 build.log).
MU_GPU_DIRECT_ARGS='BLD_*_J313_AGX_ABI_ADMISSION_PROFILE=TRUE BLD_*_J313_AGX_RESERVE_V2_PROFILE=TRUE BLD_*_J313_ANS_NATIVE_PROFILE=TRUE BLD_*_J313_ANS_INSTALLED_BOOT=TRUE BLD_*_J313_ANS_DIRECT=TRUE'
# Pre-existing host-test failures of the s2v3 base (63c13618), not build gates.
M1N1_KNOWN_HOST_TEST_FAILURES=${M1N1_KNOWN_HOST_TEST_FAILURES-"asc_tx_gate_test hv_autonomous_manifest_test hv_bootstrap_manifest_test hv_guest_cpu_state_test"}

usage() {
    echo "usage: $0 [--release|--debug-build] [--check-python]" >&2
    echo "          [--display none|physical|virtual|both] [--debug off|uart|full|monitor]" >&2
    echo "          [--apple-input on|off]" >&2
    echo "          [--agx-g2-profile]" >&2
    echo "          [--m1n1-source DIR --m1n1-commit REV [--m1n1-drivers DIR]" >&2
    echo "           [--m1n1-version-tag TAG] [--bench-m1n1-flags]]" >&2
    echo "          [--mu-profile default|gpu-direct | --firmware FD --firmware-sha256 HEX]" >&2
    echo "          [--platform legacy|production]" >&2
    exit 2
}

while [ "$#" -gt 0 ]; do
    case "$1" in
        --release) BUILD_TARGET=RELEASE; M1N1_RELEASE=1; PROFILE=release; shift ;;
        --debug-build) BUILD_TARGET=DEBUG; M1N1_RELEASE=; PROFILE=debug; MANIFEST_DIRTY=--allow-dirty; shift ;;
        --check-python) CHECK_PYTHON=1; shift ;;
        --display) [ "$#" -ge 2 ] || usage; DISPLAY=$2; shift 2 ;;
        --debug) [ "$#" -ge 2 ] || usage; DEBUG=$2; shift 2 ;;
        --apple-input) [ "$#" -ge 2 ] || usage; APPLE_INPUT=$2; shift 2 ;;
        --agx-g2-profile) AGX_G2_PROFILE=1; shift ;;
        --m1n1-source) [ "$#" -ge 2 ] || usage; M1N1_SOURCE=$2; shift 2 ;;
        --m1n1-commit) [ "$#" -ge 2 ] || usage; M1N1_SOURCE_REV=$2; shift 2 ;;
        --m1n1-drivers) [ "$#" -ge 2 ] || usage; M1N1_DRIVERS=$2; shift 2 ;;
        --m1n1-version-tag) [ "$#" -ge 2 ] || usage; M1N1_VERSION_TAG_REQUEST=$2; shift 2 ;;
        --bench-m1n1-flags) BENCH_M1N1_FLAGS=1; shift ;;
        --mu-profile) [ "$#" -ge 2 ] || usage; MU_PROFILE=$2; shift 2 ;;
        --platform) [ "$#" -ge 2 ] || usage; LAUNCH_PLATFORM=$2; shift 2 ;;
        --firmware) [ "$#" -ge 2 ] || usage; FIRMWARE=$2; shift 2 ;;
        --firmware-sha256) [ "$#" -ge 2 ] || usage; FIRMWARE_SHA256=$2; shift 2 ;;
        -h|--help) usage ;;
        *) usage ;;
    esac
done

case "$DISPLAY" in none|physical|virtual|both) ;; *) usage ;; esac
case "$MU_PROFILE" in default|gpu-direct) ;; *) usage ;; esac
case "$LAUNCH_PLATFORM" in legacy|production) ;; *) usage ;; esac
fail_usage() {
    echo "$1" >&2
    exit 2
}
if [ -n "$M1N1_SOURCE$M1N1_SOURCE_REV" ] && { [ -z "$M1N1_SOURCE" ] || [ -z "$M1N1_SOURCE_REV" ]; }; then
    fail_usage "--m1n1-source and --m1n1-commit are required together"
fi
if [ -z "$M1N1_SOURCE" ] && { [ -n "$M1N1_DRIVERS$M1N1_VERSION_TAG_REQUEST" ] || [ "$BENCH_M1N1_FLAGS" = 1 ]; }; then
    fail_usage "--m1n1-drivers, --m1n1-version-tag and --bench-m1n1-flags require --m1n1-source"
fi
if [ -n "$FIRMWARE$FIRMWARE_SHA256" ] && { [ -z "$FIRMWARE" ] || [ -z "$FIRMWARE_SHA256" ]; }; then
    fail_usage "--firmware and --firmware-sha256 are required together"
fi
if [ -n "$FIRMWARE" ] && { [ "$MU_PROFILE" != default ] || [ "$AGX_G2_PROFILE" = 1 ] || [ -z "$M1N1_SOURCE" ]; }; then
    fail_usage "--firmware replaces the Mu build: it requires --m1n1-source and excludes --mu-profile/--agx-g2-profile"
fi
if [ "$MU_PROFILE" = gpu-direct ] && [ "$AGX_G2_PROFILE" = 1 ]; then
    fail_usage "--mu-profile gpu-direct excludes --agx-g2-profile"
fi
if [ "$LAUNCH_PLATFORM" = production ] && { [ -z "$M1N1_SOURCE" ] || { [ "$MU_PROFILE" != gpu-direct ] && [ -z "$FIRMWARE" ]; }; }; then
    fail_usage "--platform production needs an m1n1 with the platform profile (--m1n1-source) and the ANS-direct Mu (--mu-profile gpu-direct or a pinned --firmware)"
fi
if [ "$M1N1_VERSION_TAG_REQUEST" = unknown ] && [ "$BUILD_TARGET" = RELEASE ]; then
    fail_usage "--m1n1-version-tag unknown (bench reproduction) requires --debug-build"
fi
case "$DEBUG" in off|uart|full|monitor) ;; *) usage ;; esac
case "$APPLE_INPUT" in
    on) ;;
    off)
        [ "$PROFILE" = debug ] || {
            echo "--apple-input off is an A/B diagnostic option and requires --debug-build" >&2
            exit 2
        }
        M1N1_DIAG="APPLE_INPUT=0"
        ;;
    *) usage ;;
esac
if [ "$PROFILE" = debug ] && [ "$DEBUG" = full ]; then
    M1N1_DIAG="$M1N1_DIAG RUNTIME_DIAG_VERBOSE=1"
fi
if [ "$PROFILE" = debug ]; then
    case "$DEBUG" in
        off) ARTIFACT_PROFILE=debug-off ;;
        uart) ARTIFACT_PROFILE=debug-uart ;;
        full) ARTIFACT_PROFILE=debug-forensic ;;
        monitor) ARTIFACT_PROFILE=debug-monitor ;;
    esac
fi
AGX_BUILD_ARG='BLD_*_J313_AGX_G2_PROFILE=FALSE'
AGX_FORWARD_ARG=
AGX_CAPABILITY_ARG=
if [ "$AGX_G2_PROFILE" = 1 ]; then
    ARTIFACT_PROFILE="${ARTIFACT_PROFILE}-agx-g2"
    AGX_BUILD_ARG='BLD_*_J313_AGX_G2_PROFILE=TRUE'
    AGX_FORWARD_ARG=--agx-g2-profile
    AGX_CAPABILITY_ARG='--capability agx-g2'
fi
MU_PROFILE_FORWARD_ARG=
if [ "$MU_PROFILE" = gpu-direct ]; then
    ARTIFACT_PROFILE="${ARTIFACT_PROFILE}-gpu-direct"
    AGX_BUILD_ARG="$AGX_BUILD_ARG $MU_GPU_DIRECT_ARGS"
    MU_PROFILE_FORWARD_ARG='--mu-profile gpu-direct'
elif [ -n "$FIRMWARE" ]; then
    ARTIFACT_PROFILE="${ARTIFACT_PROFILE}-prebuilt-fd"
fi
[ "$LAUNCH_PLATFORM" = legacy ] || ARTIFACT_PROFILE="${ARTIFACT_PROFILE}-$LAUNCH_PLATFORM"
M1N1_MAKE_FLAGS=
[ "$BENCH_M1N1_FLAGS" = 0 ] || M1N1_MAKE_FLAGS=$BENCH_MAKE_FLAGS
if [ "$PROFILE" = release ] && { [ "$DISPLAY" != physical ] || [ "$DEBUG" != off ]; }; then
    echo "release profile is fixed to --display physical --debug off; use --debug-build for diagnostics" >&2
    exit 2
fi

CONTAINER_MODE=${STANDALONE_BUILD_CONTAINER:-auto}
SKIP_MU=${STANDALONE_SKIP_MU:-0}
MU_ONLY=${STANDALONE_BUILD_MU_ONLY:-0}
PRESERVE_COMPONENTS=${STANDALONE_PRESERVE_COMPONENTS:-0}
case "$PRESERVE_COMPONENTS" in
    0|1) ;;
    *)
        echo "STANDALONE_PRESERVE_COMPONENTS must be 0 or 1" >&2
        exit 2
        ;;
esac
if [ "$PRESERVE_COMPONENTS" = 1 ] && [ "$PROFILE" != debug ]; then
    echo "STANDALONE_PRESERVE_COMPONENTS=1 requires --debug-build" >&2
    exit 2
fi
USE_CONTAINER=0
case "$CONTAINER_MODE" in
    auto)
        if [ "$(uname -s)" = Darwin ] && [ "$(uname -m)" = arm64 ]; then
            USE_CONTAINER=1
        fi
        ;;
    always)
        USE_CONTAINER=1
        ;;
    never) ;;
    *)
        echo "STANDALONE_BUILD_CONTAINER must be auto, always, or never" >&2
        exit 2
        ;;
esac

if [ "$USE_CONTAINER" = 1 ] && [ "$CHECK_PYTHON" = 0 ] && [ "${STANDALONE_IN_CONTAINER:-0}" != 1 ] &&
    [ -z "$FIRMWARE" ]; then
    IMAGE=windows-on-m1-build:local
    if [ "$DRY_RUN" = 1 ]; then
        echo "docker build -t $IMAGE -f <repository-root>/Dockerfile.build <repository-root>"
        echo "docker run --rm -e STANDALONE_IN_CONTAINER=1 -e STANDALONE_BUILD_MU_ONLY=1 -e STANDALONE_PRESERVE_COMPONENTS=$PRESERVE_COMPONENTS -v <git-worktree-root>:/work -v <git-worktree-root>:<git-worktree-root> -w <container-repository-root> $IMAGE scripts/build-standalone.sh ${M1N1_RELEASE:+--release }--display $DISPLAY --debug $DEBUG $AGX_FORWARD_ARG$MU_PROFILE_FORWARD_ARG"
    else
        COMMON_DIR=$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir)
        MOUNT_ROOT=$(dirname "$COMMON_DIR")
        case "$ROOT" in
            "$MOUNT_ROOT") CONTAINER_ROOT=/work ;;
            "$MOUNT_ROOT"/*) CONTAINER_ROOT=/work${ROOT#"$MOUNT_ROOT"} ;;
            *)
                echo "repository root is outside Git worktree root: $ROOT" >&2
                exit 2
                ;;
        esac
        docker build -t "$IMAGE" -f "$ROOT/Dockerfile.build" "$ROOT"
        set -- "$CONTAINER_ROOT/scripts/build-standalone.sh"
        if [ "$BUILD_TARGET" = RELEASE ]; then
            set -- "$@" --release
        else
            set -- "$@" --debug-build
        fi
        set -- "$@" --display "$DISPLAY" --debug "$DEBUG"
        [ -z "$AGX_FORWARD_ARG" ] || set -- "$@" "$AGX_FORWARD_ARG"
        [ -z "$MU_PROFILE_FORWARD_ARG" ] || set -- "$@" --mu-profile "$MU_PROFILE"
        docker run --rm \
            -e GIT_CONFIG_COUNT=1 \
            -e GIT_CONFIG_KEY_0=safe.directory \
            -e GIT_CONFIG_VALUE_0=* \
            -e STANDALONE_IN_CONTAINER=1 \
            -e STANDALONE_BUILD_MU_ONLY=1 \
            -e STANDALONE_PRESERVE_COMPONENTS="$PRESERVE_COMPONENTS" \
            -v "$MOUNT_ROOT:/work" \
            -v "$MOUNT_ROOT:$MOUNT_ROOT" \
            -w "$CONTAINER_ROOT" \
            "$IMAGE" "$@"
        [ "$AGX_G2_PROFILE" = 0 ] || AGX_AML_VERIFIED=1
        SKIP_MU=1
    fi
fi

if [ "$(uname -s)" = Darwin ]; then
    RUSTUP_BIN=$(brew --prefix rustup 2>/dev/null)/bin
    [ ! -d "$RUSTUP_BIN" ] || PATH="$RUSTUP_BIN:$PATH"
    export PATH
fi

python_is_compatible() {
    command -v "$1" >/dev/null 2>&1 &&
        "$1" -c 'import sys; raise SystemExit(0 if (3, 10) <= sys.version_info[:2] < (3, 13) else 1)' \
            >/dev/null 2>&1
}

MU_PYTHON_SELECTED='<python3.10-through-3.12>'
if [ "$DRY_RUN" != 1 ] || [ "$CHECK_PYTHON" = 1 ]; then
    MU_PYTHON_SELECTED=
    if [ -n "${MU_PYTHON:-}" ]; then
        if ! python_is_compatible "$MU_PYTHON"; then
            echo "Mu build requires Python >=3.10 and <3.13; MU_PYTHON=$MU_PYTHON is incompatible" >&2
            exit 2
        fi
        MU_PYTHON_SELECTED=$MU_PYTHON
    else
        for candidate in python3.12 python3.11 python3.10 python3.9 /usr/bin/python3 python3; do
            if python_is_compatible "$candidate"; then
                MU_PYTHON_SELECTED=$(command -v "$candidate")
                break
            fi
        done
        if [ -z "$MU_PYTHON_SELECTED" ]; then
            echo "Mu build requires Python >=3.10 and <3.13; set MU_PYTHON to a compatible interpreter" >&2
            exit 2
        fi
    fi
fi

if [ "$CHECK_PYTHON" = 1 ]; then
    VERSION=$($MU_PYTHON_SELECTED -c 'import sys; print(".".join(map(str, sys.version_info[:3])))')
    echo "$MU_PYTHON_SELECTED $VERSION"
    exit 0
fi

if command -v nproc >/dev/null 2>&1; then
    JOBS=$(nproc)
else
    JOBS=$(sysctl -n hw.logicalcpu 2>/dev/null || echo 4)
fi

if [ "$PRESERVE_COMPONENTS" = 1 ]; then
    COMPONENT_SETUP='git -C mu submodule update --init --recursive
git -C m1n1_windows submodule update --init --recursive'
else
    COMPONENT_SETUP='git submodule update --init --recursive'
fi

if [ "$DRY_RUN" = 1 ] && [ -n "$M1N1_SOURCE" ]; then
    if [ -n "$FIRMWARE" ]; then
        echo "use prebuilt Mu firmware <firmware> (sha256 $FIRMWARE_SHA256); no Mu build"
    else
        echo "git submodule update --init --recursive mu"
        echo ".build/mu-venv/bin/stuart_build -c Platform/MacBookAirMid2020Pkg/PlatformBuild.py TOOL_CHAIN_TAG=CLANGPDB TARGET=$BUILD_TARGET BLD_*_AIC_BUILD=FALSE $AGX_BUILD_ARG"
    fi
    cat <<EOF
git -C <m1n1-source> archive <m1n1-commit> into .build/m1n1-source/<commit>/m1n1, rust-fatfs at its gitlink commit, <m1n1-drivers>/apple-agx/shared into .build/m1n1-source/<commit>/drivers
make -j$JOBS ${M1N1_RELEASE:+RELEASE=1 }$M1N1_DIAG [TOOLCHAIN=<M1N1_TOOLCHAIN> LLDDIR=<M1N1_LLDDIR>] $M1N1_MAKE_FLAGS EXTRA_CFLAGS=-DM1N1_STAGE0 -> m1n1-stage0.bin
make -j$JOBS ${M1N1_RELEASE:+RELEASE=1 }$M1N1_DIAG [TOOLCHAIN=<M1N1_TOOLCHAIN> LLDDIR=<M1N1_LLDDIR>] $M1N1_MAKE_FLAGS EXTRA_CFLAGS=-DM1N1_STAGE1 -> m1n1-stage1.bin
make -j$JOBS ${M1N1_RELEASE:+RELEASE=1 }$M1N1_DIAG [TOOLCHAIN=<M1N1_TOOLCHAIN> LLDDIR=<M1N1_LLDDIR>] $M1N1_MAKE_FLAGS -> m1n1.macho
m1n1 host tests one by one; known failures: $M1N1_KNOWN_HOST_TEST_FAILURES
python3 tools/pack_boot.py ... --output dist/j313/$ARTIFACT_PROFILE/boot.bin --display $DISPLAY --debug $DEBUG --platform $LAUNCH_PLATFORM
python3 tools/boot_flags.py set agx-off dist/j313/$ARTIFACT_PROFILE/boot.bin --output dist/j313/$ARTIFACT_PROFILE/boot-safe.bin
python3 tools/standalone_build_info.py write --output dist/j313/$ARTIFACT_PROFILE/m1n1-build-info.json
python3 tools/artifact_manifest.py create --m1n1-source-commit <commit> --m1n1-build-tag <tag> ... boot.bin boot-safe.bin m1n1-stage0.bin m1n1-stage1.bin m1n1.macho J313_EFI.fd m1n1-build-info.json
publish complete profile atomically to dist/j313/$ARTIFACT_PROFILE
EOF
    exit 0
fi

if [ "$DRY_RUN" = 1 ]; then
    cat <<EOF
cd <repository-root>
$COMPONENT_SETUP
$MU_PYTHON_SELECTED -m venv .build/mu-venv
.build/mu-venv/bin/stuart_setup -c Platform/MacBookAirMid2020Pkg/PlatformBuild.py TOOL_CHAIN_TAG=CLANGPDB
.build/mu-venv/bin/stuart_update -c Platform/MacBookAirMid2020Pkg/PlatformBuild.py TOOL_CHAIN_TAG=CLANGPDB
.build/mu-venv/bin/stuart_build -c Platform/MacBookAirMid2020Pkg/PlatformBuild.py TOOL_CHAIN_TAG=CLANGPDB TARGET=$BUILD_TARGET BLD_*_AIC_BUILD=FALSE $AGX_BUILD_ARG
[ "$AGX_G2_PROFILE" = 0 ] || copy J313AppleAgxSsdt.aml to a temporary directory, run iasl -d J313AppleAgxSsdt.aml, then verify J313AppleAgxSsdt.dsl with tools/verify_j313_agx_g2_aml.py
mkdir -p dist/j313/$ARTIFACT_PROFILE
create temporary sibling for dist/j313/$ARTIFACT_PROFILE
make -C m1n1_windows clean
make -C m1n1_windows -j$JOBS ${M1N1_RELEASE:+RELEASE=1} $M1N1_DIAG EXTRA_CFLAGS=-DM1N1_STAGE0
copy m1n1_windows/build/m1n1.bin to dist/j313/$ARTIFACT_PROFILE/m1n1-stage0.bin
make -C m1n1_windows clean
make -C m1n1_windows -j$JOBS ${M1N1_RELEASE:+RELEASE=1} $M1N1_DIAG EXTRA_CFLAGS=-DM1N1_STAGE1
copy m1n1_windows/build/m1n1.bin to dist/j313/$ARTIFACT_PROFILE/m1n1-stage1.bin
make -C m1n1_windows clean
build plain chainload m1n1.macho
make -C m1n1_windows -j$JOBS ${M1N1_RELEASE:+RELEASE=1} $M1N1_DIAG
copy plain m1n1.macho to dist/j313/$ARTIFACT_PROFILE/m1n1.macho
python3 tools/generate_guest_layout.py --check
python3 tools/pack_boot.py --stage0-m1n1 dist/j313/$ARTIFACT_PROFILE/m1n1-stage0.bin --stage1-m1n1 dist/j313/$ARTIFACT_PROFILE/m1n1-stage1.bin --firmware mu/Build/MacBookAirMid2020-AARCH64/${BUILD_TARGET}_CLANGPDB/FV/J313MACBOOKAIRMID2020_EFI.fd --layout config/j313-guest-layout.json --output dist/j313/$ARTIFACT_PROFILE/boot.bin --display $DISPLAY --debug $DEBUG --source-commit <m1n1-source-commit> --compiler <compiler-identity>
PYTHONPATH=. python3 -c 'from pathlib import Path; from bootstrap_image import parse_bootstrap; from standalone_image import parse_image; outer, inner = parse_bootstrap(Path("dist/j313/$ARTIFACT_PROFILE/boot.bin").read_bytes()); nested, firmware = parse_image(inner); assert outer.flags == nested.flags; print("validated outer parse_bootstrap and nested parse_image")'
copy m1n1.macho and J313_EFI.fd to dist/j313/$ARTIFACT_PROFILE
write dist/j313/$ARTIFACT_PROFILE/SHA256SUMS and dist/j313/$ARTIFACT_PROFILE/MANIFEST.json
python3 tools/artifact_manifest.py create ${MANIFEST_DIRTY:+--allow-dirty }$AGX_CAPABILITY_ARG --root <repository-root> --directory dist/j313/$ARTIFACT_PROFILE --profile $PROFILE
publish complete profile atomically to dist/j313/$ARTIFACT_PROFILE
EOF
    exit 0
fi

cd "$ROOT"
if [ -n "$M1N1_SOURCE" ]; then
    # The m1n1 stages come from --m1n1-source; only a Mu build needs the mu tree.
    [ -n "$FIRMWARE" ] || [ "$SKIP_MU" = 1 ] || git submodule update --init --recursive mu
elif [ "$PRESERVE_COMPONENTS" = 1 ]; then
    git -C mu submodule update --init --recursive
    git -C m1n1_windows submodule update --init --recursive
else
    git submodule update --init --recursive
fi

if [ -n "$M1N1_SOURCE" ]; then
    M1N1_SOURCE_COMMIT=$(git -C "$M1N1_SOURCE" rev-parse --verify "$M1N1_SOURCE_REV^{commit}")
else
    M1N1_SOURCE_COMMIT=$(git -C "$ROOT/m1n1_windows" rev-parse HEAD)
fi
# M1N1_TOOLCHAIN/M1N1_LLDDIR pin the compiler like the bench recipe
# (TOOLCHAIN=/opt/homebrew/Cellar/llvm/22.1.8/bin/ LLDDIR=<lld 22.1.8>/).
M1N1_TOOLCHAIN_ARGS=
if [ -n "${M1N1_TOOLCHAIN:-}" ]; then
    M1N1_TOOLCHAIN_ARGS="TOOLCHAIN=$M1N1_TOOLCHAIN"
    [ -z "${M1N1_LLDDIR:-}" ] || M1N1_TOOLCHAIN_ARGS="$M1N1_TOOLCHAIN_ARGS LLDDIR=$M1N1_LLDDIR"
fi
if [ "$(uname -s)" = Darwin ]; then
    M1N1_CLANG="${M1N1_TOOLCHAIN:-$(brew --prefix llvm)/bin/}clang"
    M1N1_COMPILER=$("$M1N1_CLANG" --version | sed -n '1p')
    if [ "$M1N1_COMPILER" != "$VALIDATED_DARWIN_CLANG" ]; then
        if [ "$BUILD_TARGET" = RELEASE ] || [ "${ALLOW_UNVALIDATED_CLANG:-0}" != 1 ]; then
            echo "m1n1 requires $VALIDATED_DARWIN_CLANG; found: $M1N1_COMPILER" >&2
            exit 2
        fi
        echo "WARNING: unvalidated development compiler: $M1N1_COMPILER" >&2
    fi
else
    M1N1_CLANG=clang
    M1N1_COMPILER=$(clang --version 2>/dev/null | sed -n '1p' || true)
fi
[ -n "$M1N1_COMPILER" ] || M1N1_COMPILER=unknown

if [ -n "$FIRMWARE" ]; then
    FIRMWARE_ACTUAL=$(shasum -a 256 "$FIRMWARE" | cut -d ' ' -f 1)
    if [ "$FIRMWARE_ACTUAL" != "$FIRMWARE_SHA256" ]; then
        echo "firmware hash mismatch: $FIRMWARE_ACTUAL != $FIRMWARE_SHA256" >&2
        exit 2
    fi
    SKIP_MU=1
fi

if [ "$SKIP_MU" != 1 ]; then
    VENV="$ROOT/.build/mu-venv"
    if [ ! -x "$VENV/bin/python" ] || ! python_is_compatible "$VENV/bin/python"; then
        "$MU_PYTHON_SELECTED" -m venv --clear "$VENV"
    fi
    "$VENV/bin/pip" install -q --upgrade pip
    "$VENV/bin/pip" install -q -r "$ROOT/mu/pip-requirements.txt"
    "$VENV/bin/pip" install -q "setuptools<81" wheel

    PLATFORM=Platform/MacBookAirMid2020Pkg/PlatformBuild.py
    (
        cd "$ROOT/mu"
        "$VENV/bin/stuart_setup" -c "$PLATFORM" TOOL_CHAIN_TAG=CLANGPDB
        rm -f MU_BASECORE/BaseTools/Bin/nasm_ext_dep.yaml \
            MU_BASECORE/BaseTools/Bin/iasl_ext_dep.yaml \
            MU_BASECORE/.pytool/Plugin/UncrustifyCheck/uncrustify_ext_dep.yaml
        "$VENV/bin/stuart_update" -c "$PLATFORM" TOOL_CHAIN_TAG=CLANGPDB
        # AGX_BUILD_ARG holds several BLD_*_ defines; split it without globbing.
        set -f
        # shellcheck disable=SC2086
        "$VENV/bin/stuart_build" -c "$PLATFORM" TOOL_CHAIN_TAG=CLANGPDB \
            "TARGET=$BUILD_TARGET" 'BLD_*_AIC_BUILD=FALSE' $AGX_BUILD_ARG
        set +f
    )
fi

# EDK2's second Trim pass silently discards C-preprocessor include bodies from
# ASL.  Gate the compiled table itself so a firmware image can never be
# published after losing the generated APPL0001 resource contract.
if [ "$AGX_G2_PROFILE" = 1 ]; then
    DSDT_AML="$ROOT/mu/Build/MacBookAirMid2020-AARCH64/${BUILD_TARGET}_CLANGPDB/AARCH64/MacBookAirMid2020Pkg/AcpiTables/DeviceAcpiTablesG2/OUTPUT/DSDT.aml"
elif [ "$MU_PROFILE" = gpu-direct ]; then
    # MacBookAirMid2020.fdf: ANS_NATIVE + ANS_DIRECT + AGX_ABI_ADMISSION.
    DSDT_AML="$ROOT/mu/Build/MacBookAirMid2020-AARCH64/${BUILD_TARGET}_CLANGPDB/AARCH64/MacBookAirMid2020Pkg/AcpiTables/DeviceAcpiTablesAgxAbiAdmissionAnsDirect/OUTPUT/DSDT.aml"
else
    DSDT_AML="$ROOT/mu/Build/MacBookAirMid2020-AARCH64/${BUILD_TARGET}_CLANGPDB/AARCH64/MacBookAirMid2020Pkg/AcpiTables/DeviceAcpiTables/OUTPUT/DSDT.aml"
fi
# A pinned prebuilt firmware has no build tree here; its hash is the gate.
[ -n "$FIRMWARE" ] || python3 "$ROOT/tools/verify_apple_input_acpi_aml.py" "$DSDT_AML"
if [ "$AGX_G2_PROFILE" = 1 ] && [ "$AGX_AML_VERIFIED" != 1 ]; then
    AGX_SSDT_AML="$ROOT/mu/Build/MacBookAirMid2020-AARCH64/${BUILD_TARGET}_CLANGPDB/AARCH64/MacBookAirMid2020Pkg/AcpiTables/DeviceAcpiTablesG2/OUTPUT/J313AppleAgxSsdt.aml"
    (
        AGX_VERIFY_DIR=$(mktemp -d)
        trap 'rm -rf "$AGX_VERIFY_DIR"' EXIT HUP INT TERM
        cp "$AGX_SSDT_AML" "$AGX_VERIFY_DIR/J313AppleAgxSsdt.aml"
        cd "$AGX_VERIFY_DIR"
        iasl -d J313AppleAgxSsdt.aml >/dev/null
        python3 "$ROOT/tools/verify_j313_agx_g2_aml.py" \
            "$AGX_VERIFY_DIR/J313AppleAgxSsdt.dsl"
    )
fi

[ "$MU_ONLY" != 1 ] || exit 0

PROFILE_PARENT="$ROOT/dist/j313"
FINAL_DIST="$PROFILE_PARENT/$ARTIFACT_PROFILE"
mkdir -p "$PROFILE_PARENT"
DIST=$(mktemp -d "$PROFILE_PARENT/.${ARTIFACT_PROFILE}.new.XXXXXX")
cleanup_staging() {
    [ ! -d "$DIST" ] || rm -rf "$DIST"
}
trap cleanup_staging EXIT HUP INT TERM

build_m1n1_from_source() {
    # Launch-profile bits this m1n1 commit understands (src/hv_autonomous_manifest.h).
    MANIFEST_HEADER=$(git -C "$M1N1_SOURCE" show "$M1N1_SOURCE_COMMIT:src/hv_autonomous_manifest.h")
    M1N1_HAS_AGX_OFF=0
    case "$MANIFEST_HEADER" in *"#define HV_AUTONOMOUS_AGX_OFF "*) M1N1_HAS_AGX_OFF=1 ;; esac
    case "$MANIFEST_HEADER" in
        *"#define HV_AUTONOMOUS_PLATFORM_PRODUCTION "*) ;;
        *)
            if [ "$LAUNCH_PLATFORM" = production ]; then
                echo "m1n1 $M1N1_SOURCE_COMMIT has no HV_AUTONOMOUS_PLATFORM_PRODUCTION" >&2
                exit 2
            fi
            ;;
    esac
    STAGING="$ROOT/.build/m1n1-source/$M1N1_SOURCE_COMMIT"
    rm -rf "$STAGING"
    mkdir -p "$STAGING/m1n1" "$STAGING/drivers/apple-agx"
    git -C "$M1N1_SOURCE" archive "$M1N1_SOURCE_COMMIT" | tar -x -C "$STAGING/m1n1"
    FATFS_COMMIT=$(git -C "$M1N1_SOURCE" ls-tree "$M1N1_SOURCE_COMMIT" rust/vendor/rust-fatfs | awk '{print $3}')
    FATFS_GIT=
    for candidate in ${M1N1_FATFS_GIT_DIR:-} \
        "$(git -C "$M1N1_SOURCE" rev-parse --path-format=absolute --git-common-dir)/modules/rust/vendor/rust-fatfs" \
        "$(git -C "$ROOT" rev-parse --path-format=absolute --git-common-dir)/modules/m1n1_windows/modules/rust/vendor/rust-fatfs"; do
        if [ -n "$FATFS_COMMIT" ] && git --git-dir="$candidate" cat-file -e "$FATFS_COMMIT^{commit}" 2>/dev/null; then
            FATFS_GIT=$candidate
            break
        fi
    done
    if [ -z "$FATFS_GIT" ]; then
        echo "rust-fatfs $FATFS_COMMIT not found in a local repository; set M1N1_FATFS_GIT_DIR" >&2
        exit 2
    fi
    git --git-dir="$FATFS_GIT" archive "$FATFS_COMMIT" | tar -x -C "$STAGING/m1n1/rust/vendor/rust-fatfs"
    cp -R "${M1N1_DRIVERS:-$ROOT/drivers}/apple-agx/shared" "$STAGING/drivers/apple-agx/shared"
    M1N1_BUILD_TAG=${M1N1_VERSION_TAG_REQUEST:-$(printf '%s' "$M1N1_SOURCE_COMMIT" | cut -c1-12)}
    (
        cd "$STAGING/m1n1"
        export M1N1_VERSION_TAG="$M1N1_BUILD_TAG"
        [ "$M1N1_BUILD_TAG" != unknown ] || unset M1N1_VERSION_TAG
        for stage in STAGE0 STAGE1 PLAIN; do
            make clean
            stage_cflags=
            [ "$stage" = PLAIN ] || stage_cflags="EXTRA_CFLAGS=-DM1N1_$stage"
            # shellcheck disable=SC2086
            make -j"$JOBS" ${M1N1_RELEASE:+RELEASE=1} $M1N1_DIAG $M1N1_TOOLCHAIN_ARGS \
                $M1N1_MAKE_FLAGS $stage_cflags
            case "$stage" in
                STAGE0) cp build/m1n1.bin "$DIST/m1n1-stage0.bin" ;;
                STAGE1) cp build/m1n1.bin "$DIST/m1n1-stage1.bin" ;;
                PLAIN) cp build/m1n1.macho "$DIST/m1n1.macho" ;;
            esac
        done
        unexpected=
        for test in $(sed -n '/^all_tests="/,/^"/p' tests/run_host_tests.sh | grep -v '"'); do
            if ! ./tests/run_host_tests.sh "$test" >/dev/null 2>&1; then
                case " $M1N1_KNOWN_HOST_TEST_FAILURES " in
                    *" $test "*) echo "m1n1 host test $test: known failure" ;;
                    *) unexpected="$unexpected $test" ;;
                esac
            fi
        done
        if [ -n "$unexpected" ]; then
            echo "m1n1 host tests failed:$unexpected" >&2
            exit 1
        fi
    )
}

if [ -n "$M1N1_SOURCE" ]; then
    build_m1n1_from_source
else
(
    cd "$ROOT/m1n1_windows"
    make clean
    if [ -n "$M1N1_RELEASE" ]; then
        make -j"$JOBS" RELEASE=1 EXTRA_CFLAGS=-DM1N1_STAGE0
    else
        make -j"$JOBS" $M1N1_DIAG EXTRA_CFLAGS=-DM1N1_STAGE0
    fi
    cp build/m1n1.bin "$DIST/m1n1-stage0.bin"

    make clean
    if [ -n "$M1N1_RELEASE" ]; then
        make -j"$JOBS" RELEASE=1 EXTRA_CFLAGS=-DM1N1_STAGE1
    else
        make -j"$JOBS" $M1N1_DIAG EXTRA_CFLAGS=-DM1N1_STAGE1
    fi
    cp build/m1n1.bin "$DIST/m1n1-stage1.bin"

    # The stage1 Mach-O is not a chainload image.  Build the assisted-launch
    # artifact separately so the host can never accidentally chainload a
    # binary compiled with M1N1_STAGE1 semantics.
    make clean
    if [ -n "$M1N1_RELEASE" ]; then
        make -j"$JOBS" RELEASE=1
    else
        make -j"$JOBS" $M1N1_DIAG
    fi
    cp build/m1n1.macho "$DIST/m1n1.macho"
    ./tests/run_host_tests.sh
)
fi

python3 "$ROOT/tools/generate_guest_layout.py" --check

FD=${FIRMWARE:-"$ROOT/mu/Build/MacBookAirMid2020-AARCH64/${BUILD_TARGET}_CLANGPDB/FV/J313MACBOOKAIRMID2020_EFI.fd"}
PLATFORM_ARG=
[ -z "$M1N1_SOURCE" ] || PLATFORM_ARG="--platform $LAUNCH_PLATFORM"
python3 "$ROOT/tools/pack_boot.py" \
    --stage0-m1n1 "$DIST/m1n1-stage0.bin" \
    --stage1-m1n1 "$DIST/m1n1-stage1.bin" \
    --firmware "$FD" \
    --layout "$ROOT/config/j313-guest-layout.json" \
    --output "$DIST/boot.bin" \
    --display "$DISPLAY" \
    --debug "$DEBUG" \
    $PLATFORM_ARG \
    --source-commit "$M1N1_SOURCE_COMMIT" \
    --compiler "$M1N1_COMPILER"
PYTHONPATH="$ROOT" python3 -c \
    'from pathlib import Path; import sys; from bootstrap_image import parse_bootstrap; from standalone_image import parse_image; outer, inner = parse_bootstrap(Path(sys.argv[1]).read_bytes()); nested, firmware = parse_image(inner); assert outer.flags == nested.flags; print(f"Validated outer flags={outer.flags:#x}, nested flags={nested.flags:#x}, firmware={len(firmware)} bytes")' \
    "$DIST/boot.bin"
cp "$FD" "$DIST/J313_EFI.fd"
EXTRA_ARTIFACTS=
MANIFEST_M1N1_ARGS=
if [ -n "$M1N1_SOURCE" ]; then
    # The safe image: same binaries, HV_AUTONOMOUS_AGX_OFF set (LADM=0).  An
    # m1n1 without the bit would refuse it at BOOTSTRAP_VALIDATE: no safe image.
    if [ "$M1N1_HAS_AGX_OFF" = 1 ]; then
        python3 "$ROOT/tools/boot_flags.py" set agx-off "$DIST/boot.bin" --output "$DIST/boot-safe.bin"
        EXTRA_ARTIFACTS="boot-safe.bin"
        SAFE_ARTIFACT_ARG="--artifact boot-safe.bin=$DIST/boot-safe.bin"
    else
        echo "m1n1 $M1N1_SOURCE_COMMIT has no HV_AUTONOMOUS_AGX_OFF; no boot-safe.bin"
        SAFE_ARTIFACT_ARG=
    fi
    M1N1_LINKER=$("${M1N1_LLDDIR:-$(dirname "$M1N1_CLANG")/}ld.lld" --version 2>/dev/null | sed -n '1p' || true)
    [ -n "$M1N1_LINKER" ] || M1N1_LINKER=unknown
    LAUNCH_FLAGS=$(PYTHONPATH="$ROOT" python3 -c 'from pathlib import Path; import sys; from bootstrap_image import parse_bootstrap; print(hex(parse_bootstrap(Path(sys.argv[1]).read_bytes())[0].flags))' "$DIST/boot.bin")
    set --
    for flag in $M1N1_MAKE_FLAGS; do
        set -- "$@" --make-flag "$flag"
    done
    if [ -n "$FIRMWARE" ]; then
        set -- "$@" --firmware-sha256 "$FIRMWARE_SHA256"
    fi
    python3 "$ROOT/tools/standalone_build_info.py" write \
        --output "$DIST/m1n1-build-info.json" \
        --m1n1-commit "$M1N1_SOURCE_COMMIT" --m1n1-version-tag "$M1N1_BUILD_TAG" \
        --compiler "$M1N1_COMPILER" \
        --linker "$M1N1_LINKER" \
        --fatfs-commit "$FATFS_COMMIT" --drivers "$STAGING/drivers/apple-agx/shared" \
        --launch-flags "$LAUNCH_FLAGS" --mu-profile "$MU_PROFILE" \
        --artifact "boot.bin=$DIST/boot.bin" $SAFE_ARTIFACT_ARG \
        --artifact "m1n1-stage0.bin=$DIST/m1n1-stage0.bin" \
        --artifact "m1n1-stage1.bin=$DIST/m1n1-stage1.bin" \
        --artifact "m1n1.macho=$DIST/m1n1.macho" --artifact "J313_EFI.fd=$DIST/J313_EFI.fd" \
        "$@"
    EXTRA_ARTIFACTS="$EXTRA_ARTIFACTS m1n1-build-info.json"
    MANIFEST_M1N1_ARGS="--m1n1-source-commit $M1N1_SOURCE_COMMIT --m1n1-build-tag $M1N1_BUILD_TAG"
    [ -z "$FIRMWARE" ] || MANIFEST_M1N1_ARGS="$MANIFEST_M1N1_ARGS --prebuilt-firmware-sha256 $FIRMWARE_SHA256"
fi

if [ "$PROFILE" = release ]; then
    python3 "$ROOT/tools/check_release_binary.py" "$DIST/m1n1.macho"
fi

(
    cd "$DIST"
    if command -v sha256sum >/dev/null 2>&1; then
        # shellcheck disable=SC2086
        sha256sum boot.bin m1n1-stage0.bin m1n1-stage1.bin m1n1.macho J313_EFI.fd $EXTRA_ARTIFACTS >SHA256SUMS
    else
        # shellcheck disable=SC2086
        shasum -a 256 boot.bin m1n1-stage0.bin m1n1-stage1.bin m1n1.macho J313_EFI.fd $EXTRA_ARTIFACTS >SHA256SUMS
    fi
)
# shellcheck disable=SC2086
python3 "$ROOT/tools/artifact_manifest.py" create $MANIFEST_DIRTY $AGX_CAPABILITY_ARG \
    $MANIFEST_M1N1_ARGS \
    --root "$ROOT" --directory "$DIST" --profile "$PROFILE" \
    --display "$DISPLAY" --debug "$DEBUG" --compiler "$M1N1_COMPILER" \
    boot.bin m1n1-stage0.bin m1n1-stage1.bin m1n1.macho J313_EFI.fd $EXTRA_ARTIFACTS

BACKUP="$PROFILE_PARENT/.${PROFILE}.old.$$"
if [ -e "$FINAL_DIST" ]; then
    mv "$FINAL_DIST" "$BACKUP"
fi
if mv "$DIST" "$FINAL_DIST"; then
    DIST=
    [ ! -e "$BACKUP" ] || rm -rf "$BACKUP"
else
    [ ! -e "$BACKUP" ] || mv "$BACKUP" "$FINAL_DIST"
    exit 1
fi
trap - EXIT HUP INT TERM
echo "Standalone artifacts: $FINAL_DIST"
