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
  recording  one long capture running on the device, with a live preview
             streamed from the probe over a loopback TCP port forwarded by
             adb (`probe capture ... --preview-port=<port>`). The probe sends
             a 2x-downscaled copy of every bright frame while it writes the
             full-rate hvrds, so framing no longer has to be guessed blind.
             Stop kills the capture, keeps the whole frames already written,
             and drops the partial tail.

Endpoints
  GET  /                     the page
  GET  /frame.png            newest preview frame, left|right, centre box drawn
  GET  /state                json: mode, frames, path, exposure, message
  GET  /record/start         begin recording
  GET  /record/stop          stop, save, and report the path

usage:
    python3 tools/live_view.py                 # http://127.0.0.1:8110
    python3 tools/live_view.py --stream-port 8115   # live preview during record
"""

import argparse
import json
import os
import struct
import shutil
import socket
import subprocess
import threading
import time
import urllib.parse
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ADB = (os.environ.get("ADB") or shutil.which("adb")
       or os.path.expanduser("~/Library/Android/sdk/platform-tools/adb"))
REMOTE = "/data/local/tmp/hand-pointer"
DEVICE = "/dev/video2"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

HDR, W, H = 40, 640, 480
PLANE = W * H
FRAME = HDR + PLANE * 2 + 1280

# Live preview stream from `probe capture --preview-port=N` (preview_stream.h).
# 16-byte header then 640x240 bytes: per row left 320 | right 320, 2x2 mean.
PV_HEADER = 16
PV_W, PV_H = 640, 240
PV_EYE = 320
PV_FRAME = PV_W * PV_H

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
        self.rec_stream_t = 0.0
        self.rec_first_fn = 0
        self.countdown_until = 0.0
        self.countdown_total = 0.0
        self.countdown_token = 0
        self.stride_ok = None
        self.stream_ok = False
        self.live_seq = 0
        self.preview_busy = False
        self.rec_name = ""
        self.rec_target = 0
        self.rec_log = None


S = State()
OUT_DIR = os.path.join(ROOT, "captures")
REC_LOG = "/tmp/live_view_record.log"
DEBUG_STREAM = bool(os.environ.get("LV_DEBUG"))


def adb(*args):
    return subprocess.run([ADB] + list(args),
                          capture_output=True, text=True)


def recv_exact(sock, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            return None
        buf += chunk
    return bytes(buf)


def draw_live_box(buf, ox):
    """Guide box + crosshair on one 320x240 eye half of the combined frame."""
    bw, bh = int(PV_EYE * 0.44), int(PV_H * 0.44)
    x0, y0 = ox + (PV_EYE - bw) // 2, (PV_H - bh) // 2
    line = b"\xff" * bw
    for y in (y0, y0 + bh - 1):
        base = y * PV_W + x0
        buf[base:base + bw] = line
    for y in range(y0, y0 + bh):
        base = y * PV_W + x0
        buf[base] = 255
        buf[base + bw - 1] = 255
    cy, cx = PV_H // 2, ox + PV_EYE // 2
    for x in range(cx - 10, cx + 10):
        buf[cy * PV_W + x] = 255
    for y in range(cy - 10, cy + 10):
        buf[y * PV_W + cx] = 255


def render_live_frame(raw):
    """640x240 raw preview -> contrast-stretched 8-bit PNG with both guides.

    Percentile stretch on a subsample (fast bytes.translate LUT) because the
    sensor's 10 ms exposure leaves a dim hand on a dim desk; the burst preview
    had the same pixels without help. Kept cheap enough to run at 15 Hz.
    """
    sample = raw[::16]
    ordered = sorted(sample)
    cut = max(1, len(ordered) // 50)
    low, high = ordered[cut], ordered[-1 - cut]
    if high - low >= 8:
        scale = 255.0 / (high - low)
        lut = bytes(0 if v <= low else 255 if v >= high
                    else int((v - low) * scale) for v in range(256))
        buf = bytearray(raw.translate(lut))
    else:
        buf = bytearray(raw)
    draw_live_box(buf, 0)
    draw_live_box(buf, PV_EYE)
    return png_bytes(bytes(buf), PV_W, PV_H)


def stream_loop(port):
    """Receive probe preview frames while a recording is running."""
    while True:
        with S.lock:
            recording = S.mode == "recording"
        if not recording:
            time.sleep(0.1)
            continue
        sock = None
        try:
            sock = socket.create_connection(("127.0.0.1", port), timeout=0.5)
            sock.settimeout(1.5)
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            while True:
                with S.lock:
                    if S.mode != "recording":
                        break
                hdr = recv_exact(sock, PV_HEADER)
                if hdr is None or hdr[:4] != b"HVPV":
                    break
                w, h = struct.unpack_from("<HH", hdr, 6)
                exp, seq = struct.unpack_from("<HI", hdr, 10)
                if (w, h) != (PV_W, PV_H):
                    break
                raw = recv_exact(sock, PV_FRAME)
                if raw is None:
                    break
                t_rx = time.monotonic()
                img = render_live_frame(raw)
                t_rn = time.monotonic()
                with S.lock:
                    if S.mode == "recording":
                        S.frame = img
                        S.exposure = exp
                        S.live_seq = seq
                        S.stream_ok = True
                        if S.rec_first_fn == 0:
                            S.rec_first_fn = seq
                        if S.rec_stream_t == 0.0:
                            S.rec_stream_t = time.time()
                        if DEBUG_STREAM:
                            print(f"dbg seq={seq} wall={time.monotonic():.3f} render_ms={(t_rn-t_rx)*1000:.1f} lock_wait_ms={(time.monotonic()-t_rn)*1000:.1f}", flush=True)
        except OSError:
            pass
        finally:
            if sock is not None:
                try:
                    sock.close()
                except OSError:
                    pass
            with S.lock:
                S.stream_ok = False
            time.sleep(0.1)


def device_capture(frames, remote):
    """Capture on the device as root. Returns (ok, stdout+stderr)."""
    cmd = (f"su -c 'env LD_LIBRARY_PATH={REMOTE} {REMOTE}/hand-pointer-probe "
           f"capture {frames} {remote} {DEVICE}'")
    out = adb("shell", cmd)
    return "capture complete" in out.stdout, (out.stdout + out.stderr).strip()


def preview_loop(burst, period):
    """Burst viewfinder while idle. Pauses while recording/saving.

    The camera is exclusive, so a burst that is in flight when the user presses
    record would collide with the recording capture. preview_busy is set in the
    same lock that checks the mode, and start_recording waits for it to clear.
    """
    remote = f"{REMOTE}/live.hvrds"
    local = "/tmp/live.hvrds"
    while True:
        with S.lock:
            # Countdown freezes the viewfinder too: the last preview image
            # stays on screen, no burst is in flight when the countdown ends,
            # and the capture starts immediately instead of waiting for one.
            paused = (S.mode in ("recording", "saving", "countdown")
                      or S.preview_busy)
            if not paused:
                S.preview_busy = True
        if paused:
            # Sleep OUTSIDE the lock: sleeping inside it starved stream_loop
            # and /state for 0.3 s per cycle, freezing the live preview and
            # the cue timer during recordings.
            time.sleep(0.3)
            continue
        try:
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
                    S.message = (f"{n} frames, none bright -- the dark half of "
                                 f"the 1-bright-2-dark cycle; raise the room light")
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
                if S.mode not in ("recording", "saving"):
                    S.frame = img
                    S.exposure = best[0]
                    if S.mode != "countdown":
                        S.mode = "preview"
                    S.message = (f"left {sum(left) / (PW * PH):.0f}  "
                                 f"right {sum(right) / (PW * PH):.0f}  "
                                 f"exp {best[0]}us")
            elapsed = time.monotonic() - started
            if elapsed < period:
                time.sleep(period - elapsed)
        finally:
            with S.lock:
                S.preview_busy = False


def start_recording(stream_port, frames=0, name="", countdown=0.0):
    """Start a capture; frames > 0 auto-finishes after that many frames.

    countdown > 0 first enters a "countdown" state for that many seconds (the
    idle viewfinder keeps refreshing so the hand can be settled), then performs
    the real start on a background thread.
    """
    safe = "".join(c for c in name.strip() if c.isalnum() or c in "-_.")
    if countdown > 0:
        with S.lock:
            if S.mode in ("recording", "saving", "countdown"):
                return False
            S.mode = "countdown"
            S.countdown_total = float(countdown)
            S.countdown_until = time.monotonic() + float(countdown)
            S.countdown_token += 1
            token = S.countdown_token
            S.rec_name = safe
            S.rec_target = frames
            S.message = f"countdown {countdown:.0f}s"
        threading.Thread(target=_countdown_then_capture,
                         args=(stream_port, frames, name, countdown, token),
                         daemon=True).start()
        return True
    return _begin_capture(stream_port, frames, safe)


def _countdown_then_capture(stream_port, frames, name, countdown, token):
    """Wait out the countdown, then start the capture (aborts if cancelled)."""
    while True:
        with S.lock:
            if S.mode != "countdown" or S.countdown_token != token:
                return
            remaining = S.countdown_until - time.monotonic()
        if remaining <= 0:
            break
        time.sleep(min(0.05, remaining))
    safe = "".join(c for c in name.strip() if c.isalnum() or c in "-_.")
    _begin_capture(stream_port, frames, safe, token=token)


def _begin_capture(stream_port, frames, safe, token=None):
    """Launch the on-device capture; waits for an in-flight preview burst.

    Waits for an in-flight preview burst, then flips mode and clears the busy
    gate in the *same* lock acquisition: otherwise preview_loop could start a
    new burst between the check and the mode change and collide on the camera.
    """
    count = frames if frames > 0 else 1000000
    deadline = time.monotonic() + 3.0
    while True:
        with S.lock:
            if token is not None and S.countdown_token != token:
                return False
            if S.mode in ("recording", "saving"):
                return False
            if not S.preview_busy or time.monotonic() > deadline:
                S.rec_remote = f"{REMOTE}/rec.hvrds"
                S.rec_started = time.time()
                S.mode = "recording"
                S.rec_target = frames
                S.rec_name = safe
                S.message = ("recording (waiting for live preview)"
                             if frames > 0 else "recording (until stopped)")
                S.stream_ok = False
                S.live_seq = 0
                S.rec_stream_t = 0.0
                S.rec_first_fn = 0
                S.frames = 0
                S.path = ""
                try:
                    S.rec_log = open(REC_LOG, "wb")
                except OSError:
                    S.rec_log = subprocess.DEVNULL
                log_target = S.rec_log
                break
        time.sleep(0.03)
    # Forward a loopback port so the host can read the probe's preview stream.
    # The probe listens on the device side; forwarding failure is harmless
    # (the recording still runs, just without live frames).
    adb("forward", f"tcp:{stream_port}", f"tcp:{stream_port}")
    cmd = (f"su -c 'env LD_LIBRARY_PATH={REMOTE} {REMOTE}/hand-pointer-probe "
           f"capture {count} {S.rec_remote} {DEVICE} "
           f"--preview-port={stream_port}'")
    S.rec_proc = subprocess.Popen([ADB, "shell", cmd],
                                  stdout=log_target,
                                  stderr=subprocess.STDOUT)
    threading.Thread(target=watch_recording, args=(stream_port,),
                     daemon=True).start()
    return True


def watch_recording(stream_port):
    """Auto-save when a frame-bounded capture ends on its own."""
    proc = S.rec_proc
    if proc is None:
        return
    proc.wait()
    with S.lock:
        auto = S.mode == "recording"
    if auto:
        finalize_recording(stream_port, kill=False)


def finalize_recording(stream_port, kill=True):
    with S.lock:
        if S.mode != "recording":
            return False, "not recording"
        stamp = time.strftime("%Y%m%d-%H%M%S")
        seconds = time.time() - S.rec_started
        proc, remote = S.rec_proc, S.rec_remote
        name = S.rec_name or f"live-{stamp}"
        S.mode = "saving"
        S.message = "stopping capture" if kill else "saving capture"
    if kill:
        # Matches both the manual (1000000) and the frame-bounded invocation.
        adb("shell", "su -c 'pkill -INT -f \"hand-pointer-probe capture\"'")
        time.sleep(1.0)
        if proc is not None:
            adb("shell", "su -c 'pkill -9 -f \"hand-pointer-probe capture\"'")
    if proc is not None:
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
    with S.lock:
        log = S.rec_log
        S.rec_log = None
        S.stream_ok = False
    if log not in (None, subprocess.DEVNULL):
        try:
            log.close()
        except OSError:
            pass
    adb("shell", "su -c 'sync'")
    adb("forward", "--remove", f"tcp:{stream_port}")
    local = os.path.join(OUT_DIR, f"{name}.hvrds")
    os.makedirs(os.path.dirname(local), exist_ok=True)
    if os.path.exists(local):
        os.remove(local)  # re-recording the same clip replaces it cleanly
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
            buf = fh.read(FRAME)
            while len(buf) == FRAME:
                if struct.unpack_from("<H", buf, 36)[0] > 500:
                    bright += 1
                buf = fh.read(FRAME)
    tail = ""
    try:
        with open(REC_LOG, "rb") as fh:
            lines = fh.read().decode(errors="replace").strip().splitlines()
            if lines:
                tail = lines[-1][-160:]
    except OSError:
        pass
    msg = (f"saved {whole} frames ({bright} bright) in {seconds:.1f}s "
           f"-> {local}")
    if whole == 0 and tail:
        msg += f"  [capture: {tail}]"
    with S.lock:
        S.mode = "preview"
        S.frames = whole
        S.path = local
        S.message = msg
    return True, msg


def stop_recording(stream_port):
    return finalize_recording(stream_port, kill=True)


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
 #cue{font-size:20px;font-weight:600;padding:10px 12px;margin:8px 0;border-radius:8px;
      background:#1b2a1b;color:#cfe;min-height:26px}
 #cue.rec{background:#2a1b1b;color:#f3d6a0}
 #script{font-size:12px;color:#9ab;line-height:1.7;margin:2px 0 8px;
         background:#141414;border:1px solid #262626;border-radius:6px;padding:8px 10px}
 #script b{color:#cde}
 select{padding:7px;background:#181818;color:#eee;border:1px solid #444;border-radius:6px}
 #timer{font-family:ui-monospace,monospace;font-size:26px;color:#eee;margin:4px 0}
</style></head><body><div id="wrap">
 <img id="shot" src="/frame.png" alt="waiting for frames">
 <div class="row">
   <button id="rec">开始录制</button>
   <button id="stop" disabled>停止并保存</button>
   <span class="tag">左 = 左目，右 = 右目；方框是画面中央，把手放进去</span>
 </div>
 <div class="row">
   <input id="name" placeholder="片段名，如 l3_01_front_clean_35"
          style="width:250px;padding:7px;background:#181818;color:#eee;border:1px solid #444;border-radius:6px">
   <label class="tag">帧数 <input id="frames" type="number" value="600" min="0"
          style="width:76px;padding:7px;background:#181818;color:#eee;border:1px solid #444;border-radius:6px"></label>
   <label class="tag">倒计时 <input id="cd" type="number" value="3" min="0" max="10"
          style="width:56px;padding:7px;background:#181818;color:#eee;border:1px solid #444;border-radius:6px"> s</label>
   <span class="tag">600 帧 = 13.3 s 自动保存；0 帧 = 手动停止；点开始后先倒数再录</span>
 </div>
 <div class="row">
   <span class="tag">动作脚本</span>
   <select id="clip"></select>
   <span class="tag">录不同片段先在这里切换，下方「说明」和录制中的阶段提示会跟着变</span>
 </div>
 <div id="cue"></div>
 <div id="script"></div>
 <div id="timer"></div>
 <div id="state"></div>
 <div id="msg"></div>
</div>
<script>
const shot=document.getElementById('shot'),rec=document.getElementById('rec'),
      stop=document.getElementById('stop'),state=document.getElementById('state'),
      msg=document.getElementById('msg'),nameEl=document.getElementById('name'),
      framesEl=document.getElementById('frames'),
      cueEl=document.getElementById('cue'),timerEl=document.getElementById('timer'),
      cdEl=document.getElementById('cd');
let frameUrl=null, ac=null, lastPhase=-1, lastEl=null, lastCd=null;
const CLIPS={
 generic:{label:'01–08 通用节奏',phases:[
   [0,3,'① 张开手掌 · 静置（掌心保持在方框正中）'],
   [3,6,'② 缓慢平移 + 画小圈'],
   [6,10,'③ 捏合 ×3（张开 0.5s → 捏住 0.4s → 松开 0.4s）'],
   [10,13.3,'④ 张开 · 回到中央静止']]},
 '09':{label:'09 快速运动（不捏合）',phases:[
   [0,3,'① 张开手掌 · 静置（掌心保持在方框正中）'],
   [3,4.5,'② 左右快速挥动 ×3'],
   [4.5,6,'③ 上下快速移动 ×3'],
   [6,8,'④ 出画 → 进画 ×2'],
   [8,10,'⑤ 再快速挥动一轮'],
   [10,13.3,'⑥ 张开 · 回中央静止']]},
 '10':{label:'10 左手（右手不入画）',phases:[
   [0,3,'① 左手正面张开 · 静置'],
   [3,5,'② 左手正面缓慢平移'],
   [5,7,'③ 左手正面捏合 ×2'],
   [7,10,'④ 左手手背朝镜头'],
   [10,12.5,'⑤ 左手侧向'],
   [12.5,13.3,'⑥ 左手正面张开']]},
 '11':{label:'11 遮挡（不捏合）',phases:[
   [0,3,'① 张开手掌 · 静置'],
   [3,5,'② 移到画面边缘只露半只'],
   [5,7,'③ 四指并拢'],
   [7,10,'④ 另一只手 / 纸板遮住手背一半'],
   [10,13.3,'⑤ 张开 · 回中央静止']]},
 '12':{label:'12 双手（可选）',phases:[
   [0,3,'① 双手张开 · 静置'],
   [3,6,'② 双手靠近 / 拉开'],
   [6,10,'③ 双手相对旋转'],
   [10,13.3,'④ 张开 · 回中央静止']]}
};
const clipEl=document.getElementById('clip'), scriptEl=document.getElementById('script');
function initClip(){
  for(const k in CLIPS){
    const o=document.createElement('option'); o.value=k; o.textContent=CLIPS[k].label; clipEl.appendChild(o);
  }
  const q=new URLSearchParams(location.search).get('clip');
  let k=(q&&CLIPS[q])?q:null;
  if(!k){ try{ const s=localStorage.getItem('lv_clip'); if(s&&CLIPS[s]) k=s; }catch(e){} }
  clipEl.value=k||'09';
  clipEl.onchange=()=>{ try{ localStorage.setItem('lv_clip',clipEl.value); }catch(e){} applyClip(); };
  nameEl.addEventListener('input',()=>{
    const m=/l3[_-]?(\\d\\d)/.exec(nameEl.value);
    if(!m) return;
    const key=('0'+parseInt(m[1],10)).slice(-2);
    const target=CLIPS[key]?key:'generic';
    if(clipEl.value!==target){ clipEl.value=target; try{ localStorage.setItem('lv_clip',target); }catch(e){} applyClip(); }
  });
  applyClip();
}
function phases(){ return CLIPS[clipEl.value].phases; }
function applyClip(){
  lastPhase=-1;
  scriptEl.innerHTML='<b>'+CLIPS[clipEl.value].label+'</b>（600 帧 = 13.3 s）：'+
    phases().map(p=>`${p[0]}–${p[1]} s ${p[2].replace(/^[①-⑥]\\s*/,'')}`).join(' ｜ ');
  if(state.dataset.mode!=='recording'){ cueEl.className=''; cueEl.textContent='空闲：先把手放进方框正中，再点「开始录制」'; }
}
function beep(freq){
  try{
    if(!ac) ac=new (window.AudioContext||window.webkitAudioContext)();
    if(ac.state==='suspended') ac.resume();
    const o=ac.createOscillator(), g=ac.createGain();
    o.frequency.value=freq; o.connect(g); g.connect(ac.destination);
    g.gain.setValueAtTime(0.15, ac.currentTime);
    g.gain.exponentialRampToValueAtTime(0.001, ac.currentTime+0.15);
    o.start(); o.stop(ac.currentTime+0.16);
  }catch(e){}
}
function phaseOf(t){ const P=phases(); let k=-1; for(let i=0;i<P.length;i++) if(t>=P[i][0]) k=i; return k; }
function renderCue(s){
  state.dataset.mode=s.mode||'';
  if(s.mode==='saving'){ cueEl.textContent='正在保存…'; cueEl.className=''; timerEl.textContent=''; lastPhase=-1; lastCd=null; return; }
  if(s.mode==='countdown'){
    cueEl.className='rec'; lastPhase=-1; lastEl=null;
    const cd=s.countdown||0;
    if(cd<=0){ cueEl.textContent='开始录制…'; timerEl.textContent=''; return; }
    const n=Math.ceil(cd);
    timerEl.textContent='倒计时 '+n;
    cueEl.textContent='准备… 手放在方框中央保持不动，倒数结束自动开始录制（'+CLIPS[clipEl.value].label+'）';
    if(n!==lastCd){ lastCd=n; beep(880); }
    return;
  }
  if(s.mode!=='recording'){
    cueEl.textContent='空闲：先把手放进方框正中，再点「开始录制」（'+CLIPS[clipEl.value].label+'）';
    cueEl.className=''; timerEl.textContent=''; lastPhase=-1; lastEl=null; lastCd=null; return;
  }
  lastCd=null;
  cueEl.className='rec';
  const el=s.elapsed||0;
  if(el<=0){ cueEl.textContent='开始！保持手不动，等实时画面出现…'; timerEl.textContent=''; return; }
  if(el>=13.3){
    timerEl.textContent='t = '+el.toFixed(1)+' s / 13.3 s';
    if(lastPhase!==99){ cueEl.textContent='完成，等待自动保存…'; lastPhase=99; beep(440); }
    return;
  }
  const k=phaseOf(el), P=phases();
  timerEl.textContent='t = '+el.toFixed(1)+' s / 13.3 s';
  cueEl.textContent=P[k][2];
  if(k!==lastPhase){ lastPhase=k; beep([660,660,880,660,880,660][k]||660); }
}
async function frameLoop(){
  try{
    const r=await fetch('/frame.png?t='+Date.now());
    if(r.status===200){
      const b=await r.blob(), u=URL.createObjectURL(b);
      if(frameUrl) URL.revokeObjectURL(frameUrl);
      frameUrl=u; shot.src=u;
    }
  }catch(e){}
  setTimeout(frameLoop, 80);
}
async function stateLoop(){
  try{
    const s=await (await fetch('/state')).json();
    let t=`mode=${s.mode}  frames=${s.frames}  ${s.message}`;
    if(s.mode==='recording'&&s.stream_ok){t+=`   (实时预览 #${s.live_seq}, exp ${s.exposure}us)`;}
    state.textContent=t;
    msg.textContent=s.path?('文件: '+s.path):'';
    renderCue(s);
    const recording=(s.mode==='recording'||s.mode==='saving');
    const busy=(recording||s.mode==='countdown');
    rec.disabled=busy; stop.disabled=!busy;
    stop.textContent=(s.mode==='countdown')?'取消':'停止并保存';
  }catch(e){}
  setTimeout(stateLoop, 200);
}
rec.onclick=()=>{
  try{ if(!ac) ac=new (window.AudioContext||window.webkitAudioContext)(); if(ac.state==='suspended') ac.resume(); }catch(e){}
  lastPhase=-1;
  lastCd=null;
  const q='name='+encodeURIComponent(nameEl.value)+'&frames='+encodeURIComponent(framesEl.value||'0')
          +'&countdown='+encodeURIComponent(cdEl.value||'0');
  fetch('/record/start?'+q);
};
stop.onclick=()=>{fetch('/record/stop');};
initClip();
frameLoop(); stateLoop();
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
        parsed = urllib.parse.urlsplit(self.path)
        path = parsed.path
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
                elapsed = 0.0
                if S.mode == "recording":
                    # Prefer the device frame number carried by the preview
                    # stream: the first preview frame arrives 1-2 s after the
                    # capture actually starts (adb shell + probe startup), so a
                    # wall clock from that arrival makes every cue late.
                    if S.rec_first_fn and S.live_seq >= S.rec_first_fn:
                        elapsed = (S.live_seq - S.rec_first_fn) / 45.0
                    else:
                        base = S.rec_stream_t or S.rec_started
                        elapsed = max(0.0, time.time() - base) if base else 0.0
                countdown = 0.0
                if S.mode == "countdown":
                    countdown = max(0.0, S.countdown_until - time.monotonic())
                body = json.dumps({"mode": S.mode, "frames": S.frames,
                                   "path": S.path, "message": S.message,
                                   "exposure": S.exposure,
                                   "stream_ok": S.stream_ok,
                                   "live_seq": S.live_seq,
                                   "elapsed": round(elapsed, 2),
                                   "countdown": round(countdown, 2),
                                   "countdown_total": S.countdown_total}).encode()
            return self._send(200, body, "application/json")
        if path == "/record/start":
            q = urllib.parse.parse_qs(parsed.query)
            name = (q.get("name") or [""])[0]
            try:
                frames = int((q.get("frames") or ["0"])[0])
            except ValueError:
                frames = 0
            try:
                countdown = float((q.get("countdown") or ["0"])[0])
            except ValueError:
                countdown = 0.0
            countdown = min(10.0, max(0.0, countdown))
            ok = start_recording(STREAM_PORT, max(0, frames), name, countdown)
            return self._send(200, json.dumps({"started": ok}).encode(),
                              "application/json")
        if path == "/record/stop":
            with S.lock:
                cancelling = S.mode == "countdown"
                if cancelling:
                    S.countdown_token += 1
                    S.mode = "preview"
                    S.countdown_until = 0.0
                    S.countdown_total = 0.0
                    S.message = "countdown cancelled"
            if cancelling:
                return self._send(200, json.dumps(
                    {"stopped": True, "message": "countdown cancelled"}).encode(),
                    "application/json")
            ok, message = stop_recording(STREAM_PORT)
            return self._send(200, json.dumps({"stopped": ok,
                                               "message": message}).encode(),
                              "application/json")
        self._send(404, b"no", "text/plain")


STREAM_PORT = 8115


def main():
    global STREAM_PORT, OUT_DIR
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8110)
    ap.add_argument("--out", default=OUT_DIR,
                    help="directory for named recordings (default <repo>/captures)")
    ap.add_argument("--stream-port", type=int, default=8115,
                    help="loopback TCP port for the live preview during recording")
    ap.add_argument("--burst", type=int, default=15,
                    help="frames per preview refresh; 15 covers the 3-frame cycle")
    ap.add_argument("--period", type=float, default=0.35,
                    help="minimum seconds between preview refreshes")
    args = ap.parse_args()
    STREAM_PORT = args.stream_port
    OUT_DIR = os.path.abspath(args.out)

    threading.Thread(target=preview_loop, args=(args.burst, args.period),
                     daemon=True).start()
    threading.Thread(target=stream_loop, args=(STREAM_PORT,),
                     daemon=True).start()
    print(f"http://127.0.0.1:{args.port}  (left|right, centre box, record buttons; "
          f"live preview during recording via tcp:{STREAM_PORT})")
    ThreadingHTTPServer(("127.0.0.1", args.port), Handler).serve_forever()


if __name__ == "__main__":
    main()
