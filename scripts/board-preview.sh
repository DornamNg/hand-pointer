#!/usr/bin/env bash
# Live preview of what the glasses actually see, so a board can be aimed
# without guessing. Starts a tiny web server and refreshes two PNGs.
#
#   ./scripts/board-preview.sh                 # node /dev/video2, port 8765
#   ./scripts/board-preview.sh --device /dev/video3 --port 8770
#   ./scripts/board-preview.sh --push          # re-push a rebuilt probe
#
# Ctrl-C stops both the loop and the server.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
OUT="${OUT:-$ROOT/../captures/live}"
PORT="${PORT:-8765}"
DEVICE="/dev/video2"
FRAMES=4
REMOTE_DIR="${REMOTE_DIR:-/data/local/tmp/hand-pointer}"
ADB="${ADB:-adb}"
USE_SU=1
FORCE_PUSH=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --device) DEVICE="${2:?--device needs a value}"; shift 2 ;;
        --port)   PORT="${2:?--port needs a value}"; shift 2 ;;
        --out)    OUT="${2:?--out needs a value}"; shift 2 ;;
        --frames) FRAMES="${2:?--frames needs a value}"; shift 2 ;;
        --no-su)  USE_SU=0; shift ;;
        --push)   FORCE_PUSH=1; shift ;;
        -h|--help)
            sed -n '2,9p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
            exit 0 ;;
        *) printf 'unknown option: %s\n' "$1" >&2; exit 2 ;;
    esac
done

if ! command -v "$ADB" >/dev/null; then
    printf 'adb not found in PATH\n' >&2
    exit 2
fi
if [[ -z "$("$ADB" devices | sed -n '2p')" ]]; then
    printf 'no device attached; run adb devices\n' >&2
    exit 2
fi

if [[ "$FORCE_PUSH" -eq 1 ]] || \
   ! "$ADB" shell "test -x $REMOTE_DIR/hand-pointer-probe" >/dev/null 2>&1; then
    printf 'pushing the probe to %s\n' "$REMOTE_DIR"
    BUILD="$ROOT/../build/hand-pointer-android"
    if [[ ! -x "$BUILD/hand-pointer-probe" ]]; then
        printf 'no Android build at %s; run scripts/android-capture.sh first\n' \
            "$BUILD" >&2
        exit 2
    fi
    STL_LIB="$(find "${ANDROID_NDK_HOME:-/private/tmp/android-ndk-r27d/android-ndk-r27d}" \
        -name 'libc++_shared.so' -path '*aarch64*' 2>/dev/null | head -1)"
    "$ADB" shell "mkdir -p $REMOTE_DIR" >/dev/null
    "$ADB" push "$BUILD/hand-pointer-probe" "$REMOTE_DIR/" >/dev/null
    if [[ -n "$STL_LIB" ]]; then
        "$ADB" push "$STL_LIB" "$REMOTE_DIR/" >/dev/null
    fi
    "$ADB" shell "chmod 755 $REMOTE_DIR/hand-pointer-probe" >/dev/null
fi

mkdir -p "$OUT"
printf 'preview directory: %s\n' "$OUT"

python3 -m http.server "$PORT" --directory "$OUT" --bind 127.0.0.1 \
    >/dev/null 2>&1 &
SERVER_PID=$!
cleanup() {
    kill "$SERVER_PID" 2>/dev/null || true
    wait "$SERVER_PID" 2>/dev/null || true
    printf '\npreview stopped\n'
}
trap cleanup EXIT INT TERM

sleep 0.6
if ! kill -0 "$SERVER_PID" 2>/dev/null; then
    printf 'port %s is busy; pass --port with another value\n' "$PORT" >&2
    exit 2
fi

printf '\n  open  http://localhost:%s/\n' "$PORT"
printf '  左目在左、右目在右。亮帧自动挑选，暗帧会被跳过。\n'
printf '  Ctrl-C 停止。\n\n'

LIVE_PORT="$PORT" python3 "$ROOT/tools/cv10_live.py" \
    --out "$OUT" \
    --device "$DEVICE" \
    --frames "$FRAMES" \
    --remote-dir "$REMOTE_DIR" \
    --adb "$ADB" \
    $([[ "$USE_SU" -eq 1 ]] || printf -- '--no-su')
