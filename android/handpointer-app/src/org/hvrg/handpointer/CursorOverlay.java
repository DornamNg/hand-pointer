package org.hvrg.handpointer;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.os.SystemClock;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;

import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;

/**
 * Full-screen transparent overlay that draws the 2D cursor on top of whatever
 * is on screen (including the CV10 Projector mirror). Touches pass through:
 * FLAG_NOT_TOUCHABLE | FLAG_NOT_FOCUSABLE. Window alpha is kept at 0.79 so
 * Android 12+ untrusted-touch protection (threshold 0.8) does not swallow
 * touches aimed at the app underneath.
 */
final class CursorOverlay {
    private final Context context;
    private final WindowManager windowManager;
    private final CursorView view;
    private boolean shown;

    CursorOverlay(Context context) {
        this.context = context;
        this.windowManager = (WindowManager) context.getSystemService(Context.WINDOW_SERVICE);
        this.view = new CursorView(context);
    }

    void show() {
        if (shown) return;
        WindowManager.LayoutParams lp = new WindowManager.LayoutParams(
                WindowManager.LayoutParams.MATCH_PARENT,
                WindowManager.LayoutParams.MATCH_PARENT,
                WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE
                        | WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN
                        | WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS
                        | WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL,
                PixelFormat.TRANSLUCENT);
        lp.gravity = Gravity.TOP | Gravity.START;
        lp.alpha = 0.79f;
        if (android.os.Build.VERSION.SDK_INT >= 28) {
            // Extend under the cutout so the view covers the full display in
            // landscape too (otherwise the frame is 160 px narrower and the
            // cursor coordinates drift).
            lp.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        }
        try {
            windowManager.addView(view, lp);
            shown = true;
        } catch (RuntimeException e) {
            android.util.Log.e("HPCursor", "addView failed: " + e);
        }
    }

    void hide() {
        if (!shown) return;
        try {
            windowManager.removeView(view);
        } catch (RuntimeException ignored) {
        }
        shown = false;
    }

    void update(float x, float y, boolean hasCursor, boolean valid, boolean pinched, boolean dragging) {
        view.setState(x, y, hasCursor, valid, pinched, dragging);
    }

    /** Frame receive timestamp (System.nanoTime) for draw-latency instrumentation. */
    void setStamp(long recvNs) {
        view.stampNs = recvNs;
    }

    void ripple(float x, float y) {
        view.addRipple(x, y);
    }

    /**
     * Draws the cursor on the display refresh clock instead of only when a new
     * hand frame arrives (~15 Hz). Each hand update sets a target position and
     * a velocity estimate; between updates the view extrapolates the target a
     * little (covering the sensor/inference staleness) and glides the rendered
     * dot toward it with a short exponential filter, so the cursor moves
     * smoothly at 60/120 Hz without adding noticeable lag.
     */
    private static final class CursorView extends View {
        private static final float SMOOTH_TAU_S = 0.028f;
        private static final float EXTRAPOLATE_MAX_S = 0.075f;
        private static final float VELOCITY_ALPHA = 0.5f;
        private static final float VELOCITY_MAX_PX_S = 9000f;
        private static final float SNAP_FRACTION = 0.25f;

        private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint ring = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final float density;
        private final float radius;

        private float x;
        private float y;
        private boolean hasCursor;
        private boolean valid;
        private boolean pinched;
        private boolean dragging;
        long stampNs;
        private final List<float[]> ripples = new ArrayList<>();

        // Target (latest hand frame) and rendered (display-refresh) positions.
        private float targetX;
        private float targetY;
        private float dispX;
        private float dispY;
        private float velX;
        private float velY;
        private long targetNs;
        private long lastTargetNs;
        private long lastDrawNs;
        private boolean hasDisp;
        private boolean wasValid;

        CursorView(Context context) {
            super(context);
            density = context.getResources().getDisplayMetrics().density;
            radius = 6f * density;
            ring.setStyle(Paint.Style.STROKE);
            ring.setStrokeWidth(2f * density);
            setWillNotDraw(false);
        }

        void setState(float x, float y, boolean hasCursor, boolean valid, boolean pinched, boolean dragging) {
            final long nowNs = System.nanoTime();
            if (hasCursor && valid) {
                if (hasDisp && lastTargetNs > 0) {
                    final float dt = (nowNs - lastTargetNs) / 1.0e9f;
                    if (dt > 0.008f && dt < 0.25f) {
                        final float dx = x - targetX;
                        final float dy = y - targetY;
                        if (Math.abs(dx) > 0.2f || Math.abs(dy) > 0.2f) {
                            final float ivx = clamp(dx / dt, -VELOCITY_MAX_PX_S, VELOCITY_MAX_PX_S);
                            final float ivy = clamp(dy / dt, -VELOCITY_MAX_PX_S, VELOCITY_MAX_PX_S);
                            velX += (ivx - velX) * VELOCITY_ALPHA;
                            velY += (ivy - velY) * VELOCITY_ALPHA;
                        } else {
                            // Stationary (or latched while pinched): stop
                            // extrapolating right away.
                            velX = 0f;
                            velY = 0f;
                        }
                    } else if (dt >= 0.25f) {
                        velX = 0f;
                        velY = 0f;
                    }
                }
                final float w = getWidth();
                final float h = getHeight();
                if (!hasDisp || !wasValid || w <= 0 || h <= 0
                        || Math.abs(x - dispX) > SNAP_FRACTION * w
                        || Math.abs(y - dispY) > SNAP_FRACTION * h) {
                    // First acquisition / re-acquisition / huge jump: snap so
                    // the cursor never flies across the screen.
                    dispX = x;
                    dispY = y;
                    velX = 0f;
                    velY = 0f;
                }
                targetX = x;
                targetY = y;
                targetNs = nowNs;
                lastTargetNs = nowNs;
                hasDisp = true;
            } else {
                // Hand lost or invalid: freeze at the last rendered position.
                velX = 0f;
                velY = 0f;
                lastTargetNs = 0;
                if (hasDisp) {
                    targetX = dispX;
                    targetY = dispY;
                }
            }
            wasValid = valid;
            this.x = x;
            this.y = y;
            this.hasCursor = hasCursor;
            this.valid = valid;
            this.pinched = pinched;
            this.dragging = dragging;
            postInvalidateOnAnimation();
        }

        void addRipple(float x, float y) {
            ripples.add(new float[]{x, y, SystemClock.uptimeMillis()});
            postInvalidateOnAnimation();
        }

        private static float clamp(float v, float lo, float hi) {
            return v < lo ? lo : (v > hi ? hi : v);
        }

        @Override
        protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            final long st = stampNs;
            if (st != 0) {
                stampNs = 0;
                HandTrackingService.recordDraw(st);
            }
            final long nowNs = System.nanoTime();
            final long now = SystemClock.uptimeMillis();
            boolean animating = false;
            Iterator<float[]> it = ripples.iterator();
            while (it.hasNext()) {
                float[] r = it.next();
                float t = (now - r[2]) / 350f;
                if (t >= 1f) {
                    it.remove();
                    continue;
                }
                animating = true;
                float rr = radius * (1.2f + 2.6f * t);
                int alpha = (int) (255 * (1f - t));
                ring.setColor((alpha << 24) | 0xFFFFFF);
                canvas.drawCircle(r[0], r[1], rr, ring);
            }

            if (hasCursor && hasDisp) {
                if (valid && lastTargetNs > 0) {
                    final float age = (nowNs - targetNs) / 1.0e9f;
                    final float ext = clamp(age, 0f, EXTRAPOLATE_MAX_S);
                    float px = targetX + velX * ext;
                    float py = targetY + velY * ext;
                    final float w = getWidth();
                    final float h = getHeight();
                    if (w > 0 && h > 0) {
                        px = clamp(px, 0f, w);
                        py = clamp(py, 0f, h);
                    }
                    float dt = lastDrawNs > 0 ? (nowNs - lastDrawNs) / 1.0e9f : 0.016f;
                    dt = clamp(dt, 0f, 0.05f);
                    final float k = 1f - (float) Math.exp(-dt / SMOOTH_TAU_S);
                    dispX += (px - dispX) * k;
                    dispY += (py - dispY) * k;
                    final float rx = px - dispX;
                    final float ry = py - dispY;
                    if (rx * rx + ry * ry > 0.04f) animating = true; // > 0.2 px
                }
                lastDrawNs = nowNs;

                final float dx = dispX;
                final float dy = dispY;
                int color;
                if (!valid) {
                    color = 0x8CFF732E;  // orange, translucent: tracking lost
                } else if (pinched) {
                    color = 0xFFFFE633;  // yellow while pinched
                } else {
                    color = 0xFF59A6FF;  // blue
                }
                // Dark backing so the cursor stays visible on any content.
                fill.setColor(0x8C000000);
                canvas.drawCircle(dx, dy, radius + 2f * density, fill);
                fill.setColor(color);
                canvas.drawCircle(dx, dy, radius, fill);
                if (dragging) {
                    ring.setColor(color);
                    canvas.drawCircle(dx, dy, radius + 8f * density, ring);
                }
            } else {
                lastDrawNs = 0;
            }
            if (animating) {
                postInvalidateOnAnimation();
            }
        }
    }
}
