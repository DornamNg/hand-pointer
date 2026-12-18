"""End-to-end reference pipeline: capture -> stereo landmarks -> pinch -> cursor.

This is the frozen version of what was validated by hand on 2026-12-09. Every
number below was measured on a real capture, and the doc that explains them is
docs/hand-tracking-pipeline.md. Run it as:

    python3 -m tools.hand_tracking CAPTURE.hvrds [--video out.mp4] [--trace out.jsonl]

Stages, in order, none of them optional:

    0  capture   bright frames only; first 10 fed but not measured (AE settling)
    1  detect    left + right eye, raw and CLAHE both every frame, four trackers
    2  stereo    KB4 unproject -> closest point -> (point, depth, ray gap)
    3  gate      ray gap > 15 mm -> hold state, do not update the gap
    4  pinch     median-5 of the 3D gap, 45/55 mm, latched, 6-frame refractory
    5  cursor    One Euro + 1.2 px dead zone, relative, 5x gain to the panel

The pipeline never aborts on a bad frame; it records why a frame contributed
nothing in the trace. A run is judged on the summary block, and the acceptance
ranges for those numbers are in the doc.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import cv2
import numpy as np

from .capture import DEFAULT_WARMUP_BRIGHT_FRAMES, EYE_H, EYE_W, bright_frames, eye_image
from .cursor import DEADZONE_PX, SCREEN_H, SCREEN_W, RelativeCursor
from .detect import EyeDetector, index_extension, palm_width_px, pinch_ratio
from .gesture import PinchConfig, PinchDetector
from .stereo import StereoRig

DEFAULT_CALIBRATION = Path(__file__).resolve().parents[2] / "dataset/calibration/calibration.bin"
DEFAULT_BRIGHT_FPS = 15.0
CURSOR_EYE = 0            # left eye drives the pointer; it is the left camera's frame


def _draw_skeleton(image, points, connections, colour=(0, 200, 0)):
    for a, b in connections:
        cv2.line(image, tuple(points[a].astype(int)), tuple(points[b].astype(int)), colour, 1)


def _panel(width=EYE_W, height=EYE_H):
    return np.full((height, width, 3), 22, np.uint8)


def run(args) -> int:
    rig = StereoRig.load(args.calibration)
    frames = bright_frames(args.capture)
    if args.frames:
        frames = frames[:args.frames]
    if len(frames) <= args.warmup:
        print("error: capture is shorter than the warmup", file=sys.stderr)
        return 1

    pinch = PinchDetector(PinchConfig(enter_mm=args.enter, release_mm=args.release,
                                      max_ray_gap_mm=args.max_ray_gap))
    cursor = RelativeCursor(deadzone_px=args.deadzone)
    writer = None
    trace = []
    presses, releases = [], []
    left_hits = right_hits = both_hits = 0
    depths, gaps, ray_gaps = [], [], []
    cursor_positions = []
    hand_present = []
    previous_ts = None

    with EyeDetector(use_clahe=args.clahe) as left_eye, EyeDetector(use_clahe=args.clahe) as right_eye:
        for frame in frames:
            gray_l = eye_image(frame.payload, 0)
            gray_r = eye_image(frame.payload, 1)
            points_l, score_l, variant_l = left_eye.detect(gray_l)
            points_r, score_r, variant_r = right_eye.detect(gray_r)
            if frame.bright_index < args.warmup:
                # preroll: the trackers have seen it, we do not trust it
                continue

            dt = 1.0 / DEFAULT_BRIGHT_FPS
            if previous_ts is not None:
                dt = max((frame.timestamp_ns - previous_ts) / 1e9, 1e-3)
            previous_ts = frame.timestamp_ns

            row = {"i": frame.bright_index, "ts": frame.timestamp_ns,
                   "exposure_us": frame.exposure_us,
                   "left": points_l is not None, "right": points_r is not None,
                   "variant": [variant_l, variant_r]}

            if points_l is not None:
                left_hits += 1
            if points_r is not None:
                right_hits += 1
            both = points_l is not None and points_r is not None
            both_hits += both

            gap_mm = ray_gap_mm = depth_m = None
            if both:
                tip = rig.triangulate(points_l[8], points_r[8])
                thumb = rig.triangulate(points_l[4], points_r[4])
                if tip is not None and thumb is not None:
                    depth_m = tip["depth_m"]
                    ray_gap_mm = tip["ray_gap_mm"]
                    gap_mm = float(np.linalg.norm(tip["point"] - thumb["point"]) * 1000.0)
                    depths.append(depth_m)
                    gaps.append(gap_mm)
                    ray_gaps.append(ray_gap_mm)
                    row.update({"depth_m": depth_m, "gap_mm": gap_mm,
                                "ray_gap_mm": ray_gap_mm,
                                "score": min(score_l, score_r)})
            # -- pinch: needs a 3D gap, but the extension gate works off 2D --
            extension = index_extension(points_l if points_l is not None else points_r) \
                if (points_l is not None or points_r is not None) else 0.0
            event = pinch.update(frame.bright_index, gap_mm, extension,
                                 ray_gap_mm if args.gate_rays else None)
            if event.pressed:
                presses.append(frame.bright_index)
            if event.released:
                releases.append(frame.bright_index)
            row.update({"pinch": pinch.pinched, "reason": event.reason,
                        "median_gap_mm": pinch.median_gap_mm})

            # -- cursor: one fixed eye, never both -------------------------------
            # Switching eyes mid-stream is not a fusion, it is a 92 px jump: at
            # 30 cm the disparity is fx*baseline/Z = 235.1*0.1216/0.309. So the
            # pointer reads a single eye and simply holds when that eye misses.
            driver = points_l if args.cursor_eye == 0 else points_r
            if driver is not None:
                position = cursor.update(driver[8], dt, frozen=pinch.pinched)
                row["tip_px"] = driver[8].tolist()
                row["tip_filtered_px"] = cursor.filter.x.tolist()
                row["pinch_ratio"] = pinch_ratio(driver)
                row["ext"] = extension
                row["palm_px"] = palm_width_px(driver)
            else:
                position = cursor.hold(dt)
            cursor_positions.append(position.tolist())
            hand_present.append(driver is not None)
            row["cursor"] = position.tolist()
            trace.append(row)

            if args.video:
                view = _panel()
                if driver is not None:
                    eye_gray = gray_l if args.cursor_eye == 0 else gray_r
                    view = cv2.cvtColor(cv2.cvtColor(eye_gray, cv2.COLOR_GRAY2RGB),
                                        cv2.COLOR_RGB2BGR)
                    _draw_skeleton(view, driver, left_eye.connections)
                    cv2.circle(view, tuple(driver[8].astype(int)), 4, (255, 120, 0), -1)
                cv2.putText(view, event.reason[:40], (8, 22),
                            cv2.FONT_HERSHEY_SIMPLEX, 0.45, (0, 255, 255), 1)
                if pinch.pinched:
                    cv2.putText(view, "PINCHED", (8, 46), cv2.FONT_HERSHEY_SIMPLEX,
                                0.7, (0, 0, 255), 2)
                canvas = _panel()
                sx, sy = EYE_W / SCREEN_W, EYE_H / SCREEN_H
                cv2.drawMarker(canvas, (int(position[0] * sx), int(position[1] * sy)),
                               (0, 0, 255) if pinch.pinched else (0, 255, 0),
                               cv2.MARKER_CROSS, 14, 2)
                cv2.putText(canvas, f"presses {len(presses)}", (8, 22),
                            cv2.FONT_HERSHEY_SIMPLEX, 0.5, (200, 200, 200), 1)
                frame_out = np.hstack([view, canvas])
                if writer is None:
                    writer = cv2.VideoWriter(args.video, cv2.VideoWriter_fourcc(*"mp4v"),
                                             DEFAULT_BRIGHT_FPS,
                                             (frame_out.shape[1], frame_out.shape[0]))
                writer.write(frame_out)

    if writer is not None:
        writer.release()

    if args.trace:
        with open(args.trace, "w") as handle:
            for row in trace:
                handle.write(json.dumps(row) + "\n")

    if args.gaps_out:
        # Flat format for `hand-pointer-pinch-replay`: one frame per line,
        # `frame gap_mm ray_gap_mm index_extension`, `nan` when not measured.
        with open(args.gaps_out, "w") as handle:
            for row in trace:
                gap = row.get("gap_mm")
                ray_gap = row.get("ray_gap_mm")
                extension = row.get("ext")
                handle.write(f"{row['i']} "
                             f"{'nan' if gap is None else f'{gap:.6f}'} "
                             f"{'nan' if ray_gap is None else f'{ray_gap:.6f}'} "
                             f"{'nan' if extension is None else f'{extension:.6f}'}\n")

    # ---------------- summary ----------------
    total = len(trace)
    print(f"capture            {args.capture}")
    print(f"bright frames      {total} measured, {args.warmup} preroll")
    print(f"detection          left {100.0 * left_hits / total:5.1f}%   "
          f"right {100.0 * right_hits / total:5.1f}%   both {100.0 * both_hits / total:5.1f}%")
    print(f"calibration        baseline {rig.baseline_mm:.2f} mm")
    if depths:
        ray = np.array(ray_gaps)
        print(f"depth              median {np.median(depths):.3f} m")
        print(f"ray gap            median {np.median(ray):.1f} mm   "
              f"p90 {np.percentile(ray, 90):.1f} mm   "
              f"> {args.max_ray_gap:.0f} mm on {100.0 * (ray > args.max_ray_gap).mean():.1f}% of both-eye frames")
        gap = np.array(gaps)
        print(f"3D thumb-index gap min {gap.min():.1f}  p10 {np.percentile(gap, 10):.1f}  "
              f"median {np.median(gap):.1f}  p90 {np.percentile(gap, 90):.1f}  max {gap.max():.1f} mm")
    else:
        print("depth              no frame had both eyes")
    print(f"pinch presses      {len(presses)} at {presses}")
    print(f"pinch releases     {len(releases)}")
    if cursor_positions:
        positions = np.array(cursor_positions)
        window = _pick_window(positions, np.array(hand_present), args.static)
        if window is None:
            print("cursor hold        no 60-frame stretch with a hand in it")
        else:
            a, b, label = window
            held = positions[a:b]
            raw = np.array([row["tip_px"] for row in trace[a:b] if "tip_px" in row])
            smooth = np.array([row["tip_filtered_px"] for row in trace[a:b]
                               if "tip_filtered_px" in row])
            if len(held) > 1:
                step = np.linalg.norm(np.diff(held, axis=0), axis=1)
                print(f"cursor hold ({label})  frames {a}:{b}   "
                      f"net {np.linalg.norm(held[-1] - held[0]):.2f} panel px   "
                      f"step p95 {np.percentile(step, 95):.2f} panel px")
            if len(raw) > 1:
                raw_step = np.linalg.norm(np.diff(raw, axis=0), axis=1)
                smooth_step = np.linalg.norm(np.diff(smooth, axis=0), axis=1)
                # Frame-to-frame step, not std: the hand drifts slowly even when
                # the user is trying to hold still, and that drift inflates std
                # while contributing nothing to perceived jitter.
                print(f"hand jitter        raw step p95 {np.percentile(raw_step, 95):.2f} px   "
                      f"filtered p95 {np.percentile(smooth_step, 95):.2f} px   "
                      f"net drift {np.linalg.norm(smooth[-1] - smooth[0]):.2f} px  "
                      f"(camera px, {len(raw)} frames)")
            else:
                print("hand jitter        no detection inside the window")
        print(f"cursor travel      {np.linalg.norm(np.diff(positions, axis=0), axis=1).sum():.0f} panel px")
    return 0


def _pick_window(positions: np.ndarray, hand_present: np.ndarray, spec: str, width: int = 60):
    """`auto` = the quietest `width` frames that all have a hand in them.

    A capture recorded for pinch testing never asks the user to hold still, and
    no-hand frames freeze the pointer trivially. So: only windows where every
    frame has a detection, then the smallest total travel. What is left is an
    upper bound on drift during slow motion, and it is labelled that way.
    """
    if spec != "auto":
        a, b = (int(v) for v in spec.split(":"))
        return a, b, "explicit"
    if len(positions) <= width:
        return (0, len(positions), "whole capture") if hand_present.all() else None
    steps = np.linalg.norm(np.diff(positions, axis=0), axis=1)
    usable = hand_present[:-1] & hand_present[1:]
    steps = np.where(usable, steps, np.inf)
    sums = np.convolve(steps, np.ones(width - 1), mode="valid")
    if not np.isfinite(sums).any():
        return None
    start = int(np.argmin(sums))
    return start, start + width, "quietest window with a hand, upper bound"


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("capture", type=Path)
    parser.add_argument("--calibration", type=Path, default=DEFAULT_CALIBRATION)
    parser.add_argument("--frames", type=int, default=0, help="limit processed bright frames")
    parser.add_argument("--warmup", type=int, default=DEFAULT_WARMUP_BRIGHT_FRAMES)
    parser.add_argument("--enter", type=float, default=45.0, help="press below this 3D gap (mm)")
    parser.add_argument("--release", type=float, default=55.0, help="release above this 3D gap (mm)")
    parser.add_argument("--max-ray-gap", type=float, default=15.0,
                        dest="max_ray_gap", help="reject frames whose rays miss by more (mm)")
    parser.add_argument("--gate-rays", action="store_true", default=True,
                        help="hold the pinch state on bad stereo matches (default on)")
    parser.add_argument("--no-gate-rays", dest="gate_rays", action="store_false")
    parser.add_argument("--deadzone", type=float, default=DEADZONE_PX,
                        help="cursor dead zone in camera px")
    parser.add_argument("--no-clahe", dest="clahe", action="store_false", default=True)
    parser.add_argument("--video", type=Path, default=None)
    parser.add_argument("--trace", type=Path, default=None)
    parser.add_argument("--gaps-out", type=Path, default=None, dest="gaps_out",
                        help="flat per-frame gap track for hand-pointer-pinch-replay")
    parser.add_argument("--cursor-eye", type=int, choices=(0, 1), default=CURSOR_EYE,
                        dest="cursor_eye", help="eye that drives the pointer (never mixed)")
    parser.add_argument("--static", default="auto",
                        help="'auto' (quietest 60 frames) or an explicit a:b range")
    args = parser.parse_args(argv)
    if args.release <= args.enter:
        parser.error("--release must be above --enter")
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
