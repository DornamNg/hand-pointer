import struct
import tempfile
import unittest
from pathlib import Path

from tools.cv10_dataset import MAGIC, PAYLOAD_SIZE, DatasetError, validate_dataset


def frame_bytes(
    frame_number, device_ns, uvc_ns, fill, exposure_us=21175, a_frame_flag=0
):
    return (
        MAGIC
        + struct.pack(
            "<QqqIHBB",
            frame_number,
            device_ns,
            uvc_ns,
            PAYLOAD_SIZE,
            exposure_us,
            a_frame_flag,
            0,
        )
        + bytes([fill]) * PAYLOAD_SIZE
    )


class DatasetValidationTests(unittest.TestCase):
    def test_reports_duplicate_frame_numbers_without_rejecting_file(self):
        with tempfile.NamedTemporaryFile(suffix=".hvrds") as stream:
            stream.write(frame_bytes(7, 1_000, 2_000, 1))
            stream.write(frame_bytes(7, 1_100, 2_100, 2))
            stream.flush()
            summary = validate_dataset(Path(stream.name))

        self.assertEqual(summary.frame_count, 2)
        self.assertEqual(summary.duplicate_frame_numbers, 1)
        self.assertEqual(summary.duration_ns, 100)

    def test_rejects_truncated_payload_with_frame_number(self):
        with tempfile.NamedTemporaryFile(suffix=".hvrds") as stream:
            stream.write(frame_bytes(9, 1_000, 2_000, 1)[:-1])
            stream.flush()
            with self.assertRaisesRegex(DatasetError, "frame 1"):
                validate_dataset(Path(stream.name))

    def test_rejects_backward_device_timestamp(self):
        with tempfile.NamedTemporaryFile(suffix=".hvrds") as stream:
            stream.write(frame_bytes(1, 1_000, 2_000, 1))
            stream.write(frame_bytes(2, 999, 2_100, 2))
            stream.flush()
            with self.assertRaisesRegex(DatasetError, "timestamp"):
                validate_dataset(Path(stream.name))

    def test_counts_bright_and_dark_frames_from_exposure(self):
        with tempfile.NamedTemporaryFile(suffix=".hvrds") as stream:
            stream.write(frame_bytes(1, 1_000, 2_000, 1, exposure_us=21175))
            stream.write(frame_bytes(2, 2_000, 3_000, 2, exposure_us=121))
            stream.write(frame_bytes(3, 3_000, 4_000, 3, exposure_us=121))
            stream.write(frame_bytes(4, 4_000, 5_000, 4, exposure_us=0))
            stream.flush()
            summary = validate_dataset(Path(stream.name))

        self.assertEqual(summary.bright_frames, 1)
        self.assertEqual(summary.zero_exposure_frames, 1)
        self.assertEqual(summary.exposure_us_min, 0)
        self.assertEqual(summary.exposure_us_max, 21175)

    def test_separates_exposure_delay_from_dropped_bright_frames(self):
        # The kit delivers bright/dark/dark on a 66.7 ms cadence. A bright
        # frame's 21 ms exposure delays the dark frame behind it, so that gap
        # is the exposure and not a stalled link. A missing cadence is.
        cadence_ns = 66_700_000
        frames = []
        for slot in (0, 1, 2, 3, 5):  # slot 4 is never delivered
            base = slot * cadence_ns
            frames.append((base, 21175))
            frames.append((base + 43_100_000, 121))
            frames.append((base + 65_300_000, 121))
        with tempfile.NamedTemporaryFile(suffix=".hvrds") as stream:
            for index, (timestamp_ns, exposure_us) in enumerate(frames):
                stream.write(
                    frame_bytes(
                        index,
                        timestamp_ns,
                        timestamp_ns,
                        1,
                        exposure_us=exposure_us,
                    )
                )
            stream.flush()
            summary = validate_dataset(Path(stream.name))

        self.assertEqual(summary.bright_frames, 5)
        self.assertEqual(summary.bright_interval_median_ns, cadence_ns)
        self.assertEqual(summary.dropped_bright_frames, 1)
        # dark -> dark only, so the 43 ms behind a bright frame is excluded
        self.assertEqual(summary.dark_interval_max_ns, 22_200_000)
        self.assertGreater(summary.maximum_interval_ns, 43_000_000)

    def test_rejects_the_old_header_version(self):
        with tempfile.NamedTemporaryFile(suffix=".hvrds") as stream:
            stream.write(
                b"HVRY8DS1"
                + struct.pack("<QqqI", 1, 1_000, 2_000, PAYLOAD_SIZE)
                + bytes(PAYLOAD_SIZE)
            )
            stream.flush()
            with self.assertRaisesRegex(DatasetError, "magic"):
                validate_dataset(Path(stream.name))


if __name__ == "__main__":
    unittest.main()
