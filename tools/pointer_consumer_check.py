#!/usr/bin/env python3
"""Reference consumer for the HVPP1 channel: proves the contract, not the C#.

Why this exists
---------------
`unity/PointerReceiver.cs` cannot be run here -- there is no Unity on this
machine and no C# toolchain. What CAN be run is the part that actually goes
wrong: the arithmetic between "a packet arrived" and "the ray hits this point".
That arithmetic has four places to get it wrong, and each has bitten a real
implementation at least once:

  1. the vendor -> Unity axis mapping        (x right, y DOWN, z forward)
  2. the 22.6 degree yaw, applied once and in the right direction
  3. whether the origin is the wrist or the fingertip (same line, different t)
  4. the plane intersection and the nearest-grid-node rounding

So this file re-implements the consumer in Python, expression for expression,
and checks it against synthetic data whose correct answer is known. When the
error is 0.0 cm, the SPEC is right. The remaining risk in Unity is then only
"does this C# compile", which is visible in five minutes, not two days.

It cannot prove the C# is a faithful implementation of the spec. Nothing on
this machine can. `--cross-check` narrows that gap by reading the constants out
of the .cs files and comparing them with the ones used here.

Modes
-----
    # self-contained: generate packets, parse them, report the error
    python3 tools/pointer_consumer_check.py --self-test

    # prove the checker itself discriminates, by feeding it known-wrong maths
    python3 tools/pointer_consumer_check.py --self-test --inject-fault mirror-x

    # listen on the real channel (Unity's replacement, for a live run)
    python3 tools/pointer_consumer_check.py --live --seconds 30

    # make sure the .cs defaults still match this file
    python3 tools/pointer_consumer_check.py --self-test --cross-check
"""

import argparse
import math
import os
import re
import socket
import sys
import time

# --- defaults, mirroring unity/PointerTargetTest.cs and PointerReceiver.cs ----
PORT = 47811
PLANE = 1.2
GRID = 5
SPACING = 0.12
LEFT_EYE_YAW_DEG = 22.6


def node_positions(grid, spacing):
    half = (grid - 1) * 0.5 * spacing
    return [(ix * spacing - half, iy * spacing - half)
            for iy in range(grid) for ix in range(grid)]


def synth_packets(plane, grid, spacing, frames_per_node=8, yaw_deg=0.0):
    """The same stream tools/udp_synth.py sends, built in memory.

    The aim points exactly at a grid node, in the VENDOR frame: the node at
    Unity-local (u, v, plane) needs vendor aim normalize(u, -v, plane), because
    the consumer flips y once.
    """
    theta = math.radians(yaw_deg)
    cos_t, sin_t = math.cos(theta), math.sin(theta)
    seq = 0
    for u, v in node_positions(grid, spacing):
        intended = (u, v)
        ax, ay, az = u, -v, plane
        n = math.sqrt(ax * ax + ay * ay + az * az)
        ax, ay, az = ax / n, ay / n, az / n
        if yaw_deg:
            ax, az = cos_t * ax - sin_t * az, sin_t * ax + cos_t * az
        for dwell in range(frames_per_node):
            flags = 1
            if dwell == 3:
                flags |= 2          # pressed, one frame only (an edge)
            elif dwell == 5:
                flags |= 4          # released
            elif dwell == 6:
                flags |= 8          # pinched
            yield (f"HVPP1 {seq} {1_700_000_000_000_000_000 + seq * 100_000_000} "
                   f"{flags} {ax:.4f} {ay:.4f} {az:.4f} "
                   f"0.0000 0.0000 0.0000 80.0 95.0"), intended
            seq += 1


class Consumer:
    """PointerReceiver.Parse + PointerTargetTest.TryHitPlane, line for line."""

    def __init__(self, plane, grid, spacing, convert_to_head,
                 yaw_deg, origin_at_tip, hand_length, fault):
        self.plane = plane
        self.grid = grid
        self.spacing = spacing
        self.convert = convert_to_head
        self.yaw = yaw_deg
        self.at_tip = origin_at_tip
        self.hand_length = hand_length
        self.fault = fault

        self.tracked = False
        self.pinched = False
        self.origin = (0.0, 0.0, 0.0)
        self.direction = (0.0, 0.0, 1.0)
        self.shots = []
        # In self-test the intended node is known exactly. Nearest-node scoring
        # cannot see an axis error at all: the 5x5 grid is symmetric, so a
        # mirrored ray lands exactly on another dot and scores 0.0 cm. The
        # first version of this file passed both mirror-x and no-y-flip for
        # that reason.
        self.expected = None
        self.dropped = 0
        self.last_seq = -1
        self.bad_lines = 0

    # -- PointerReceiver.TryVec: vendor (x right, y DOWN, z forward) -> Unity --
    def _axes(self, x, y, z):
        if self.fault == "no-y-flip":
            return (x, y, z)
        return (x, -y, z)

    # -- PointerReceiver.LeftEyeToHead: yaw about the vertical, xz plane only --
    def _yaw(self, v):
        theta = math.radians(self.yaw)
        c, s = math.cos(theta), math.sin(theta)
        x, y, z = v
        return (c * x - s * z, y, s * x + c * z)

    def parse(self, line):
        f = line.split(" ")
        if len(f) < 4 or f[0] != "HVPP1":
            self.bad_lines += 1
            return
        try:
            seq = int(f[1])
            int(f[2])                      # t_ns, parsed but unused here
            flags = int(f[3])
        except ValueError:
            self.bad_lines += 1
            return

        if self.last_seq >= 0 and seq != self.last_seq + 1:
            self.dropped += max(0, seq - self.last_seq - 1)
        self.last_seq = seq
        self.pinched = (flags & 8) != 0

        if len(f) >= 11:
            try:
                ax, ay, az = (float(f[4]), float(f[5]), float(f[6]))
                ox, oy, oz = (float(f[7]), float(f[8]), float(f[9]))
            except ValueError:
                self.bad_lines += 1
                return
            aim = self._axes(ax, ay, az)
            origin = self._axes(ox, oy, oz)
            if self.fault == "mirror-x":
                aim = (-aim[0], aim[1], aim[2])
            if self.fault == "double-yaw":
                aim = self._yaw(self._yaw(aim))
            if self.convert:
                aim = self._yaw(aim)
                origin = self._yaw(origin)
            n = math.sqrt(sum(c * c for c in aim)) or 1.0
            direction = tuple(c / n for c in aim)
            if self.at_tip:
                origin = tuple(origin[i] + direction[i] * self.hand_length
                               for i in range(3))
            self.tracked = True
            self.direction = direction
            self.origin = origin
        else:
            self.tracked = False

        if flags & 2:
            self.on_pressed()

    def hit_plane(self):
        if not self.tracked:
            return None
        if abs(self.direction[2]) < 1e-3:
            return None
        t = (self.plane - self.origin[2]) / self.direction[2]
        if t <= 0:
            return None
        return (self.origin[0] + self.direction[0] * t,
                self.origin[1] + self.direction[1] * t)

    def nearest_node(self, p):
        half = (self.grid - 1) * 0.5 * self.spacing
        ix = round((p[0] + half) / self.spacing)
        iy = round((p[1] + half) / self.spacing)
        ix = min(max(ix, 0), self.grid - 1)
        iy = min(max(iy, 0), self.grid - 1)
        return (ix * self.spacing - half, iy * self.spacing - half), (ix, iy)

    def on_pressed(self):
        p = self.hit_plane()
        if p is None:
            self.shots.append((None, None, None, None))
            return
        node, idx = self.nearest_node(p)
        target = self.expected if self.expected is not None else node
        err_cm = math.hypot(p[0] - target[0], p[1] - target[1]) * 100.0
        self.shots.append((err_cm, p, target, idx))


def cross_check(script_dir):
    """Compare the .cs defaults with the ones compiled into this file."""
    problems = []
    checks = [
        ("unity/PointerReceiver.cs", r"public int port = (\d+)", PORT, "port"),
        ("unity/PointerReceiver.cs",
         r"public float leftEyeYawDeg = ([\d.]+)f", LEFT_EYE_YAW_DEG,
         "leftEyeYawDeg"),
        ("unity/PointerReceiver.cs",
         r"public bool convertToHeadFrame = (true|false)",
         "false", "convertToHeadFrame default"),
        ("unity/PointerTargetTest.cs",
         r"public float planeDistance = ([\d.]+)f", PLANE, "planeDistance"),
        ("unity/PointerTargetTest.cs",
         r"public int gridSize = (\d+)", GRID, "gridSize"),
        ("unity/PointerTargetTest.cs",
         r"public float gridSpacing = ([\d.]+)f", SPACING, "gridSpacing"),
    ]
    for path, pattern, expected, label in checks:
        full = os.path.join(script_dir, path)
        if not os.path.exists(full):
            problems.append(f"{label}: {path} 不存在")
            continue
        text = open(full).read()
        m = re.search(pattern, text)
        if not m:
            problems.append(f"{label}: 在 {path} 里没找到（字段改名了？）")
            continue
        got = m.group(1)
        if str(expected) != got:
            problems.append(f"{label}: .cs 是 {got}，本工具是 {expected}")
    return problems


def ascii_grid(consumer):
    grid = consumer.grid
    cells = {}
    for err, _hit, _node, idx in consumer.shots:
        if idx is None:
            continue
        cells.setdefault(idx, []).append(err)
    lines = []
    for iy in range(grid - 1, -1, -1):
        row = []
        for ix in range(grid):
            vals = cells.get((ix, iy))
            if not vals:
                row.append("  .  ")
            else:
                row.append(f"{max(vals):5.2f}"[:5].rjust(5))
        lines.append(" ".join(row))
    return lines


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--self-test", action="store_true",
                    help="generate packets in memory and check them")
    ap.add_argument("--live", action="store_true",
                    help="listen on the UDP port instead")
    ap.add_argument("--port", type=int, default=PORT)
    ap.add_argument("--seconds", type=float, default=30.0)
    ap.add_argument("--plane", type=float, default=PLANE)
    ap.add_argument("--grid", type=int, default=GRID)
    ap.add_argument("--spacing", type=float, default=SPACING)
    ap.add_argument("--yaw-deg", type=float, default=LEFT_EYE_YAW_DEG)
    ap.add_argument("--convert-to-head", action="store_true",
                    help="apply the 22.6 deg yaw like convertToHeadFrame")
    ap.add_argument("--origin-at-tip", action="store_true")
    ap.add_argument("--hand-length", type=float, default=0.11)
    ap.add_argument("--synth-yaw", type=float, default=0.0,
                    help="yaw baked into the synthetic packets, vendor frame")
    ap.add_argument("--inject-fault", default="none",
                    choices=["none", "mirror-x", "double-yaw", "no-y-flip"],
                    help="break the maths on purpose; the checker must FAIL")
    ap.add_argument("--cross-check", action="store_true",
                    help="compare the .cs defaults with this file")
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args()

    consumer = Consumer(args.plane, args.grid, args.spacing,
                        args.convert_to_head, args.yaw_deg,
                        args.origin_at_tip, args.hand_length, args.inject_fault)

    if args.self_test:
        for line, intended in synth_packets(args.plane, args.grid, args.spacing,
                                            yaw_deg=args.synth_yaw):
            consumer.expected = intended
            consumer.parse(line)
    elif args.live:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind(("0.0.0.0", args.port))
        sock.settimeout(0.5)
        print(f"listening on udp/{args.port} for {args.seconds:.0f}s "
              f"(plane {args.plane:.2f} m)")
        t0 = time.monotonic()
        while time.monotonic() - t0 < args.seconds:
            try:
                data, addr = sock.recvfrom(512)
            except socket.timeout:
                continue
            before = len(consumer.shots)
            consumer.parse(data.decode("ascii", "replace"))
            if len(consumer.shots) > before and not args.quiet:
                err = consumer.shots[-1][0]
                print(f"  press #{len(consumer.shots)}  "
                      + (f"error {err:.2f} cm" if err is not None
                         else "no usable ray"))
    else:
        ap.error("choose --self-test or --live")

    errs = [s[0] for s in consumer.shots if s[0] is not None]
    missing = sum(1 for s in consumer.shots if s[0] is None)
    print()
    print(f"packets parsed   {consumer.last_seq + 1 if consumer.last_seq >= 0 else 0}"
          f"   bad lines {consumer.bad_lines}   dropped {consumer.dropped}")
    print(f"presses          {len(consumer.shots)}"
          + (f"   ({missing} had no usable ray)" if missing else ""))
    if errs:
        errs_sorted = sorted(errs)
        print(f"error cm         min {errs_sorted[0]:.4f}   "
              f"mean {sum(errs) / len(errs):.4f}   "
              f"max {errs_sorted[-1]:.4f}")
        print()
        print(f"per-node max error on the {args.grid}x{args.grid} grid "
              f"(top row = +y):")
        for row in ascii_grid(consumer):
            print("   " + row)

    ok = bool(errs) and max(errs) < 0.1 and not missing
    print()
    print("PASS" if ok else "FAIL")
    if not ok and errs and max(errs) >= 0.1:
        print("  误差超过 0.1 cm：注入的错或在 --convert-to-head / 轴映射上找原因")

    if args.cross_check:
        problems = cross_check(os.path.dirname(os.path.dirname(
            os.path.abspath(__file__))))
        print()
        if problems:
            print("cross-check vs .cs: FAIL")
            for p in problems:
                print("  " + p)
            return 2
        print("cross-check vs .cs: 全部一致")

    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
