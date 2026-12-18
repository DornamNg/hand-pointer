#!/usr/bin/env bash
#
# Headless pinch test: no camera preview, so the only feedback the operator
# gets is audio, and the only thing that says "now" is a click.
#
# The hard part is not the pinch, it is the rendezvous. A fixed lead time
# assumes the hand is already up when the process starts, and in three runs it
# never was -- the operator was still lifting it, or had already dropped it.
# So `auto` mode (the default) watches the probe's own output and fires the
# beats once the stereo pair has been accepted unbroken for LOCK_FRAMES frames.
# The run therefore starts when the operator is ready, not when the script is.
#
# usage: blind-test.sh [--mode auto|pinch|hold] [--frames N] [--beats N]
#                      [--beat-ms N] [--name NAME] [--no-voice]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$ROOT/.." && pwd)"
ADB="${ADB:-adb}"
SERIAL="${SERIAL:-192.168.3.4:5555}"
REMOTE_DIR="${REMOTE_DIR:-/data/local/tmp/hand-pointer}"
OUT_DIR="${OUT_DIR:-$REPO/captures}"

FRAMES=1200
BEATS=8
LEAD=3
BEAT_MS=1600
MODE=auto
LOCK_FRAMES=20
NAME="blind-$(date +%Y%m%d-%H%M%S)"
DEVICE="/dev/video2"
VOICE=1

usage() {
    cat <<EOF
usage: $(basename "$0") [options]

  --mode MODE    auto  (default) wait for a detection lock, then cue the beats
                 pinch fire the beats after a fixed --lead
                 hold  no beats, just run (a positioning check)
  --frames N     processed frames to run (default $FRAMES). The probe's own
                 counter, not raw frames: it ticks at the inference rate
                 (~8 Hz), so this is the outer time limit, not the test length.
  --beats N      number of pinches to cue (default $BEATS)
  --beat-ms N    cue spacing in ms (default $BEAT_MS -- the pipeline runs at
                 ~8 Hz, so a 1s beat leaves no room past the 6-frame
                 refractory; see the runbook's latency table)
  --lock S       auto mode: seconds of unbroken detection before the first cue
                 (default $LOCK_FRAMES, ~2.5s at 8 Hz)
  --lead S       pinch mode only: seconds of open hand before the first cue
  --name NAME    run name (default blind-<timestamp>)
  --out DIR      where the transcript lands (default $OUT_DIR)
  --device PATH  V4L2 node on the device (default $DEVICE)
  --no-voice     print the cues instead of playing them
  -h, --help     show this message
EOF
}

while (( $# > 0 )); do
    case "$1" in
        --mode)     MODE="${2:?}"; shift 2 ;;
        --frames)   FRAMES="${2:?}"; shift 2 ;;
        --beats)    BEATS="${2:?}"; shift 2 ;;
        --lead)     LEAD="${2:?}"; shift 2 ;;
        --beat-ms)  BEAT_MS="${2:?}"; shift 2 ;;
        --lock)     LOCK_FRAMES="${2:?}"; shift 2 ;;
        --name)     NAME="${2:?}"; shift 2 ;;
        --out)      OUT_DIR="${2:?}"; shift 2 ;;
        --device)   DEVICE="${2:?}"; shift 2 ;;
        --no-voice) VOICE=0; shift ;;
        -h|--help)  usage; exit 0 ;;
        *)          printf 'unknown option: %s\n\n' "$1" >&2; usage >&2; exit 2 ;;
    esac
done

mkdir -p "$OUT_DIR"
LOG="$OUT_DIR/$NAME.log"
CLICK="$ROOT/scripts/assets/click.wav"
if (( VOICE )) && [[ ! -f "$CLICK" ]]; then
    printf 'missing cue sound: %s\n' "$CLICK" >&2
    exit 1
fi

cues() {
    if (( VOICE )); then
        printf '  >> %s\n' "$1"
        say -v Tingting "$1" >/dev/null 2>&1 &
    else
        printf '  >> %s\n' "$1"
    fi
}

beat() {
    # A click, not a word. `say` serialises through the system speech queue, so
    # eight spoken cues 1.6s apart came out ~2s apart and the operator -- who
    # was following the sound, correctly -- pinched at 1.9s. A sound file plays
    # on its own queue and starts when asked.
    #
    # -v 1.5 because the first silent run turned out to be a muted Mac at
    # volume 0: the cue has to survive a quiet default, not just a normal one.
    printf '  %s  beat\n' "$(date +%H:%M:%S)"
    if (( VOICE )); then
        afplay -v 1.5 "$CLICK" >/dev/null 2>&1 &
    fi
}

# The pattern must not match this script's own command line, or pkill kills the
# su shell that is running it and reports nothing.
stop_probe() {
    kill "$probe_pid" 2>/dev/null || true
    "$ADB" -s "$SERIAL" shell 'su -c "pkill -f \"hand-pointer-prob[e]\""' \
        >/dev/null 2>&1 || true
}

command_on_device="cd $REMOTE_DIR && LD_LIBRARY_PATH=$REMOTE_DIR ./hand-pointer-probe \
backend-smoke hand_landmarker.task calibration.bin $FRAMES $DEVICE"

printf 'run:    %s  mode=%s\n' "$NAME" "$MODE"
printf 'limit:  %s processed frames (~%ds at 8 Hz)\n' "$FRAMES" $((FRAMES / 8))
printf 'log:    %s\n\n' "$LOG"

"$ADB" -s "$SERIAL" shell "su -c '$command_on_device'" >"$LOG" 2>&1 &
probe_pid=$!
trap 'stop_probe' EXIT INT TERM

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
printf '\n'
if ! grep -q '^frame=' "$LOG" 2>/dev/null; then
    printf 'no frame within 30s\n' >&2
    exit 1
fi

beat_s="$(printf '%d.%03d' $((BEAT_MS / 1000)) $((BEAT_MS % 1000)))"
countdown() {
    # The first run that locked fired the beat 1.5s after the lock, and the
    # operator -- who had no idea a clock had started -- began pinching four
    # beats in. A spoken 3-2-1 is long enough to get the hand into the rhythm
    # and different enough in timbre from the click that the beat is never
    # mistaken for the count.
    cues "准备"
    sleep 1
    cues "三"
    sleep 1
    cues "二"
    sleep 1
    cues "一"
    sleep 0.6
}

run_beats() {
    # A countdown, not a lead time. Without it the first click lands while the
    # operator is still registering that the test has started, and in three of
    # four runs the first two beats were missed -- the same 6-out-of-8 every
    # time, with presses and releases otherwise perfectly paired.
    cues "准备"
    sleep 0.8
    cues "三"
    sleep 0.8
    cues "二"
    sleep 0.8
    cues "一"
    sleep 0.8
    for (( i = 1; i <= BEATS; i++ )); do
        beat
        printf '  cue %d/%d\n' "$i" "$BEATS"
        sleep "$beat_s"
    done
    cues "好"
}

case "$MODE" in
    hold)
        cues "保持"
        while kill -0 "$probe_pid" 2>/dev/null; do sleep 0.5; done
        ;;
    pinch)
        cues "手张开"
        sleep "$LEAD"
        countdown
        run_beats
        printf '\nletting the tail drain...\n'
        while kill -0 "$probe_pid" 2>/dev/null; do sleep 0.5; done
        ;;
    auto)
        cues "手张开"
        printf 'waiting for %s unbroken accepted frames' "$LOCK_FRAMES"
        # Content, not wall-clock. The transcript used to arrive in ~30-line
        # bursts through the adb pipe, so any "no new lines for N seconds"
        # test either fired early on a flicker or never fired at all. Asking
        # the last LOCK_FRAMES frame lines whether every one of them was
        # accepted is immune to both, and the probe now flushes per frame so
        # the answer is current.
        locked=0
        while kill -0 "$probe_pid" 2>/dev/null; do
            recent="$(tail -n 120 "$LOG" 2>/dev/null | grep '^frame=' | tail -"$LOCK_FRAMES" || true)"
            n_total="$(printf '%s\n' "$recent" | grep -c '^frame=' || true)"
            n_acc="$(printf '%s\n' "$recent" | grep -c ' wrist=' || true)"
            if (( n_total >= LOCK_FRAMES && n_acc == n_total )); then
                locked=1
                break
            fi
            printf '.'
            sleep 0.2
        done
        printf '\n'
        if (( locked == 0 )); then
            printf 'never locked: no %s accepted frames in a row\n' \
                "$LOCK_FRAMES" >&2
            exit 1
        fi
        printf 'locked after %s frames, counting in\n' \
            "$(grep -c '^frame=' "$LOG" || true)"
        countdown
        run_beats
        # The test is over; the remaining frames would only be a tail of
        # no-hand frames and would take another minute to burn through.
        sleep 1
        stop_probe
        ;;
    *)
        printf 'unknown mode: %s\n' "$MODE" >&2
        exit 2
        ;;
esac

wait "$probe_pid" 2>/dev/null || true
trap - EXIT INT TERM

printf '\n--- summary ---\n'
if grep -q '^backend-smoke complete' "$LOG"; then
    grep '^backend-smoke complete' "$LOG"
else
    # Killed after the beats: no summary line was printed, so derive the same
    # numbers from the per-frame lines. rate_hz here is frames/wall-clock,
    # which is what the report needs to turn press indices into seconds.
    total="$(grep -c '^frame=' "$LOG" || true)"
    hits="$(grep -c ' wrist=' "$LOG" || true)"
    # grep -c exits 1 when nothing matched, and under `set -e` that would abort
    # the script exactly when the run has zero presses -- the case most worth
    # reporting.
    presses="$(grep -c 'pinch_pressed=1' "$LOG" || true)"
    releases="$(grep -c 'pinch_released=1' "$LOG" || true)"
    printf 'derived: processed=%s accepted=%s presses=%s releases=%s\n' \
        "$total" "$hits" "$presses" "$releases"
fi
printf '\ntranscript: %s\n' "$LOG"
