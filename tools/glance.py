#!/usr/bin/env python3
"""Take one look through the left camera and save it as a PNG.

Sending a person a paragraph about "hold it 30 cm in front" is not the same as
showing them what the camera sees. This exists so the instruction can become
"look at this, move your hand until it appears".

It captures a short burst, keeps the brightest frame (the CV10 alternates
1 bright : 2 dark, so a random frame is usually black), writes left and right
as PNG, and prints the mean brightness of each.

usage:
    python3 tools/glance.py                    # 60 frames (~1.5 s)
    python3 tools/glance.py --frames 150 --out /tmp/g
"""

import argparse
import os
import struct
import subprocess
import sys
import zlib

ADB = os.path.expanduser("~/Library/Android/sdk/platform-tools/adb")
REMOTE = "/data/local/tmp/hand-pointer"
DEVICE = "/dev/video2"

HDR, W, H = 40, 640, 480
PLANE = W * H
FRAME = HDR + PLANE * 2 + 1280


def stride_check(left):
    """Adjacent-row correlation, as a guard against a wrong row stride.

    The 2026-12-14 bug read the payload as two contiguous 640x480 planes
    instead of 1280-byte rows. Both layouts total 615680 bytes, so size checks
    stayed silent, but the wrong one shears every image: neighbouring rows
    then carry unrelated content. Correlation separates them -- correct stride
    measures ~0.96 here, the sheared one ~0.12.

    An assertion that the copy matches its source cannot catch this, because
    the copy is correct under the wrong assumption. This tests the assumption
    against the pixels.
    """
    scores = []
    for a, b in ((0, 1), (100, 101), (239, 240), (478, 479)):
        ra = left[a * W:(a + 1) * W]
        rb = left[b * W:(b + 1) * W]
        ma = sum(ra) / W
        mb = sum(rb) / W
        num = sum((x - ma) * (y - mb) for x, y in zip(ra, rb))
        da = sum((x - ma) ** 2 for x in ra)
        db = sum((y - mb) ** 2 for y in rb)
        den = (da * db) ** 0.5
        if den > 1e-6:
            scores.append(num / den)
    return sum(scores) / len(scores) if scores else 0.0


def png(path, raw, w, h):
    rows = b"".join(b"\x00" + raw[y * w:(y + 1) * w] for y in range(h))

    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + \
            struct.pack(">I", zlib.crc32(body) & 0xffffffff)

    with open(path, "wb") as fh:
        fh.write(b"\x89PNG\r\n\x1a\n" +
                 chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)) +
                 chunk(b"IDAT", zlib.compress(rows, 6)) +
                 chunk(b"IEND", b""))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--frames", type=int, default=90)
    ap.add_argument("--out", default="/tmp/glance")
    ap.add_argument("--device", default=DEVICE)
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    local = "/tmp/glance.hvrds"
    remote = f"{REMOTE}/glance.hvrds"

    cmd = (f"su -c 'env LD_LIBRARY_PATH={REMOTE} {REMOTE}/hand-pointer-probe "
           f"capture {args.frames} {remote} {args.device}'")
    out = subprocess.run([ADB, "shell", cmd], capture_output=True, text=True)
    if "capture complete" not in out.stdout:
        sys.exit("capture failed: " + (out.stdout + out.stderr).strip()[-300:])

    subprocess.run([ADB, "pull", remote, local], capture_output=True)
    data = open(local, "rb").read()
    n = len(data) // FRAME

    best = None
    for i in range(n):
        exp = struct.unpack_from("<H", data, i * FRAME + 36)[0]
        if exp > 500 and (best is None or exp > best[0]):
            best = (exp, i)
    if best is None:
        sys.exit("no bright frame in that burst -- the device is in its dark "
                 "half of the 1-bright-2-dark cycle for the whole burst; retry")

    off = best[1] * FRAME
    # Row-interleaved: each of the 480 rows is 1280 bytes, left eye 640 then
    # right eye 640. Taking two contiguous halves instead shears the picture.
    left = bytearray(PLANE)
    right = bytearray(PLANE)
    for y in range(H):
        src = off + HDR + y * (W * 2)
        dst = y * W
        left[dst:dst + W] = data[src:src + W]
        right[dst:dst + W] = data[src + W:src + 2 * W]
    png(os.path.join(args.out, "left.png"), left, W, H)
    png(os.path.join(args.out, "right.png"), right, W, H)
    score = stride_check(left)
    print(f"frames {n}  brightest frame {best[1]} at {best[0]} us")
    print(f"stride check {score:.3f}  ({'ok' if score >= 0.30 else 'WRONG'}"
          f" -- adjacent rows should correlate; "
          f"low means the rows are not 1280 bytes)")
    if score < 0.30:
        sys.exit("refusing to write a sheared pair: row stride is wrong, "
                 "the images below would look like a double exposure")
    print(f"left  mean {sum(left) / PLANE:.1f}  -> {args.out}/left.png")
    print(f"right mean {sum(right) / PLANE:.1f}  -> {args.out}/right.png")
    return 0


if __name__ == "__main__":
    sys.exit(main())
