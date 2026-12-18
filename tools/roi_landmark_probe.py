#!/usr/bin/env python3
"""Prove out the ROI-landmark geometry before writing any C++.

Plan: skip MediaPipe's palm detector and run hand_landmarks_detector directly on
a crop predicted from the previous frame. Every constant below comes from the
MediaPipe graph source, not from guessing:

  mediapipe/modules/hand_landmark/hand_landmark_landmarks_to_roi.pbtxt
      scale_x = 2.0, scale_y = 2.0, shift_y = -0.1, square_long = true
  mediapipe/modules/hand_landmark/hand_landmark_cpu.pbtxt
      224x224, keep_aspect_ratio, float range [0, 1]
  calculators/hand_landmarks_to_rect_calculator.cc
      rotation from wrist -> mean(index_pip, middle_pip, ring_pip), target +90 deg
  calculators/rect_transformation_calculator.cc
      shift first (in the rotated frame), then square_long, then scale

Verification without a TFLite binding: run the stock landmarker again on the
224x224 crop. Inside that crop the palm detector sees a hand filling the frame,
so its rect is essentially the whole crop and the answer is the landmark model's
own answer -- which is exactly what the C++ path will produce by calling the
landmark model directly.

Ground truth is the stock landmarker on the full frame. If our crop reproduces
its own answer, the transform is right.
"""

import struct
import sys

import cv2
import numpy as np

HEADER = struct.Struct("<8sQqqIHBB")
PAYLOAD = 615680
W, H = 640, 480
BRIGHT_US = 500
SIDE = 224


def read_bright(path, want=1):
    frames = []
    with open(path, "rb") as handle:
        while len(frames) < want:
            head = handle.read(HEADER.size)
            if len(head) < HEADER.size:
                break
            payload = handle.read(PAYLOAD)
            if len(payload) < PAYLOAD:
                break
            _, number, _, _, _, exposure, _, _ = HEADER.unpack(head)
            if exposure <= BRIGHT_US:
                continue
            left = np.frombuffer(payload[: W * H], np.uint8).reshape(H, W).copy()
            frames.append((left, exposure, number))
    return frames


def norm_radians(a):
    return a - 2 * np.pi * np.floor((a - (-np.pi)) / (2 * np.pi))


def compute_rotation(pts_px):
    x0, y0 = pts_px[0]
    x1 = (pts_px[5][0] + pts_px[17][0]) / 2.0
    y1 = (pts_px[5][1] + pts_px[17][1]) / 2.0
    x1 = (x1 + pts_px[9][0]) / 2.0
    y1 = (y1 + pts_px[9][1]) / 2.0
    return norm_radians(np.pi * 0.5 - np.arctan2(-(y1 - y0), x1 - x0))


def rect_from_landmarks(pts_px):
    """HandLandmarksToRectCalculator + RectTransformationCalculator, in pixels."""
    rotation = compute_rotation(pts_px)
    reverse = norm_radians(-rotation)

    min_x, min_y = pts_px.min(axis=0)
    max_x, max_y = pts_px.max(axis=0)
    axis_cx = (max_x + min_x) / 2.0
    axis_cy = (max_y + min_y) / 2.0

    centred = pts_px - np.array([axis_cx, axis_cy])
    cos_r, sin_r = np.cos(reverse), np.sin(reverse)
    proj_x = centred[:, 0] * cos_r - centred[:, 1] * sin_r
    proj_y = centred[:, 0] * sin_r + centred[:, 1] * cos_r
    pmin_x, pmin_y = proj_x.min(), proj_y.min()
    pmax_x, pmax_y = proj_x.max(), proj_y.max()
    pcx = (pmax_x + pmin_x) / 2.0
    pcy = (pmax_y + pmin_y) / 2.0

    cos_o, sin_o = np.cos(rotation), np.sin(rotation)
    cx = pcx * cos_o - pcy * sin_o + axis_cx
    cy = pcx * sin_o + pcy * cos_o + axis_cy
    width = pmax_x - pmin_x
    height = pmax_y - pmin_y

    # shift_y = -0.1, applied before squaring, in the rotated frame.
    shift_x, shift_y = 0.0, -0.1
    if rotation == 0.0:
        cx += width * shift_x
        cy += height * shift_y
    else:
        cx += width * shift_x * np.cos(rotation) - height * shift_y * np.sin(rotation)
        cy += width * shift_x * np.sin(rotation) + height * shift_y * np.cos(rotation)

    side = max(width, height) * 2.0  # square_long, then scale_x = scale_y = 2.0
    return cx, cy, side, rotation


def affine(centre, side, rotation):
    """image px -> crop px (SIDE x SIDE)."""
    scale = SIDE / side
    c, s = np.cos(rotation) * scale, np.sin(rotation) * scale
    m = np.array([[c, s, 0.0], [-s, c, 0.0]])
    m[0, 2] = SIDE / 2.0 - (m[0, 0] * centre[0] + m[0, 1] * centre[1])
    m[1, 2] = SIDE / 2.0 - (m[1, 0] * centre[0] + m[1, 1] * centre[1])
    return m


def main():
    clip = sys.argv[1] if len(sys.argv) > 1 else "/Users/dornamwu/hvrg/captures/hand7.hvrds"
    frames = read_bright(clip, want=1)
    if not frames:
        raise SystemExit("no bright frame in " + clip)
    left, exposure, number = frames[0]
    print("frame %d exposure %d us" % (number, exposure))

    import mediapipe as mp
    from mediapipe.tasks import python as mp_python
    from mediapipe.tasks.python import vision

    base = mp_python.BaseOptions(model_asset_path="models/hand_landmarker.task")
    options = vision.HandLandmarkerOptions(
        base_options=base,
        running_mode=vision.RunningMode.IMAGE,
        num_hands=1,
        min_hand_detection_confidence=0.2,
        min_hand_presence_confidence=0.2,
    )
    landmarker = vision.HandLandmarker.create_from_options(options)

    def run(image_bgr, size_w, size_h):
        rgb = cv2.cvtColor(image_bgr, cv2.COLOR_GRAY2RGB)
        res = landmarker.detect(mp.Image(image_format=mp.ImageFormat.SRGB, data=rgb))
        if not res.hand_landmarks:
            return None
        return np.array(
            [[p.x * size_w, p.y * size_h] for p in res.hand_landmarks[0]],
            dtype=np.float64,
        )

    pts_px = run(left, W, H)
    if pts_px is None:
        raise SystemExit("stock HandLandmarker found nothing in this frame")
    print("stock  wrist=(%.2f,%.2f) index_tip=(%.2f,%.2f)"
          % (pts_px[0][0], pts_px[0][1], pts_px[8][0], pts_px[8][1]))

    cx, cy, side, rotation = rect_from_landmarks(pts_px)
    print("roi    centre=(%.2f,%.2f) side=%.2f rotation=%.1f deg"
          % (cx, cy, side, np.degrees(rotation)))
    print("roi    covers x[%.0f..%.0f] y[%.0f..%.0f]"
          % (cx - side / 2, cx + side / 2, cy - side / 2, cy + side / 2))

    m = affine((cx, cy), side, rotation)
    crop = cv2.warpAffine(left, m, (SIDE, SIDE), flags=cv2.INTER_LINEAR)
    cv2.imwrite("/tmp/roi-crop.png", crop)

    in_crop = run(crop, SIDE, SIDE)
    if in_crop is None:
        raise SystemExit("landmarker found nothing inside the crop")
    inv = cv2.invertAffineTransform(m)
    back = np.array([inv @ np.array([p[0], p[1], 1.0]) for p in in_crop])

    err = np.linalg.norm(back - pts_px, axis=1)
    print("error  mean %.2f px  p95 %.2f  max %.2f" % (err.mean(), np.percentile(err, 95), err.max()))
    print("wrist  ours=(%.2f,%.2f) stock=(%.2f,%.2f)" % (back[0][0], back[0][1], pts_px[0][0], pts_px[0][1]))
    print("tip    ours=(%.2f,%.2f) stock=(%.2f,%.2f)" % (back[8][0], back[8][1], pts_px[8][0], pts_px[8][1]))
    print("crop written to /tmp/roi-crop.png")


if __name__ == "__main__":
    main()
