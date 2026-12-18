#!/usr/bin/env python3
"""Record the HVPP1 stream and say what the aim vector actually is.

Unity answers "did the ray land on the dot". That is the right question at the
end, and the wrong one while the pose is still being learned: a flat hand with
the fingers up produces a perfectly well-formed ray pointing at the ceiling,
and the only visible symptom is a shot at node (0,4) with a 141 cm error.

So this prints the vector in words a person can act on:

    pitch  +62 deg   (up)     how far the ray is above the camera axis
    yaw    -12 deg   (left)   how far it is to the side
    hit@1.20m  (-0.21, +1.66) m   where it crosses that plane
    wrist 0.11 m from camera      a hand this close is half out of frame

Positive pitch is up, positive yaw is to the right, both relative to the LEFT
CAMERA axis -- which points 22.6 deg to the user's left of "straight ahead".

usage:
    python3 tools/aim_recorder.py --seconds 90
    python3 tools/aim_recorder.py --hit-plane 1.2 --quiet
"""

import argparse
import math
import socket
import sys
import time


def parse(line):
    f = line.split()
    if len(f) < 4 or f[0] != "HVPP1":
        return None
    try:
        rec = {"seq": int(f[1]), "flags": int(f[3]),
               "tracked": bool(int(f[3]) & 1),
               "pressed": bool(int(f[3]) & 2),
               "released": bool(int(f[3]) & 4),
               "pinched": bool(int(f[3]) & 8)}
    except (ValueError, IndexError):
        return None
    if len(f) >= 11:
        try:
            ax, ay, az = (float(v) for v in f[4:7])
            ox, oy, oz = (float(v) for v in f[7:10])
            rec["aim"] = (ax, ay, az)
            rec["origin"] = (ox, oy, oz)
        except ValueError:
            return None
    return rec


def describe(rec, plane):
    """Vendor frame: x right, y DOWN, z forward. Report in human terms."""
    ax, ay, az = rec["aim"]
    ox, oy, oz = rec["origin"]
    n = math.sqrt(ax * ax + ay * ay + az * az) or 1.0
    ax, ay, az = ax / n, ay / n, az / n
    pitch = math.degrees(math.asin(max(-1.0, min(1.0, -ay))))   # -ay is up
    horiz = math.sqrt(ax * ax + az * az) or 1e-9
    yaw = math.degrees(math.atan2(ax, az))
    wrist = math.sqrt(ox * ox + oy * oy + oz * oz)
    if abs(az) < 1e-3:
        hit = float("nan"), float("nan")
    else:
        t = (plane - oz) / az
        hit = (ox + ax * n * t, oy + ay * n * t) if t > 0 else (float("nan"),) * 2
    return pitch, yaw, hit, wrist, horiz


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=47811)
    ap.add_argument("--seconds", type=float, default=90.0)
    ap.add_argument("--hit-plane", type=float, default=1.2)
    ap.add_argument("--quiet", action="store_true", help="only presses and the summary")
    ap.add_argument("--every", type=float, default=1.0, help="seconds between status lines")
    ap.add_argument("--out", default="", help="also append raw lines here")
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("0.0.0.0", args.port))
    sock.settimeout(0.5)

    out = open(args.out, "a") if args.out else None
    tracked = 0
    total = 0
    pitches, yaws, hits, wrists = [], [], [], []
    presses = 0
    t_start = time.monotonic()
    last_status = 0.0

    print(f"listening on {args.port} for {args.seconds:.0f}s, plane {args.hit_plane:.2f} m")
    try:
        while time.monotonic() - t_start < args.seconds:
            try:
                payload, _ = sock.recvfrom(1024)
            except socket.timeout:
                continue
            line = payload.decode("ascii", "replace").strip()
            if out:
                out.write(f"{time.time():.3f} {line}\n")
            rec = parse(line)
            if rec is None:
                continue
            total += 1
            if not rec["tracked"]:
                continue
            tracked += 1
            pitch, yaw, hit, wrist, _ = describe(rec, args.hit_plane)
            pitches.append(pitch)
            yaws.append(yaw)
            hits.append(hit)
            wrists.append(wrist)

            if rec["pressed"]:
                presses += 1
                print(f"PRESS {presses}: pitch {pitch:+5.1f} deg  yaw {yaw:+6.1f} deg  "
                      f"hit@ {hit[0]:+.3f},{hit[1]:+.3f} m  wrist {wrist:.2f} m")

            now = time.monotonic() - t_start
            if not args.quiet and now - last_status >= args.every:
                last_status = now
                print(f"[{now:5.1f}s] pitch {pitch:+6.1f}  yaw {yaw:+6.1f}  "
                      f"hit {hit[0]:+.3f},{hit[1]:+.3f}  wrist {wrist:.2f}  "
                      f"tracked {tracked}/{total}")
    except KeyboardInterrupt:
        pass
    finally:
        sock.close()
        if out:
            out.close()

    print()
    if not tracked:
        print("no tracked frame arrived -- hand out of frame, too dark, or the "
              "probe is not sending to this machine")
        return 1

    def stat(values):
        mean = sum(values) / len(values)
        sd = math.sqrt(sum((v - mean) ** 2 for v in values) / len(values))
        return mean, sd, min(values), max(values)

    pm, ps, plo, phi = stat(pitches)
    ym, ys, ylo, yhi = stat(yaws)
    hx = [h[0] for h in hits if not math.isnan(h[0])]
    hy = [h[1] for h in hits if not math.isnan(h[1])]
    print(f"tracked   {tracked}/{total} packets ({100.0 * tracked / max(total, 1):.0f}%)")
    print(f"presses   {presses}")
    print(f"pitch     mean {pm:+.1f} deg  sd {ps:.2f}  range {plo:+.1f}..{phi:+.1f}")
    print(f"yaw       mean {ym:+.1f} deg  sd {ys:.2f}  range {ylo:+.1f}..{yhi:+.1f}")
    print(f"wrist     mean {sum(wrists) / len(wrists):.2f} m  "
          f"range {min(wrists):.2f}..{max(wrists):.2f} m from camera")
    if hx:
        print(f"hit@pm   x mean {sum(hx) / len(hx):+.3f}  sd {stat(hx)[1]:.4f} m")
        print(f"         y mean {sum(hy) / len(hy):+.3f}  sd {stat(hy)[1]:.4f} m")
        spread_x = max(hx) - min(hx)
        spread_y = max(hy) - min(hy)
        print(f"spread   {spread_x * 100:.1f} x {spread_y * 100:.1f} cm "
              f"(hand still? this is the repeatability)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
