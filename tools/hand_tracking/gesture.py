"""Pinch detection in millimetres, with the gates that keep it from misfiring.

The C++ `PinchStateMachine` decides on a 2D ratio (`enter 0.20 / release 0.30`).
That ratio is scale-invariant but not distance-invariant: the same finger gap
maps to a different ratio at 25 cm and at 60 cm, so the threshold that works
close up fires late far away. Once stereo gives us a real depth we can just use
the actual finger gap in millimetres, which is what a user perceives.

Four gates, each one earned by a false positive in the recordings:

* median of 5 frames -- MediaPipe's index tip jitters a few pixels, and a single
  frame below threshold was enough to register a phantom click;
* latch (`armed`) -- a press is only allowed after the gap has been seen open
  (> release_mm) since the last press. Without it a slow close produced one
  click per frame while the fingers kept approaching;
* index extension -- a fist has a small thumb-index gap too, so require the
  index to actually be out (`|tip-wrist| / palm > 1.9`). Measured 2.75-3.13 for
  a real pinch;
* ray mismatch -- only trust a 3D point when the two back-projected rays
  actually meet (`< 15 mm`). Otherwise hold the previous state instead of
  updating on garbage; a bad stereo match otherwise walks the gap around.

Two rules make the window itself trustworthy, and both exist in the C++
`PinchStateMachine` too, in the same order:

* a press needs a *full* window -- a median one or two samples deep is as noisy
  as the raw measurement the median was introduced to replace, and that is
  exactly the state the window is in right after a dropout;
* a lost pair clears the window and releases the button -- stale geometry from
  before the hand left must not decide the next press, and a stuck `pinched`
  would freeze the pointer forever.
"""

from __future__ import annotations

from collections import deque
from dataclasses import dataclass


@dataclass
class PinchConfig:
    enter_mm: float = 45.0
    release_mm: float = 55.0
    median_window: int = 5
    refractory_frames: int = 6
    min_index_extension: float = 1.9
    max_ray_gap_mm: float = 15.0


@dataclass
class PinchEvent:
    pressed: bool = False
    released: bool = False
    reason: str = ""          # why nothing happened; for the trace, not for logic


class PinchDetector:
    def __init__(self, config: PinchConfig | None = None):
        self.config = config or PinchConfig()
        self._gaps = deque(maxlen=self.config.median_window)
        self.pinched = False
        self.armed = False
        self.last_press_index = -10 ** 9

    def update(self, index: int, gap_mm: float | None, index_extension: float,
               ray_gap_mm: float | None) -> PinchEvent:
        """Feed one frame. `gap_mm`/`ray_gap_mm` are None when stereo is missing."""
        cfg = self.config

        if gap_mm is None:
            # The pair is gone (no hand, or only one eye saw it). Release rather
            # than hold, and drop the window: it describes a hand that is no
            # longer being measured.
            released = self.pinched
            self.pinched = False
            self.armed = False
            self._gaps.clear()
            return PinchEvent(released=released, reason="no stereo")
        if ray_gap_mm is not None and ray_gap_mm > cfg.max_ray_gap_mm:
            return PinchEvent(reason=f"ray gap {ray_gap_mm:.0f} mm")

        self._gaps.append(gap_mm)
        median = sorted(self._gaps)[len(self._gaps) // 2]

        if self.pinched:
            if median > cfg.release_mm:
                self.pinched = False
                self.armed = True
                return PinchEvent(released=True, reason=f"released at {median:.1f} mm")
            return PinchEvent(reason=f"still pinched {median:.1f} mm")

        if median > cfg.release_mm:
            self.armed = True
            return PinchEvent(reason=f"open {median:.1f} mm")
        if not self.armed:
            return PinchEvent(reason="not armed")
        if len(self._gaps) < cfg.median_window:
            return PinchEvent(reason=f"filling window {len(self._gaps)}/{cfg.median_window}")
        if median >= cfg.enter_mm:
            return PinchEvent(reason=f"between thresholds {median:.1f} mm")
        if index_extension <= cfg.min_index_extension:
            return PinchEvent(reason=f"index folded {index_extension:.2f}")
        if index - self.last_press_index < cfg.refractory_frames:
            return PinchEvent(reason="refractory")

        self.pinched = True
        self.armed = False
        self.last_press_index = index
        return PinchEvent(pressed=True, reason=f"pressed at {median:.1f} mm")

    @property
    def median_gap_mm(self) -> float | None:
        if not self._gaps:
            return None
        return sorted(self._gaps)[len(self._gaps) // 2]
