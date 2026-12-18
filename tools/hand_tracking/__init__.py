"""Reference hand-tracking pipeline for the CV10 (see docs/hand-tracking-pipeline.md)."""

from .capture import Frame, bright_frames, eye_image, iter_frames
from .cursor import OneEuro, RelativeCursor
from .gesture import PinchConfig, PinchDetector
from .stereo import Kb4Camera, StereoRig

__all__ = ["Frame", "bright_frames", "eye_image", "iter_frames", "OneEuro",
           "RelativeCursor", "PinchConfig", "PinchDetector", "Kb4Camera", "StereoRig"]
