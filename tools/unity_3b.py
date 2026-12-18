#!/usr/bin/env python3
"""3b: run the in-Unity self test and report one number.

Sends known targets from udp_synth.py, lets Unity's own PointerReceiver +
PointerTargetTest consume them in play mode, then reads back the per-shot log
line PointerTargetTest prints and checks it against what was sent.

What a pass means
    every press landed within `--tolerance` cm of the node that was sent.
    udp_synth aims at node (ix, iy) of a 5x5 grid on the plane at z =
    --plane, and uses origin (0,0,0), so the expected intersection is the
    node itself -- the error is the consumer's arithmetic, not its geometry.

What a pass does NOT mean
    that the three scripts look right on screen, or that a real hand aims
    where you think. This is the sender/consumer contract, nothing else.

Usage
    python3 tools/unity_3b.py                    # setup if needed, then run
    python3 tools/unity_3b.py --setup-only
    python3 tools/unity_3b.py --shots 60 --tolerance 1.0 --keep-log

Exit code 0 on pass, 1 on fail, 2 on environment problems.
"""

import argparse
import glob
import os
import re
import signal
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PROJECT = os.path.join(ROOT, "unity-project")
LOG_DIR = os.path.join(ROOT, "unity-project", "Logs")

SHOT_RE = re.compile(
    r"\[pointer\] shot (\d+): node \((\d+),(\d+)\)\s+error ([\d.]+) cm at ([\d.]+) m"
    r"\s+\(hit (-?[\d.]+),(-?[\d.]+)\)")


def find_editor():
    env = os.environ.get("UNITY_EDITOR")
    if env and os.path.exists(env):
        return env
    patterns = [
        os.path.expanduser("~/Applications/Unity/*/Unity.app/Contents/MacOS/Unity"),
        "/Applications/Unity/Hub/Editor/*/Unity.app/Contents/MacOS/Unity",
        "/Applications/Unity*/Unity.app/Contents/MacOS/Unity",
    ]
    found = []
    for p in patterns:
        found.extend(glob.glob(p))
    if not found:
        sys.exit("no Unity editor found; set UNITY_EDITOR=/path/to/Unity.app/Contents/MacOS/Unity")
    return sorted(found)[-1]


SHIPPING = ["PointerReceiver.cs", "PointerDebugDraw.cs", "PointerTargetTest.cs",
            "HandCursor2D.cs", "HandSkeletonDraw.cs"]


def sync_scripts():
    """unity/ is the source; the project's Assets/Scripts is a copy.

    The copy exists only because Unity needs the files inside the project. If
    the two ever disagree, the test would be measuring an old build of the
    consumer, so the driver overwrites rather than trusts.
    """
    src_dir = os.path.join(ROOT, "unity")
    dst_dir = os.path.join(PROJECT, "Assets", "Scripts")
    os.makedirs(dst_dir, exist_ok=True)
    copied = []
    for name in SHIPPING:
        src = os.path.join(src_dir, name)
        dst = os.path.join(dst_dir, name)
        with open(src, "r", encoding="utf-8") as fh:
            want = fh.read()
        have = None
        if os.path.exists(dst):
            with open(dst, "r", encoding="utf-8") as fh:
                have = fh.read()
        if have != want:
            with open(dst, "w", encoding="utf-8") as fh:
                fh.write(want)
            copied.append(name)
    print("scripts  " + (f"updated {', '.join(copied)}" if copied else "in sync with unity/"))


def shots_in(path):
    try:
        with open(path, "r", errors="ignore") as fh:
            text = fh.read()
    except FileNotFoundError:
        return []
    return [tuple(m.groups()) for m in SHOT_RE.finditer(text)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--shots", type=int, default=60,
                    help="stop after this many presses (25 nodes need 25)")
    ap.add_argument("--tolerance", type=float, default=1.0,
                    help="cm; must stay under gridSpacing/2 = 6 cm to mean anything")
    ap.add_argument("--plane", type=float, default=1.2)
    ap.add_argument("--grid", type=int, default=5)
    ap.add_argument("--spacing", type=float, default=0.12)
    ap.add_argument("--port", type=int, default=47811)
    ap.add_argument("--setup", action="store_true", help="rebuild the scene first")
    ap.add_argument("--setup-only", action="store_true")
    ap.add_argument("--keep-log", action="store_true", help="do not truncate play.log")
    ap.add_argument("--timeout", type=float, default=420.0, help="wall clock guard")
    args = ap.parse_args()

    editor = find_editor()
    print(f"editor   {editor}")
    print(f"project  {PROJECT}")
    sync_scripts()

    # A build of the scene is cheap once the project exists, and rebuilding it
    # keeps a stale scene from passing for the wrong reason.
    scene = os.path.join(PROJECT, "Assets", "Scenes", "ThreeB.unity")
    if args.setup or args.setup_only or not os.path.exists(scene):
        log = "/tmp/unity-3b-setup.log"
        print("setup    building scene ...")
        rc = subprocess.call([editor, "-batchmode", "-nographics", "-quit",
                              "-projectPath", PROJECT, "-executeMethod", "ThreeB.Setup",
                              "-logFile", log])
        text = open(log, errors="ignore").read() if os.path.exists(log) else ""
        if "scene saved=True" not in text:
            errs = [l for l in text.splitlines() if "error CS" in l]
            print("setup failed; compiler errors:" if errs else "setup failed; tail:")
            for line in (errs or text.splitlines()[-15:]):
                print("   " + line)
            return 2
        print("setup    scene ok")
    if args.setup_only:
        return 0

    os.makedirs(LOG_DIR, exist_ok=True)
    play_log = os.path.join(LOG_DIR, "3b-play.log")
    if not args.keep_log:
        open(play_log, "w").close()

    synth_log = "/tmp/unity-3b-synth.log"
    synth = subprocess.Popen(
        [sys.executable, os.path.join(HERE, "udp_synth.py"),
         "--plane", str(args.plane), "--grid", str(args.grid),
         "--spacing", str(args.spacing), "--rate", "10", "--seconds", "600",
         "--port", str(args.port)],
        stdout=open(synth_log, "w"), stderr=subprocess.STDOUT)
    print(f"synth    pid {synth.pid} -> {args.port}")

    unity = subprocess.Popen(
        [editor, "-batchmode", "-nographics", "-projectPath", PROJECT,
         "-executeMethod", "ThreeB.Play", "-logFile", play_log])

    started = time.time()
    deadline = started + args.timeout
    seen = 0
    try:
        while time.time() < deadline:
            if unity.poll() is not None:
                print(f"unity    exited early with {unity.returncode}")
                break
            got = shots_in(play_log)
            if len(got) != seen:
                seen = len(got)
                print(f"shots    {seen}", flush=True)
            if seen >= args.shots:
                break
            time.sleep(1.0)
    finally:
        for proc, name in ((unity, "unity"), (synth, "synth")):
            if proc.poll() is None:
                proc.send_signal(signal.SIGTERM)
                try:
                    proc.wait(timeout=20)
                except subprocess.TimeoutExpired:
                    proc.kill()
                print(f"stopped  {name}")

    rows = shots_in(play_log)
    if not rows:
        print("FAIL no press reached the consumer -- check the port and that "
              "PointerReceiver.listenOnStart is on")
        return 1

    seqs = [int(r[0]) for r in rows]
    errors = [float(r[3]) for r in rows]
    nodes = sorted({(int(r[1]), int(r[2])) for r in rows})
    missing = [(x, y) for y in range(args.grid) for x in range(args.grid)
               if (x, y) not in nodes]
    contiguous = seqs == list(range(1, len(seqs) + 1))

    print()
    print(f"shots    {len(rows)}")
    print(f"error    mean {sum(errors) / len(errors):.4f}  max {max(errors):.4f} cm")
    print(f"nodes    {len(nodes)}/{args.grid * args.grid} covered"
          + (f"  missing {missing}" if missing else ""))
    print(f"sequence {'contiguous (no packets lost)' if contiguous else 'HAS GAPS'}")

    problems = []
    if max(errors) > args.tolerance:
        problems.append(f"max {max(errors):.3f} cm > {args.tolerance} cm")
    if missing and len(rows) >= args.grid * args.grid:
        problems.append(f"{len(missing)} node(s) never hit")
    if not contiguous:
        problems.append("sequence gaps: packets were lost between sender and consumer")

    print()
    if problems:
        print("FAIL " + "; ".join(problems))
        return 1
    print(f"PASS every press within {max(errors):.4f} cm of the node that was sent")
    return 0


if __name__ == "__main__":
    sys.exit(main())
