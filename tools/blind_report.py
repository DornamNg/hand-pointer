#!/usr/bin/env python3
"""Read a `backend-smoke` transcript and say whether the blind test passed.

The operator had no preview, so the only evidence that a pinch was intended is
the beat: eight cues one second apart. At 15 Hz bright frames that is ~15
bright indices between presses, and the whole point of the check is that the
eight presses land on eight distinct frames with a release in between -- a
missed cue and a double count look identical in the summary line alone.

usage: blind_report.py <transcript.log>
"""

from __future__ import annotations

import argparse
import re
import sys

FRAME_RE = re.compile(r"^frame=(\d+) i=(\d+) ")
PRESS_RE = re.compile(r"pinch_pressed=1")
RELEASE_RE = re.compile(r"pinch_released=1")
GAP_RE = re.compile(r" gap_mm=([-\d.]+)")
PALM_RE = re.compile(r" palm_len_mm=([-\d.]+)")
SUMMARY_RE = re.compile(r"^backend-smoke complete (.*)$")
KV_RE = re.compile(r"(\w+)=([^\s]+)")

BRIGHT_HZ = 15.0
# `i` is the processed-frame counter, not the bright-frame counter: the probe
# already skips the 121 us frames and any frame less than 60 ms after the last
# one it consumed. So the second-per-index conversion has to come from the
# run's own rate_hz, not from the 15 Hz delivery cadence.
DEFAULT_HZ = 7.7


def parse(path: str):
    frames = []          # (frame, i) for every processed frame
    accepted = []        # (frame, i, gap_mm, palm_len_mm)
    presses = []         # i where pinch_pressed=1
    releases = []        # i where pinch_released=1
    summary = {}

    with open(path, "r", errors="replace") as handle:
        for line in handle:
            if line.startswith("frame="):
                match = FRAME_RE.match(line)
                if not match:
                    continue
                frame, index = int(match.group(1)), int(match.group(2))
                frames.append((frame, index))
                if " wrist=" in line:
                    gap = GAP_RE.search(line)
                    palm = PALM_RE.search(line)
                    accepted.append(
                        (
                            frame,
                            index,
                            float(gap.group(1)) if gap else float("nan"),
                            float(palm.group(1)) if palm else float("nan"),
                        )
                    )
                if PRESS_RE.search(line):
                    presses.append(index)
                if RELEASE_RE.search(line):
                    releases.append(index)
                continue
            match = SUMMARY_RE.match(line)
            if match:
                summary = dict(KV_RE.findall(match.group(1)))
    return frames, accepted, presses, releases, summary


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("log")
    parser.add_argument(
        "--beats", type=int, default=8, help="cues the operator was given"
    )
    parser.add_argument(
        "--rate",
        type=float,
        default=None,
        help="override the frame rate; needed when the run was stopped after "
             "the beats and never printed a summary line",
    )
    args = parser.parse_args()

    frames, accepted, presses, releases, summary = parse(args.log)
    if not frames:
        print("no frame lines in this transcript", file=sys.stderr)
        return 2

    try:
        hz = args.rate if args.rate else float(summary.get("rate_hz", DEFAULT_HZ))
    except ValueError:
        hz = DEFAULT_HZ
    if hz <= 0:
        hz = DEFAULT_HZ

    print(f"frames processed : {len(frames)}")
    print(f"frames accepted  : {len(accepted)}")
    if frames:
        print(f"both_rate        : {len(accepted) / len(frames):.3f}  (whole run)")
    if frames:
        span = (frames[-1][1] - frames[0][1]) / hz
        print(f"run span         : {span:.1f}s over i={frames[0][1]}..{frames[-1][1]} at {hz:.2f} Hz")
    if summary:
        for key in ("both_rate", "presses", "releases", "ray_gap_median_mm",
                    "chir3d_median", "reconnects", "gate", "enter_ratio",
                    "rate_hz"):
            if key in summary:
                print(f"summary {key:16s}: {summary[key]}")

    print(f"\npresses          : {len(presses)}")
    print(f"releases         : {len(releases)}")
    if presses:
        intervals = [
            (b - a) / hz for a, b in zip(presses, presses[1:])
        ]
        print("press i          : " + " ".join(str(p) for p in presses))
        print(f"press t (s)      : " + " ".join(f"{p / hz:.1f}" for p in presses))
        if intervals:
            print(
                "press intervals  : "
                + " ".join(f"{d:.2f}s" for d in intervals)
            )
            # The first interval is the operator joining the beat, so the
            # steady-state spacing is the median of the rest.
            tail = intervals[1:] or intervals
            tail_sorted = sorted(tail)
            steady = tail_sorted[len(tail_sorted) // 2]
            print(f"steady interval  : {steady:.2f}s (median of all but the first)")
        # both_rate is only meaningful where the hand was meant to be: the
        # operator drops it once the beats stop, and a tail of no-hand frames
        # would drag the whole-run number down for no reason.
        accepted_at = {entry[1] for entry in accepted}
        lo = max(frames[0][1], presses[0] - 20)
        hi = min(frames[-1][1], presses[-1] + 20)
        window = [idx for _, idx in frames if lo <= idx <= hi]
        hits = sum(1 for idx in window if idx in accepted_at)
        if window:
            print(f"both_rate window : {hits / len(window):.3f}  (i={lo}..{hi}, "
                  f"{len(window)} frames)")

    if accepted:
        gaps = sorted(g for _, _, g, _ in accepted if g == g)
        palms = sorted(p for _, _, _, p in accepted if p == p)
        if gaps:
            print(
                f"\ngap_mm           : min {gaps[0]:.1f}  p10 "
                f"{gaps[len(gaps) // 10]:.1f}  median {gaps[len(gaps) // 2]:.1f}"
            )
        if palms:
            print(f"palm_len_mm      : median {palms[len(palms) // 2]:.1f}")

    # A pinch that never registers is a miss; one that registers twice is a
    # gate that is too loose. Both are one line here so the verdict cannot be
    # read off a single number.
    print("\n--- verdict ---")
    ok = True
    if len(presses) != args.beats:
        print(f"FAIL presses={len(presses)} expected {args.beats}")
        ok = False
    if len(releases) != args.beats:
        print(f"FAIL releases={len(releases)} expected {args.beats}")
        ok = False
    # Judge both_rate where the hand was held, not over the trailing frames
    # after the last beat: the operator has no reason to keep it up there.
    rate = None
    if presses:
        accepted_at = {entry[1] for entry in accepted}
        lo = max(frames[0][1], presses[0] - 20)
        hi = min(frames[-1][1], presses[-1] + 20)
        window = [idx for _, idx in frames if lo <= idx <= hi]
        if window:
            rate = sum(1 for idx in window if idx in accepted_at) / len(window)
    if rate is not None and rate < 0.95:
        print(f"FAIL both_rate={rate:.3f} < 0.95 in the beat window")
        ok = False
    if ok:
        print(f"PASS {len(presses)}/{args.beats} pinches, "
              f"both_rate {rate:.3f} while the hand was up")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
