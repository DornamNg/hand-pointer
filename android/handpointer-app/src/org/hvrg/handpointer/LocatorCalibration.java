package org.hvrg.handpointer;

import android.hardware.usb.UsbConstants;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbEndpoint;
import android.hardware.usb.UsbInterface;
import android.hardware.usb.UsbManager;
import android.hardware.usb.UsbRequest;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.Locale;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;

/**
 * Reads the per-unit factory calibration from the Huawei VR Glass (CV10)
 * locator HID interface (USB 12d1:3a09, HID interface 2).
 *
 * Ported from Monado_CV10's Cv10KitCalibration / Cv10KitHid:
 *   request[64] = {0x02, selector 0x81, 0x80, 0, dialect, command, sequence}
 *   HASH (0x2a) -> device hash (34 bytes on Android dialect)
 *   CHUNK (0x29) -> 22 chunks, payload [0x33 .. 0x33 + len - 3) -> 990-byte
 *   locator calibration.bin
 * Android dialect (0x02) is tried first, then Windows dialect (0x05).
 */
final class LocatorCalibration {
    private static final String TAG = "HPLocator";

    private static final int HASH = 0x2a;
    private static final int CHUNK = 0x29;
    private static final int ANDROID_DIALECT = 0x02;
    private static final int WINDOWS_DIALECT = 0x05;
    private static final int REPLY_TIMEOUT_MS = 600;
    private static final int MAX_CHUNKS = 64;
    private static final int MAX_CALIBRATION_BYTES = 2048;

    private static final int LOCATOR_SELECTOR = 0x81;
    private static final int WINDOWS_CHUNKS = 22;
    private static final int WINDOWS_BYTES = 0x3de;
    private static final int HID_REPORT_SIZE = 128;
    private static final int HID_CLASS_INTERFACE_OUT = 0x21;
    private static final int SET_REPORT = 9;
    private static final int OUTPUT_REPORT_ID_2 = 0x0202;

    static final class Result {
        final byte[] data;
        final byte[] deviceHash;
        final int dialect;
        final int chunkCount;

        Result(byte[] data, byte[] deviceHash, int dialect, int chunkCount) {
            this.data = data;
            this.deviceHash = deviceHash;
            this.dialect = dialect;
            this.chunkCount = chunkCount;
        }

        String dialectName() {
            return dialect == ANDROID_DIALECT ? "android" : "windows";
        }

        String hashHex() {
            StringBuilder sb = new StringBuilder(deviceHash.length * 2);
            for (byte b : deviceHash) sb.append(String.format(Locale.ROOT, "%02x", b & 0xff));
            return sb.toString();
        }
    }

    private interface Link {
        byte[] read(int timeoutMs) throws IOException;
        void write(byte[] report) throws IOException;
    }

    /** Read + decode the locator calibration from the attached glasses. */
    static Result read(UsbManager usb, UsbDevice device) throws IOException {
        if (usb == null || device == null) throw new IOException("no USB device");
        HidLink link = HidLink.open(usb, device);
        try {
            return read(link);
        } finally {
            link.close();
        }
    }

    private static Result read(Link link) throws IOException {
        int dialect = ANDROID_DIALECT;
        byte[] hash = exchange(link, dialect, HASH, 0);
        if (hash == null) {
            dialect = WINDOWS_DIALECT;
            hash = exchange(link, dialect, HASH, 0);
        }
        if (hash == null) throw new IOException("locator did not answer HASH on either dialect");

        int hashLength = dialect == WINDOWS_DIALECT ? 33 : unsigned(hash[0x2f]);
        byte[] deviceHash = Arrays.copyOfRange(hash, 0x31, 0x31 + hashLength);

        ByteArrayOutputStream data = new ByteArrayOutputStream();
        int chunkCount = 1;
        for (int index = 1; index <= chunkCount; index++) {
            byte[] reply = exchange(link, dialect, CHUNK, index);
            if (reply == null) {
                throw new IOException("locator calibration chunk " + index + " timed out");
            }
            if (index == 1) {
                chunkCount = dialect == WINDOWS_DIALECT ? WINDOWS_CHUNKS : unsigned(reply[0x31]);
                if (chunkCount < 1 || chunkCount > MAX_CHUNKS) {
                    throw new IOException("invalid locator calibration chunk count: " + chunkCount);
                }
            }
            int length = payloadLength(reply, dialect) - 3;
            if (data.size() + length > MAX_CALIBRATION_BYTES) {
                throw new IOException("locator calibration exceeds its buffer");
            }
            data.write(reply, 0x33, length);
        }
        if (dialect == WINDOWS_DIALECT && data.size() != WINDOWS_BYTES) {
            throw new IOException("unexpected Windows calibration size: " + data.size());
        }
        return new Result(data.toByteArray(), deviceHash, dialect, chunkCount);
    }

    private static byte[] exchange(Link link, int dialect, int command, int sequence)
            throws IOException {
        byte[] request = new byte[64];
        request[0] = 2;
        request[1] = (byte) LOCATOR_SELECTOR;
        request[2] = (byte) 0x80;
        request[4] = (byte) dialect;
        request[5] = (byte) command;
        request[6] = (byte) sequence;
        link.write(request);
        long end = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(REPLY_TIMEOUT_MS);
        while (true) {
            long left = end - System.nanoTime();
            if (left <= 0) return null;
            int timeoutMs = (int) Math.max(1, TimeUnit.NANOSECONDS.toMillis(left));
            byte[] report = link.read(timeoutMs);
            if (report != null && matches(report, dialect, command, sequence)) return report;
        }
    }

    private static boolean matches(byte[] report, int dialect, int command, int sequence) {
        if (report.length < 0x31 || unsigned(report[0x30]) != command
                || unsigned(report[0x2d]) != LOCATOR_SELECTOR) {
            return false;
        }
        if (command == HASH) {
            int length = dialect == WINDOWS_DIALECT ? 33 : unsigned(report[0x2f]);
            if (length == 0 || length > report.length - 0x31) return false;
            for (int i = 0x31; i < 0x31 + length; i++) {
                if (report[i] != 0) return true;
            }
            return false;
        }
        if (report.length < 0x33 || unsigned(report[0x32]) != sequence
                || (dialect == ANDROID_DIALECT && unsigned(report[0x2c]) != 0x80)) {
            return false;
        }
        int length = payloadLength(report, dialect);
        return length > 3 && length - 3 <= report.length - 0x33;
    }

    private static int payloadLength(byte[] report, int dialect) {
        return (dialect == WINDOWS_DIALECT ? unsigned(report[0x2e]) << 8 : 0)
                | unsigned(report[0x2f]);
    }

    private static int unsigned(byte value) {
        return value & 0xff;
    }

    /** HID interrupt IN/OUT (or control SET_REPORT fallback) transport. */
    private static final class HidLink implements Link {
        private static final int USB_TIMEOUT_MS = 300;

        private final UsbDeviceConnection port;
        private final UsbInterface iface;
        private final UsbEndpoint output;
        private final UsbRequest input = new UsbRequest();
        private final ByteBuffer incoming;
        private boolean queued;

        private HidLink(UsbDeviceConnection port, UsbInterface iface,
                        UsbEndpoint inputEp, UsbEndpoint output, int maxPacket) throws IOException {
            this.port = port;
            this.iface = iface;
            this.output = output;
            this.incoming = ByteBuffer.allocateDirect(Math.max(HID_REPORT_SIZE, maxPacket));
            if (!this.input.initialize(port, inputEp)) {
                this.input.close();
                throw new IOException("could not initialize HID input request");
            }
        }

        static HidLink open(UsbManager usb, UsbDevice device) throws IOException {
            for (int i = 0; i < device.getInterfaceCount(); i++) {
                UsbInterface iface = device.getInterface(i);
                if (iface.getId() != 2 || iface.getAlternateSetting() != 0
                        || iface.getInterfaceClass() != UsbConstants.USB_CLASS_HID) {
                    continue;
                }
                UsbEndpoint input = null, output = null;
                for (int j = 0; j < iface.getEndpointCount(); j++) {
                    UsbEndpoint ep = iface.getEndpoint(j);
                    if (ep.getType() != UsbConstants.USB_ENDPOINT_XFER_INT) continue;
                    if (ep.getDirection() == UsbConstants.USB_DIR_IN) {
                        if (input == null) input = ep;
                    } else if (output == null) {
                        output = ep;
                    }
                }
                if (input == null) continue;
                UsbDeviceConnection port = usb.openDevice(device);
                if (port == null) throw new IOException("openDevice returned null for locator HID");
                boolean claimed = false;
                try {
                    claimed = port.claimInterface(iface, false);
                    if (!claimed) claimed = port.claimInterface(iface, true);
                    if (!claimed) throw new IOException("could not claim locator HID interface 2");
                    Log.i(TAG, "HID interface 2 opened: in=0x"
                            + Integer.toHexString(input.getAddress()) + " out="
                            + (output == null ? "control" : "0x" + Integer.toHexString(output.getAddress())));
                    return new HidLink(port, iface, input, output, input.getMaxPacketSize());
                } catch (IOException e) {
                    if (claimed) port.releaseInterface(iface);
                    port.close();
                    throw e;
                }
            }
            throw new IOException("USB interface 2 (HID) not found on " + device.getDeviceName());
        }

        @Override
        public byte[] read(int timeoutMs) throws IOException {
            if (!queued) {
                incoming.clear();
                if (!input.queue(incoming)) throw new IOException("could not queue HID input");
                queued = true;
            }
            UsbRequest done;
            try {
                done = port.requestWait((long) timeoutMs);
            } catch (TimeoutException timeout) {
                return null;
            }
            if (done != input) throw new IOException("HID input request failed");
            queued = false;
            int n = incoming.position();
            if (n < 0) n = 0;
            byte[] report = new byte[n];
            incoming.flip();
            incoming.get(report);
            return report;
        }

        @Override
        public void write(byte[] report) throws IOException {
            discardPendingInput();
            if (output == null) {
                int size = port.controlTransfer(HID_CLASS_INTERFACE_OUT, SET_REPORT,
                        OUTPUT_REPORT_ID_2, iface.getId(), report, report.length, USB_TIMEOUT_MS);
                if (size != report.length) {
                    throw new IOException("HID SET_REPORT returned " + size + " bytes");
                }
                return;
            }
            UsbRequest request = new UsbRequest();
            try {
                ByteBuffer buffer = ByteBuffer.allocateDirect(report.length);
                buffer.put(report);
                buffer.flip();
                if (!request.initialize(port, output) || !request.queue(buffer)) {
                    throw new IOException("could not queue HID output report");
                }
                try {
                    UsbRequest done = port.requestWait((long) USB_TIMEOUT_MS);
                    if (done != request || buffer.position() != report.length) {
                        throw new IOException("HID output report was not sent in full");
                    }
                } catch (TimeoutException timeout) {
                    request.cancel();
                    try {
                        port.requestWait((long) USB_TIMEOUT_MS);
                    } catch (TimeoutException drain) {
                        throw new IOException("could not drain timed-out HID output", drain);
                    }
                    throw new IOException("HID output report timed out", timeout);
                }
            } finally {
                request.close();
            }
        }

        private void discardPendingInput() throws IOException {
            if (!queued) return;
            input.cancel();
            try {
                port.requestWait((long) USB_TIMEOUT_MS);
            } catch (TimeoutException timeout) {
                throw new IOException("could not drain pending HID input", timeout);
            }
            queued = false;
        }

        void close() {
            try {
                discardPendingInput();
            } catch (IOException ignored) {
            }
            try {
                input.close();
            } finally {
                try {
                    port.releaseInterface(iface);
                } finally {
                    port.close();
                }
            }
        }
    }

    private LocatorCalibration() {
    }
}
