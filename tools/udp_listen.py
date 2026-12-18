#!/usr/bin/env python3
"""Reference receiver for the probe's UDP pointer channel.

Twenty lines of parsing is the whole integration, which is the point: the
format was designed to be read on the other side without a schema, a codegen
step, or an agreement about struct packing.

usage: udp_listen.py [--port 47811] [--seconds 30]
"""

from __future__ import annotations

import argparse
import socket
import time

TRACKED, PRESSED, RELEASED, PINCHED = 1, 2, 4, 8


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=47811)
    parser.add_argument("--seconds", type=float, default=30.0)
    args = parser.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("0.0.0.0", args.port))
    sock.settimeout(2.0)
    print(f"listening on udp/{args.port}")

    started = time.time()
    packets = 0
    last_seq = None
    dropped = 0
    while time.time() - started < args.seconds:
        try:
            data, address = sock.recvfrom(512)
        except socket.timeout:
            continue
        packets += 1
        fields = data.decode(errors="replace").split()
        if not fields or fields[0] != "HVPP1":
            continue
        sequence = int(fields[1])
        timestamp_ns = int(fields[2])
        flags = int(fields[3])

        # A missing-tracking packet is three fields long: the aim is stale and
        # the receiver is the one that decides how long to coast on it.
        if len(fields) >= 11:
            aim = tuple(float(v) for v in fields[4:7])
            origin = tuple(float(v) for v in fields[7:10])
            gap_mm = float(fields[10])
            palm_mm = float(fields[11])
            detail = (f"aim=({aim[0]:+.3f},{aim[1]:+.3f},{aim[2]:+.3f}) "
                      f"gap={gap_mm:5.1f} palm={palm_mm:5.1f}")
        else:
            detail = "no aim (tracking lost)"

        state = []
        if flags & TRACKED:
            state.append("tracked")
        if flags & PRESSED:
            state.append("PRESS")
        if flags & RELEASED:
            state.append("RELEASE")
        if flags & PINCHED:
            state.append("pinched")
        if last_seq is not None and sequence != last_seq + 1:
            dropped += sequence - last_seq - 1
        last_seq = sequence

        print(f"seq={sequence:5d} t={timestamp_ns / 1e9:8.3f}s "
              f"{' '.join(state):28s} {detail}  from {address[0]}")

    print(f"\n{packets} packets, {dropped} sequence gaps")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
