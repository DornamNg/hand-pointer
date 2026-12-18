"""MediaPipe Hands over one CV10 eye, with the pre-processing that makes it work.

Two findings are baked in here:

1. CLAHE is not optional. The hand arrives as a *dark silhouette* against an
   over-exposed background; handing the raw frame to MediaPipe gave 0/232
   detections on one capture, 97.4% after `clipLimit=2.0, tile 8x8`.
   Raw-first / CLAHE-fallback keeps the sharpen-free case for properly lit
   frames and costs one extra tracker instance.
2. One tracker per (eye, variant). `mp.solutions.hands.Hands` carries temporal
   tracking state; feeding it left, right, left, right destroys the track and
   the detection rate collapses. That means four instances for stereo.
"""

from __future__ import annotations

import cv2
import numpy as np

from .capture import EYE_H, EYE_W

CLAHE_CLIP = 2.0
CLAHE_TILES = (8, 8)
MODEL_COMPLEXITY = 0
MIN_DETECTION_CONFIDENCE = 0.4
MIN_TRACKING_CONFIDENCE = 0.4


def make_clahe():
    return cv2.createCLAHE(clipLimit=CLAHE_CLIP, tileGridSize=CLAHE_TILES)


class EyeDetector:
    """Both variants for a single eye, both fed every frame.

    The obvious optimisation -- run the CLAHE tracker only as a fallback -- costs
    real detection rate: an intermittent tracker loses its temporal lock, and on
    one capture it dropped the left eye from 97.4% (CLAHE every frame) to 68.0%
    (CLAHE on the frames raw missed). So both trackers see every frame and we
    pick between their answers.
    """

    def __init__(self, use_clahe: bool = True, model_complexity: int = MODEL_COMPLEXITY):
        import mediapipe as mp            # imported here so the math modules stay importable

        self._mp = mp
        kwargs = dict(static_image_mode=False, max_num_hands=1,
                      model_complexity=model_complexity,
                      min_detection_confidence=MIN_DETECTION_CONFIDENCE,
                      min_tracking_confidence=MIN_TRACKING_CONFIDENCE)
        self._raw = mp.solutions.hands.Hands(**kwargs)
        self._clahe_hands = mp.solutions.hands.Hands(**kwargs) if use_clahe else None
        self._clahe = make_clahe() if use_clahe else None
        self._last_tip: np.ndarray | None = None
        self.variant_counts = {"raw": 0, "clahe": 0, "none": 0}

    @staticmethod
    def _parse(result):
        if not result.multi_hand_landmarks:
            return None, 0.0
        lm = result.multi_hand_landmarks[0].landmark
        points = np.array([[p.x * EYE_W, p.y * EYE_H] for p in lm], dtype=np.float64)
        return points, float(result.multi_handedness[0].classification[0].score)

    def detect(self, gray: np.ndarray):
        """Return (landmarks_px (21,2) or None, handedness score, variant used)."""
        raw_points, raw_score = self._parse(
            self._raw.process(cv2.cvtColor(gray, cv2.COLOR_GRAY2RGB)))
        if self._clahe_hands is None:
            clahe_points, clahe_score = None, 0.0
        else:
            bright = self._clahe.apply(gray)
            clahe_points, clahe_score = self._parse(
                self._clahe_hands.process(cv2.cvtColor(bright, cv2.COLOR_GRAY2RGB)))

        points, score, variant = self._pick(raw_points, raw_score, clahe_points, clahe_score)
        self.variant_counts[variant] += 1
        if points is not None:
            self._last_tip = points[8]
        return points, score, variant

    def _pick(self, raw_points, raw_score, clahe_points, clahe_score):
        """Prefer the answer that agrees with the last frame; ties go to raw."""
        if raw_points is not None and clahe_points is not None:
            if self._last_tip is not None:
                jump_clahe = np.linalg.norm(clahe_points[8] - self._last_tip)
                jump_raw = np.linalg.norm(raw_points[8] - self._last_tip)
                if jump_clahe < jump_raw:
                    return clahe_points, clahe_score, "clahe"
            return raw_points, raw_score, "raw"
        if raw_points is not None:
            return raw_points, raw_score, "raw"
        if clahe_points is not None:
            return clahe_points, clahe_score, "clahe"
        return None, 0.0, "none"

    def close(self):
        self._raw.close()
        if self._clahe_hands is not None:
            self._clahe_hands.close()

    @property
    def connections(self):
        return self._mp.solutions.hands.HAND_CONNECTIONS

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.close()


def palm_width_px(points: np.ndarray) -> float:
    return float(np.linalg.norm(points[5] - points[17]))


def index_extension(points: np.ndarray) -> float:
    """|index tip - wrist| / palm width. > 1.9 means the finger is out, not fisted."""
    palm = palm_width_px(points)
    if palm < 1e-6:
        return 0.0
    return float(np.linalg.norm(points[8] - points[0]) / palm)


def pinch_ratio(points: np.ndarray) -> float:
    """2D thumb-index gap normalised by hand size -- the single-eye fallback metric."""
    scale = max(np.linalg.norm(points[0] - points[8]), np.linalg.norm(points[0] - points[4]))
    if scale < 1e-6:
        return float("nan")
    return float(np.linalg.norm(points[4] - points[8]) / scale)
