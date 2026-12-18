"""CV10 stereo rig: KB4 fisheye model, calibration loader, triangulation.

Conventions, written down because the vendor documents none of them and both
have been gotten wrong once:

    p_right = R @ p_left + t          # right camera pose expressed in left frame
    C_right = -R.T @ t                # right camera centre in the left frame
    d_right = R.T @ d_left            # a direction is covector-like, use R.T

Using `R @ d` instead of `R.T @ d` silently produces a plausible-looking but
wrong depth (measured 3.8 cm instead of ~25 cm, ray mismatch 43 mm).

The KB4 model is Monado's T_DISTORTION_FISHEYE_KB4 with the unit leading term
written out, coefficients taken as raw[0], raw[1], raw[3], raw[4] -- the
shader's gDist = (k0, k1, k3, k4), index 2 is a skipped slot:

    r_d = theta * (1 + k1*theta^2 + k2*theta^4 + k3*theta^6 + k4*theta^8)

theta is clamped at 1.25 rad, where fx*rd covers the horizontal field and the
four corners are already extrapolation.
"""

from __future__ import annotations

import struct
from pathlib import Path

import numpy as np

DESKTOP_OFFSET = 0x40      # left camera record in calibration.bin
ANDROID_OFFSET = 0x170     # right camera record
MAX_THETA = 1.25


def _u32(buf: bytes, offset: int) -> int:
    return struct.unpack_from("<I", buf, offset)[0]


def _f32(buf: bytes, offset: int) -> float:
    return struct.unpack_from("<f", buf, offset)[0]


def _f64(buf: bytes, offset: int) -> float:
    return struct.unpack_from("<d", buf, offset)[0]


def parse_camera(buf: bytes, base: int) -> dict:
    o = base + 1                      # skip the record tag byte
    width = _u32(buf, o); o += 4
    height = _u32(buf, o); o += 4
    _f32(buf, o); o += 4              # fps
    o += 1 + 8 + 8 + 8                # rolling shutter, readout, exposure, cam-imu delay
    fx, fy = _f64(buf, o), _f64(buf, o + 8)
    cx, cy = _f64(buf, o + 16), _f64(buf, o + 24)
    o += 32
    o += 1                            # needs undistortion
    model = buf[o]; o += 1
    raw = [_f64(buf, o + 8 * i) for i in range(8)]
    o += 64
    o += 4 + 4 * 4 + 7 * 8
    qx, qy, qz, qw = (_f64(buf, o), _f64(buf, o + 8), _f64(buf, o + 16), _f64(buf, o + 24))
    o += 32
    t = np.array([_f64(buf, o), _f64(buf, o + 8), _f64(buf, o + 16)])
    return dict(fx=fx, fy=fy, cx=cx, cy=cy, model=model, width=width, height=height,
                k=[raw[0], raw[1], raw[3], raw[4]],
                q=np.array([qw, qx, qy, qz]), t=t, raw=raw)


def quat_to_R(q: np.ndarray) -> np.ndarray:
    w, x, y, z = np.asarray(q, dtype=np.float64) / np.linalg.norm(q)
    return np.array([
        [1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
        [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
        [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)],
    ])


class Kb4Camera:
    """Fisheye projection/unprojection for one eye."""

    def __init__(self, record: dict):
        self.fx, self.fy = record["fx"], record["fy"]
        self.cx, self.cy = record["cx"], record["cy"]
        self.k = list(record["k"])

    def _poly(self, th2: float) -> float:
        k1, k2, k3, k4 = self.k
        return 1.0 + th2 * (k1 + th2 * (k2 + th2 * (k3 + th2 * k4)))

    def _dpoly(self, th2: float) -> float:
        k1, k2, k3, k4 = self.k
        return 1.0 + th2 * (3 * k1 + th2 * (5 * k2 + th2 * (7 * k3 + th2 * 9 * k4)))

    def unproject(self, pixel) -> np.ndarray | None:
        """Pixel -> unit direction in this camera's frame. None past MAX_THETA."""
        xn = (pixel[0] - self.cx) / self.fx
        yn = (pixel[1] - self.cy) / self.fy
        rd = float(np.hypot(xn, yn))
        if rd < 1e-12:
            return np.array([0.0, 0.0, 1.0])
        th = rd
        for _ in range(60):
            th2 = th * th
            f = th * self._poly(th2) - rd
            d = self._dpoly(th2)
            if abs(d) < 1e-12:
                break
            step = f / d
            th -= step
            if abs(step) < 1e-12:
                break
        if th > MAX_THETA:
            return None
        r = np.tan(th)
        direction = np.array([xn / rd * r, yn / rd * r, 1.0])
        return direction / np.linalg.norm(direction)

    def project(self, direction) -> np.ndarray:
        d = np.asarray(direction, dtype=np.float64)
        radial = float(np.hypot(d[0], d[1]))
        th = float(np.arctan2(radial, d[2]))
        rd = th * self._poly(th * th)
        s = rd / radial if radial > 1e-12 else 0.0
        return np.array([self.fx * d[0] * s + self.cx, self.fy * d[1] * s + self.cy])


class StereoRig:
    """Left camera as the world frame; the right one placed by (R, t)."""

    def __init__(self, left: Kb4Camera, right: Kb4Camera, R: np.ndarray, t: np.ndarray):
        self.left = left
        self.right = right
        self.R = np.asarray(R, dtype=np.float64)
        self.t = np.asarray(t, dtype=np.float64)
        self.centre_right = -self.R.T @ self.t

    @classmethod
    def load(cls, path: str | Path) -> "StereoRig":
        buf = Path(path).read_bytes()
        left = parse_camera(buf, DESKTOP_OFFSET)
        right = parse_camera(buf, ANDROID_OFFSET)
        return cls(Kb4Camera(left), Kb4Camera(right),
                   quat_to_R(right["q"]), right["t"])

    @property
    def baseline_mm(self) -> float:
        return float(np.linalg.norm(self.t) * 1000.0)

    def triangulate(self, pixel_left, pixel_right):
        """Closest point to the two rays.

        Returns a dict with the point in the left frame, the two per-ray closest
        points and the distance between them (`ray_gap_mm` -- the honesty metric
        for a stereo match), or None if either ray is outside the calibrated FOV.
        """
        d_l = self.left.unproject(pixel_left)
        d_r = self.right.unproject(pixel_right)
        if d_l is None or d_r is None:
            return None
        d_r_left = self.R.T @ d_r
        A = np.stack([d_l, -d_r_left], axis=1)
        lam, *_ = np.linalg.lstsq(A, self.centre_right, rcond=None)
        p1 = d_l * lam[0]
        p2 = self.centre_right + d_r_left * lam[1]
        point = (p1 + p2) / 2.0
        return {"point": point, "p_left": p1, "p_right": p2,
                "ray_gap_mm": float(np.linalg.norm(p1 - p2) * 1000.0),
                "depth_m": float(np.linalg.norm(point))}


def synthetic_roundtrip(rig: StereoRig, point_left, seed: int = 0) -> float:
    """Project a known point into both eyes, triangulate, return error in mm.

    Used by tests/test_hand_tracking.py to guard the direction convention: a
    wrong `R @ d` shows up here as a many-centimetre error.
    """
    X = np.asarray(point_left, dtype=np.float64)
    pl = rig.left.project(X)
    pr = rig.right.project(rig.R @ X + rig.t)
    out = rig.triangulate(pl, pr)
    if out is None:
        raise ValueError("point fell outside the calibrated field")
    return float(np.linalg.norm(out["point"] - X) * 1000.0)
