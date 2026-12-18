#!/usr/bin/env python3

import argparse
import struct
from dataclasses import dataclass
from pathlib import Path
from typing import Optional

MAGIC = b"HVRY8DS2"
PAYLOAD_SIZE = 615680
# magic, frame_number, device_ns, uvc_ns, payload_size, exposure_us,
# a_frame_flag, reserved
HEADER = struct.Struct("<8sQqqIHBB")
BRIGHT_EXPOSURE_US = 500


class DatasetError(RuntimeError):
    pass


@dataclass(frozen=True)
class DatasetSummary:
    frame_count: int
    duplicate_frame_numbers: int
    duration_ns: int
    minimum_interval_ns: Optional[int]
    maximum_interval_ns: Optional[int]
    average_fps: float
    bright_frames: int
    zero_exposure_frames: int
    exposure_us_min: Optional[int]
    exposure_us_max: Optional[int]
    # A bright frame is exposed for ~21.2 ms, so the dark frame that follows it
    # never arrives before the exposure ends: a 43 ms gap right after a bright
    # frame is the exposure, not a stalled link. Only gaps that follow a dark
    # frame can mean the link stalled, and only the bright-frame cadence can
    # show a dropped frame.
    dark_interval_max_ns: Optional[int]
    dark_interval_median_ns: Optional[int]
    bright_interval_min_ns: Optional[int]
    bright_interval_max_ns: Optional[int]
    bright_interval_median_ns: Optional[int]
    bright_fps: float
    dropped_bright_frames: int


def validate_dataset(path: Path) -> DatasetSummary:
    frame_count = 0
    duplicate_frame_numbers = 0
    previous_frame_number = None
    previous_timestamp_ns = None
    minimum_interval_ns = None
    maximum_interval_ns = None
    bright_frames = 0
    zero_exposure_frames = 0
    exposure_us_min = None
    exposure_us_max = None
    previous_exposure_us = None
    dark_intervals = []
    bright_timestamps = []

    with path.open("rb") as stream:
        while True:
            header = stream.read(HEADER.size)
            if not header:
                break
            if len(header) != HEADER.size:
                raise DatasetError(
                    f"frame {frame_count + 1}: truncated dataset header"
                )

            (
                magic,
                frame_number,
                timestamp_ns,
                _uvc_ns,
                payload_size,
                exposure_us,
                _a_frame_flag,
                _reserved,
            ) = HEADER.unpack(header)
            if magic != MAGIC:
                raise DatasetError(
                    f"frame {frame_count + 1}: dataset magic mismatch"
                )
            if payload_size != PAYLOAD_SIZE:
                raise DatasetError(
                    f"frame {frame_count + 1}: payload size {payload_size}"
                )
            if (
                previous_timestamp_ns is not None
                and timestamp_ns < previous_timestamp_ns
            ):
                raise DatasetError(
                    f"frame {frame_count + 1}: device timestamp moved backward"
                )

            payload = stream.read(PAYLOAD_SIZE)
            if len(payload) != PAYLOAD_SIZE:
                raise DatasetError(
                    f"frame {frame_count + 1}: truncated dataset payload"
                )

            if exposure_us > BRIGHT_EXPOSURE_US:
                bright_frames += 1
                bright_timestamps.append(timestamp_ns)
            if exposure_us == 0:
                zero_exposure_frames += 1
            if exposure_us_min is None or exposure_us < exposure_us_min:
                exposure_us_min = exposure_us
            if exposure_us_max is None or exposure_us > exposure_us_max:
                exposure_us_max = exposure_us

            if (
                previous_frame_number is not None
                and frame_number == previous_frame_number
            ):
                duplicate_frame_numbers += 1
            if previous_timestamp_ns is not None:
                interval = timestamp_ns - previous_timestamp_ns
                if minimum_interval_ns is None or interval < minimum_interval_ns:
                    minimum_interval_ns = interval
                if maximum_interval_ns is None or interval > maximum_interval_ns:
                    maximum_interval_ns = interval
                if (
                    previous_exposure_us is not None
                    and previous_exposure_us <= BRIGHT_EXPOSURE_US
                    and exposure_us <= BRIGHT_EXPOSURE_US
                ):
                    dark_intervals.append(interval)

            previous_frame_number = frame_number
            previous_timestamp_ns = timestamp_ns
            previous_exposure_us = exposure_us
            frame_count += 1

    if frame_count == 0:
        raise DatasetError("dataset is empty")
    if previous_timestamp_ns is None:
        raise DatasetError("dataset has no timestamp")

    first_timestamp_ns = _first_timestamp(path)
    duration_ns = previous_timestamp_ns - first_timestamp_ns
    average_fps = (
        (frame_count - 1) * 1_000_000_000.0 / duration_ns
        if frame_count > 1 and duration_ns > 0
        else 0.0
    )

    dark_interval_max_ns = max(dark_intervals) if dark_intervals else None
    dark_interval_median_ns = None
    if dark_intervals:
        ordered_dark = sorted(dark_intervals)
        dark_interval_median_ns = ordered_dark[len(ordered_dark) // 2]

    bright_intervals = [
        b - a for a, b in zip(bright_timestamps, bright_timestamps[1:])
    ]
    bright_interval_min_ns = min(bright_intervals) if bright_intervals else None
    bright_interval_max_ns = max(bright_intervals) if bright_intervals else None
    bright_interval_median_ns = None
    dropped_bright_frames = 0
    bright_fps = 0.0
    if bright_intervals:
        ordered = sorted(bright_intervals)
        bright_interval_median_ns = ordered[len(ordered) // 2]
        bright_fps = 1_000_000_000.0 / bright_interval_median_ns
        # The kit exposes a bright frame on a fixed cadence. A gap of two or
        # more cadences means the slot was never delivered.
        for interval in bright_intervals:
            if interval > bright_interval_median_ns * 1.5:
                dropped_bright_frames += (
                    round(interval / bright_interval_median_ns) - 1
                )

    return DatasetSummary(
        frame_count=frame_count,
        duplicate_frame_numbers=duplicate_frame_numbers,
        duration_ns=duration_ns,
        minimum_interval_ns=minimum_interval_ns,
        maximum_interval_ns=maximum_interval_ns,
        average_fps=average_fps,
        bright_frames=bright_frames,
        zero_exposure_frames=zero_exposure_frames,
        exposure_us_min=exposure_us_min,
        exposure_us_max=exposure_us_max,
        dark_interval_max_ns=dark_interval_max_ns,
        dark_interval_median_ns=dark_interval_median_ns,
        bright_interval_min_ns=bright_interval_min_ns,
        bright_interval_max_ns=bright_interval_max_ns,
        bright_interval_median_ns=bright_interval_median_ns,
        bright_fps=bright_fps,
        dropped_bright_frames=dropped_bright_frames,
    )


def _first_timestamp(path: Path) -> int:
    with path.open("rb") as stream:
        header = stream.read(HEADER.size)
    if len(header) != HEADER.size:
        raise DatasetError("dataset header is missing")
    return HEADER.unpack(header)[2]


def _ms(value: Optional[int]) -> str:
    if value is None:
        return "n/a"
    return f"{value / 1_000_000.0:.3f}"


def main() -> int:
    parser = argparse.ArgumentParser()
    subcommands = parser.add_subparsers(dest="command", required=True)
    validate = subcommands.add_parser("validate")
    validate.add_argument("--dataset", type=Path, required=True)
    args = parser.parse_args()

    if args.command == "validate":
        try:
            summary = validate_dataset(args.dataset)
        except (OSError, DatasetError) as error:
            parser.exit(1, f"error: {error}\n")
        print(f"frames={summary.frame_count}")
        print(f"duration_s={summary.duration_ns / 1_000_000_000.0:.3f}")
        print(f"average_fps={summary.average_fps:.3f}")
        print(f"interval_min_ms={_ms(summary.minimum_interval_ns)}")
        print(f"interval_max_ms={_ms(summary.maximum_interval_ns)}")
        print(f"duplicate_frame_numbers={summary.duplicate_frame_numbers}")
        print(f"bright_frames={summary.bright_frames}")
        print(
            "bright_ratio="
            f"{summary.bright_frames / summary.frame_count:.3f}"
        )
        print(f"bright_fps={summary.bright_fps:.2f}")
        print(f"dark_gap_p50_ms={_ms(summary.dark_interval_median_ns)}")
        print(f"dark_gap_max_ms={_ms(summary.dark_interval_max_ns)}")
        print(f"bright_gap_p50_ms={_ms(summary.bright_interval_median_ns)}")
        print(f"dropped_bright_frames={summary.dropped_bright_frames}")
        print(f"zero_exposure_frames={summary.zero_exposure_frames}")
        print(f"exposure_us_min={summary.exposure_us_min}")
        print(f"exposure_us_max={summary.exposure_us_max}")
        return 0
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
