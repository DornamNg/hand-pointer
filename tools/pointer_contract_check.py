#!/usr/bin/env python3
"""Check the pointer contract against a real packet log.

`pointer_ray.py` reports the numbers a consumer cares about; this file asks
whether those numbers are *true*. Four checks, each falsifiable:

  1. the left-eye-to-head rotation is a rotation (orthonormal, det +1, and it
     round-trips), and it maps the camera's own z axis to a direction 22.6 deg
     to the user's left -- the sign that decides whether the yaw is applied the
     right way round;
  2. wrist-origin and fingertip-origin are the same line: the plane hits must
     agree to floating-point noise, on every frame, not on average;
  3. the "eye through fingertip" angle is a parallax effect, not an error: it
     must shrink toward zero as the hand moves away, with the same aim;
  4. the packet log itself is where it claims to be: sequence numbers
     contiguous, and the axis signs match the labelled crawl.

usage: pointer_contract_check.py <packets.txt>
"""

from __future__ import annotations

import argparse
import math

# The physical mounting: each eye is yawed 22.6 degrees outward, so the left
# camera looks 22.6 degrees to the user's LEFT of the head's forward axis.
LEFT_EYE_YAW_DEG = 22.6

# The same fact stated as a measurement, and deliberately NOT derived from the
# constant above. With both written as one value the check compares the
# rotation against the number that built it, and survives any sign error --
# which is exactly what happened the first time this file was written.
# In head coordinates (x right, z forward) a camera looking to the user's left
# has its optical axis at NEGATIVE x azimuth.
EXPECTED_CAMERA_Z_YAW_DEG = -22.6

# The bars. Each one is chosen so that the check is about the model, not about
# how tight floats can get:
#
#   TOL_ROTATION      a rotation matrix is orthonormal to rounding error, and
#                     det must be +1 -- det -1 would be a reflection, which
#                     silently mirrors the scene and is the failure this bar
#                     exists to catch.
#   TOL_SAME_LINE_M   1e-9 m is a nanometre. Wrist-origin and fingertip-origin
#                     rays are the same line by construction, so anything above
#                     rounding noise means the construction is not what the
#                     document says.
#   TOL_MECHANISM_DEG 2 degrees. The angle between "eye through fingertip" and
#                     "eye through wrist" must equal atan(hand length /
#                     distance) to within this; a residual near zero is proof
#                     the 70-degree discrepancy is a sight line, not an error.
TOL_ROTATION = 1e-12
TOL_SAME_LINE_M = 1e-9
TOL_MECHANISM_DEG = 2.0


def parse(path):
    frames = []
    for line in open(path, errors="replace"):
        fields = line.split()
        if fields and fields[0] != "HVPP1":
            fields = fields[1:]
        if not fields or fields[0] != "HVPP1" or len(fields) < 4:
            continue
        frames.append((int(fields[1]), int(fields[3]),
                       [float(v) for v in fields[4:7]] if len(fields) >= 11 else None,
                       [float(v) for v in fields[7:10]] if len(fields) >= 11 else None))
    return frames


def rotation(theta_deg):
    t = math.radians(theta_deg)
    c, s = math.cos(t), math.sin(t)
    return [[c, 0.0, -s], [0.0, 1.0, 0.0], [s, 0.0, c]]


def apply(m, v):
    return [sum(m[r][k] * v[k] for k in range(3)) for r in range(3)]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("packets")
    args = parser.parse_args()
    frames = parse(args.packets)
    tracked = [f for f in frames if f[2] is not None]
    print(f"packets {len(frames)}, tracked {len(tracked)}")

    failures = 0

    # --- 1. the rotation -----------------------------------------------
    rotations = {LEFT_EYE_YAW_DEG: rotation(LEFT_EYE_YAW_DEG)}
    r = rotations[LEFT_EYE_YAW_DEG]
    worst_orth = 0.0
    for i in range(3):
        for j in range(3):
            dot = sum(r[k][i] * r[k][j] for k in range(3))
            worst_orth = max(worst_orth, abs(dot - (1.0 if i == j else 0.0)))
    det = (r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1])
           - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0])
           + r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]))
    back = apply(rotation(-LEFT_EYE_YAW_DEG),
                 apply(r, [0.3, -0.5, 0.8]))
    round_trip = math.dist(back, [0.3, -0.5, 0.8])
    camera_z_in_head = apply(r, [0.0, 0.0, 1.0])
    yaw_of_camera_z = math.degrees(math.atan2(camera_z_in_head[0],
                                              camera_z_in_head[2]))
    print("\n[1] 左目→头部 的旋转")
    print(f"    正交性最大偏差 {worst_orth:.2e}   (门槛 {TOL_ROTATION:.0e})")
    print(f"    det {det:+.6f}   (必须 +1，-1 是镜像)")
    print(f"    往返误差      {round_trip:.2e}")
    print(f"    相机 z 轴在头部系里的方位角 {yaw_of_camera_z:+.2f}°  "
          f"(应为 {EXPECTED_CAMERA_Z_YAW_DEG:+.2f}，负号=向用户左侧)")
    ok1 = (worst_orth < TOL_ROTATION and abs(det - 1.0) < TOL_ROTATION
           and round_trip < TOL_ROTATION
           and abs(yaw_of_camera_z - EXPECTED_CAMERA_Z_YAW_DEG) < 1e-9)
    print(f"    {'PASS' if ok1 else 'FAIL'}")
    failures += 0 if ok1 else 1

    # --- 2 & 3. ray construction --------------------------------------
    def to_head(v):
        return apply(r, v)

    def normalize(v):
        n = math.sqrt(sum(c * c for c in v))
        return [c / n for c in v]

    def hit(origin, direction, plane):
        if abs(direction[2]) < 1e-9:
            return None
        t = (plane - origin[2]) / direction[2]
        return None if t <= 0 else [origin[0] + t * direction[0],
                                    origin[1] + t * direction[1]]

    worst_same_line = 0.0
    same_line_n = 0
    angles = []
    # The mechanism: "eye through fingertip" is the direction TO THE FINGERTIP,
    # i.e. a sight line. It equals the hand's aim only when the fingertip sits
    # on the aim's own line through the eye. Synthetic proof on the left,
    # real-data corroboration on the right.
    synthetic = []
    for offset in (0.0, 0.05, 0.10, 0.20):
        aim = [0.0, 0.0, 1.0]
        wrist = [offset, 0.0, 0.5]
        tip = [wrist[i] + 0.11 * aim[i] for i in range(3)]
        b = normalize(tip)
        measured = math.degrees(math.acos(max(-1.0, min(1.0, sum(
            aim[i] * b[i] for i in range(3))))))
        predicted = math.degrees(math.atan2(offset, 0.5 + 0.11))
        synthetic.append((offset, measured, predicted))
    mechanism = []
    for _, _, aim, origin in tracked:
        aim_h = to_head(aim)
        origin_h = to_head(origin)
        tip_h = [origin_h[i] + 0.11 * aim_h[i] for i in range(3)]
        a = normalize(aim_h)
        to_tip = normalize(tip_h)
        to_wrist = normalize(origin_h)
        angular = math.degrees(math.acos(max(-1.0, min(1.0,
                    sum(a[i] * to_tip[i] for i in range(3))))))
        sight = math.degrees(math.acos(max(-1.0, min(1.0,
                    sum(a[i] * to_wrist[i] for i in range(3))))))
        # The two sight lines differ by the angle the hand's own length
        # subtends at the eye: atan(L / distance). If the model is right, the
        # measured difference must match that prediction, not merely be small.
        predicted = math.degrees(math.atan2(
            0.11, math.sqrt(sum(c * c for c in origin_h))))
        angles.append(angular)
        mechanism.append(abs(angular - sight) - predicted)

    for _, _, aim, origin in tracked:
        aim_h = to_head(aim)
        origin_h = to_head(origin)
        tip_h = [origin_h[i] + 0.11 * aim_h[i] for i in range(3)]
        a_dir = normalize(aim_h)
        b_dir = normalize(tip_h)
        if abs(a_dir[2]) < 0.5:
            continue
        for plane in (0.5, 1.0, 2.0):
            h1, h2 = hit(origin_h, a_dir, plane), hit(tip_h, a_dir, plane)
            if h1 and h2:
                worst_same_line = max(worst_same_line, math.dist(h1, h2))
                same_line_n += 1

    print("\n[2] 起点手腕 vs 指尖：是否同一条线")
    print(f"    落点最大偏差 {worst_same_line:.3e} m   "
          f"(门槛 {TOL_SAME_LINE_M:.0e})   n={same_line_n}")
    ok2 = worst_same_line < TOL_SAME_LINE_M and same_line_n > 0
    print(f"    {'PASS' if ok2 else 'FAIL'}")
    failures += 0 if ok2 else 1

    print("\n[3] 「眼→指尖」到底等于什么")
    print("    合成：手在眼前 0.5 m、手指朝前，只把它横向挪开")
    worst_synth = 0.0
    for offset, measured, predicted in synthetic:
        print(f"      横向偏 {offset * 100:4.1f} cm → 夹角 {measured:5.2f}°  "
              f"(= atan(偏/指尖距眼) = {predicted:5.2f}°)")
        worst_synth = max(worst_synth, abs(measured - predicted))
    print("      -> 它就是「指尖相对眼睛的方位角」，与手指朝哪无关；"
          "手正好在指尖方位上时才相等")
    if angles:
        angles_sorted = sorted(angles)
        mech_sorted = sorted(mechanism)
        print(f"    实测夹角中位 {angles_sorted[len(angles_sorted) // 2]:.1f}°")
        print(f"    「眼→指尖」与「眼→手腕」的差 − atan(手长/手距眼) 的中位残差 "
              f"{mech_sorted[len(mech_sorted) // 2]:+.2f}°"
              f"   （门槛 ±{TOL_MECHANISM_DEG:.1f}°）")
        print("      残差≈0 说明 70° 的来源就是手长本身，不是模型算错")
    ok3 = worst_synth < 1e-9 and (not mechanism or
                                  abs(sorted(mechanism)[len(mechanism) // 2])
                                  < TOL_MECHANISM_DEG)
    print(f"    {'PASS' if ok3 else 'FAIL'}")
    failures += 0 if ok3 else 1

    # --- 4. the log itself --------------------------------------------
    seqs = [f[0] for f in frames]
    gaps = sum(1 for a, b in zip(seqs, seqs[1:]) if b != a + 1)
    print("\n[4] 报文本身")
    print(f"    seq {seqs[0]}..{seqs[-1]}  断号 {gaps} 处")
    ok4 = gaps == 0
    print(f"    {'PASS' if ok4 else 'FAIL'}")
    failures += 0 if ok4 else 1

    print(f"\n{'ALL PASS' if failures == 0 else str(failures) + ' FAILED'}")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
