package org.hvrg.handpointer;

/**
 * Mapping B for a flat screen: where the hand IS in the left camera image
 * becomes where the cursor IS on the phone screen.
 *
 * This is a direct port of unity-project/Assets/Scripts/HandCursor2D.cs:
 *   - hand point = filtered palm centre (midpoint of wrist 0 and middle-finger
 *     root 9), with the index fingertip as fallback;
 *   - left camera frame (x right, y down, z forward, metres) -> head frame:
 *     rotate yaw 22.6 deg, then subtract half the 121.6 mm stereo baseline
 *     (60.8 mm);
 *   - normalise by tan(fov/2) horizontally and tan(fov/2)/aspect vertically;
 *   - freeze the cursor while pinched (latch on the press frame), blend 0.15 s
 *     on release, blend 0.2 s on re-acquisition.
 */
final class CursorMapper {
    static final float LEFT_EYE_YAW_DEG = 22.6f;
    static final float HALF_BASELINE_M = 0.0608f;
    /** Reference FOV of the original ×1.00 sensitivity (kept for the factor label). */
    static final float BASELINE_FOV_DEG = 50f;
    /** Default sensitivity: FOV 18° ≈ ×2.94 versus the old 50° default. */
    static final float DEFAULT_FOV_DEG = 18f;
    static final float FASTEST_FOV_DEG = 10f;
    static final float SLOWEST_FOV_DEG = 90f;
    static final float RELEASE_BLEND_S = 0.15f;
    static final float REACQUIRE_BLEND_S = 0.2f;

    volatile float horizontalFovDeg = DEFAULT_FOV_DEG;
    volatile int screenW = 1440;
    volatile int screenH = 3168;

    // Published state (read by the service after update()).
    boolean hasCursor;
    boolean valid;
    float x;
    float y;
    /** Unlatched cursor position for the current hand pose, used by drag. */
    float liveX;
    float liveY;
    boolean liveValid;

    private float liveNx;
    private float liveNy;
    private boolean followLive;
    private float lastNx;
    private float lastNy;
    private boolean latched;
    private float latchNx;
    private float latchNy;
    private float blendFromNx;
    private float blendFromNy;
    private long blendStartNs = -1;
    private float blendDurationS;
    private boolean wasPinched;
    private boolean wasValid;

    void reset() {
        hasCursor = false;
        valid = false;
        liveValid = false;
        followLive = false;
        latched = false;
        wasPinched = false;
        wasValid = false;
        blendStartNs = -1;
    }

    /** While dragging, the cursor follows the live hand instead of the latch. */
    void setFollowLive(boolean follow) {
        followLive = follow;
    }

    /**
     * @param tracked  stereo observation this frame
     * @param px,py,pz palm centre (or fingertip) in left camera frame, metres
     * @param pinched  pinch state machine currently pinched
     * @param nowNs    monotonic clock, nanoseconds
     */
    void update(boolean tracked, float px, float py, float pz, boolean pinched, long nowNs) {
        if (!tracked) {
            valid = false;
            liveValid = false;
            latched = false;
            wasPinched = false;
            wasValid = false;
            return;
        }

        // Pinch release edge: ease from the latched position to the live one.
        if (wasPinched && !pinched && latched && RELEASE_BLEND_S > 0f) {
            blendFromNx = lastNx;
            blendFromNy = lastNy;
            blendStartNs = nowNs;
            blendDurationS = RELEASE_BLEND_S;
        }
        wasPinched = pinched;

        // Project the live pose every frame: the drag detector compares this
        // against the press point while the displayed cursor stays latched.
        final boolean projOk = project(px, py, pz, out);
        if (projOk) {
            liveNx = out[0];
            liveNy = out[1];
            liveX = (liveNx * 0.5f + 0.5f) * screenW;
            liveY = (0.5f - liveNy * 0.5f) * screenH;
            liveValid = true;
        } else {
            liveValid = false;
        }

        // Held pinch: replay the latched position, skipping the drift caused by
        // the fingers closing. Once a drag starts the latch is released so the
        // cursor follows the hand again.
        if (pinched && latched && !followLive) {
            valid = true;
            wasValid = true;
            publish();
            return;
        }

        if (!projOk) {
            valid = false;
            latched = false;
            wasValid = false;
            return;
        }
        float nx = liveNx;
        float ny = liveNy;

        // Re-acquisition: glide from the last shown position to the live one.
        if (!wasValid && hasCursor && REACQUIRE_BLEND_S > 0f) {
            blendFromNx = lastNx;
            blendFromNy = lastNy;
            blendStartNs = nowNs;
            blendDurationS = REACQUIRE_BLEND_S;
        }

        if (blendStartNs >= 0) {
            float t = (nowNs - blendStartNs) / (blendDurationS * 1e9f);
            if (t >= 1f) {
                blendStartNs = -1;
            } else {
                float e = t * t * (3f - 2f * t);
                nx = blendFromNx + (nx - blendFromNx) * e;
                ny = blendFromNy + (ny - blendFromNy) * e;
            }
        }

        lastNx = nx;
        lastNy = ny;
        valid = true;
        hasCursor = true;
        wasValid = true;

        if (pinched) {
            latchNx = nx;
            latchNy = ny;
            latched = true;
            blendStartNs = -1;
        } else {
            latched = false;
        }
        publish();
    }

    private final float[] out = new float[2];

    /** Left camera frame -> head frame -> normalised [-1,1] (+y up), clamped. */
    private boolean project(float px, float py, float pz, float[] result) {
        // Vendor frame is y down; Unity flips y to up first.
        float ux = px;
        float uy = -py;
        float uz = pz;
        float theta = (float) Math.toRadians(LEFT_EYE_YAW_DEG);
        float c = (float) Math.cos(theta);
        float s = (float) Math.sin(theta);
        float xh = c * ux - s * uz;
        float zh = s * ux + c * uz;
        float yh = uy;
        xh -= HALF_BASELINE_M;
        if (zh <= 0.05f) return false;

        float fov = horizontalFovDeg;
        if (fov < FASTEST_FOV_DEG) fov = FASTEST_FOV_DEG;
        if (fov > SLOWEST_FOV_DEG) fov = SLOWEST_FOV_DEG;
        float tanH = (float) Math.tan(Math.toRadians(fov * 0.5f));
        int w = screenW;
        int h = screenH;
        float aspect = h > 0 ? (float) w / h : 16f / 9f;
        float tanV = tanH / aspect;
        float nx = (xh / zh) / tanH;
        float ny = (yh / zh) / tanV;
        if (nx > 1f) nx = 1f;
        if (nx < -1f) nx = -1f;
        if (ny > 1f) ny = 1f;
        if (ny < -1f) ny = -1f;
        result[0] = nx;
        result[1] = ny;
        return true;
    }

    private void publish() {
        x = (lastNx * 0.5f + 0.5f) * screenW;
        y = (0.5f - lastNy * 0.5f) * screenH;
    }

    static float sensitivityFactor(float fovDeg) {
        return (float) (Math.tan(Math.toRadians(BASELINE_FOV_DEG * 0.5))
                / Math.tan(Math.toRadians(fovDeg * 0.5)));
    }

    static float fovForSensitivity(float factor) {
        return (float) (2.0 * Math.toDegrees(
                Math.atan(Math.tan(Math.toRadians(BASELINE_FOV_DEG * 0.5)) / factor)));
    }

    /** The old default was FOV 50°: migrate a persisted 50° to the new default. */
    static float migrateStoredFov(float stored) {
        return (stored > 49.5f && stored < 50.5f) ? DEFAULT_FOV_DEG : stored;
    }
}
