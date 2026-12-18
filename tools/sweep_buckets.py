#!/usr/bin/env python3
"""Bucket a probe run into (distance x pose) cells and report the tracked rate.

Why not just read the UDP packets: a packet with no pose carries seq/flags
only -- no wrist, no aim -- so it cannot be placed in a distance or pose bucket
and the denominator disappears. The probe log has one line per *processed*
frame whether or not it found a hand, and mentions wrist/pitch when it did, so
the log is the only place where numerator and denominator live together.

Output is a table: rows are wrist distance, columns are pitch (pose), cells are
"tracked% (frames)". A cell needs enough frames to mean anything; the script
prints the frame count so a one-pass cell is visibly thin.

usage:
    python3 tools/sweep_buckets.py /tmp/3c-sweep-probe.log
    python3 tools/sweep_buckets.py LOG --window 2.0 --rate 15
"""

import argparse
import math
import re
import statistics
import sys

# Ordered low-to-high, and each pose bucket is named for what it reads like
# rather than for its numbers, because the numbers move between sessions and
# the meaning does not.
POSE_EDGES = [(-90, 20), (20, 35), (35, 50), (50, 90)]
DIST_EDGES = [0.20, 0.25, 0.30, 0.35, 0.40, 0.45, 0.50, 0.60]


def pose_label(lo, hi):
    if hi <= 20:
        return "forward<20"
    if lo >= 50:
        return "up>50"
    return f"{lo}-{hi}"


def parse(path):
    """One entry per processed frame: (pitch, wrist) or None."""
    pose_re = re.compile(
        r"wrist=\s*(-?[\d.]+)\s+(-?[\d.]+)\s+(-?[\d.]+).*?"
        r"aim=(-?[\d.]+)\s+(-?[\d.]+)\s+(-?[\d.]+)")
    frames = []
    for line in open(path, errors="ignore"):
        if "frame=" not in line:
            continue
        m = pose_re.search(line)
        if not m:
            frames.append(None)
            continue
        ax, ay, az = (float(m.group(i)) for i in (4, 5, 6))
        n = math.sqrt(ax * ax + ay * ay + az * az) or 1.0
        pitch = math.degrees(math.asin(max(-1.0, min(1.0, -ay / n))))
        wrist = math.sqrt(sum(float(m.group(i)) ** 2 for i in (1, 2, 3)))
        frames.append((pitch, wrist))
    return frames


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("--window", type=float, default=2.0,
                    help="seconds per bucket sample")
    ap.add_argument("--rate", type=float, default=15.0,
                    help="processed frames per second; the bright-frame cadence")
    ap.add_argument("--min-frames", type=int, default=100,
                    help="flag cells thinner than this")
    args = ap.parse_args()

    frames = parse(args.log)
    if not frames:
        sys.exit("no processed frames in that log")

    tracked = sum(1 for f in frames if f)
    print(f"frames {len(frames)}  tracked {tracked} "
          f"({100.0 * tracked / len(frames):.1f}%)")

    per_window = max(1, int(round(args.window * args.rate)))
    cells = {}
    for start in range(0, len(frames), per_window):
        chunk = frames[start:start + per_window]
        posed = [f for f in chunk if f]
        if not posed:
            continue
        rate = len(posed) / len(chunk)
        pitch = statistics.median(f[0] for f in posed)
        dist = statistics.median(f[1] for f in posed)
        pose = next((pose_label(lo, hi) for lo, hi in POSE_EDGES
                     if lo <= pitch < hi), None)
        bucket = next((DIST_EDGES[i] for i in range(len(DIST_EDGES) - 1)
                       if DIST_EDGES[i] <= dist < DIST_EDGES[i + 1]), None)
        if pose is None or bucket is None:
            continue
        cell = cells.setdefault((bucket, pose), [0.0, 0])
        cell[0] += rate * len(chunk)
        cell[1] += len(chunk)

    dists = sorted({d for d, _ in cells})
    if not dists:
        sys.exit("no window landed in a distance x pose cell")

    poses = [pose_label(lo, hi) for lo, hi in POSE_EDGES]
    print("wrist   " + "".join(f"{p:>15}" for p in poses))
    for d in dists:
        row = f"{d:4.2f} m "
        for p in poses:
            entry = cells.get((d, p))
            row += f"{'—':>15}" if not entry else \
                   f"{100.0 * entry[0] / entry[1]:>8.0f}% ({entry[1]:>3})"
        print(row)

    thin = [(d, p, v[1]) for (d, p), v in cells.items() if v[1] < args.min_frames]
    print(f"\ntracked% (frames). {len(cells)} cells, "
          f"{len(thin)} with < {args.min_frames} frames — those are one pass "
          f"through the distance range, not a measurement.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
