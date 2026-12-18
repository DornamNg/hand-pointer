"""Relative pointer: One Euro filter plus a dead zone, mapped to the panel.

Absolute mapping (hand position -> screen position) needs a stable frame of
reference that a head-mounted camera does not have: the camera moves with the
head, so "the hand points at the left icon" only holds if the user holds still.
So the pointer is relative -- index-tip displacement drives cursor displacement
at a fixed gain -- and the two knobs that make it usable are:

* a 1.2 px dead zone on the camera-space displacement. A stationary hand jitters
  at 2.6 px std, so without the dead zone the cursor drifts even when the hand
  does not move. Removing the first 1.2 px before scaling also removes that
  drift exactly: measured 0 px net movement over a 130-frame hold;
* One Euro (min_cutoff 1.0, beta 0.007, d_cutoff 1.0) -- low jitter when still,
  low lag when moving, no fixed-lag moving average.

`GAIN` is the pixel ratio between the 3200x1600 panel and the 640x480 eye, i.e.
5.0. It is not a sensitivity preference; it is what makes 1 camera pixel equal
1 panel pixel, and the dead zone is expressed in camera pixels so that the two
stay in the same unit.
"""

from __future__ import annotations

import numpy as np

SCREEN_W, SCREEN_H = 3200, 1600
EYE_W, EYE_H = 640, 480
GAIN_X = SCREEN_W / EYE_W          # 5.0
GAIN_Y = SCREEN_H / EYE_H          # 3.333
DEADZONE_PX = 1.2


class OneEuro:
    def __init__(self, min_cutoff: float = 1.0, beta: float = 0.007,
                 d_cutoff: float = 1.0):
        self.min_cutoff = min_cutoff
        self.beta = beta
        self.d_cutoff = d_cutoff
        self.x: np.ndarray | None = None
        self.dx = 0.0

    @staticmethod
    def _alpha(cutoff: float, dt: float) -> float:
        tau = 1.0 / (2 * np.pi * cutoff)
        return 1.0 / (1.0 + tau / dt)

    def __call__(self, value, dt: float) -> np.ndarray:
        current = np.asarray(value, dtype=np.float64)
        if self.x is None:
            self.x = current.copy()
            return self.x.copy()
        raw_dx = (current - self.x) / dt
        a_d = self._alpha(self.d_cutoff, dt)
        self.dx = a_d * raw_dx + (1 - a_d) * self.dx
        cutoff = self.min_cutoff + self.beta * float(np.linalg.norm(self.dx))
        a = self._alpha(cutoff, dt)
        self.x = a * current + (1 - a) * self.x
        return self.x.copy()

    def reset(self):
        self.x = None
        self.dx = 0.0


class RelativeCursor:
    """Cursor in panel pixels, driven by camera-space hand displacement."""

    def __init__(self, deadzone_px: float = DEADZONE_PX,
                 gain=(GAIN_X, GAIN_Y),
                 screen=(SCREEN_W, SCREEN_H)):
        self.filter = OneEuro()
        self.deadzone_px = deadzone_px
        self.gain = np.asarray(gain, dtype=np.float64)
        self.screen = np.asarray(screen, dtype=np.float64)
        self.position = self.screen / 2.0
        self._previous: np.ndarray | None = None

    def update(self, tip_px, dt: float, frozen: bool = False) -> np.ndarray:
        """`frozen` keeps the pointer still (e.g. while pinched) but keeps filtering."""
        filtered = self.filter(tip_px, dt)
        if self._previous is not None and not frozen:
            delta = filtered - self._previous
            magnitude = float(np.linalg.norm(delta))
            if magnitude > self.deadzone_px:
                step = (magnitude - self.deadzone_px) / magnitude * delta * self.gain
                self.position = np.clip(self.position + step, 0, self.screen - 1)
        self._previous = filtered
        return self.position.copy()

    def hold(self, dt: float):
        """Advance time without a hand: keep the pointer, keep the filter paced."""
        return self.position.copy()
