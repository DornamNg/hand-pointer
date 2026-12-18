#!/usr/bin/env python3
"""Terminal crosshair view of the pointer, no Unity and no dependencies.

The question this answers is "is the pipeline pointing where I am pointing",
which is the same question Unity answers, minus the setup. When the Unity
version looks wrong, running this on the same stream splits the blame in one
step: same numbers here, different picture there -> the scene is wrong; wrong
here too -> the pipeline is.

Two panes, because one is not enough:

  left    a 1-2 m plane in front of the face, seen from the eye. The crosshair
          is where the aim ray crosses it.
  right   the pitch/yaw of the aim in degrees, plus the pinch state.

usage: aim_view.py [--port 47811]
"""

from __future__ import annotations

import argparse
import math
import os
import socket
import sys
import time

TRACKED, PRESSED, RELEASED, PINCHED = 1, 2, 4, 8
LEFT_EYE_YAW_DEG = 22.6

W, H = 41, 15
PLANE_M = 1.2


def left_eye_to_head(v):
    t = math.radians(LEFT_EYE_YAW_DEG)
    c, s = math.cos(t), math.sin(t)
    return [c * v[0] - s * v[2], v[1], s * v[0] + c * v[2]]


def render(origin, direction, tracked, pinched, seq):
    lines = []
    angle_yaw = math.degrees(math.atan2(direction[0], direction[2]))
    angle_pitch = math.degrees(math.asin(max(-1.0, min(1.0, -direction[1]))))

    # Where the ray crosses the plane, in metres from the eye axis.
    if abs(direction[2]) > 1e-6:
        t = (PLANE_M - origin[2]) / direction[2]
        if t > 0:
            hx = origin[0] + t * direction[0]
            hy = origin[1] + t * direction[1]
        else:
            hx = hy = None
    else:
        hx = hy = None

    # The plane pane covers +-0.6 m at 1.2 m, i.e. +-26.5 degrees.
    grid = [[" "] * W for _ in range(H)]
    for x in range(0, W, 4):
        for y in range(H):
            grid[y][x] = "."
    for y in range(0, H, 4):
        for x in range(W):
            grid[y][x] = "."

    if hx is not None and abs(hx) < 0.62 and abs(hy) < 0.45:
        cx = int(round((hx + 0.6) / 1.2 * (W - 1)))
        cy = int(round((hy + 0.45) / 0.9 * (H - 1)))
        cx, cy = max(0, min(W - 1, cx)), max(0, min(H - 1, cy))
        grid[cy][cx] = "O" if pinched else "+"

    status = "PINCH" if pinched else ("track" if tracked else "LOST ")
    lines.append(f"seq {seq:5d}   {status}   yaw {angle_yaw:+6.1f}°  "
                 f"pitch {angle_pitch:+6.1f}°")
    lines.append(f"plane {PLANE_M:.1f} m in front  (x right, y down, "
                 f"±0.6 × ±0.45 m)"
                 + ("" if hx is None else f"   hit {hx:+.2f} {hy:+.2f}"))
    lines.append("+" + "-" * W + "+")
    for row in grid:
        lines.append("|" + "".join(row) + "|")
    lines.append("+" + "-" * W + "+")
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=47811)
    args = parser.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("0.0.0.0", args.port))
    sock.settimeout(1.0)

    origin = [0.0, 0.0, 0.0]
    direction = [0.0, 0.0, 1.0]
    tracked = False
    pinched = False
    seq = 0
    last_draw = 0.0

    while True:
        try:
            data, _ = sock.recvfrom(512)
        except socket.timeout:
            continue
        except KeyboardInterrupt:
            break

        f = data.decode(errors="replace").split()
        if len(f) < 4 or f[0] != "HVPP1":
            continue
        seq = int(f[1])
        flags = int(f[3])
        pinched = bool(flags & PINCHED)
        if len(f) >= 11:
            tracked = True
            direction = left_eye_to_head([float(v) for v in f[4:7]])
            origin = left_eye_to_head([float(v) for v in f[7:10]])
        else:
            tracked = False

        now = time.time()
        if now - last_draw < 0.1:
            continue
        last_draw = now
        frame = render(origin, direction, tracked, pinched, seq)
        sys.stdout.write("\x1b[H\x1b[2J" + frame + "\n")
        sys.stdout.flush()
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        sys.stdout.write("\x1b[?25h\n")
