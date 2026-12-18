"""Diff a device probe replay against the Python reference on the same frames.

The two stacks share the geometry and the pinch rules but not the detector, so
mixing their numbers into one rate hides which half moved. This tool keeps them
apart:

* **geometry** is compared only on frames both sides paired, where a difference
  can only come from the triangulation / camera model;
* **detection** is reported as two counts and never folded into the verdict,
  because the C++ detector has no CLAHE fallback yet (see the runbook);
* **presses** are compared frame by frame, which is the only end-to-end check of
  the pinch rules.

Usage (the package imports numpy, so use the venv interpreter):
    /tmp/hpvenv/bin/python -m tools.hand_tracking.compare_probe PY_TRACE PROBE_OUT

`PY_TRACE` comes from `python3 -m tools.hand_tracking CAPTURE --trace ...`,
`PROBE_STDOUT` is what `hand-pointer-probe backend-smoke ... --replay` printed.
"""

from __future__ import annotations

import argparse
import json
import re
import statistics
import sys

PAIR_TOLERANCE_MM = 0.5   # geometry parity: same pixels must give the same rays
PRESS_TOLERANCE_FRAMES = 2


def parse_probe(path):
    """Return (per-frame dict keyed by bright index, summary dict)."""
    frames = {}
    summary = {}
    with open(path) as handle:
        for line in handle:
            line = line.strip()
            if line.startswith("backend-smoke complete"):
                for token in line.split():
                    if "=" in token:
                        key, _, value = token.partition("=")
                        summary[key] = value
                continue
            if not line.startswith("frame="):
                continue
            fields = {}
            for token in line.split():
                key, sep, value = token.partition("=")
                if sep and key not in fields:
                    fields[key] = value
            index = int(fields["i"])
            paired = "no_right_pair" not in line
            frames[index] = {
                "paired": paired,
                "ray_gap_mm": _float(fields.get("ray_gap_mm")),
                "gap_mm": _float(fields.get("gap_mm")),
                "depth_m": _depth(line),
                "pressed": fields.get("pinch_pressed") == "1",
                "released": fields.get("pinch_released") == "1",
            }
    return frames, summary


def parse_python(path):
    frames = {}
    presses = []
    with open(path) as handle:
        for line in handle:
            row = json.loads(line)
            index = int(row["i"])
            frames[index] = {
                "paired": bool(row.get("left")) and bool(row.get("right")),
                "ray_gap_mm": row.get("ray_gap_mm"),
                "gap_mm": row.get("gap_mm"),
                "depth_m": row.get("depth_m"),
                "pressed": str(row.get("reason", "")).startswith("pressed"),
            }
            if str(row.get("reason", "")).startswith("pressed"):
                presses.append(index)
    return frames, presses


def _float(value):
    try:
        return float(value)
    except (TypeError, ValueError):
        return None


def _norm(value):
    """`index=x y z` -> its distance from the camera."""
    if not value:
        return None
    parts = [_float(token) for token in str(value).split(",")]
    try:
        return sum(part * part for part in parts) ** 0.5
    except TypeError:
        return None


TRIPLE = re.compile(r"\bindex=([-\d.eE+]+) ([-\d.eE+]+) ([-\d.eE+]+)")


def _depth(line):
    """Distance of the index tip from the left camera, in metres.

    The triangulation works in the left camera frame, so the norm of the point
    is the depth up to the lateral offset, which is what the reference calls
    `depth_m` too.
    """
    match = TRIPLE.search(line)
    if match is None:
        return None
    x, y, z = (float(group) for group in match.groups())
    return (x * x + y * y + z * z) ** 0.5


def _median_abs_diff(pairs):
    if not pairs:
        return None
    return statistics.median(abs(a - b) for a, b in pairs)


def _p90(values):
    if not values:
        return None
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(round(0.9 * (len(ordered) - 1))))]


def _match_presses(expected, actual):
    """True when the probe reproduced the reference clicks.

    A missing click is tolerated (one dropped pair is a detector difference); an
    extra click is not, because that is the failure the whole gate exists to
    prevent.
    """
    if len(actual) > len(expected):
        return False
    if len(expected) - len(actual) > 1:
        return False
    remaining = list(actual)
    unmatched = 0
    for frame in expected:
        if not remaining:
            unmatched += 1
            continue
        closest = min(remaining, key=lambda other: abs(other - frame))
        if abs(closest - frame) > PRESS_TOLERANCE_FRAMES:
            unmatched += 1
            continue
        remaining.remove(closest)
    return unmatched <= 1 and not remaining


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("python_trace")
    parser.add_argument("probe_output")
    parser.add_argument("--json", action="store_true", help="machine-readable output")
    args = parser.parse_args(argv)

    py_frames, py_presses = parse_python(args.python_trace)
    probe_frames, summary = parse_probe(args.probe_output)
    if not py_frames or not probe_frames:
        print("error: one side produced no frames", file=sys.stderr)
        return 2

    common = sorted(set(py_frames) & set(probe_frames))
    gap_pairs = []
    depth_pairs = []
    only_python = only_probe = 0
    for index in common:
        left, right = py_frames[index], probe_frames[index]
        if left["paired"] and right["paired"]:
            if left["ray_gap_mm"] is not None and right["ray_gap_mm"] is not None:
                gap_pairs.append((left["ray_gap_mm"], right["ray_gap_mm"]))
            if left["depth_m"] is not None and right["depth_m"] is not None:
                depth_pairs.append((left["depth_m"], right["depth_m"]))
        elif left["paired"] and not right["paired"]:
            only_python += 1
        elif right["paired"] and not left["paired"]:
            only_probe += 1

    probe_presses = [index for index, row in probe_frames.items() if row["pressed"]]
    probe_presses.sort()

    common_paired = len(gap_pairs)
    gap_median = _median_abs_diff(gap_pairs)
    gap_p90 = _p90([abs(a - b) for a, b in gap_pairs]) if gap_pairs else None
    depth_median = _median_abs_diff(depth_pairs)
    depth_cm = None if depth_median is None else depth_median * 100.0

    geometry_ok = gap_median is not None and gap_median <= PAIR_TOLERANCE_MM
    presses_ok = _match_presses(py_presses, probe_presses)
    coverage = common_paired / max(1, len(common))
    verdict = geometry_ok and presses_ok and coverage >= 0.90

    report = {
        "frames": {"python": len(py_frames), "probe": len(probe_frames),
                   "common": len(common)},
        "paired": {"python": sum(1 for r in py_frames.values() if r["paired"]),
                   "probe": sum(1 for r in probe_frames.values() if r["paired"])},
        "paired_only": {"python": only_python, "probe": only_probe},
        "geometry": {"common_paired": common_paired,
                     "ray_gap_median_abs_mm": gap_median,
                     "ray_gap_p90_abs_mm": gap_p90,
                     "depth_median_abs_cm": depth_cm},
        "presses": {"python": py_presses, "probe": probe_presses,
                    "matched": presses_ok},
        "coverage": coverage,
        "verdict": "PASS" if verdict else "FAIL",
    }
    if args.json:
        print(json.dumps(report, indent=2))
        return 0 if verdict else 1

    print(f"frames         python {len(py_frames)}   probe {len(probe_frames)}   "
          f"common {len(common)}")
    print(f"paired         python {report['paired']['python']}   "
          f"probe {report['paired']['probe']}   "
          f"(only python {only_python} / only probe {only_probe})")
    print("detection      informational: the C++ detector has no CLAHE fallback")
    if common_paired:
        print(f"ray gap        median |delta| {gap_median:.2f} mm   "
              f"p90 {gap_p90:.2f} mm   on {common_paired} paired frames")
    else:
        print("ray gap        no frame was paired on both sides")
    if depth_cm is not None:
        print(f"depth          median |delta| {depth_cm:.2f} cm")
    print(f"presses        python {py_presses}")
    print(f"               probe  {probe_presses}   "
          f"{'matched' if presses_ok else 'MISMATCH'}")
    print(f"verdict        {report['verdict']}")
    return 0 if verdict else 1


if __name__ == "__main__":
    raise SystemExit(main())
