package org.hvrg.handpointer;

/**
 * Thin JNI facade over the existing hand_pointer_core + MediaPipe backend.
 * All methods are called from the service's inference thread (except create,
 * which may be called there too).
 */
public final class NativeBridge {
    /** Must match kOutSize / OutIndex in native/handpointer_jni.cpp. */
    public static final int OUT_SIZE = 24;
    public static final int OUT_TRACKED = 0;
    public static final int OUT_PRESSED = 1;
    public static final int OUT_RELEASED = 2;
    public static final int OUT_PINCHED = 3;
    public static final int OUT_PALM_X = 4;
    public static final int OUT_PALM_Y = 5;
    public static final int OUT_PALM_Z = 6;
    public static final int OUT_HAS_PALM = 7;
    public static final int OUT_INDEX_X = 8;
    public static final int OUT_INDEX_Y = 9;
    public static final int OUT_INDEX_Z = 10;
    public static final int OUT_GESTURE_RAW = 11;
    public static final int OUT_GESTURE_STABLE = 12;
    public static final int OUT_GAP_MM = 13;
    public static final int OUT_PALM_LEN_MM = 14;
    public static final int OUT_SELF_CHECK = 15;
    public static final int OUT_ACCEPTED = 16;
    public static final int OUT_LEFT_MODE = 17;
    public static final int OUT_RIGHT_MODE = 18;
    public static final int OUT_PROCESSED = 19;
    public static final int OUT_WRIST_X = 20;
    public static final int OUT_WRIST_Y = 21;
    public static final int OUT_WRIST_Z = 22;

    static {
        System.loadLibrary("c++_shared");
        System.loadLibrary("opencv_java4");
        System.loadLibrary("hvr_mediapipe_hand_backend");
        System.loadLibrary("handpointer_jni");
    }

    public static native long nativeCreate(String modelPath, String calibrationPath);

    /**
     * Parses a CV10 locator calibration file and checks its stereo baseline.
     * Returns the baseline in metres (> 0) when valid, or a negative code:
     * -1 unreadable, -2 parse error, -3 implausible baseline.
     */
    public static native float nativeValidateCalibration(String calibrationPath);

    /** Returns 1 when a bright frame was processed, 0 when skipped, -1 on error. */
    public static native int nativeProcess(long handle, byte[] frame, float[] out);

    public static native void nativeDestroy(long handle);

    private NativeBridge() {
    }
}
