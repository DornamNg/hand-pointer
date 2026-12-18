"""Read CV10 HVRY8DS2 captures and hand out per-eye 8-bit images.

The header is the same 40-byte struct tools/cv10_dataset.py validates
("<8sQqqIHBB": magic, frame number, device ns, uvc ns, payload size,
exposure us, A-frame flag, reserved), with a fixed 615680-byte payload.

The UVC format string says YUYV 1280x481, but the kit actually ships two
640x480 Y8 planes side by side: a row is 1280 grey pixels, left eye in
columns 0..639, right eye in 640..1279, and no chroma anywhere. We take the
first 480 rows; the 481st is the extra row the V4L2 height accounts for.

Two rules from the field, both load-bearing:

* Only `exposure_us > 500` frames carry image. The 121 us group is an
  under-exposed frame -- a passive hand is pure black in it.
* The first ~10 bright frames after STREAMON are still converging (AE settles
  over ~0.4 s, up to 29% darker). They must not be measured -- but they must
  still be fed to the detector, because the tracker needs them to lock on.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, replace
from pathlib import Path

import numpy as np

MAGIC = b"HVRY8DS2"
HEADER = struct.Struct("<8sQqqIHBB")
HEADER_SIZE = HEADER.size
PAYLOAD_SIZE = 615680
EYE_W, EYE_H = 640, 480
ROW_BYTES = EYE_W * 2
VALID_ROWS = 480
BRIGHT_EXPOSURE_US = 500
DEFAULT_WARMUP_BRIGHT_FRAMES = 10


class CaptureError(RuntimeError):
    pass


@dataclass(frozen=True)
class Frame:
    index: int            # position in the file, 0-based
    frame_number: int
    timestamp_ns: int
    exposure_us: int
    payload: bytes
    bright_index: int = -1   # position in the bright-frame sequence, 0-based

    @property
    def bright(self) -> bool:
        return self.exposure_us > BRIGHT_EXPOSURE_US


def iter_frames(path: str | Path):
    """Yield every frame in order; raise on a truncated or foreign file."""
    path = Path(path)
    with path.open("rb") as stream:
        index = 0
        while True:
            header = stream.read(HEADER_SIZE)
            if not header:
                return
            if len(header) != HEADER_SIZE:
                raise CaptureError(f"frame {index}: truncated header")
            (magic, frame_number, timestamp_ns, _uvc_ns, payload_size,
             exposure_us, _a_frame, _reserved) = HEADER.unpack(header)
            if magic != MAGIC:
                raise CaptureError(f"frame {index}: magic {magic!r}, expected {MAGIC!r}")
            if payload_size != PAYLOAD_SIZE:
                raise CaptureError(f"frame {index}: payload {payload_size}")
            payload = stream.read(PAYLOAD_SIZE)
            if len(payload) != PAYLOAD_SIZE:
                raise CaptureError(f"frame {index}: truncated payload")
            yield Frame(index, frame_number, timestamp_ns, exposure_us, payload)
            index += 1


def bright_frames(path: str | Path):
    """Every bright frame, numbered from 0 in `Frame.bright_index`.

    The caller decides what to do about AE settling. Note that the answer is
    *not* "skip the first ten": MediaPipe's tracker needs those frames to lock
    on, and hard-skipping them cost 32% of detections on one capture (151/222
    vs 222/222 with a preroll). Feed them, discard their output.
    """
    out = []
    for frame in iter_frames(path):
        if not frame.bright:
            continue
        out.append(replace(frame, bright_index=len(out)))
    return out


def eye_image(payload: bytes, eye: int) -> np.ndarray:
    """One eye as a 480x640 uint8 image (a copy -- MediaPipe mutates nothing)."""
    if eye not in (0, 1):
        raise ValueError("eye must be 0 (left) or 1 (right)")
    buf = np.frombuffer(payload, dtype=np.uint8)
    if buf.size < VALID_ROWS * ROW_BYTES:
        raise CaptureError(f"payload too short: {buf.size} bytes")
    rows = buf[:VALID_ROWS * ROW_BYTES].reshape(VALID_ROWS, ROW_BYTES)
    return rows[:, eye * EYE_W:(eye + 1) * EYE_W].copy()
