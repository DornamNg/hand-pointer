#!/usr/bin/env python3
"""Live viewfinder for the glasses, with start/stop recording.

Why this exists: every instruction so far ("30 cm in front", "40 cm", "in
front of the monitor") was a guess about where the camera is looking, and the
answer kept being wrong by 5x. A person cannot aim at a camera they cannot
see. This page shows both eyes at ~1.5 fps so the hand can be placed by eye,
then records full rate for the analysis.

Two modes, because the camera is exclusive (one V4L2 owner at a time):

  preview    short bursts (--burst frames). Only the brightest frame of each
             burst is shown: the CV10 alternates 1 bright : 2 dark, so a random
             frame is black. Costs ~0.6 s per refresh.
  recording  one long capture running on the device. No preview while it runs
             (the camera is busy). Stop kills the capture, keeps the whole
             frames already written, and drops the partial tail.

Endpoints
  GET  /                     the page
  GET  /frame.png            newest preview frame, left|right, centre box drawn
  GET  /state                json: mode, frames, path, exposure, message
  GET  /record/start         begin recording
  GET  /record/stop          stop, save, and report the path

usage:
    python3 tools/live_view.py                 # http://127.0.0.1:8110
"""

import argparse
import json
import os
import struct
import subprocess
import threading
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ADB = os.path.expanduser("~/Library/Android/sdk/platform-tools/adb")
REMOTE = "/data/local/tmp/hand-pointer"
DEVICE = "/dev/video2"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

HDR, W, H = 40, 640, 480
PLANE = W * H
FRAME = HDR + PLANE * 2 + 1280

# Downscale factor for the preview. 2 gives 320x240 per eye, which is enough
# to see a hand and far cheaper to PNG than full resolution.
SCALE = 2
PW, PH = W // SCALE, H // SCALE


def png_bytes(raw, w, h):
    rows = b"".join(b"\x00" + bytes(raw[y * w:(y + 1) * w]) for y in range(h))

    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + \
            struct.pack(">I", zlib.crc32(body) & 0xffffffff)

    return (b"\x89PNG\r\n\x1a\n" +
            chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows, 6)) +
            chunk(b"IEND", b""))


def deinterleave(data, off):
    """Split one raw frame into left/right planes.

    The device interleaves by row: each of the 480 rows is 1280 bytes,
    left eye 640 then right eye 640. Reading the payload as two contiguous
    640x480 planes (what this file used to do) shears every image into an
    upper and a lower half, which reads as a double exposure and makes one
    eye look like it sees the room while the other sees the desk.
    """
    left = bytearray(PLANE)
    right = bytearray(PLANE)
    for y in range(H):
        src = off + HDR + y * (W * 2)
        dst = y * W
        left[dst:dst + W] = data[src:src + W]
        right[dst:dst + W] = data[src + W:src + 2 * W]
    return left, right


def stride_check(left):
    """Adjacent-row correlation, as a guard against a wrong row stride.

    The 2026-12-14 bug read the payload as two contiguous 640x480 planes
    instead of 1280-byte rows. Both layouts total 615680 bytes per payload,
    so size and frame-count checks stayed silent, but the wrong one shears
    every image: neighbouring rows then carry unrelated content. Correlation
    is what separates them -- correct stride measures ~0.96 here, the sheared
    one ~0.12.

    A self-referential assertion ("did the copy produce what we copied") cannot
    catch this, because the copy is correct under the wrong assumption. This
    checks the assumption itself against the pixels.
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


def downscale(plane):
    out = bytearray(PW * PH)
    for y in range(PH):
        sy = y * SCALE
        base = sy * W
        for x in range(PW):
            sx = x * SCALE
            i = base + sx
            # 2x2 mean, integer maths: keeps the stripe pattern visible but
            # halves it, which is what makes a hand readable at this size.
            v = (plane[i] + plane[i + 1] + plane[i + W] + plane[i + W + 1]) >> 2
            out[y * PW + x] = v
    return out


def draw_box(buf, w, h, frac=0.44, value=255):
    """Centre box: the guide the user aims the hand into."""
    bw, bh = int(w * frac), int(h * frac)
    x0, y0 = (w - bw) // 2, (h - bh) // 2
    x1, y1 = x0 + bw, y0 + bh
    for x in range(x0, x1):
        buf[y0 * w + x] = value
        buf[(y1 - 1) * w + x] = value
    for y in range(y0, y1):
        buf[y * w + x0] = value
        buf[y * w + (x1 - 1)] = value
    # crosshair: the optical axis, which is what "point at it" has to mean
    cy, cx = h // 2, w // 2
    for x in range(cx - 12, cx + 12):
        buf[cy * w + x] = value
    for y in range(cy - 12, cy + 12):
        buf[y * w + cx] = value


class State:
    def __init__(self):
        self.lock = threading.Lock()
        self.mode = "starting"
        self.frame = None
        self.exposure = 0
        self.frames = 0
        self.path = ""
        self.message = "starting"
        self.rec_proc = None
        self.rec_remote = ""
        self.rec_started = 0.0
        self.stride_ok = None


S = State()


def adb(*args):
    return subprocess.run([ADB] + list(args),
                          capture_output=True, text=True)


def device_capture(frames, remote):
    """Capture on the device as root. Returns (ok, stdout+stderr)."""
    cmd = (f"su -c 'env LD_LIBRARY_PATH={REMOTE} {REMOTE}/hand-pointer-probe "
           f"capture {frames} {remote} {DEVICE}'")
    out = adb("shell", cmd)
    return "capture complete" in out.stdout, (out.stdout + out.stderr).strip()


def preview_loop(burst, period):
    remote = f"{REMOTE}/live.hvrds"
    local = "/tmp/live.hvrds"
    while True:
        with S.lock:
            if S.mode == "recording":
                time.sleep(0.4)
                continue
        started = time.monotonic()
        ok, text = device_capture(burst, remote)
        if not ok:
            with S.lock:
                S.message = "capture failed: " + text[-200:]
            time.sleep(1.0)
            continue
        adb("pull", remote, local)
        try:
            data = open(local, "rb").read()
        except OSError:
            continue
        n = len(data) // FRAME
        best = None
        for i in range(n):
            exp = struct.unpack_from("<H", data, i * FRAME + 36)[0]
            if exp > 500 and (best is None or exp > best[0]):
                best = (exp, i)
        if best is None:
            with S.lock:
                S.message = (f"{n} frames, none bright -- the dark half of the "
                             f"1-bright-2-dark cycle; raise the room light")
            continue
        off = best[1] * FRAME
        left_raw, right_raw = deinterleave(data, off)
        if S.stride_ok is None:
            score = stride_check(left_raw)
            S.stride_ok = score >= 0.30
            print(f"stride check: adjacent-row correlation {score:.3f} "
                  f"-> {'ok' if S.stride_ok else 'WRONG (expected >=0.30)'}",
                  flush=True)
            if not S.stride_ok:
                with S.lock:
                    S.message = (f"row stride looks wrong: adjacent rows are "
                                 f"uncorrelated ({score:.2f}); the frame is "
                                 f"probably not 1280-byte rows")
        left = downscale(left_raw)
        right = downscale(right_raw)
        draw_box(left, PW, PH)
        draw_box(right, PW, PH)
        combo = bytearray(PW * 2 * PH)
        for y in range(PH):
            combo[y * PW * 2:y * PW * 2 + PW] = left[y * PW:(y + 1) * PW]
            combo[y * PW * 2 + PW:y * PW * 2 + 2 * PW] = right[y * PW:(y + 1) * PW]
        img = png_bytes(combo, PW * 2, PH)
        with S.lock:
            S.frame = img
            S.exposure = best[0]
            S.mode = "preview"
            S.message = (f"left {sum(left) / (PW * PH):.0f}  "
                         f"right {sum(right) / (PW * PH):.0f}  "
                         f"exp {best[0]}us")
        elapsed = time.monotonic() - started
        if elapsed < period:
            time.sleep(period - elapsed)


def start_recording():
    with S.lock:
        if S.mode == "recording":
            return False
        stamp = time.strftime("%Y%m%d-%H%M%S")
        S.rec_remote = f"{REMOTE}/rec.hvrds"
        S.rec_started = time.time()
        S.mode = "recording"
        S.message = "recording"
    # A long capture; stop kills it. 1e6 frames is ~6 hours, i.e. "until told".
    cmd = (f"su -c 'env LD_LIBRARY_PATH={REMOTE} {REMOTE}/hand-pointer-probe "
           f"capture 1000000 {S.rec_remote} {DEVICE}'")
    S.rec_proc = subprocess.Popen([ADB, "shell", cmd],
                                  stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, text=True)
    return True


def stop_recording():
    with S.lock:
        if S.mode != "recording":
            return False, "not recording"
        stamp = time.strftime("%Y%m%d-%H%M%S")
        seconds = time.time() - S.rec_started
        proc, remote = S.rec_proc, S.rec_remote
        S.mode = "saving"
        S.message = "stopping capture"
    adb("shell", f"su -c 'pkill -INT -f \"capture 1000000\"'")
    time.sleep(1.0)
    if proc is not None:
        adb("shell", f"su -c 'pkill -9 -f \"capture 1000000\"'")
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
    adb("shell", f"su -c 'sync'")
    local = os.path.join(ROOT, "captures", f"live-{stamp}.hvrds")
    os.makedirs(os.path.dirname(local), exist_ok=True)
    adb("pull", remote, local)
    adb("shell", f"su -c 'rm -f {remote}'")

    # A killed capture can leave a partial frame at the end; keep whole ones.
    size = os.path.getsize(local) if os.path.exists(local) else 0
    whole = size // FRAME
    keep = whole * FRAME
    if keep != size:
        with open(local, "r+b") as fh:
            fh.truncate(keep)
    bright = 0
    if whole:
        with open(local, "rb") as fh:
            data = fh.read()
        for i in range(whole):
            if struct.unpack_from("<H", data, i * FRAME + 36)[0] > 500:
                bright += 1
    with S.lock:
        S.mode = "preview"
        S.frames = whole
        S.path = local
        S.message = (f"saved {whole} frames ({bright} bright) in "
                     f"{seconds:.1f}s -> {local}")
    return True, S.message


PAGE = """<!doctype html>
<html><head><meta charset="utf-8"><title>glasses viewfinder</title>
<style>
 body{margin:0;background:#111;color:#ddd;font:14px -apple-system,sans-serif}
 #wrap{max-width:1040px;margin:0 auto;padding:14px}
 #shot{width:100%;min-height:220px;image-rendering:pixelated;background:#000;
       border:1px solid #333;display:block}
 .row{display:flex;gap:10px;align-items:center;margin:10px 0}
 button{font-size:15px;padding:9px 16px;border-radius:6px;border:1px solid #444;
        background:#222;color:#eee;cursor:pointer}
 button:disabled{opacity:.35;cursor:default}
 #rec{background:#7a1f1f;border-color:#a33}
 #state{font-family:ui-monospace,monospace;font-size:12px;color:#9c9}
 #msg{font-family:ui-monospace,monospace;font-size:12px;color:#bbb;
      word-break:break-all}
 .tag{color:#888;font-size:12px}
</style></head><body><div id="wrap">
 <img id="shot" src="/frame.png" alt="waiting for frames">
 <div class="row">
   <button id="rec">开始录制</button>
   <button id="stop" disabled>停止并保存</button>
   <span class="tag">左 = 左目，右 = 右目；方框是画面中央，把手放进去</span>
 </div>
 <div id="state"></div>
 <div id="msg"></div>
</div>
<script>
const shot=document.getElementById('shot'),rec=document.getElementById('rec'),
      stop=document.getElementById('stop'),state=document.getElementById('state'),
      msg=document.getElementById('msg');
let live=true;
async function tick(){
  if(live){
    try{
      const r=await fetch('/frame.png?t='+Date.now());
      if(r.ok){const b=await r.blob();shot.src=URL.createObjectURL(b);}
      else{shot.src='/frame.png?t='+Date.now();}
    }catch(e){shot.src='/frame.png?t='+Date.now();}
  }
  try{
    const s=await (await fetch('/state')).json();
    state.textContent=`mode=${s.mode}  frames=${s.frames}  ${s.message}`;
    msg.textContent=s.path?('文件: '+s.path):'';
    const recording=(s.mode==='recording'||s.mode==='saving');
    live=!recording;
    rec.disabled=recording; stop.disabled=!recording;
    if(recording){state.textContent+='   (录制中，取景暂停)';}
  }catch(e){}
  setTimeout(tick, live?400:600);
}
rec.onclick=()=>{fetch('/record/start');};
stop.onclick=()=>{fetch('/record/stop');};
tick();
</script></body></html>"""


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def _send(self, code, body, ctype):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = self.path.split("?")[0]
        if path == "/":
            return self._send(200, PAGE.encode(), "text/html; charset=utf-8")
        if path == "/frame.png":
            with S.lock:
                frame = S.frame
            if frame is None:
                return self._send(204, b"", "image/png")
            return self._send(200, frame, "image/png")
        if path == "/state":
            with S.lock:
                body = json.dumps({"mode": S.mode, "frames": S.frames,
                                   "path": S.path, "message": S.message,
                                   "exposure": S.exposure}).encode()
            return self._send(200, body, "application/json")
        if path == "/record/start":
            ok = start_recording()
            return self._send(200, json.dumps({"started": ok}).encode(),
                              "application/json")
        if path == "/record/stop":
            ok, message = stop_recording()
            return self._send(200, json.dumps({"stopped": ok,
                                               "message": message}).encode(),
                              "application/json")
        self._send(404, b"no", "text/plain")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8110)
    ap.add_argument("--burst", type=int, default=15,
                    help="frames per preview refresh; 15 covers the 3-frame cycle")
    ap.add_argument("--period", type=float, default=0.35,
                    help="minimum seconds between preview refreshes")
    args = ap.parse_args()

    threading.Thread(target=preview_loop, args=(args.burst, args.period),
                     daemon=True).start()
    print(f"http://127.0.0.1:{args.port}  (left|right, centre box, record buttons)")
    ThreadingHTTPServer(("127.0.0.1", args.port), Handler).serve_forever()


if __name__ == "__main__":
    main()
