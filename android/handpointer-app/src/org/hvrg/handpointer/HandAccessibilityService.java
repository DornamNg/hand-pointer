package org.hvrg.handpointer;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.GestureDescription;
import android.graphics.Path;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.accessibility.AccessibilityEvent;

/**
 * Root-free touch injection for the hand cursor: pinch without movement taps,
 * pinch + movement drags (a continuing stroke that follows the cursor).
 * Every method may be called from the inference thread; all gesture dispatch
 * happens on the main looper.
 */
public class HandAccessibilityService extends AccessibilityService {
    private static final String TAG = "HPAccessibility";
    private static final long DRAG_TICK_MS = 40;
    private static final long DRAG_STROKE_MS = 120;

    private static volatile HandAccessibilityService instance;

    private final Handler main = new Handler(Looper.getMainLooper());
    private boolean dragging;
    private GestureDescription.StrokeDescription activeStroke;
    private float lastX;
    private float lastY;
    private float targetX;
    private float targetY;
    private boolean continueLogged;
    private float maxX = 1438f;
    private float maxY = 3166f;

    public static boolean isReady() {
        return instance != null;
    }

    public static HandAccessibilityService get() {
        return instance;
    }

    @Override
    protected void onServiceConnected() {
        super.onServiceConnected();
        instance = this;
        android.util.DisplayMetrics dm = getResources().getDisplayMetrics();
        int w = dm.widthPixels;
        int h = dm.heightPixels;
        android.view.WindowManager wm =
                (android.view.WindowManager) getSystemService(WINDOW_SERVICE);
        if (wm != null) {
            android.util.DisplayMetrics real = new android.util.DisplayMetrics();
            wm.getDefaultDisplay().getRealMetrics(real);
            if (real.widthPixels > 0) w = real.widthPixels;
            if (real.heightPixels > 0) h = real.heightPixels;
        }
        maxX = Math.max(1f, w - 2f);
        maxY = Math.max(1f, h - 2f);
        Log.i(TAG, "accessibility service connected screen=" + w + "x" + h);
    }

    private float clampX(float x) {
        return x < 1f ? 1f : (x > maxX ? maxX : x);
    }

    private float clampY(float y) {
        return y < 1f ? 1f : (y > maxY ? maxY : y);
    }

    @Override
    public boolean onUnbind(android.content.Intent intent) {
        instance = null;
        return super.onUnbind(intent);
    }

    @Override
    public void onDestroy() {
        instance = null;
        super.onDestroy();
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent event) {
    }

    @Override
    public void onInterrupt() {
    }

    /** Refresh the full display bounds on the main thread (handles rotation). */
    private void refreshBounds() {
        android.view.WindowManager wm =
                (android.view.WindowManager) getSystemService(WINDOW_SERVICE);
        if (wm == null) return;
        android.view.Display display = wm.getDefaultDisplay();
        if (display == null) return;
        android.util.DisplayMetrics real = new android.util.DisplayMetrics();
        display.getRealMetrics(real);
        if (real.widthPixels > 0) maxX = Math.max(1f, real.widthPixels - 2f);
        if (real.heightPixels > 0) maxY = Math.max(1f, real.heightPixels - 2f);
    }

    public void tap(float x, float y) {
        final float px = x;
        final float py = y;
        main.post(() -> {
            refreshBounds();
            doTap(clampX(px), clampY(py));
        });
    }

    public void dragStart(float x, float y) {
        final float px = x;
        final float py = y;
        main.post(() -> {
            refreshBounds();
            doDragStart(clampX(px), clampY(py));
        });
    }

    public void dragMove(float x, float y) {
        final float px = x;
        final float py = y;
        main.post(() -> {
            refreshBounds();
            targetX = clampX(px);
            targetY = clampY(py);
        });
    }

    public void dragEnd(float x, float y) {
        final float px = x;
        final float py = y;
        main.post(() -> {
            refreshBounds();
            doDragEnd(clampX(px), clampY(py));
        });
    }

    public void cancelDrag() {
        main.post(this::doCancel);
    }

    /** Runs a user-mapped gesture action on the main thread. */
    public void performMappedAction(int action) {
        if (action == GestureMapping.ACT_NONE) return;
        main.post(() -> runMappedAction(action));
    }

    private void runMappedAction(int action) {
        switch (action) {
            case GestureMapping.ACT_BACK:
                global("back", GLOBAL_ACTION_BACK);
                break;
            case GestureMapping.ACT_HOME:
                global("home", GLOBAL_ACTION_HOME);
                break;
            case GestureMapping.ACT_RECENTS:
                global("recents", GLOBAL_ACTION_RECENTS);
                break;
            case GestureMapping.ACT_NOTIFICATIONS:
                global("notifications", GLOBAL_ACTION_NOTIFICATIONS);
                break;
            case GestureMapping.ACT_QUICK_SETTINGS:
                global("quick_settings", GLOBAL_ACTION_QUICK_SETTINGS);
                break;
            case GestureMapping.ACT_POWER_DIALOG:
                global("power_dialog", GLOBAL_ACTION_POWER_DIALOG);
                break;
            case GestureMapping.ACT_LOCK_SCREEN:
                if (android.os.Build.VERSION.SDK_INT >= 28) {
                    global("lock_screen", GLOBAL_ACTION_LOCK_SCREEN);
                } else {
                    Log.i(TAG, "action lock_screen unsupported on SDK " + android.os.Build.VERSION.SDK_INT);
                }
                break;
            case GestureMapping.ACT_SCREENSHOT:
                if (android.os.Build.VERSION.SDK_INT >= 28) {
                    global("screenshot", GLOBAL_ACTION_TAKE_SCREENSHOT);
                } else {
                    Log.i(TAG, "action screenshot unsupported on SDK " + android.os.Build.VERSION.SDK_INT);
                }
                break;
            case GestureMapping.ACT_VOLUME_UP:
            case GestureMapping.ACT_VOLUME_DOWN:
                changeVolume(action == GestureMapping.ACT_VOLUME_UP);
                break;
            case GestureMapping.ACT_MEDIA_PLAY_PAUSE:
                mediaKey(android.view.KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE);
                break;
            case GestureMapping.ACT_MEDIA_NEXT:
                mediaKey(android.view.KeyEvent.KEYCODE_MEDIA_NEXT);
                break;
            case GestureMapping.ACT_MEDIA_PREV:
                mediaKey(android.view.KeyEvent.KEYCODE_MEDIA_PREVIOUS);
                break;
            case GestureMapping.ACT_SWIPE_UP:
                swipe("up", 0f, -1f);
                break;
            case GestureMapping.ACT_SWIPE_DOWN:
                swipe("down", 0f, 1f);
                break;
            case GestureMapping.ACT_SWIPE_LEFT:
                swipe("left", -1f, 0f);
                break;
            case GestureMapping.ACT_SWIPE_RIGHT:
                swipe("right", 1f, 0f);
                break;
            default:
                Log.w(TAG, "unknown mapped action " + action);
        }
    }

    private void global(String name, int code) {
        try {
            final boolean ok = performGlobalAction(code);
            Log.i(TAG, "action " + name + " ok=" + ok);
        } catch (RuntimeException e) {
            Log.w(TAG, "action " + name + " failed: " + e);
        }
    }

    private void changeVolume(boolean up) {
        android.media.AudioManager am =
                (android.media.AudioManager) getSystemService(AUDIO_SERVICE);
        if (am == null) return;
        try {
            am.adjustStreamVolume(android.media.AudioManager.STREAM_MUSIC,
                    up ? android.media.AudioManager.ADJUST_RAISE
                       : android.media.AudioManager.ADJUST_LOWER,
                    android.media.AudioManager.FLAG_SHOW_UI);
            Log.i(TAG, "action volume_" + (up ? "up" : "down") + " ok");
        } catch (RuntimeException e) {
            Log.w(TAG, "action volume failed: " + e);
        }
    }

    private void mediaKey(int keyCode) {
        android.media.AudioManager am =
                (android.media.AudioManager) getSystemService(AUDIO_SERVICE);
        if (am == null) return;
        try {
            am.dispatchMediaKeyEvent(new android.view.KeyEvent(
                    android.view.KeyEvent.ACTION_DOWN, keyCode));
            am.dispatchMediaKeyEvent(new android.view.KeyEvent(
                    android.view.KeyEvent.ACTION_UP, keyCode));
            Log.i(TAG, "action media_key " + keyCode + " dispatched");
        } catch (RuntimeException e) {
            Log.w(TAG, "action media_key failed: " + e);
        }
    }

    private void swipe(String name, float dxSign, float dySign) {
        refreshBounds();
        final float w = maxX + 2f;
        final float h = maxY + 2f;
        final float cx = w * 0.5f;
        final float cy = h * 0.5f;
        final float dx = dxSign * w * 0.55f * 0.5f;
        final float dy = dySign * h * 0.55f * 0.5f;
        Path path = new Path();
        path.moveTo(cx - dx, cy - dy);
        path.lineTo(cx + dx, cy + dy);
        GestureDescription.StrokeDescription stroke =
                new GestureDescription.StrokeDescription(path, 0, 260);
        GestureDescription gesture = new GestureDescription.Builder().addStroke(stroke).build();
        try {
            boolean ok = dispatchGesture(gesture, new GestureResultCallback() {
                @Override
                public void onCompleted(GestureDescription g) {
                    Log.i(TAG, "action swipe_" + name + " completed");
                }

                @Override
                public void onCancelled(GestureDescription g) {
                    Log.w(TAG, "action swipe_" + name + " cancelled");
                }
            }, main);
            Log.i(TAG, "action swipe_" + name + " dispatched ok=" + ok);
        } catch (RuntimeException e) {
            Log.w(TAG, "action swipe_" + name + " failed: " + e);
        }
    }

    private void doTap(float x, float y) {
        Path path = new Path();
        path.moveTo(x, y);
        GestureDescription.StrokeDescription stroke =
                new GestureDescription.StrokeDescription(path, 0, 60);
        GestureDescription gesture = new GestureDescription.Builder().addStroke(stroke).build();
        final long dispatchNs = System.nanoTime();
        boolean ok = dispatchGesture(gesture, new GestureResultCallback() {
            @Override
            public void onCompleted(GestureDescription gestureDescription) {
                final double ms = (System.nanoTime() - dispatchNs) / 1.0e6;
                HandTrackingService.recordTapCompleted(ms);
                Log.i(TAG, String.format(java.util.Locale.ROOT,
                        "tap completed latency_ms=%.1f", ms));
            }

            @Override
            public void onCancelled(GestureDescription gestureDescription) {
                Log.w(TAG, "tap cancelled");
            }
        }, main);
        if (!ok) {
            Log.w(TAG, "tap dispatchGesture returned false");
        }
    }

    private void doDragStart(float x, float y) {
        if (dragging) doCancel();
        dragging = true;
        continueLogged = false;
        lastX = x;
        lastY = y;
        targetX = x;
        targetY = y;
        Path path = new Path();
        path.moveTo(x, y);
        GestureDescription.StrokeDescription stroke =
                new GestureDescription.StrokeDescription(path, 0, DRAG_STROKE_MS, true);
        if (dispatchStroke(stroke)) {
            activeStroke = stroke;
            Log.i(TAG, "drag start at " + x + "," + y);
            main.postDelayed(dragTick, DRAG_TICK_MS);
        } else {
            dragging = false;
            activeStroke = null;
        }
    }

    private final Runnable dragTick = new Runnable() {
        @Override
        public void run() {
            if (!dragging || activeStroke == null) return;
            float nx = targetX;
            float ny = targetY;
            Path path = new Path();
            path.moveTo(lastX, lastY);
            if (nx != lastX || ny != lastY) {
                path.lineTo(nx, ny);
            } else {
                // A continued stroke needs a non-empty path; nudge by 0.01 px.
                path.lineTo(lastX + 0.01f, lastY);
            }
            try {
                GestureDescription.StrokeDescription next =
                        activeStroke.continueStroke(path, 0, DRAG_STROKE_MS, true);
                if (dispatchStroke(next)) {
                    activeStroke = next;
                    lastX = nx;
                    lastY = ny;
                    if (!continueLogged) {
                        continueLogged = true;
                        Log.i(TAG, "drag continueStroke accepted");
                    }
                } else {
                    Log.w(TAG, "drag continue dispatch failed");
                    dragging = false;
                    activeStroke = null;
                    return;
                }
            } catch (RuntimeException e) {
                Log.w(TAG, "continueStroke failed: " + e);
                dragging = false;
                activeStroke = null;
                return;
            }
            main.postDelayed(this, DRAG_TICK_MS);
        }
    };

    private void doDragEnd(float x, float y) {
        main.removeCallbacks(dragTick);
        if (!dragging) {
            activeStroke = null;
            return;
        }
        dragging = false;
        if (activeStroke == null) return;
        Path path = new Path();
        path.moveTo(lastX, lastY);
        if (x != lastX || y != lastY) {
            path.lineTo(x, y);
        } else {
            path.lineTo(lastX + 0.01f, lastY);
        }
        try {
            GestureDescription.StrokeDescription next =
                    activeStroke.continueStroke(path, 0, 40, false);
            dispatchStroke(next);
            Log.i(TAG, "drag end at " + x + "," + y);
        } catch (RuntimeException e) {
            Log.w(TAG, "drag end continueStroke failed: " + e);
        }
        activeStroke = null;
        lastX = x;
        lastY = y;
    }

    private void doCancel() {
        main.removeCallbacks(dragTick);
        if (dragging && activeStroke != null) {
            Path path = new Path();
            path.moveTo(lastX, lastY);
            path.lineTo(lastX + 0.01f, lastY);
            try {
                GestureDescription.StrokeDescription next =
                        activeStroke.continueStroke(path, 0, 20, false);
                dispatchStroke(next);
            } catch (RuntimeException e) {
                Log.w(TAG, "cancel continueStroke failed: " + e);
            }
        }
        dragging = false;
        activeStroke = null;
    }

    private boolean dispatchStroke(GestureDescription.StrokeDescription stroke) {
        GestureDescription gesture = new GestureDescription.Builder().addStroke(stroke).build();
        return dispatchGesture(gesture, new GestureResultCallback() {
            @Override
            public void onCompleted(GestureDescription gestureDescription) {
            }

            @Override
            public void onCancelled(GestureDescription gestureDescription) {
                // Expected on every continueStroke: dispatching the continued
                // stroke replaces the previous gesture and cancels its callback.
            }
        }, main);
    }
}
