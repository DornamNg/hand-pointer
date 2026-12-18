#!/usr/bin/env bash
#
# Blind alignment: the probe has no preview, so the only feedback available is
# audio. This runs one long session and turns "did the detector accept a
# stereo pair" into two spoken words -- 看到 on the first accepted frame,
# 没了 after three seconds without one. The operator moves the hand until the
# 看到s are continuous, then the beat run is worth doing.
#
# A transition-only cue is deliberate: a repeating beep every second is noise
# the ear stops hearing, while an edge is impossible to miss.
#
# usage: blind-align.sh [--frames N] [--name NAME] [--device /dev/video2]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$ROOT/.." && pwd)"
ADB="${ADB:-adb}"
SERIAL="${SERIAL:-192.168.3.4:5555}"
REMOTE_DIR="${REMOTE_DIR:-/data/local/tmp/hand-pointer}"
OUT_DIR="${OUT_DIR:-$REPO/captures}"

FRAMES=900
NAME="align-$(date +%Y%m%d-%H%M%S)"
DEVICE="/dev/video2"
UDP=""
VOICE=1

usage() {
    cat <<EOF
usage: $(basename "$0") [options]

  --frames N     raw frames to run (default 900, ~20s at 45 fps)
  --name NAME    run name (default align-<timestamp>)
  --out DIR      where the transcript lands (default $OUT_DIR)
  --device PATH  V4L2 node on the device (default /dev/video2)
  --udp HOST:PORT  also publish every frame downstream (see tools/aim_view_server.py)
  --no-voice     print the edges instead of speaking them
  -h, --help     show this message
EOF
}

while (( $# > 0 )); do
    case "$1" in
        --frames)   FRAMES="${2:?}"; shift 2 ;;
        --name)     NAME="${2:?}"; shift 2 ;;
        --out)      OUT_DIR="${2:?}"; shift 2 ;;
        --device)   DEVICE="${2:?}"; shift 2 ;;
        --udp)      UDP="${2:?}"; shift 2 ;;
        --no-voice) VOICE=0; shift ;;
        -h|--help)  usage; exit 0 ;;
        *)          printf 'unknown option: %s\n\n' "$1" >&2; usage >&2; exit 2 ;;
    esac
done

mkdir -p "$OUT_DIR"
LOG="$OUT_DIR/$NAME.log"

say_() {
    printf '  %s  %s\n' "$(date +%H:%M:%S)" "$1"
    if (( VOICE )); then say -v Tingting "$1" >/dev/null 2>&1 & fi
}

command_on_device="cd $REMOTE_DIR && LD_LIBRARY_PATH=$REMOTE_DIR ./hand-pointer-probe \
backend-smoke hand_landmarker.task calibration.bin $FRAMES $DEVICE"
if [[ -n "$UDP" ]]; then
    command_on_device="$command_on_device --udp=$UDP"
fi

printf 'run:    %s\n' "$NAME"
printf 'log:    %s\n\n' "$LOG"

"$ADB" -s "$SERIAL" shell "su -c '$command_on_device'" >"$LOG" 2>&1 &
probe_pid=$!

printf 'waiting for the first frame'
deadline=$((SECONDS + 30))
while (( SECONDS < deadline )); do
    if grep -q '^frame=' "$LOG" 2>/dev/null; then break; fi
    if ! kill -0 "$probe_pid" 2>/dev/null; then
        printf '\nprobe exited before the first frame:\n' >&2
        tail -5 "$LOG" >&2
        exit 1
    fi
    printf '.'
    sleep 0.2
done
printf '\n\n'

last=-1
seen=0
last_change=$SECONDS
say_ "开始"

while kill -0 "$probe_pid" 2>/dev/null; do
    accepted="$(grep -c ' wrist=' "$LOG" 2>/dev/null || true)"
    accepted="${accepted:-0}"
    if [[ "$accepted" != "$last" ]]; then
        last="$accepted"
        last_change=$SECONDS
    fi
    quiet=$((SECONDS - last_change))
    if (( seen == 0 )) && (( last > 0 )) && (( quiet <= 2 )); then
        say_ "看到"
        seen=1
    elif (( seen == 1 )) && (( quiet > 3 )); then
        say_ "没了"
        seen=0
    fi
    sleep 0.5
done

wait "$probe_pid" || true
printf '\n--- summary ---\n'
grep '^backend-smoke complete' "$LOG" || tail -5 "$LOG"
printf '\ntranscript: %s\n' "$LOG"
