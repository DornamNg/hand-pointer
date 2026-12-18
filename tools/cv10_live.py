#!/usr/bin/env python3
"""Live preview of the CV10 stereo stream on the host.

Grabs a short burst on the device, pulls it back, splits the interleaved Y8
plane into the two eyes and writes them as PNG so a browser can show them.
The burst is needed because only every third frame is an IR-flash frame: the
dark ones are nearly black and useless for framing a checkerboard.

The loop deliberately reuses the probe binary rather than adding a streaming
mode: a capture round trip is about 0.8 s end to end, which is enough to aim a
board and keeps the device-side code untouched.
"""

import argparse
import json
import os
import struct
import subprocess
import sys
import time
import zlib

HEADER_BYTES = 40
STRIDE = 1280
ROWS = 481
PAYLOAD_BYTES = STRIDE * ROWS
EYE_WIDTH = 640
IMAGE_HEIGHT = 480
BRIGHT_EXPOSURE_US = 500


def stretch_contrast(pixels):
    """Percentile stretch so a dark hand against a dark room is still visible.

    The sensor runs at 10 ms and the scene is mostly dim desk; without this the
    preview is nearly black and useless for aiming. Percentiles rather than
    min/max so one specular pixel cannot flatten the whole frame.
    """
    ordered = sorted(pixels)
    cut = len(ordered) // 50
    low = ordered[cut]
    high = ordered[-1 - cut]
    if high - low < 8:
        return pixels
    scale = 255.0 / (high - low)
    table = bytes(
        0 if value <= low else 255 if value >= high
        else int((value - low) * scale)
        for value in range(256))
    return pixels.translate(table)


def write_gray_png(path, width, height, pixels, stretch=False):
    """Minimal 8-bit greyscale PNG writer (zlib is in the stdlib)."""
    if stretch:
        pixels = stretch_contrast(pixels)
    raw = bytearray()
    for row in range(height):
        raw.append(0)  # filter: none
        raw += pixels[row * width:(row + 1) * width]

    def chunk(tag, payload):
        body = tag + payload
        return (struct.pack('>I', len(payload)) + body +
                struct.pack('>I', zlib.crc32(body) & 0xFFFFFFFF))

    header = struct.pack('>IIBBBBB', width, height, 8, 0, 0, 0, 0)
    blob = (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) +
            chunk(b'IDAT', zlib.compress(bytes(raw), 6)) +
            chunk(b'IEND', b''))
    tmp = path + '.tmp'
    with open(tmp, 'wb') as stream:
        stream.write(blob)
    os.replace(tmp, path)


def brightest_frame(data):
    """Return (frame_count, offset, frame_number, exposure_us) of the best frame.

    The metadata row carries the exposure, so the brightest frame is the one the
    IR flash actually lit. Dark frames would show an almost empty picture.
    """
    count = len(data) // (HEADER_BYTES + PAYLOAD_BYTES)
    best = None
    for index in range(count):
        offset = index * (HEADER_BYTES + PAYLOAD_BYTES)
        _, frame_number, _, _, _, exposure, _, _ = struct.unpack_from(
            '<8sQQQiHBB', data, offset)
        if best is None or exposure > best[3]:
            best = (count, offset, frame_number, exposure)
    return best


def split_eyes(data, offset):
    left = bytearray(EYE_WIDTH * IMAGE_HEIGHT)
    right = bytearray(EYE_WIDTH * IMAGE_HEIGHT)
    base = offset + HEADER_BYTES
    for row in range(IMAGE_HEIGHT):
        start = base + row * STRIDE
        line = data[start:start + STRIDE]
        left[row * EYE_WIDTH:(row + 1) * EYE_WIDTH] = line[:EYE_WIDTH]
        right[row * EYE_WIDTH:(row + 1) * EYE_WIDTH] = line[EYE_WIDTH:]
    return left, right


def write_status(out, sequence, failures, detail):
    """Publish a failure so the page can say so instead of freezing silently."""
    payload = {
        'sequence': sequence,
        'stalled': True,
        'failures': failures,
        'error': detail,
        'time': time.time(),
    }
    with open(os.path.join(out, 'info.json'), 'w') as stream:
        json.dump(payload, stream)


def write_html(path):
    page = """<!doctype html>
<html lang="zh-CN">
<meta charset="utf-8">
<title>CV10 实时预览</title>
<style>
html,body{margin:0;background:#0f0f0f;color:#e4e4e4;
  font:13px/1.5 -apple-system,"PingFang SC","Helvetica Neue",sans-serif}
header{display:flex;gap:14px;align-items:baseline;
  padding:9px 14px;border-bottom:1px solid #262626}
header strong{font-weight:500}
#status{color:#8c8c8c;font-size:12px}
#status.warn{color:#d97706}
.hint{padding:10px 14px 0;color:#a3a3a3;font-size:12px}
.hint b{color:#e4e4e4;font-weight:500}
main{display:grid;grid-template-columns:1fr 1fr;gap:10px;padding:10px}
figure{margin:0;position:relative}
figcaption{color:#8c8c8c;font-size:12px;margin-bottom:5px}
img{width:100%;display:block;background:#000;border:1px solid #262626;
  image-rendering:pixelated}
.frame{position:absolute;border:1px dashed rgba(245,245,245,.5);
  pointer-events:none;left:7%;top:7%;right:7%;bottom:7%}
.frame span{position:absolute;left:6px;top:6px;font-size:11px;
  color:rgba(255,255,255,.75);background:rgba(0,0,0,.45);padding:1px 5px}
.mark{position:absolute;left:50%;top:50%;width:22px;height:22px;
  margin:-11px 0 0 -11px;pointer-events:none;opacity:.55}
.mark:before,.mark:after{content:"";position:absolute;background:#f5f5f5}
.mark:before{left:10px;top:0;width:1px;height:22px}
.mark:after{left:0;top:10px;width:22px;height:1px}
</style>
<header><strong>CV10 实时预览</strong><span id="status">连接中</span></header>
<div class="hint">
  <b>只看一件事：整只手（腕、手指根、指尖）是不是都在虚线框里面。</b>
  这是两个目各自拍的同一只手，同一个位置在左目偏右、在右目偏左是正常的（两眼朝向左右分开）。
  亮度和对比度已自动拉过，画面比真实的更亮。
</div>
<main>
<figure><figcaption>左目（640×480）</figcaption><img id="left" alt=""><div class="frame"><span>手放框内</span></div><span class="mark"></span></figure>
<figure><figcaption>右目（640×480）</figcaption><img id="right" alt=""><div class="frame"><span>手放框内</span></div><span class="mark"></span></figure>
</main>
<script>
let tick = 0;
function refresh() {
  tick += 1;
  const stamp = Date.now();
  document.getElementById('left').src = 'left.png?t=' + stamp;
  document.getElementById('right').src = 'right.png?t=' + stamp;
  fetch('info.json?t=' + stamp)
    .then(r => r.json())
    .then(d => {
      const node = document.getElementById('status');
      const age = stamp / 1000 - d.time;
      if (d.stalled) {
        node.textContent = '设备无响应：' + d.error;
        node.className = 'warn';
        return;
      }
      if (age > 4) {
        node.textContent = '画面已停止更新 ' + age.toFixed(0) + ' 秒';
        node.className = 'warn';
        return;
      }
      node.textContent = '第 ' + d.sequence + ' 帧 · 曝光 ' + d.exposure_us +
        ' us · ' + d.kind + ' · 本帧采集耗时 ' + d.frame_age_s + ' s';
      node.className = '';
    })
    .catch(() => {
      document.getElementById('status').textContent = '等待数据';
    });
}
setInterval(refresh, 700);
refresh();
</script>
</html>
"""
    with open(path, 'w', encoding='utf-8') as stream:
        stream.write(page)


def main():
    parser = argparse.ArgumentParser(description='live CV10 preview')
    parser.add_argument('--out', required=True, help='directory for the PNGs')
    parser.add_argument('--device', default='/dev/video2', help='video node')
    parser.add_argument('--frames', type=int, default=4,
                        help='frames per burst (4 guarantees a bright one)')
    parser.add_argument('--interval', type=float, default=0.0,
                        help='extra sleep between bursts')
    parser.add_argument('--remote-dir', default='/data/local/tmp/hand-pointer')
    parser.add_argument('--adb', default='adb')
    parser.add_argument('--timeout', type=float, default=25.0,
                        help='seconds to wait for one capture burst')
    parser.add_argument('--no-su', action='store_true')
    options = parser.parse_args()

    os.makedirs(options.out, exist_ok=True)
    write_html(os.path.join(options.out, 'index.html'))

    remote = '{}/live.hvrds'.format(options.remote_dir)
    # Overwritten in place on every burst. Never deleted: a delete per cycle
    # trips the host's bulk-delete guard after ~50 iterations and kills the run.
    local = os.path.join(options.out, 'live.hvrds')
    probe = '{}/hand-pointer-probe capture {} {} {}'.format(
        options.remote_dir, options.frames, remote, options.device)
    command = 'LD_LIBRARY_PATH={} {}'.format(options.remote_dir, probe)
    if not options.no_su:
        command = "su -c '{}'".format(command)

    sequence = 0
    failures = 0
    kill_remote = "pkill -f hand-pointer-probe"
    if not options.no_su:
        kill_remote = "su -c '{}'".format(kill_remote)
    print('preview: {} -> {}/left.png'.format(options.device, options.out))
    print('serving on http://localhost:{}'.format(os.environ.get('LIVE_PORT', '8765')))
    try:
        while True:
            started = time.time()
            try:
                subprocess.run([options.adb, 'shell', command], check=True,
                               stdout=subprocess.DEVNULL,
                               stderr=subprocess.PIPE,
                               timeout=options.timeout)
                subprocess.run([options.adb, 'pull', remote, local], check=True,
                               stdout=subprocess.DEVNULL,
                               stderr=subprocess.PIPE, timeout=15)
                with open(local, 'rb') as stream:
                    data = stream.read()
            except (subprocess.CalledProcessError,
                    subprocess.TimeoutExpired) as error:
                failures += 1
                if isinstance(error, subprocess.TimeoutExpired):
                    # A wedged UVC stream leaves the probe spinning on the
                    # device; it has to be killed or the next burst inherits it.
                    detail = 'device did not answer within {:g}s, killing probe'.format(
                        error.timeout)
                    try:
                        subprocess.run([options.adb, 'shell', kill_remote],
                                       stdout=subprocess.DEVNULL,
                                       stderr=subprocess.DEVNULL, timeout=10)
                    except (subprocess.CalledProcessError,
                            subprocess.TimeoutExpired):
                        pass
                else:
                    detail = (error.stderr or b'').decode('utf-8', 'replace').strip()
                    if not detail:
                        detail = 'exit {}'.format(error.returncode)
                print('\ncapture failed ({}/3): {}'.format(failures, detail),
                      file=sys.stderr)
                write_status(options.out, sequence, failures, detail)
                if failures >= 3:
                    print('giving up: check the video node and su access',
                          file=sys.stderr)
                    return 1
                time.sleep(1.0)
                continue

            failures = 0
            best = brightest_frame(data)
            if best is None:
                print('the burst came back empty', file=sys.stderr)
                time.sleep(0.5)
                continue

            count, offset, frame_number, exposure = best
            left, right = split_eyes(data, offset)
            write_gray_png(os.path.join(options.out, 'left.png'),
                           EYE_WIDTH, IMAGE_HEIGHT, left, stretch=True)
            write_gray_png(os.path.join(options.out, 'right.png'),
                           EYE_WIDTH, IMAGE_HEIGHT, right, stretch=True)

            sequence += 1
            info = {
                'sequence': sequence,
                'stalled': False,
                'frame_number': frame_number,
                'exposure_us': exposure,
                'kind': '亮帧' if exposure > BRIGHT_EXPOSURE_US else '暗帧',
                'burst': count,
                'frame_age_s': round(time.time() - started, 2),
                'time': time.time(),
            }
            with open(os.path.join(options.out, 'info.json'), 'w') as stream:
                json.dump(info, stream)

            print('\rframe {:>4d}  expo {:>6d} us  {}  cycle {:.2f} s'.format(
                sequence, exposure, info['kind'], time.time() - started),
                end='', flush=True)
            if options.interval > 0:
                time.sleep(options.interval)
    except KeyboardInterrupt:
        print('\nstopped')
    return 0


if __name__ == '__main__':
    sys.exit(main())
