#!/usr/bin/env bash
#
# Push hand-pointer-probe to a CV10 device, capture a raw stereo session, pull
# it back and validate it locally.
#
# The probe links libc++_shared.so (ANDROID_STL=c++_shared) and carries no
# RUNPATH, so LD_LIBRARY_PATH has to be set explicitly on the device.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$ROOT/.." && pwd)"
BUILD="${BUILD:-$REPO/build/hand-pointer-android}"
ADB="${ADB:-adb}"
REMOTE_DIR="${REMOTE_DIR:-/data/local/tmp/hand-pointer}"
PULL_DIR="${PULL_DIR:-$REPO/captures}"

FRAMES=200
NAME="session-$(date +%Y%m%d-%H%M%S)"
DEVICE="/dev/video2"
DRY_RUN=0
SKIP_BUILD=0
PUSH_ONLY=0
USE_SU="${USE_SU:-0}"

usage() {
    cat <<EOF
usage: $(basename "$0") [options]

  --frames N     frames to capture (default 200, about 4.4s at 45 fps)
  --name NAME    session name (default session-<timestamp>)
  --device PATH  V4L2 node on the device (default /dev/video2)
  --out DIR      local directory for the pulled dataset (default $PULL_DIR)
  --su           run the probe through su -c (needed when /dev/video* is 0660)
  --skip-build   reuse the existing probe binary
  --push-only    push probe and its native libraries, then exit (no capture)
  --dry-run      print the commands instead of touching the device
  -h, --help     show this message
EOF
}

while (( $# > 0 )); do
    case "$1" in
        --frames)     FRAMES="${2:?--frames needs a value}"; shift 2 ;;
        --name)       NAME="${2:?--name needs a value}"; shift 2 ;;
        --device)     DEVICE="${2:?--device needs a value}"; shift 2 ;;
        --out)        PULL_DIR="${2:?--out needs a value}"; shift 2 ;;
        --su)         USE_SU=1; shift ;;
        --skip-build) SKIP_BUILD=1; shift ;;
        --push-only)  PUSH_ONLY=1; shift ;;
        --dry-run)    DRY_RUN=1; shift ;;
        -h|--help)    usage; exit 0 ;;
        *)            printf 'unknown option: %s\n\n' "$1" >&2; usage >&2; exit 2 ;;
    esac
done

run() {
    if (( DRY_RUN )); then
        printf '+ %s\n' "$*"
    else
        "$@"
    fi
}

shell_() {
    if (( DRY_RUN )); then
        printf '+ adb shell %s\n' "$1"
    else
        "$ADB" shell "$1"
    fi
}

probe_on_device() {
    # $1: probe arguments
    local command="LD_LIBRARY_PATH=$REMOTE_DIR $REMOTE_DIR/hand-pointer-probe $1"
    if (( USE_SU )); then
        shell_ "su -c '$command'"
    else
        shell_ "$command"
    fi
}

# --- toolchain ------------------------------------------------------------
if (( ! SKIP_BUILD )); then
    if [[ ! -f "$BUILD/CMakeCache.txt" ]]; then
        printf 'missing Android build tree: %s\n' "$BUILD" >&2
        printf 'configure it first, see docs/android-capture-runbook.md\n' >&2
        exit 1
    fi
    run cmake --build "$BUILD" -j 8
fi

PROBE="$BUILD/hand-pointer-probe"
if [[ ! -x "$PROBE" ]]; then
    printf 'missing probe binary: %s\n' "$PROBE" >&2
    exit 1
fi

# The cache records the type as FILEPATH on a first configure but keeps it
# UNINITIALIZED when -D overwrites an existing entry, so match any type.
TOOLCHAIN="$(sed -n 's/^CMAKE_TOOLCHAIN_FILE:[A-Z_]*=//p' "$BUILD/CMakeCache.txt" | head -1)"
if [[ -z "$TOOLCHAIN" ]]; then
    printf 'cannot read CMAKE_TOOLCHAIN_FILE from %s/CMakeCache.txt\n' "$BUILD" >&2
    exit 1
fi
NDK="$(cd "$(dirname "$TOOLCHAIN")/../.." && pwd)"
STL_LIB="$(find "$NDK/toolchains/llvm/prebuilt" -name libc++_shared.so \
    -path '*aarch64-linux-android*' 2>/dev/null | head -1)"
if [[ -z "$STL_LIB" ]]; then
    printf 'cannot find libc++_shared.so under %s\n' "$NDK" >&2
    printf 'the NDK may have been unpacked into a temporary directory and pruned\n' >&2
    exit 1
fi

printf 'probe:  %s\n' "$PROBE"
printf 'ndk:    %s\n' "$NDK"
printf 'device: %s\n' "$DEVICE"

# --- preflight ------------------------------------------------------------
if (( ! DRY_RUN )); then
    state="$("$ADB" get-state 2>/dev/null || true)"
    if [[ "$state" != "device" ]]; then
        "$ADB" devices -l
        printf '\nADB is not ready. Re-allow wireless debugging on the phone.\n' >&2
        exit 1
    fi
fi

shell_ "mkdir -p $REMOTE_DIR"
run "$ADB" push "$PROBE" "$REMOTE_DIR/"
run "$ADB" push "$STL_LIB" "$REMOTE_DIR/"
# The probe's DT_NEEDED names hvr_mediapipe_hand_backend.so, and that library
# in turn needs libopencv_java4.so. Pushing the current pair alongside the
# binary keeps a rebuilt probe from failing at exec against a stale device
# copy (missing symbols / mismatched OpenCV). Missing files are tolerated:
# capture itself never calls the backend, and an older device setup may rely
# on whatever is already there.
BACKEND_SO="${MEDIAPIPE_BACKEND_SO:-$REPO/hand-pointer/third_party/mediapipe-src/bazel-bin/hvr_backend/hvr_mediapipe_hand_backend.so}"
OPENCV_SO="${ANDROID_OPENCV_SO:-$REPO/hand-pointer/third_party/mediapipe-src/bazel-out/arm64-v8a-opt/bin/_solib_arm64-v8a/_U@android_Uopencv_S_S_Clibopencv_Uarm64-v8a___Usdk_Snative_Slibs_Sarm64-v8a/libopencv_java4.so}"
if [[ -r "$BACKEND_SO" ]]; then
    run "$ADB" push "$BACKEND_SO" "$REMOTE_DIR/"
fi
if [[ -r "$OPENCV_SO" ]]; then
    run "$ADB" push "$OPENCV_SO" "$REMOTE_DIR/"
fi
shell_ "chmod 755 $REMOTE_DIR/hand-pointer-probe"

if (( PUSH_ONLY )); then
    printf 'pushed %s -> %s (probe, libc++_shared, backend, opencv when present)\n' \
        "$PROBE" "$REMOTE_DIR"
    exit 0
fi

# These four lines are the only way to tell a permission problem from a
# wrong-node problem, so always keep them in the log.
shell_ "id"
shell_ "getenforce 2>/dev/null || true"
shell_ "ls -lZ /dev/video* 2>&1 || true"
shell_ "df -h /data/local/tmp | tail -1"

if (( ! USE_SU )); then
    printf 'hint: crw-rw---- (0660) nodes need root, rerun with --su\n'
fi

# --- capture --------------------------------------------------------------
DATASET="$REMOTE_DIR/$NAME.hvrds"
printf '\ncapture %s frames from %s\n' "$FRAMES" "$DEVICE"
probe_on_device "capture $FRAMES $DATASET $DEVICE"

# Read the dataset back on the device first: if the exposure split looks wrong
# there is no point in pulling a few hundred megabytes over Wi-Fi ADB.
printf '\ninspect on device\n'
probe_on_device "inspect $DATASET"

# --- pull and validate ----------------------------------------------------
run mkdir -p "$PULL_DIR"
run "$ADB" pull "$DATASET" "$PULL_DIR/$NAME.hvrds"

printf '\nvalidate %s\n' "$PULL_DIR/$NAME.hvrds"
run python3 "$ROOT/tools/cv10_dataset.py" validate \
    --dataset "$PULL_DIR/$NAME.hvrds"

cat <<EOF

session:  $PULL_DIR/$NAME.hvrds
frames:   $FRAMES  (~$(awk "BEGIN{printf \"%.0f\", $FRAMES * 615720 / 1048576}") MiB)

what to look at next:
  bright_ratio   should sit near 0.33 (15 Hz bright out of 45 Hz delivered)
  exposure_us    bright frames ~21 ms, IR flash frames ~121 us
  bright_gap_p50 the bright cadence; ~66.7 ms (15 Hz) on a healthy link
  dropped_bright_frames  nonzero means slots were lost, recapture
  dark_gap_max   only this one flags a stalled link; interval_max sits at
                 ~43 ms simply because a bright frame's 21 ms exposure plus
                 read-out delays the dark frame that follows it
EOF
