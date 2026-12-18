package org.hvrg.handpointer;

import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbEndpoint;
import android.hardware.usb.UsbInterface;
import android.hardware.usb.UsbManager;
import android.hardware.usb.UsbRequest;
import android.util.Log;

import java.nio.ByteBuffer;
import java.util.Locale;

/**
 * Root-free UVC capture of the Huawei VR Glass (CV10) stereo camera
 * (12d1:3a09), ported from android/usb-probe after it was verified on device.
 *
 * Flow: openDevice -> claimInterface(VideoStreaming, force=true) -> UVC
 * PROBE/COMMIT (YUY2 640x481, maxFrame=615680, maxPayload=32768) -> 8 async
 * bulk IN UsbRequests kept in flight -> kernel-style frame reassembly
 * (uvc_video_decode_bulk) -> complete 615,680-byte frames.
 */
final class UvcCamera {
    interface FrameSink {
        /** Called on the reader thread with a reusable buffer; copy what you keep. */
        void onFrame(byte[] frame);
    }

    static final String TAG = "HPUvc";
    static final int VID = 0x12D1;
    static final int PID = 0x3A09;
    static final int EXPECTED_FRAME = 640 * 480 * 2 + 1280;  // 615680
    static final int META_OFFSET = 640 * 480 * 2;            // 614400
    static final int BRIGHT_EXPOSURE_US = 500;
    static final int QUEUE_DEPTH = 16;

    private final UsbDeviceConnection conn;
    private final UsbInterface vs;
    private final UsbEndpoint bulkIn;
    private final int xferSize;
    private final int payloadLimit;
    private final byte[] xfer;
    private final byte[] frame = new byte[EXPECTED_FRAME];
    private final UsbRequest[] reqs = new UsbRequest[QUEUE_DEPTH];
    private final Object reqLock = new Object();
    private volatile boolean running = true;
    private volatile boolean opened;

    // Stats, read by the service for periodic logging.
    volatile int frames;
    volatile int brightFrames;
    volatile int darkFrames;
    volatile int mismatches;
    volatile int badHeaders;
    volatile int errPayloads;
    volatile int overflow;
    volatile long bytes;
    volatile int queued;

    static UvcCamera open(UsbManager usbManager, UsbDevice dev) {
        UsbInterface vs = null;
        UsbEndpoint bulkIn = null;
        for (int i = 0; i < dev.getInterfaceCount(); i++) {
            UsbInterface it = dev.getInterface(i);
            if (it.getInterfaceClass() != UsbConstants.USB_CLASS_VIDEO
                    || it.getInterfaceSubclass() != 2) {
                continue;
            }
            for (int j = 0; j < it.getEndpointCount(); j++) {
                UsbEndpoint ep = it.getEndpoint(j);
                if (ep.getType() == UsbConstants.USB_ENDPOINT_XFER_BULK
                        && ep.getDirection() == UsbConstants.USB_DIR_IN) {
                    vs = it;
                    bulkIn = ep;
                }
            }
        }
        if (vs == null || bulkIn == null) {
            Log.e(TAG, "no UVC bulk streaming interface found");
            return null;
        }
        UsbDeviceConnection conn = usbManager.openDevice(dev);
        if (conn == null) {
            Log.e(TAG, "openDevice returned null");
            return null;
        }
        boolean claimed = conn.claimInterface(vs, true);
        Log.i(TAG, "claimInterface(id=" + vs.getId() + ", force=true) = " + claimed);
        if (!claimed) {
            claimed = conn.claimInterface(vs, false);
            Log.i(TAG, "claimInterface(force=false) = " + claimed);
            if (!claimed) {
                conn.close();
                return null;
            }
        }

        // Start from the camera's default (GET_DEF) probe settings, like the
        // kernel uvcvideo driver does.  After a fresh USB power-up the camera's
        // GET_CUR probe reports dwFrameInterval=333333 (30 fps), which the
        // firmware accepts on commit but never streams (bulk IN NAKs forever);
        // GET_DEF reports the supported 222222 (45 fps).  If uvcvideo probed the
        // device first, GET_CUR already carries 222222 and everything worked -
        // which is why replug-without-probe (or a different probe order) broke.
        byte[] ctrl = new byte[34];
        int r = conn.controlTransfer(0xA1, 0x87, 0x0100, vs.getId(), ctrl, ctrl.length, 1000);
        if (r < 0 || le32(ctrl, 18) == 0 || le32(ctrl, 22) == 0) {
            Log.w(TAG, "GET_DEF probe failed (" + r + "), falling back to GET_CUR");
            r = conn.controlTransfer(0xA1, 0x81, 0x0100, vs.getId(), ctrl, ctrl.length, 1000);
            if (r < 0) {
                Log.e(TAG, "GET_CUR probe failed: " + r);
                releaseQuietly(conn, vs);
                return null;
            }
        }
        putLe16(ctrl, 0, 1);  // bmHint: fix format/frame/interval
        ctrl[2] = 1;          // bFormatIndex
        ctrl[3] = 1;          // bFrameIndex
        if (le32(ctrl, 4) == 0) putLe32(ctrl, 4, 222222);
        int w = conn.controlTransfer(0x21, 0x01, 0x0100, vs.getId(), ctrl, ctrl.length, 1000);
        if (w < 0) {
            Log.e(TAG, "SET_CUR probe failed: " + w);
            releaseQuietly(conn, vs);
            return null;
        }
        r = conn.controlTransfer(0xA1, 0x81, 0x0100, vs.getId(), ctrl, ctrl.length, 1000);
        if (r < 0) {
            Log.e(TAG, "GET_CUR probe(after SET) failed: " + r);
            releaseQuietly(conn, vs);
            return null;
        }
        int maxPayload = le32(ctrl, 22);
        int maxFrame = le32(ctrl, 18);
        int interval = le32(ctrl, 4);
        Log.i(TAG, "negotiated maxFrame=" + maxFrame + " maxPayload=" + maxPayload
                + " interval_us=" + interval);
        if (maxFrame != EXPECTED_FRAME) {
            Log.w(TAG, "unexpected maxFrame " + maxFrame + " (expected " + EXPECTED_FRAME + ")");
        }
        w = conn.controlTransfer(0x21, 0x01, 0x0200, vs.getId(), ctrl, ctrl.length, 1000);
        if (w < 0) {
            Log.e(TAG, "SET_CUR commit failed: " + w);
            releaseQuietly(conn, vs);
            return null;
        }
        int xferSize = (maxPayload >= 512 && maxPayload <= (4 << 20)) ? maxPayload : EXPECTED_FRAME + 64;
        int payloadLimit = (maxPayload >= 512 && maxPayload <= (4 << 20)) ? maxPayload : xferSize;
        UvcCamera camera = new UvcCamera(conn, vs, bulkIn, xferSize, payloadLimit);
        Log.i(TAG, "opened xfer=" + xferSize + " payloadLimit=" + payloadLimit
                + " ep=0x" + Integer.toHexString(bulkIn.getAddress()));
        return camera;
    }

    private UvcCamera(UsbDeviceConnection conn, UsbInterface vs, UsbEndpoint bulkIn,
                      int xferSize, int payloadLimit) {
        this.conn = conn;
        this.vs = vs;
        this.bulkIn = bulkIn;
        this.xferSize = xferSize;
        this.payloadLimit = payloadLimit;
        this.xfer = new byte[xferSize];
    }

    /** Blocks on the calling thread until stop() is called or the device fails. */
    void run(FrameSink sink) {
        int count = 0;
        for (int i = 0; i < QUEUE_DEPTH; i++) {
            UsbRequest rq = new UsbRequest();
            if (!rq.initialize(conn, bulkIn)) {
                Log.e(TAG, "UsbRequest.initialize failed at " + i);
                break;
            }
            ByteBuffer b = ByteBuffer.allocateDirect(xferSize);
            rq.setClientData(b);
            if (!rq.queue(b)) {
                Log.e(TAG, "UsbRequest.queue failed at " + i);
                rq.close();
                break;
            }
            synchronized (reqLock) {
                reqs[i] = rq;
            }
            count++;
        }
        queued = count;
        opened = true;
        Log.i(TAG, "queued async bulk requests=" + count + " size=" + xferSize);
        if (count == 0) return;

        // Kernel-style bulk state.
        boolean haveHeader = false;
        boolean skipPayload = false;
        int payloadSize = 0;
        int curHinfo = 0;
        int lastFid = -1;
        int got = 0;
        long lastLogMs = android.os.SystemClock.elapsedRealtime();

        while (running && queued > 0) {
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
            if (!running) break;
            if (!done.queue(bb)) {
                Log.w(TAG, "requeue failed");
                break;
            }
            if (n == 0) continue;
            bytes += n;
            int hlen = xfer[0] & 0xFF;
            int hinfo = xfer[1] & 0xFF;

            payloadSize += n;
            int off = 0;
            if (!haveHeader) {
                boolean validHeader = n >= 2 && hlen >= 2 && hlen <= n && (hinfo & 0x30) == 0;
                if (!validHeader) {
                    badHeaders++;
                    skipPayload = true;
                    haveHeader = true;
                    curHinfo = 0;
                } else {
                    int fid = hinfo & 1;
                    if (lastFid != -1 && fid != lastFid) {
                        if (got > 0) {
                            finishFrame(got, sink);
                            got = 0;
                        }
                    }
                    lastFid = fid;
                    haveHeader = true;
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
                        overflow++;
                        got = 0;
                    }
                }
            }
            if (n < xferSize || payloadSize >= payloadLimit) {
                if (!skipPayload && haveHeader) {
                    if ((curHinfo & 2) != 0 && got > 0) {
                        finishFrame(got, sink);
                        got = 0;
                    }
                }
                haveHeader = false;
                skipPayload = false;
                payloadSize = 0;
                curHinfo = 0;
            }

            long nowMs = android.os.SystemClock.elapsedRealtime();
            if (nowMs - lastLogMs >= 5000) {
                lastLogMs = nowMs;
                Log.i(TAG, String.format(Locale.ROOT,
                        "stats frames=%d bright=%d dark=%d mismatch=%d badHdr=%d err=%d overflow=%d",
                        frames, brightFrames, darkFrames, mismatches, badHeaders, errPayloads, overflow));
            }
        }
    }

    private void finishFrame(int size, FrameSink sink) {
        if (size != EXPECTED_FRAME) {
            mismatches++;
            return;
        }
        if (!hasMetaMagic(frame)) {
            mismatches++;
            return;
        }
        frames++;
        int exposure = le16(frame, META_OFFSET + 0x16);
        if (exposure <= BRIGHT_EXPOSURE_US) {
            darkFrames++;
            return;
        }
        brightFrames++;
        sink.onFrame(frame);
    }

    private static boolean hasMetaMagic(byte[] frame) {
        byte[] a = {0x44, 0x33, 0x22, 0x11, (byte) 0x88, 0x77, 0x66, 0x55};
        for (int i = 0; i < 8; i++) {
            if (frame[META_OFFSET + 32 + i] != a[i]) return false;
        }
        return true;
    }

    void stop() {
        running = false;
        synchronized (reqLock) {
            for (int i = 0; i < QUEUE_DEPTH; i++) {
                if (reqs[i] != null) {
                    try {
                        reqs[i].cancel();
                    } catch (RuntimeException ignored) {
                    }
                }
            }
        }
    }

    /** Must be called after run() returns (or from the same thread). */
    void release() {
        running = false;
        synchronized (reqLock) {
            for (int i = 0; i < QUEUE_DEPTH; i++) {
                if (reqs[i] != null) {
                    try {
                        reqs[i].cancel();
                        reqs[i].close();
                    } catch (RuntimeException ignored) {
                    }
                    reqs[i] = null;
                }
            }
        }
        releaseQuietly(conn, vs);
    }

    private static void releaseQuietly(UsbDeviceConnection conn, UsbInterface vs) {
        try {
            conn.releaseInterface(vs);
        } catch (RuntimeException ignored) {
        }
        try {
            conn.close();
        } catch (RuntimeException ignored) {
        }
    }

    private static int le16(byte[] b, int o) {
        return (b[o] & 0xFF) | ((b[o + 1] & 0xFF) << 8);
    }

    private static int le32(byte[] b, int o) {
        return (b[o] & 0xFF) | ((b[o + 1] & 0xFF) << 8)
                | ((b[o + 2] & 0xFF) << 16) | ((b[o + 3] & 0xFF) << 24);
    }

    private static void putLe16(byte[] b, int o, int v) {
        b[o] = (byte) v;
        b[o + 1] = (byte) (v >> 8);
    }

    private static void putLe32(byte[] b, int o, int v) {
        b[o] = (byte) v;
        b[o + 1] = (byte) (v >> 8);
        b[o + 2] = (byte) (v >> 16);
        b[o + 3] = (byte) (v >> 24);
    }
}
