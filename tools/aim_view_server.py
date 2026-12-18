#!/usr/bin/env python3
"""Live crosshair view of the pointer, in a browser instead of a terminal.

The terminal version (aim_view.py) redraws an ANSI grid, which is fine on your
own console and useless when the stream has to be watched by someone else.
This serves a page on localhost and pushes the latest sample into it, so the
person doing the pointing can see the crosshair move while their hand moves --
which is the only real test of "does it point where I point".

  UDP 47811  (from the probe)   ->   HTTP 127.0.0.1:8099  (this page)

No dependencies: http.server, socket, threading.

usage: aim_view_server.py [--udp-port 47811] [--http-port 8099]
"""

from __future__ import annotations

import argparse
import json
import math
import socket
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

LEFT_EYE_YAW_DEG = 22.6
PLANE_M = 1.2
HALF_W_M = 0.60
HALF_H_M = 0.45

PAGE = """<!doctype html>
<meta charset="utf-8">
<title>hand-pointer live</title>
<style>
  :root { color-scheme: dark; }
  body { margin:0; background:#0b0d10; color:#e8ecf1;
         font:14px/1.4 -apple-system, "PingFang SC", sans-serif;
         display:flex; flex-direction:column; align-items:center; gap:14px;
         padding:18px; }
  h1 { font-size:15px; font-weight:600; letter-spacing:.02em; margin:0;
       color:#9fb0c3; }
  #wrap { position:relative; }
  canvas { display:block; border-radius:10px; background:#11151a; }
  #badge { position:absolute; left:14px; top:12px; padding:4px 10px;
           border-radius:999px; font-weight:600; font-size:12px;
           letter-spacing:.06em; background:#2a323c; color:#9fb0c3; }
  #badge.on { background:#1c6b46; color:#c8ffe4; }
  #badge.pinch { background:#8a6a12; color:#ffeeb0; }
  #badge.lost { background:#5c2320; color:#ffc9c2; }
  #stats { display:grid; grid-template-columns:repeat(4, minmax(110px, 1fr));
           gap:10px; width:720px; }
  .cell { background:#11151a; border:1px solid #1d242c; border-radius:8px;
          padding:8px 10px; }
  .k { font-size:11px; color:#7d8b9a; letter-spacing:.04em; }
  .v { font-size:16px; font-variant-numeric:tabular-nums; margin-top:2px; }
  #hint { color:#7d8b9a; font-size:12px; }
</style>
<h1>hand-pointer · 1.2 m 平面（十字准星 = 射线落点）</h1>
<div id="wrap">
  <canvas id="c" width="720" height="540"></canvas>
  <div id="badge">等待数据</div>
</div>
<div id="stats">
  <div class="cell"><div class="k">YAW</div><div class="v" id="yaw">–</div></div>
  <div class="cell"><div class="k">PITCH</div><div class="v" id="pitch">–</div></div>
  <div class="cell"><div class="k">RATE</div><div class="v" id="rate">–</div></div>
  <div class="cell"><div class="k">SEQ / 丢包</div><div class="v" id="seq">–</div></div>
</div>
<div id="hint">手举到眼镜前 30–35 cm、指尖朝上；捏合时准星变黄。灰色十字是最后一次有效位置。</div>
<script>
const c = document.getElementById('c'), g = c.getContext('2d');
const badge = document.getElementById('badge');
const HALF_W = 0.60, HALF_H = 0.45;
let trail = [];

function toPx(x, y) {
  return [ (x / HALF_W * 0.5 + 0.5) * c.width,
           (y / HALF_H * 0.5 + 0.5) * c.height ];
}

function drawGrid() {
  g.clearRect(0, 0, c.width, c.height);
  g.strokeStyle = '#1d242c'; g.lineWidth = 1;
  for (let i = -3; i <= 3; i++) {
    const [x] = toPx(i * 0.2, 0);
    g.beginPath(); g.moveTo(x, 0); g.lineTo(x, c.height); g.stroke();
  }
  for (let i = -2; i <= 2; i++) {
    const [, y] = toPx(0, i * 0.2);
    g.beginPath(); g.moveTo(0, y); g.lineTo(c.width, y); g.stroke();
  }
  g.strokeStyle = '#2b333d';
  g.beginPath(); g.moveTo(c.width/2, 0); g.lineTo(c.width/2, c.height); g.stroke();
  g.beginPath(); g.moveTo(0, c.height/2); g.lineTo(c.width, c.height/2); g.stroke();
  g.fillStyle = '#5c6a78'; g.font = '11px -apple-system';
  g.fillText('+0.6 m', c.width - 52, c.height/2 - 6);
  g.fillText('-0.6 m', 8, c.height/2 - 6);
  g.fillText('+0.45', c.width/2 + 6, 14);
  g.fillText('-0.45', c.width/2 + 6, c.height - 6);
}

function crosshair(px, py, color, size) {
  g.strokeStyle = color; g.lineWidth = 2;
  g.beginPath(); g.arc(px, py, size, 0, Math.PI * 2); g.stroke();
  g.beginPath();
  g.moveTo(px - size*1.9, py); g.lineTo(px + size*1.9, py);
  g.moveTo(px, py - size*1.9); g.lineTo(px, py + size*1.9);
  g.stroke();
}

function render(s) {
  drawGrid();
  for (const [x, y, a] of trail) {
    const [px, py] = toPx(x, y);
    g.fillStyle = `rgba(64, 214, 146, ${a})`;
    g.beginPath(); g.arc(px, py, 2.5, 0, Math.PI*2); g.fill();
  }
  if (s.hit) {
    const [px, py] = toPx(s.hit[0], s.hit[1]);
    crosshair(px, py, s.pinched ? '#f0c040' : (s.tracked ? '#40d692' : '#57687a'),
              s.pinched ? 16 : 12);
  }
  badge.className = s.pinched ? 'pinch' : (s.tracked ? 'on' : (s.ever ? 'lost' : ''));
  badge.textContent = s.pinched ? '捏合中' : (s.tracked ? '跟踪中' : (s.ever ? '丢失跟踪' : '等待数据'));
}

async function tick() {
  try {
    const s = await (await fetch('/state')).json();
    document.getElementById('yaw').textContent =
      s.tracked ? s.yaw.toFixed(1) + '°' : '–';
    document.getElementById('pitch').textContent =
      s.tracked ? s.pitch.toFixed(1) + '°' : '–';
    document.getElementById('rate').textContent =
      s.rate ? s.rate.toFixed(1) + ' Hz' : '–';
    document.getElementById('seq').textContent =
      s.seq + ' / ' + s.dropped;
    if (s.tracked && s.hit) {
      trail.push([s.hit[0], s.hit[1], 0.55]);
      if (trail.length > 90) trail.shift();
    }
    for (const p of trail) p[2] *= 0.94;
    render(s);
  } catch (e) { /* server restarting */ }
  requestAnimationFrame(tick);
}
tick();
</script>
"""


class State:
    def __init__(self):
        self.lock = threading.Lock()
        self.tracked = False
        self.pinched = False
        self.ever = False
        self.hit = None
        self.yaw = 0.0
        self.pitch = 0.0
        self.seq = 0
        self.dropped = 0
        self.rate = 0.0
        self._times = []

    def update(self, fields):
        with self.lock:
            seq = int(fields[1])
            flags = int(fields[3])
            if self.seq and seq != self.seq + 1:
                self.dropped += max(0, seq - self.seq - 1)
            self.seq = seq
            self.pinched = bool(flags & 8)
            now = time.time()
            self._times.append(now)
            while self._times and now - self._times[0] > 1.0:
                self._times.pop(0)
            self.rate = len(self._times) / 1.0

            if len(fields) >= 11:
                aim = left_eye_to_head([float(v) for v in fields[4:7]])
                origin = left_eye_to_head([float(v) for v in fields[7:10]])
                self.tracked = True
                self.ever = True
                self.yaw = math.degrees(math.atan2(aim[0], aim[2]))
                self.pitch = math.degrees(math.asin(
                    max(-1.0, min(1.0, -aim[1]))))
                if abs(aim[2]) > 1e-6:
                    t = (PLANE_M - origin[2]) / aim[2]
                    self.hit = ([origin[0] + t * aim[0],
                                 origin[1] + t * aim[1]] if t > 0 else None)
                else:
                    self.hit = None
            else:
                self.tracked = False

    def snapshot(self):
        with self.lock:
            return {
                "tracked": self.tracked, "pinched": self.pinched,
                "ever": self.ever, "hit": self.hit, "yaw": self.yaw,
                "pitch": self.pitch, "seq": self.seq,
                "dropped": self.dropped, "rate": self.rate,
            }


def left_eye_to_head(v):
    t = math.radians(LEFT_EYE_YAW_DEG)
    c, s = math.cos(t), math.sin(t)
    return [c * v[0] - s * v[2], v[1], s * v[0] + c * v[2]]


def udp_loop(state, port, stop):
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("0.0.0.0", port))
    sock.settimeout(0.5)
    while not stop.is_set():
        try:
            data, _ = sock.recvfrom(512)
        except socket.timeout:
            continue
        fields = data.decode(errors="replace").split()
        if len(fields) >= 4 and fields[0] == "HVPP1":
            state.update(fields)
    sock.close()


def make_handler(state):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            if self.path.startswith("/state"):
                body = json.dumps(state.snapshot()).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            body = PAGE.encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    return Handler


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--udp-port", type=int, default=47811)
    parser.add_argument("--http-port", type=int, default=8099)
    args = parser.parse_args()

    state = State()
    stop = threading.Event()
    thread = threading.Thread(target=udp_loop, args=(state, args.udp_port, stop),
                              daemon=True)
    thread.start()
    server = ThreadingHTTPServer(("127.0.0.1", args.http_port),
                                 make_handler(state))
    print(f"udp {args.udp_port} -> http://127.0.0.1:{args.http_port}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
