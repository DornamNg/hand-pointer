#!/usr/bin/env python3
"""Consumer reference for the pointer channel, option A.

Option A is the decision that the pipeline stays pure geometry: it reports
where the hand is and which way the hand points, both in the **left camera
frame**, and says nothing about eyes, heads, or where a client should shoot a
ray from. This file is the other half of that deal -- the twenty lines a
consumer writes to turn those numbers into something usable.

It does two things:

  1. rotates the sample out of the left-eye frame into a head frame
     (the left camera is yawed 22.6 degrees to the user's left),
  2. builds both candidate rays -- wrist-origin (what the pipeline gives you)
     and eye-origin (what a pointer usually means) -- and reports how far
     apart they land on a plane at a given distance.

The point of (2) is to make the A-vs-B question empirical instead of a matter
of taste: if the two rays land within a centimetre at two metres, option A
costs the consumer nothing.

usage:
  pointer_ray.py <packets.txt> [--distance 1.0] [--hand-length 0.11]
  pointer_ray.py --check <packets.txt> --segment 0:6,6:13,13:22
"""

from __future__ import annotations

import argparse
import math
import statistics

# From docs/pointer-frame-contract.md: left camera yawed 22.6 deg outward.
LEFT_EYE_YAW_DEG = 22.6
# Wrist to index tip on an open hand. Only used to place the fingertip when
# building the eye-origin ray; the pipeline does not send it.
DEFAULT_HAND_LENGTH_M = 0.11


def parse(path: str):
    """Yield (wall_clock_or_None, seq, flags, aim, origin)."""
    frames = []
    for line in open(path, errors="replace"):
        fields = line.split()
        if not fields:
            continue
        wall = None
        if fields[0] != "HVPP1":
            # capture files are prefixed with an epoch timestamp
            try:
                wall = float(fields[0])
            except ValueError:
                continue
            fields = fields[1:]
            if not fields or fields[0] != "HVPP1":
                continue
        if len(fields) < 11:
            frames.append((wall, int(fields[1]), int(fields[3]), None, None))
            continue
        frames.append((
            wall,
            int(fields[1]),
            int(fields[3]),
            [float(v) for v in fields[4:7]],
            [float(v) for v in fields[7:10]],
        ))
    return frames


def left_eye_to_head(vector):
    """Rotate a vector out of the left camera frame into the head frame.

    Both frames are x right / y down / z forward. The left camera's z axis
    points 22.6 deg to the user's left, so expressed in head coordinates

        z_cam = (-sin, 0, cos)      x_cam = (cos, 0, sin)

    and a vector given in camera coordinates maps to

        x_h =  cos*x - sin*z
        y_h =  y
        z_h =  sin*x + cos*z
    """
    theta = math.radians(LEFT_EYE_YAW_DEG)
    c, s = math.cos(theta), math.sin(theta)
    x, y, z = vector
    return [c * x - s * z, y, s * x + c * z]


def normalize(v):
    n = math.sqrt(sum(c * c for c in v))
    return [c / n for c in v]


def project_to_plane(origin, direction, z_plane):
    """Where a ray crosses the plane z = z_plane, in head coordinates."""
    if abs(direction[2]) < 1e-6:
        return None
    t = (z_plane - origin[2]) / direction[2]
    if t <= 0:
        return None
    return [origin[0] + t * direction[0],
            origin[1] + t * direction[1],
            z_plane]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("packets")
    parser.add_argument("--distance", type=float, nargs="*",
                        default=[1.0, 2.0])
    parser.add_argument("--hand-length", type=float,
                        default=DEFAULT_HAND_LENGTH_M)
    args = parser.parse_args()

    frames = parse(args.packets)
    tracked = [f for f in frames if f[3] is not None]
    if not tracked:
        print("no tracked packets in this file")
        return 2

    print(f"packets {len(frames)}, tracked {len(tracked)} "
          f"({len(tracked) / len(frames):.0%})")

    gaps = []
    angles = []
    offsets = []
    same_line = []
    for wall, seq, flags, aim, origin in tracked:
        aim_h = left_eye_to_head(aim)
        origin_h = left_eye_to_head(origin)

        fingertip_h = [origin_h[i] + args.hand_length * aim_h[i]
                       for i in range(3)]
        a_dir = normalize(aim_h)
        # "Eye through fingertip" -- the construction most people reach for
        # first, and the one this file exists to talk you out of.
        b_dir = normalize(fingertip_h)
        angles.append(math.degrees(math.acos(max(-1.0, min(1.0,
                    sum(a_dir[i] * b_dir[i] for i in range(3)))))))
        offsets.append(math.sqrt(sum(c * c for c in origin_h)))

        if abs(a_dir[2]) < 0.5:
            continue
        for distance in args.distance:
            # wrist-origin and fingertip-origin differ only ALONG the ray, so
            # they hit the plane in the same place. The assertion is measured
            # rather than argued.
            a = project_to_plane(origin_h, a_dir, distance)
            tip = project_to_plane(fingertip_h, a_dir, distance)
            b = project_to_plane([0.0, 0.0, 0.0], b_dir, distance)
            if a is None or b is None or tip is None:
                continue
            gaps.append((distance, math.hypot(a[0] - b[0], a[1] - b[1])))
            same_line.append(math.hypot(a[0] - tip[0], a[1] - tip[1]))

    angles.sort()
    offsets.sort()
    print("\n两个数字先摆出来，后面的结论都从这里来：")
    print(f"  手腕到左目距离          {offsets[len(offsets) // 2] * 100:5.1f} cm "
          f"(射线起点比眼睛靠后这么多)")
    print(f"  「手的方向」与「眼→指尖」夹角 "
          f"{angles[len(angles) // 2]:5.1f}°  "
          f"p10 {angles[len(angles) // 10]:.1f}  "
          f"p90 {angles[int(len(angles) * 0.9)]:.1f}")

    if same_line:
        print(f"\n起点从手腕换到指尖，落点位移 median "
              f"{sorted(same_line)[len(same_line) // 2] * 1000:.2f} mm  "
              f"(n={len(same_line)})")
        print("  -> 两者是同一条射线，只是参数原点不同。"
              "争论「起点该用哪个」没有意义。")

    if not gaps:
        print("\n没有任何一帧的手指向场景（pitch 太大），无法比较「眼→指尖」的落点差。")
        return 0

    print("\nplane   「手的方向」与「眼→指尖」两条射线的横向落点差")
    for distance in args.distance:
        values = [g for d, g in gaps if d == distance]
        if not values:
            print(f"  {distance:4.1f} m   (该距离无有效射线)")
            continue
        values.sort()
        print(f"  {distance:4.1f} m   median {values[len(values) // 2] * 100:5.1f} cm "
              f"  p10 {values[len(values) // 10] * 100:5.1f}  "
              f"p90 {values[int(len(values) * 0.9)] * 100:5.1f}   "
              f"n={len(values)}")

    # And the same sample in both frames, so the rotation is auditable.
    wall, seq, flags, aim, origin = tracked[len(tracked) // 2]
    print(f"\nmid-run sample seq={seq}")
    print(f"  aim   left-eye frame {aim[0]:+.3f} {aim[1]:+.3f} {aim[2]:+.3f}")
    print(f"        head frame     "
          + " ".join(f"{v:+.3f}" for v in left_eye_to_head(aim)))
    print(f"  origin left-eye frame "
          + " ".join(f"{v:+.3f}" for v in origin))
    print(f"         head frame     "
          + " ".join(f"{v:+.3f}" for v in left_eye_to_head(origin)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
