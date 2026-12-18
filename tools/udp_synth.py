#!/usr/bin/env python3
"""Synthetic HVPP1 sender: walks a grid of known targets, one pinch per node.

Why this exists
---------------
The Unity side can be wrong in ways no amount of real data makes obvious: a
missing Transform step, a y-axis flipped once too often, a CultureInfo that
turns "0.24" into 24. Real hand data cannot separate those from "the tracking
is a bit off", and it needs the glasses, the phone and a person in the loop.

So this sender produces data whose correct answer is known exactly. Each frame
aims at a grid node on a plane `--plane` metres ahead, and each node is
followed by a press. A correct consumer reports 0.0 cm on every shot; anything
else is a bug in the consumer, with no hardware involved.

Frame convention
----------------
The payload is in the vendor frame (x right, y DOWN, z forward, metres), the
same as the probe's. A Unity consumer maps it with (x, -y, z), so the node at
local (u, v, plane) needs the vendor aim `normalize(u, -v, plane)`.

Usage
-----
    python3 tools/udp_synth.py --host 127.0.0.1 --port 47811 --plane 1.2
    python3 tools/udp_synth.py --host 192.168.3.2 --seconds 60 --rate 10
"""

import argparse
import math
import socket
import sys
import time


def parse_args():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=47811)
    ap.add_argument("--plane", type=float, default=1.2,
                    help="target plane distance in metres (the Unity test's "
                         "planeDistance must match)")
    ap.add_argument("--grid", type=int, default=5, help="dots per side")
    ap.add_argument("--spacing", type=float, default=0.12,
                    help="metres between dots")
    ap.add_argument("--rate", type=float, default=10.0, help="packets/s")
    ap.add_argument("--seconds", type=float, default=45.0,
                    help="total runtime; the grid repeats until it is up")
    ap.add_argument("--frames-per-node", type=int, default=8,
                    help="frames spent on each node; the press lands mid-way")
    ap.add_argument("--vendor-yaw-deg", type=float, default=0.0,
                    help="rotate the aim by this yaw (vendor frame) to exercise "
                         "the consumer's convertToHeadFrame path")
    return ap.parse_args()


def nodes(grid, spacing):
    half = (grid - 1) * 0.5 * spacing
    for iy in range(grid):
        for ix in range(grid):
            yield ix * spacing - half, iy * spacing - half


def main():
    args = parse_args()
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    period = 1.0 / args.rate
    seq = 0
    t0 = time.monotonic()
    node_iter = nodes(args.grid, args.spacing)
    current = next(node_iter)
    dwell = 0
    theta = math.radians(args.vendor_yaw_deg)
    cos_t, sin_t = math.cos(theta), math.sin(theta)

    print(f"sending to {args.host}:{args.port}  plane {args.plane:.2f} m  "
          f"grid {args.grid}x{args.grid}  {args.rate:.0f} Hz")
    print("expected: every press reports ~0.0 cm in PointerTargetTest")

    while time.monotonic() - t0 < args.seconds:
        u, v = current
        # Vendor frame: x right, y DOWN, z forward.
        ax, ay, az = u, -v, args.plane
        norm = math.sqrt(ax * ax + ay * ay + az * az)
        ax, ay, az = ax / norm, ay / norm, az / norm
        if args.vendor_yaw_deg:
            # Rotate about the vertical axis, in vendor signs (y down).
            ax, az = cos_t * ax - sin_t * az, sin_t * ax + cos_t * az

        flags = 1  # tracked
        if dwell == 3:
            flags |= 2  # pressed (edge: only this one frame)
        elif dwell == 5:
            flags |= 4  # released
        if dwell == 6:
            flags |= 8  # pinched, held for a couple of frames

        line = (f"HVPP1 {seq} {int((time.monotonic() - t0) * 1e9) + 1_700_000_000_000_000_000} "
                f"{flags} {ax:.4f} {ay:.4f} {az:.4f} "
                f"0.0000 0.0000 0.0000 80.0 95.0")
        sock.sendto(line.encode("ascii"), (args.host, args.port))
        seq += 1

        dwell += 1
        if dwell > args.frames_per_node:
            dwell = 0
            try:
                current = next(node_iter)
            except StopIteration:
                node_iter = nodes(args.grid, args.spacing)
                current = next(node_iter)
        time.sleep(period)

    print(f"sent {seq} packets")
    return 0


if __name__ == "__main__":
    sys.exit(main())
