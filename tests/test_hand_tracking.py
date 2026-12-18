"""Guards for the frozen hand-tracking pipeline (tools/hand_tracking).

Runs without MediaPipe on purpose: the parts that can silently go wrong are the
geometry, the state machine and the dead zone, and all three are pure maths.
Needs numpy, so run it with a Python that has numpy:

    /tmp/hpvenv/bin/python -m unittest tests.test_hand_tracking -v
"""

import contextlib
import io
import json
import struct
import tempfile
import unittest
from pathlib import Path

import numpy as np

from tools.hand_tracking.capture import (EYE_H, EYE_W, HEADER, PAYLOAD_SIZE,
                                         bright_frames, eye_image)
from tools.hand_tracking.cursor import DEADZONE_PX, GAIN_X, RelativeCursor
from tools.hand_tracking import compare_probe
from tools.hand_tracking.gesture import PinchConfig, PinchDetector
from tools.hand_tracking.stereo import StereoRig, synthetic_roundtrip

CALIBRATION = Path(__file__).resolve().parents[1] / "dataset/calibration/calibration.bin"


def _write_capture(path: Path, exposures):
    with path.open("wb") as stream:
        for number, exposure in enumerate(exposures):
            payload = bytearray(PAYLOAD_SIZE)
            payload[0] = 11                      # left eye, pixel (0, 0)
            payload[EYE_W] = 22                  # right eye, pixel (0, 0)
            stream.write(HEADER.pack(b"HVRY8DS2", number, number * 66_700_000,
                                     0, PAYLOAD_SIZE, exposure, 0, 0))
            stream.write(payload)


class CaptureTest(unittest.TestCase):
    def test_bright_selection_and_eye_split(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "synthetic.hvrds"
            _write_capture(path, [21175, 121, 10083])
            frames = bright_frames(path)
            self.assertEqual([f.bright_index for f in frames], [0, 1])
            self.assertTrue(all(f.exposure_us > 500 for f in frames))
            left = eye_image(frames[0].payload, 0)
            right = eye_image(frames[0].payload, 1)
            self.assertEqual(left.shape, (EYE_H, EYE_W))
            self.assertEqual(int(left[0, 0]), 11)
            self.assertEqual(int(right[0, 0]), 22)

    def test_rejects_foreign_file(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "old.hvrds"
            path.write_bytes(struct.pack("<8sQqqIHBB", b"HVRY8DS1", 0, 0, 0,
                                         PAYLOAD_SIZE, 21175, 0, 0) + bytes(PAYLOAD_SIZE))
            with self.assertRaisesRegex(RuntimeError, "magic"):
                list(bright_frames(path))


class StereoTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.rig = StereoRig.load(CALIBRATION)

    def test_baseline_matches_recorded_rig(self):
        self.assertAlmostEqual(self.rig.baseline_mm, 121.6, delta=0.1)

    def test_projection_roundtrip(self):
        """A wrong direction convention (R @ d instead of R.T @ d) fails here."""
        for point in [(0.0, 0.0, 0.25), (0.05, -0.04, 0.35), (0.0, 0.02, 0.60)]:
            error_mm = synthetic_roundtrip(self.rig, point)
            self.assertLess(error_mm, 0.05, f"{point} reconstructed {error_mm:.3f} mm off")


class PinchTest(unittest.TestCase):
    def _feed(self, detector, gaps, extension=3.0, ray_gap=1.0, start=0):
        presses = []
        for offset, gap in enumerate(gaps):
            event = detector.update(start + offset, gap, extension, ray_gap)
            if event.pressed:
                presses.append(start + offset)
        return presses

    def test_one_press_per_gesture(self):
        detector = PinchDetector()
        gaps = [80.0] * 30 + list(np.linspace(70, 30, 10)) + [30.0] * 10 + list(np.linspace(30, 80, 10))
        presses = self._feed(detector, gaps)
        self.assertEqual(len(presses), 1, presses)

    def test_does_not_fire_without_opening_first(self):
        detector = PinchDetector()
        presses = self._feed(detector, [30.0] * 40)
        self.assertEqual(presses, [])

    def test_folded_index_is_not_a_pinch(self):
        detector = PinchDetector()
        gaps = [80.0] * 30 + [30.0] * 10
        self.assertEqual(self._feed(detector, gaps, extension=1.2), [])

    def test_bad_stereo_holds_state(self):
        detector = PinchDetector(PinchConfig(max_ray_gap_mm=15.0))
        gaps = [80.0] * 30 + [30.0] * 10
        self.assertEqual(self._feed(detector, gaps, ray_gap=40.0), [])
        self.assertFalse(detector.pinched)

    def test_refractory_blocks_immediate_repress(self):
        """Even armed, a press cannot repeat inside the refractory window."""
        detector = PinchDetector(PinchConfig(median_window=1))
        self._feed(detector, [80.0] * 2)      # armed, and the window is full
        detector.last_press_index = 100
        event = detector.update(102, 20.0, 3.0, 1.0)
        self.assertFalse(event.pressed)
        self.assertIn("refractory", event.reason)
        self.assertTrue(detector.update(106, 20.0, 3.0, 1.0).pressed)

    def test_press_needs_a_full_window(self):
        """A two-sample median is the raw measurement with extra steps."""
        detector = PinchDetector()
        detector.update(0, 80.0, 3.0, 1.0)    # armed, one sample
        detector.update(1, 30.0, 3.0, 1.0)    # median still 80, open
        event = detector.update(2, 30.0, 3.0, 1.0)
        self.assertIn("filling", event.reason)
        self.assertFalse(event.pressed)
        self.assertFalse(detector.update(3, 30.0, 3.0, 1.0).pressed)
        self.assertTrue(detector.update(4, 30.0, 3.0, 1.0).pressed,
                        "the fifth sample completes the window and the press")

    def test_lost_pair_releases_and_clears_the_window(self):
        detector = PinchDetector()
        self._feed(detector, [80.0] * 6 + [30.0] * 3)
        self.assertTrue(detector.pinched)

        event = detector.update(10, None, 3.0, None)
        self.assertTrue(event.released, "losing the pair releases the button")
        self.assertFalse(detector.pinched)
        self.assertIsNone(detector.median_gap_mm, "the window is emptied")

        # A hand that reappears already closed cannot click on its own.
        self.assertEqual(self._feed(detector, [30.0] * 12, start=11), [])


class CursorTest(unittest.TestCase):
    def test_dead_zone_swallows_static_jitter(self):
        cursor = RelativeCursor()
        rng = np.random.default_rng(0)
        start = cursor.position.copy()
        for _ in range(120):
            cursor.update(np.array([320.0, 240.0]) + rng.normal(0, 0.8, 2), 1 / 15)
        self.assertLess(np.linalg.norm(cursor.position - start), 1e-6,
                        "sub-dead-zone jitter must not move the pointer")

    def test_gain_is_one_to_one_in_pixels(self):
        """100 camera px of movement is 500 panel px, dead zone aside."""
        cursor = RelativeCursor(deadzone_px=0.0)
        start = cursor.position.copy()
        for frame in range(40):
            x = 320.0 if frame == 0 else 420.0
            cursor.update(np.array([x, 240.0]), 1 / 15)
        self.assertAlmostEqual(cursor.position[0] - start[0], 100.0 * GAIN_X, delta=1.0)

    def test_clamps_to_panel(self):
        cursor = RelativeCursor()
        for _ in range(400):
            cursor.update(np.array([0.0, 0.0]), 1 / 15)
        self.assertGreaterEqual(cursor.position[0], 0.0)
        self.assertLessEqual(cursor.position[1], 1599.0)


class ProbeCompareTest(unittest.TestCase):
    """The device/probe diff has to fail on the two things it exists to catch."""

    def _write(self, rows, probe_rows=None):
        trace = Path(tempfile.mkdtemp()) / "trace.jsonl"
        probe = trace.with_name("probe.txt")
        with open(trace, "w") as handle:
            for index, (gap, ray, press) in enumerate(rows):
                handle.write(json.dumps({
                    "i": index, "left": True, "right": True,
                    "gap_mm": gap, "ray_gap_mm": ray, "depth_m": 0.31,
                    "reason": "pressed" if press else "open",
                }) + "\n")
        with open(probe, "w") as handle:
            for index, (gap, ray, press) in enumerate(probe_rows or rows):
                handle.write(
                    f"frame={index} i={index} left_candidates=1 right_candidates=1 "
                    f"wrist=0 0 0.31 index=0 0 0.31 thumb=0 0 0.31 gap_mm={gap} "
                    f"palm_mm=80 ray_gap_mm={ray} pinch=open reason=x tracked=1 "
                    f"pressed=0 released=0 pinch_pressed={1 if press else 0} "
                    f"pinch_released=0 aim=0 0 1\n")
            handle.write("backend-smoke complete processed=3 accepted=3\n")
        return trace, probe

    def _run(self, rows, probe_rows=None):
        trace, probe = self._write(rows, probe_rows)
        with contextlib.redirect_stdout(io.StringIO()):
            return compare_probe.main([str(trace), str(probe)])

    def test_identical_tracks_pass(self):
        rows = [(60.0, 1.0, False), (58.0, 1.1, True), (56.0, 0.9, False)]
        self.assertEqual(self._run(rows), 0)

    def test_ray_gap_drift_fails(self):
        rows = [(60.0, 1.0, False), (58.0, 1.1, False), (56.0, 0.9, False)]
        drifted = [(gap, ray + 2.0, press) for gap, ray, press in rows]
        self.assertEqual(self._run(rows, drifted), 1,
                         "2mm of ray gap drift must not pass as parity")

    def test_displaced_press_fails(self):
        rows = [(60.0, 1.0, False)] * 12
        probe = list(rows)
        probe[7] = (60.0, 1.0, True)      # reference presses nowhere
        self.assertEqual(self._run(rows, probe), 1)


if __name__ == "__main__":
    unittest.main()
