package org.hvrg.usbprobe;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbEndpoint;
import android.hardware.usb.UsbInterface;
import android.hardware.usb.UsbManager;
import android.hardware.usb.UsbRequest;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.WindowManager;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.ByteBuffer;
import java.util.Locale;

/**
 * Minimal root-free CV10 kit camera probe (12d1:3a09).
 *
 * Flow: UsbManager permission -> openDevice -> claimInterface(VideoStreaming, force=true)
 * -> UVC VS_PROBE/VS_COMMIT (YUY2 640x481) -> bulk IN 0x81 -> assemble frames -> log stats.
 * No root, no /dev/video*, no native libs.
 *
 * Frame reassembly mirrors Linux uvc_video_decode_bulk():
 *   - a payload starts with a header at the first byte of a transfer;
 *   - a payload spans transfers until a short transfer or payloadSize >= maxPayload;
 *   - FID toggle at payload start, or EOF bit at payload end, completes a frame.
 */
public class MainActivity extends Activity {
    static final String TAG = "HPUsbProbe";
    static final int VID = 0x12D1;
    static final int PID = 0x3A09;
    static final String ACTION_PERM = "org.hvrg.usbprobe.PERM";
    static final int EXPECTED_FRAME = 640 * 480 * 2 + 1280;  // 615680
    static final int META_OFFSET = 640 * 480 * 2;            // 614400
    static final int MAX_FRAMES = 20;
    static final long RUN_MS = 6000;
    static final int DUMP_CAP = 24 << 20;

    final Handler main = new Handler(Looper.getMainLooper());
    final StringBuilder ui = new StringBuilder();
    UsbManager usbManager;
    TextView text;
    volatile boolean probeStarted = false;
    volatile boolean requested = false;
    int savedFrames = 0;

    final BroadcastReceiver receiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            if (!ACTION_PERM.equals(intent.getAction())) return;
            boolean granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false);
            log("permission broadcast granted=" + granted);
            if (granted) startProbe();
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        ScrollView scroll = new ScrollView(this);
        text = new TextView(this);
        text.setTextSize(11);
        text.setPadding(24, 24, 24, 24);
        scroll.addView(text);
        setContentView(scroll);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        usbManager = (UsbManager) getSystemService(Context.USB_SERVICE);
        registerReceiver(receiver, new IntentFilter(ACTION_PERM));
        log("HPUsbProbe start");
        if (usbManager == null) {
            log("UsbManager null");
            return;
        }
        for (UsbDevice d : usbManager.getDeviceList().values()) {
            log(String.format(Locale.ROOT, "usb %04x:%04x %s ifaces=%d", d.getVendorId(), d.getProductId(),
                    d.getDeviceName(), d.getInterfaceCount()));
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (requested || probeStarted) return;
        requested = true;
        // Request only after the activity is actually resumed/drawn; requesting from onCreate
        // can be auto-denied by BAL rules on Android 14+.
        main.postDelayed(new Runnable() {
            @Override
            public void run() {
                begin();
            }
        }, 1500);
    }

    @Override
    protected void onDestroy() {
        try {
            unregisterReceiver(receiver);
        } catch (RuntimeException ignored) {
        }
        super.onDestroy();
    }

    UsbDevice findDevice() {
        for (UsbDevice d : usbManager.getDeviceList().values()) {
            if (d.getVendorId() == VID && d.getProductId() == PID) return d;
        }
        return null;
    }

    void log(String msg) {
        Log.i(TAG, msg);
        final String line = msg + "\n";
        main.post(new Runnable() {
            @Override
            public void run() {
                ui.append(line);
                text.setText(ui.toString());
            }
        });
    }

    void startProbe() {
        if (probeStarted) return;
        probeStarted = true;
        new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    probe();
                } catch (Throwable t) {
                    log("probe threw: " + Log.getStackTraceString(t));
                }
            }
        }, "usb-probe").start();
    }

    void begin() {
        UsbDevice dev = findDevice();
        if (dev == null) {
            log("camera 12d1:3a09 not found");
            return;
        }
        // Android P+ UsbUserPermissionManager refuses USB permission for UVC devices
        // unless the app holds the runtime CAMERA permission.
        if (checkSelfPermission(android.Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            log("requesting CAMERA runtime permission (required for USB video class devices) ...");
            requestPermissions(new String[] {android.Manifest.permission.CAMERA}, 1);
            return;
        }
        requestUsb(dev);
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        boolean ok = grantResults.length > 0 && grantResults[0] == PackageManager.PERMISSION_GRANTED;
        log("CAMERA permission result=" + ok);
        if (ok) {
            UsbDevice dev = findDevice();
            if (dev != null) requestUsb(dev);
        }
    }

    void requestUsb(UsbDevice dev) {
        log("hasPermission=" + usbManager.hasPermission(dev));
        if (usbManager.hasPermission(dev)) {
            log("already has permission");
            startProbe();
        } else {
            log("requesting USB permission ...");
            Intent intent = new Intent(ACTION_PERM).setPackage(getPackageName());
            PendingIntent pi = PendingIntent.getBroadcast(this, 0, intent, 0x02000000 /* FLAG_MUTABLE */);
            usbManager.requestPermission(dev, pi);
        }
    }

    void probe() {
        UsbDevice dev = findDevice();
        if (dev == null) {
            log("probe: device gone");
            return;
        }
        UsbInterface vs = null;
        UsbEndpoint bulkIn = null;
        for (int i = 0; i < dev.getInterfaceCount(); i++) {
            UsbInterface it = dev.getInterface(i);
            StringBuilder sb = new StringBuilder();
            sb.append(String.format(Locale.ROOT, "iface %d alt=%d class=%02x/%02x/%02x eps=",
                    it.getId(), it.getAlternateSetting(), it.getInterfaceClass(), it.getInterfaceSubclass(),
                    it.getInterfaceProtocol()));
            for (int j = 0; j < it.getEndpointCount(); j++) {
                UsbEndpoint ep = it.getEndpoint(j);
                sb.append(String.format(Locale.ROOT, "[%02x type=%d maxp=%d int=%d] ", ep.getAddress(),
                        ep.getType(), ep.getMaxPacketSize(), ep.getInterval()));
                if (it.getInterfaceClass() == UsbConstants.USB_CLASS_VIDEO
                        && it.getInterfaceSubclass() == 2
                        && ep.getType() == UsbConstants.USB_ENDPOINT_XFER_BULK
                        && ep.getDirection() == UsbConstants.USB_DIR_IN) {
                    vs = it;
                    bulkIn = ep;
                }
            }
            log(sb.toString());
        }
        if (vs == null || bulkIn == null) {
            log("no UVC bulk streaming interface found");
            return;
        }

        UsbDeviceConnection conn = usbManager.openDevice(dev);
        if (conn == null) {
            log("openDevice returned null");
            return;
        }
        log("openDevice ok");
        boolean claimed = conn.claimInterface(vs, true);
        log("claimInterface(id=" + vs.getId() + ", force=true) = " + claimed);
        if (!claimed) {
            boolean again = conn.claimInterface(vs, false);
            log("claimInterface(force=false) = " + again);
            if (!again) {
                conn.close();
                log("claim failed: kernel driver not detached or permission denied");
                return;
            }
        }

        byte[] ctrl = new byte[34];
        int r = conn.controlTransfer(0xA1, 0x81, 0x0100, vs.getId(), ctrl, ctrl.length, 1000);
        log("GET_CUR probe ret=" + r);
        if (r < 0) {
            log("GET_CUR probe failed");
            release(conn, vs);
            return;
        }
        dumpCtrl("cur", ctrl);

        // Negotiate: keep interval from GET_CUR (default), force format 1 / frame 1.
        putLe16(ctrl, 0, 1);      // bmHint: fix format/frame/interval
        ctrl[2] = 1;              // bFormatIndex
        ctrl[3] = 1;              // bFrameIndex
        if (le32(ctrl, 4) == 0) putLe32(ctrl, 4, 666666);
        int w = conn.controlTransfer(0x21, 0x01, 0x0100, vs.getId(), ctrl, ctrl.length, 1000);
        log("SET_CUR probe ret=" + w);
        if (w < 0) {
            release(conn, vs);
            return;
        }
        r = conn.controlTransfer(0xA1, 0x81, 0x0100, vs.getId(), ctrl, ctrl.length, 1000);
        log("GET_CUR probe(after SET) ret=" + r);
        if (r > 0) dumpCtrl("neg", ctrl);

        int maxPayload = le32(ctrl, 22);
        int maxFrame = le32(ctrl, 18);
        log("negotiated maxFrameSize=" + maxFrame + " maxPayloadTransferSize=" + maxPayload);

        w = conn.controlTransfer(0x21, 0x01, 0x0200, vs.getId(), ctrl, ctrl.length, 1000);
        log("SET_CUR commit ret=" + w);
        if (w < 0) {
            release(conn, vs);
            return;
        }

        int xferSize = (maxPayload >= 512 && maxPayload <= (4 << 20)) ? maxPayload : EXPECTED_FRAME + 64;
        int payloadLimit = (maxPayload >= 512 && maxPayload <= (4 << 20)) ? maxPayload : xferSize;
        log("bulk xfer buffer=" + xferSize + " payloadLimit=" + payloadLimit + " ep=0x"
                + Integer.toHexString(bulkIn.getAddress()));

        byte[] xfer = new byte[xferSize];
        byte[] frame = new byte[EXPECTED_FRAME];
        byte[] dump = new byte[DUMP_CAP];
        int dumpLen = 0;
        int dumpXfers = 0;

        // Keep several bulk requests in flight, like the kernel's UVC URBs, so the camera
        // FIFO never overflows (a single synchronous bulkTransfer loop drops frames and
        // triggers canned ERR-bit bursts from the camera).
        final int QUEUE_DEPTH = 8;
        UsbRequest[] reqs = new UsbRequest[QUEUE_DEPTH];
        ByteBuffer[] bufs = new ByteBuffer[QUEUE_DEPTH];
        int queued = 0;
        for (int i = 0; i < QUEUE_DEPTH; i++) {
            UsbRequest rq = new UsbRequest();
            if (!rq.initialize(conn, bulkIn)) {
                log("UsbRequest.initialize failed at " + i);
                break;
            }
            ByteBuffer b = ByteBuffer.allocateDirect(xferSize);
            rq.setClientData(b);
            if (!rq.queue(b)) {
                log("UsbRequest.queue failed at " + i);
                rq.close();
                break;
            }
            reqs[i] = rq;
            bufs[i] = b;
            queued++;
        }
        log("queued async bulk requests=" + queued + " size=" + xferSize);

        // kernel-style bulk state
        boolean haveHeader = false;
        boolean skipPayload = false;
        int payloadSize = 0;
        int curHlen = 0;
        int curHinfo = 0;
        int lastFid = -1;
        int got = 0;

        int transfers = 0;
        int shortXfers = 0;
        int badHeaders = 0;
        int errPayloads = 0;
        int fidToggles = 0;
        int eofEnds = 0;
        int frameOverflow = 0;
        int frames = 0;
        int sizeOk = 0;
        int metaOk = 0;
        long bytes = 0;
        int lastN = -1;
        int firstXferN = -1, firstXferHlen = -1, firstXferHinfo = -1;
        long t0 = SystemClock.elapsedRealtime();
        long deadline = t0 + RUN_MS;

        while (queued > 0 && frames < MAX_FRAMES && SystemClock.elapsedRealtime() < deadline) {
            UsbRequest done = conn.requestWait();
            if (done == null) break;
            ByteBuffer bb = (ByteBuffer) done.getClientData();
            int n = bb.position();
            if (n < 0) n = 0;
            if (n > xfer.length) n = xfer.length;
            if (n > 0) {
                bb.position(0);
                bb.get(xfer, 0, n);
            }
            bb.clear();
            if (!done.queue(bb)) {
                log("requeue failed");
                queued = 0;
                break;
            }
            if (n == 0) continue;
            transfers++;
            bytes += n;
            lastN = n;
            if (n < xferSize) shortXfers++;
            if (dumpLen + 4 + n <= dump.length) {
                putLe32(dump, dumpLen, n);
                System.arraycopy(xfer, 0, dump, dumpLen + 4, n);
                dumpLen += 4 + n;
                dumpXfers++;
            }
            int hlen = xfer[0] & 0xFF;
            int hinfo = xfer[1] & 0xFF;
            if (transfers == 1) {
                firstXferN = n;
                firstXferHlen = hlen;
                firstXferHinfo = hinfo;
            }

            payloadSize += n;
            int off = 0;
            if (!haveHeader) {
                boolean validHeader = n >= 2 && hlen >= 2 && hlen <= n && (hinfo & 0x30) == 0;
                if (!validHeader) {
                    badHeaders++;
                    skipPayload = true;
                    haveHeader = true;
                    curHlen = 0;
                    curHinfo = 0;
                } else {
                    int fid = hinfo & 1;
                    if (lastFid != -1 && fid != lastFid) {
                        fidToggles++;
                        if (got > 0) {
                            frames++;
                            if (finishFrame(frame, got, frames)) sizeOk++;
                            got = 0;
                        }
                    }
                    lastFid = fid;
                    haveHeader = true;
                    curHlen = hlen;
                    curHinfo = hinfo;
                    if ((hinfo & 0x40) != 0) {
                        // ERR payload: camera-generated error marker, never copy its data.
                        errPayloads++;
                        skipPayload = true;
                    } else {
                        skipPayload = false;
                        off = hlen;
                    }
                }
            }
            if (!skipPayload) {
                int dataLen = n - off;
                if (dataLen > 0) {
                    if (got + dataLen <= frame.length) {
                        System.arraycopy(xfer, off, frame, got, dataLen);
                        got += dataLen;
                    } else {
                        frameOverflow++;
                        got = 0;
                    }
                }
            }
            if (n < xferSize || payloadSize >= payloadLimit) {
                if (!skipPayload && haveHeader) {
                    if ((curHinfo & 2) != 0 && got > 0) {
                        eofEnds++;
                        frames++;
                        if (finishFrame(frame, got, frames)) sizeOk++;
                        got = 0;
                    }
                }
                haveHeader = false;
                skipPayload = false;
                payloadSize = 0;
                curHlen = 0;
                curHinfo = 0;
            }
        }
        for (int i = 0; i < QUEUE_DEPTH; i++) {
            if (reqs[i] != null) {
                try {
                    reqs[i].cancel();
                    reqs[i].close();
                } catch (RuntimeException ignored) {
                }
            }
        }
        long dt = SystemClock.elapsedRealtime() - t0;
        log(String.format(Locale.ROOT,
                "DONE frames=%d sizeOk=%d transfers=%d short=%d bytes=%d badHdr=%d err=%d fidTog=%d eofEnds=%d overflow=%d elapsed_ms=%d fps=%.2f lastN=%d",
                frames, sizeOk, transfers, shortXfers, bytes, badHeaders, errPayloads, fidToggles, eofEnds,
                frameOverflow, dt, frames > 0 ? frames * 1000.0 / dt : 0.0, lastN));
        log(String.format(Locale.ROOT, "firstXfer n=%d hlen=%d hinfo=0x%02x", firstXferN, firstXferHlen,
                firstXferHinfo));
        if (dumpXfers > 0) {
            try {
                File out = new File(getFilesDir(), "bulk1.bin");
                FileOutputStream fos = new FileOutputStream(out);
                fos.write(dump, 0, dumpLen);
                fos.close();
                log("saved bulk1.bin xfers=" + dumpXfers + " bytes=" + dumpLen);
            } catch (Throwable t) {
                log("dump failed: " + t);
            }
        }
        if (frames > 0 && sizeOk * 2 >= frames) log("PASS: root-free UVC bulk streaming works");
        else log("FAIL: frames=" + frames + " sizeOk=" + sizeOk);
        release(conn, vs);
    }

    void release(UsbDeviceConnection conn, UsbInterface vs) {
        try {
            boolean rel = conn.releaseInterface(vs);
            log("releaseInterface = " + rel);
        } catch (RuntimeException e) {
            log("releaseInterface threw: " + e);
        }
        try {
            conn.close();
        } catch (RuntimeException ignored) {
        }
    }

    boolean finishFrame(byte[] frame, int size, int index) {
        boolean ok = size == EXPECTED_FRAME;
        if (!ok) {
            if (index <= 8) log("frame#" + index + " bytes=" + size + " SIZE_MISMATCH");
            return false;
        }
        boolean meta = hasMetaMagic(frame);
        long sumL = 0, sumR = 0;
        for (int row = 0; row < 480; row++) {
            int base = row * 1280;
            for (int col = 0; col < 640; col++) {
                sumL += frame[base + col] & 0xFF;
                sumR += frame[base + 640 + col] & 0xFF;
            }
        }
        log(String.format(Locale.ROOT,
                "frame#%d bytes=%d SIZE_OK meta=%b meanL=%.2f meanR=%.2f ts0=%d ts1=%d meta[0..48]=%s",
                index, size, meta, sumL / (640.0 * 480.0), sumR / (640.0 * 480.0),
                le64(frame, META_OFFSET), le64(frame, META_OFFSET + 8), hex(frame, META_OFFSET, 48)));
        if (meta) {
            if (index <= 3 || savedFrames < 2) {
                try {
                    File out = new File(getFilesDir(), "frame" + index + ".raw");
                    FileOutputStream fos = new FileOutputStream(out);
                    fos.write(frame, 0, size);
                    fos.close();
                    savedFrames++;
                    log("saved " + out.getName());
                } catch (Throwable t) {
                    log("save frame failed: " + t);
                }
            }
            return true;
        }
        return false;
    }

    static boolean hasMetaMagic(byte[] frame) {
        byte[] a = {0x44, 0x33, 0x22, 0x11, (byte) 0x88, 0x77, 0x66, 0x55};
        for (int i = 0; i < 8; i++) {
            if (frame[META_OFFSET + 32 + i] != a[i]) return false;
        }
        return true;
    }

    void dumpCtrl(String tag, byte[] b) {
        log(String.format(Locale.ROOT,
                "%s hint=%d fmt=%d frame=%d interval=%d key=%d p=%d qual=%d win=%d delay=%d maxFrame=%d maxPayload=%d clk=%d framing=0x%02x pref=%d min=%d max=%d",
                tag, le16(b, 0), b[2] & 0xFF, b[3] & 0xFF, le32(b, 4), le16(b, 8), le16(b, 10), le16(b, 12),
                le16(b, 14), le16(b, 16), le32(b, 18), le32(b, 22), le32(b, 26), b[30] & 0xFF, b[31] & 0xFF,
                b[32] & 0xFF, b[33] & 0xFF));
    }

    static int le16(byte[] b, int o) {
        return (b[o] & 0xFF) | ((b[o + 1] & 0xFF) << 8);
    }

    static int le32(byte[] b, int o) {
        return (b[o] & 0xFF) | ((b[o + 1] & 0xFF) << 8) | ((b[o + 2] & 0xFF) << 16) | ((b[o + 3] & 0xFF) << 24);
    }

    static long le64(byte[] b, int o) {
        long v = 0;
        for (int i = 7; i >= 0; i--) v = (v << 8) | (b[o + i] & 0xFFL);
        return v;
    }

    static void putLe16(byte[] b, int o, int v) {
        b[o] = (byte) v;
        b[o + 1] = (byte) (v >> 8);
    }

    static void putLe32(byte[] b, int o, int v) {
        b[o] = (byte) v;
        b[o + 1] = (byte) (v >> 8);
        b[o + 2] = (byte) (v >> 16);
        b[o + 3] = (byte) (v >> 24);
    }

    static String hex(byte[] b, int off, int n) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < n && off + i < b.length; i++) {
            sb.append(String.format(Locale.ROOT, "%02x", b[off + i] & 0xFF));
            if (i + 1 < n) sb.append(' ');
        }
        return sb.toString();
    }
}
