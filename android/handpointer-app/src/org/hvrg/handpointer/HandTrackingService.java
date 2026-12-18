package org.hvrg.handpointer;

import android.Manifest;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbManager;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.WindowManager;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.util.ArrayDeque;
import java.util.Locale;

/**
 * Foreground service that ties the four pieces together:
 *   UVC reader thread -> latest-frame slot -> JNI inference thread ->
 *   CursorMapper -> overlay + AccessibilityService gestures.
 */
public class HandTrackingService extends Service {
    public static final String TAG = "HPHandService";

    // Lightweight timing instrumentation (host-side stages). Logged every 5 s
    // as "timing ..." when samples exist; reset on service start.
    static final TimingStats T_WAIT = new TimingStats();
    static final TimingStats T_INFER = new TimingStats();
    static final TimingStats T_RECV2RESULT = new TimingStats();
    static final TimingStats T_RESULT2MAIN = new TimingStats();
    static final TimingStats T_RECV2DRAW = new TimingStats();
    static final TimingStats T_INTERVAL = new TimingStats();
    static final TimingStats T_TAP = new TimingStats();

    static void recordDraw(long recvNs) {
        if (recvNs > 0) T_RECV2DRAW.add((System.nanoTime() - recvNs) / 1.0e6);
    }

    static void recordTapCompleted(double ms) {
        T_TAP.add(ms);
    }

    private static void resetTiming() {
        T_WAIT.summaryAndReset("wait");
        T_INFER.summaryAndReset("infer");
        T_RECV2RESULT.summaryAndReset("recv2result");
        T_RESULT2MAIN.summaryAndReset("result2main");
        T_RECV2DRAW.summaryAndReset("recv2draw");
        T_INTERVAL.summaryAndReset("interval");
        T_TAP.summaryAndReset("tap");
    }
    public static final String ACTION_STOP = "org.hvrg.handpointer.STOP";
    public static final String PREFS = "hand_pointer";
    public static final String PREF_FOV = "horizontalFovDeg";
    private static final String CHANNEL = "hand_pointer";
    private static final int NOTIF_ID = 1001;
    private static final String MODEL_ASSET = "hand_landmarker.task";
    private static final String CALIB_ASSET = "calibration.bin";

    // Status read by MainActivity (same process).
    public static volatile boolean running;
    public static volatile String status = "未启动";
    public static volatile String error = "";
    public static volatile boolean tracked;
    public static volatile boolean pinched;
    public static volatile boolean dragging;
    public static volatile boolean selfCheckDone;
    public static volatile int gestureStable = -1;
    public static volatile int selfCheckCode;
    public static volatile int leftMode;
    public static volatile int rightMode;
    public static volatile long acceptedTotal;
    public static volatile long processedTotal;
    public static volatile long droppedFrames;
    public static volatile float inferHz;
    public static volatile float cursorX;
    public static volatile float cursorY;
    public static volatile float gapMm;
    public static volatile String calibrationSource = "未加载";

    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final Object frameLock = new Object();
    /** Ensures the HID calibration read finishes before UVC claims interface 1. */
    private final Object uvcGate = new Object();
    private boolean calibrationResolved;
    private final ArrayDeque<byte[]> freeFrames = new ArrayDeque<>();
    private byte[] pendingFrame;
    private long pendingRecvNs;
    private long lastOfferNs;
    private CursorOverlay overlay;
    private CursorMapper mapper;
    private SharedPreferences prefs;
    private UsbManager usbManager;
    private WindowManager windowManager;
    private final DisplayMetrics realMetrics = new DisplayMetrics();
    private UsbDevice device;
    private volatile UvcCamera camera;
    private Thread readerThread;
    private Thread inferThread;
    private volatile boolean stopRequested;
    private volatile boolean debugMark;
    private float fovDeg = CursorMapper.DEFAULT_FOV_DEG;
    private int dragThresholdPx = 48;

    // Gesture state machine (inference thread only).
    private boolean pressActive;
    private boolean dragStarted;
    private float pressX;
    private float pressY;

    // User-mapped pure-gesture shortcuts (scheme A). Each gesture held for
    // SHORTCUT_HOLD_NS fires its mapped action once until the gesture changes.
    private static final long SHORTCUT_HOLD_NS = 450_000_000L;
    private final int[] gestureActions = new int[8];
    private int holdGesture = -1;
    private long holdStartNs;
    private boolean holdFired;

    private final SharedPreferences.OnSharedPreferenceChangeListener prefListener =
            new SharedPreferences.OnSharedPreferenceChangeListener() {
                @Override
                public void onSharedPreferenceChanged(SharedPreferences sharedPreferences, String key) {
                    if (PREF_FOV.equals(key)) {
                        fovDeg = CursorMapper.migrateStoredFov(
                                sharedPreferences.getFloat(PREF_FOV, CursorMapper.DEFAULT_FOV_DEG));
                    } else if (key != null && key.startsWith("gesture_action_")) {
                        loadGestureActions();
                    }
                }
            };

    @Override
    public void onCreate() {
        super.onCreate();
        usbManager = (UsbManager) getSystemService(Context.USB_SERVICE);
        windowManager = (WindowManager) getSystemService(Context.WINDOW_SERVICE);
        overlay = new CursorOverlay(this);
        mapper = new CursorMapper();
        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        fovDeg = CursorMapper.migrateStoredFov(
                prefs.getFloat(PREF_FOV, CursorMapper.DEFAULT_FOV_DEG));
        loadGestureActions();
        dragThresholdPx = (int) (16f * getResources().getDisplayMetrics().density);
        createChannel();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && ACTION_STOP.equals(intent.getAction())) {
            stopTracking();
            stopSelf();
            return START_NOT_STICKY;
        }
        if (intent != null && "org.hvrg.handpointer.DEBUG_MARK".equals(intent.getAction())) {
            if ((getApplicationInfo().flags & android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
                debugMark = true;
                Log.i(TAG, "debug mark enabled");
            }
            return START_NOT_STICKY;
        }
        if (intent != null && "org.hvrg.handpointer.DEBUG_CALIB".equals(intent.getAction())) {
            if ((getApplicationInfo().flags & android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
                final UsbManager um = usbManager;
                final UsbDevice dev = findDevice();
                new Thread(new Runnable() {
                    @Override
                    public void run() {
                        try {
                            LocatorCalibration.Result r = LocatorCalibration.read(um, dev);
                            Log.i(TAG, "debug calib: bytes=" + r.data.length + " chunks=" + r.chunkCount
                                    + " dialect=" + r.dialectName() + " deviceHash=" + r.hashHex());
                        } catch (Throwable t) {
                            Log.e(TAG, "debug calib failed", t);
                        }
                    }
                }, "hp-debug-calib").start();
            }
            return START_NOT_STICKY;
        }
        if (intent != null && "org.hvrg.handpointer.DEBUG_ACTION".equals(intent.getAction())) {
            if ((getApplicationInfo().flags & android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
                final int action = intent.getIntExtra("action", 0);
                HandAccessibilityService svc = HandAccessibilityService.get();
                Log.i(TAG, "debug action " + action + " svc=" + (svc != null));
                if (svc != null) svc.performMappedAction(action);
            }
            return START_NOT_STICKY;
        }
        if (intent != null && "org.hvrg.handpointer.DEBUG_ACTION".equals(intent.getAction())) {
            if ((getApplicationInfo().flags & android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
                final int action = intent.getIntExtra("action", 0);
                HandAccessibilityService svc = HandAccessibilityService.get();
                Log.i(TAG, "debug action " + action + " svc=" + (svc != null));
                if (svc != null) svc.performMappedAction(action);
            }
            return START_NOT_STICKY;
        }
        if (intent != null && "org.hvrg.handpointer.DEBUG_DRAG".equals(intent.getAction())) {
            // Debug-only path to exercise AccessibilityService.dispatchGesture drag
            // on devices without a hand in front of the glasses.
            if ((getApplicationInfo().flags & android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
                runDebugDrag();
            }
            return START_NOT_STICKY;
        }
        startForegroundCompat(buildNotification("正在启动手势光标…"));
        startTracking();
        return START_NOT_STICKY;
    }

    private void runDebugDrag() {
        final HandAccessibilityService service = HandAccessibilityService.get();
        if (service == null) {
            Log.e(TAG, "debug drag: accessibility service not bound");
            return;
        }
        new Thread(new Runnable() {
            @Override
            public void run() {
                float x0 = 500f;
                float y0 = 1700f;
                Log.i(TAG, "debug drag start");
                service.dragStart(x0, y0);
                for (int i = 1; i <= 20; i++) {
                    float t = i / 20f;
                    service.dragMove(x0 + 500f * t, y0 - 600f * t);
                    try {
                        Thread.sleep(40);
                    } catch (InterruptedException e) {
                        break;
                    }
                }
                service.dragEnd(x0 + 500f, y0 - 600f);
                Log.i(TAG, "debug drag end");
            }
        }, "hp-debug-drag").start();
    }

    @Override
    public void onDestroy() {
        stopTracking();
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    private void createChannel() {
        NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        if (nm != null && nm.getNotificationChannel(CHANNEL) == null) {
            NotificationChannel channel = new NotificationChannel(
                    CHANNEL, "手势光标", NotificationManager.IMPORTANCE_LOW);
            channel.setDescription("华为 VR Glass 手势追踪前台服务");
            nm.createNotificationChannel(channel);
        }
    }

    private Notification buildNotification(String text) {
        Intent open = new Intent(this, MainActivity.class);
        PendingIntent pi = PendingIntent.getActivity(this, 0, open,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        return new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.ic_cursor)
                .setContentTitle("手势光标")
                .setContentText(text)
                .setContentIntent(pi)
                .setOngoing(true)
                .build();
    }

    private void updateNotification(String text) {
        NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        if (nm != null) nm.notify(NOTIF_ID, buildNotification(text));
    }

    private void startForegroundCompat(Notification notification) {
        if (Build.VERSION.SDK_INT >= 29) {
            startForeground(NOTIF_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA);
        } else {
            startForeground(NOTIF_ID, notification);
        }
    }

    /** Keep the mapper's screen size in sync with display rotation (portrait/landscape). */
    private void syncScreenSize() {
        WindowManager wm = windowManager;
        if (wm == null) return;
        android.view.Display display = wm.getDefaultDisplay();
        if (display == null) return;
        display.getRealMetrics(realMetrics);
        if (realMetrics.widthPixels > 0 && realMetrics.heightPixels > 0) {
            mapper.screenW = realMetrics.widthPixels;
            mapper.screenH = realMetrics.heightPixels;
        }
    }

    private void startTracking() {
        if (running) return;
        stopRequested = false;
        error = "";
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            fail("缺少相机权限（请回 app 点「相机权限」）");
            return;
        }
        if (usbManager == null) {
            fail("UsbManager 不可用");
            return;
        }
        device = findDevice();
        if (device == null) {
            fail("未找到华为 VR Glass 相机 (12d1:3a09)，请检查 USB 连接");
            return;
        }
        if (!usbManager.hasPermission(device)) {
            fail("USB 未授权：请回 app 点「连接眼镜」授权");
            return;
        }

        WindowManager wm = (WindowManager) getSystemService(Context.WINDOW_SERVICE);
        if (wm != null) {
            DisplayMetrics dm = new DisplayMetrics();
            wm.getDefaultDisplay().getRealMetrics(dm);
            mapper.screenW = dm.widthPixels;
            mapper.screenH = dm.heightPixels;
        }
        mapper.horizontalFovDeg = fovDeg;
        mapper.reset();
        synchronized (frameLock) {
            pendingFrame = null;
            freeFrames.clear();
        }
        droppedFrames = 0;
        acceptedTotal = 0;
        processedTotal = 0;
        inferHz = 0;
        tracked = false;
        pinched = false;
        dragging = false;
        gestureStable = -1;
        selfCheckCode = 0;
        selfCheckDone = false;
        pressActive = false;
        dragStarted = false;

        synchronized (uvcGate) {
            calibrationResolved = false;
        }
        resetTiming();
        lastOfferNs = 0;
        loadGestureActions();
        holdGesture = -1;
        holdStartNs = 0;
        holdFired = false;
        prefs.registerOnSharedPreferenceChangeListener(prefListener);
        running = true;
        status = "启动中（加载模型约需数秒）…";
        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                overlay.show();
            }
        });
        updateNotification("正在启动…");

        readerThread = new Thread(this::readerLoop, "hp-uvc");
        inferThread = new Thread(this::inferLoop, "hp-infer");
        readerThread.start();
        inferThread.start();
    }

    private UsbDevice findDevice() {
        if (usbManager == null) return null;
        for (UsbDevice d : usbManager.getDeviceList().values()) {
            if (d.getVendorId() == UvcCamera.VID && d.getProductId() == UvcCamera.PID) {
                return d;
            }
        }
        return null;
    }

    private void readerLoop() {
        // Requeueing bulk URBs promptly is what keeps the camera FIFO from
        // overrunning; give the reader thread priority over inference/UI.
        android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_AUDIO);
        UvcCamera cam = null;
        try {
            // HID locator (interface 2) must be read and released before UVC
            // claims interface 1; opening UVC first makes the HID read time out
            // and the camera stop streaming.
            synchronized (uvcGate) {
                long deadline = android.os.SystemClock.elapsedRealtime() + 8000;
                while (!calibrationResolved && running && !stopRequested) {
                    long left = deadline - android.os.SystemClock.elapsedRealtime();
                    if (left <= 0) break;
                    try {
                        uvcGate.wait(left);
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                        break;
                    }
                }
            }
            if (!running || stopRequested) return;
            cam = UvcCamera.open(usbManager, device);
            if (cam == null) {
                if (!stopRequested) fail("UVC 打开失败（眼镜相机被占用或未授权）");
                return;
            }
            camera = cam;
            if (stopRequested) return;
            cam.run(new UvcCamera.FrameSink() {
                @Override
                public void onFrame(byte[] frame) {
                    offerFrame(frame);
                }
            });
        } catch (Throwable t) {
            Log.e(TAG, "reader threw", t);
            if (!stopRequested) fail("UVC 异常: " + t);
        } finally {
            camera = null;
            if (cam != null) cam.release();
            if (!stopRequested && running) {
                fail("UVC 读线程意外结束");
            }
        }
    }

    private void offerFrame(byte[] frame) {
        final long recvNs = System.nanoTime();
        if (lastOfferNs > 0 && recvNs > lastOfferNs) {
            T_INTERVAL.add((recvNs - lastOfferNs) / 1.0e6);
        }
        lastOfferNs = recvNs;
        byte[] buffer;
        synchronized (frameLock) {
            if (!running) return;
            buffer = freeFrames.poll();
        }
        if (buffer == null) buffer = new byte[UvcCamera.EXPECTED_FRAME];
        System.arraycopy(frame, 0, buffer, 0, UvcCamera.EXPECTED_FRAME);
        synchronized (frameLock) {
            if (pendingFrame != null) {
                freeFrames.add(pendingFrame);
                droppedFrames++;
            }
            pendingFrame = buffer;
            pendingRecvNs = recvNs;
            frameLock.notifyAll();
        }
    }

    private void inferLoop() {
        long handle = 0;
        try {
            File model = copyAsset(MODEL_ASSET);
            File calib = resolveCalibration();
            synchronized (uvcGate) {
                calibrationResolved = true;
                uvcGate.notifyAll();
            }
            if (model == null || calib == null) {
                fail("assets/标定 不可用");
                return;
            }
            handle = NativeBridge.nativeCreate(model.getAbsolutePath(), calib.getAbsolutePath());
            if (handle == 0) {
                fail("原生管线初始化失败（模型/标定/MediaPipe）");
                return;
            }
            Log.i(TAG, "native pipeline created");
            if (stopRequested) return;
            status = "运行中";
            updateNotification("运行中 · 捏合点击 / 捏合拖动");

            float[] out = new float[NativeBridge.OUT_SIZE];
            long hzStart = SystemClock.elapsedRealtime();
            int hzCount = 0;
            long lastNotify = 0;
            long lastTiming = 0;

            while (running) {
                byte[] frame;
                long recvNs;
                synchronized (frameLock) {
                    while (running && pendingFrame == null) {
                        frameLock.wait(100);
                    }
                    if (!running) break;
                    frame = pendingFrame;
                    pendingFrame = null;
                    recvNs = pendingRecvNs;
                }
                final long takeNs = System.nanoTime();
                if (recvNs > 0 && takeNs >= recvNs) {
                    T_WAIT.add((takeNs - recvNs) / 1.0e6);
                }
                int rc = NativeBridge.nativeProcess(handle, frame, out);
                final long doneNs = System.nanoTime();
                T_INFER.add((doneNs - takeNs) / 1.0e6);
                if (recvNs > 0 && doneNs >= recvNs) {
                    T_RECV2RESULT.add((doneNs - recvNs) / 1.0e6);
                }
                synchronized (frameLock) {
                    if (freeFrames.size() < 4) freeFrames.add(frame);
                }
                if (rc < 0) continue;

                long nowNs = System.nanoTime();
                boolean trackedNow = out[NativeBridge.OUT_TRACKED] > 0.5f;
                boolean pressed = out[NativeBridge.OUT_PRESSED] > 0.5f;
                boolean released = out[NativeBridge.OUT_RELEASED] > 0.5f;
                boolean pinchedNow = out[NativeBridge.OUT_PINCHED] > 0.5f;
                float px = out[NativeBridge.OUT_PALM_X];
                float py = out[NativeBridge.OUT_PALM_Y];
                float pz = out[NativeBridge.OUT_PALM_Z];

                syncScreenSize();
                mapper.horizontalFovDeg = fovDeg;
                mapper.update(trackedNow, px, py, pz, pinchedNow, nowNs);
                final float cx = mapper.x;
                final float cy = mapper.y;
                final boolean cValid = mapper.valid;
                final boolean cHas = mapper.hasCursor;
                final boolean cPinched = pinchedNow;

                boolean dragNow = handleGesture(cValid, cx, cy, mapper.liveX, mapper.liveY,
                        mapper.liveValid, pressed, released, pinchedNow);
                final boolean dragShown = dragNow;
                handlePureGestures((int) out[NativeBridge.OUT_GESTURE_STABLE], cValid,
                        pinchedNow, pressed, released, dragNow, nowNs);

                tracked = cValid;
                pinched = pinchedNow;
                dragging = dragNow;
                cursorX = cx;
                cursorY = cy;
                gestureStable = (int) out[NativeBridge.OUT_GESTURE_STABLE];
                gapMm = out[NativeBridge.OUT_GAP_MM];
                acceptedTotal = (long) out[NativeBridge.OUT_ACCEPTED];
                processedTotal = (long) out[NativeBridge.OUT_PROCESSED];
                selfCheckCode = (int) out[NativeBridge.OUT_SELF_CHECK];
                leftMode = (int) out[NativeBridge.OUT_LEFT_MODE];
                rightMode = (int) out[NativeBridge.OUT_RIGHT_MODE];
                selfCheckDone = selfCheckCode >= 2;

                final boolean mark = debugMark;
                final long frameRecvNs = recvNs;
                final long resultDoneNs = doneNs;
                mainHandler.post(new Runnable() {
                    @Override
                    public void run() {
                        final long runNs = System.nanoTime();
                        if (resultDoneNs > 0 && runNs >= resultDoneNs) {
                            T_RESULT2MAIN.add((runNs - resultDoneNs) / 1.0e6);
                        }
                        overlay.setStamp(frameRecvNs);
                        if (mark) {
                            // Debug-only marker to check overlay visibility without a hand.
                            syncScreenSize();
                            overlay.update(mapper.screenW * 0.5f, mapper.screenH * 0.5f,
                                    true, true, false, false);
                        } else {
                            overlay.update(cx, cy, cHas, cValid, cPinched, dragShown);
                        }
                    }
                });
                if (pressed && cHas) {
                    mainHandler.post(new Runnable() {
                        @Override
                        public void run() {
                            overlay.ripple(cx, cy);
                        }
                    });
                }

                hzCount++;
                long nowMs = SystemClock.elapsedRealtime();
                if (nowMs - hzStart >= 1000) {
                    inferHz = hzCount * 1000f / (nowMs - hzStart);
                    hzCount = 0;
                    hzStart = nowMs;
                    if (nowMs - lastNotify >= 3000) {
                        lastNotify = nowMs;
                        Log.i(TAG, String.format(Locale.ROOT,
                                "tracked=%b pinched=%b hz=%.1f accepted=%d processed=%d dropped=%d",
                                cValid, cPinched, inferHz, acceptedTotal, processedTotal, droppedFrames));
                    }
                }
                if (lastTiming == 0) lastTiming = nowMs;
                if (nowMs - lastTiming >= 5000) {
                    lastTiming = nowMs;
                    StringBuilder sb = new StringBuilder("timing");
                    String[] names = {"wait", "infer", "recv2result", "result2main",
                            "recv2draw", "interval", "tap"};
                    TimingStats[] stats = {T_WAIT, T_INFER, T_RECV2RESULT, T_RESULT2MAIN,
                            T_RECV2DRAW, T_INTERVAL, T_TAP};
                    for (int k = 0; k < names.length; k++) {
                        String part = stats[k].summaryAndReset(names[k]);
                        if (part != null) sb.append(' ').append(part);
                    }
                    Log.i(TAG, sb.toString());
                }
            }
        } catch (Throwable t) {
            Log.e(TAG, "infer threw", t);
            if (!stopRequested) fail("推理异常: " + t);
        } finally {
            synchronized (uvcGate) {
                calibrationResolved = true;
                uvcGate.notifyAll();
            }
            if (handle != 0) NativeBridge.nativeDestroy(handle);
            if (!stopRequested && running) {
                fail("推理线程退出");
            }
        }
    }

    private void loadGestureActions() {
        for (int g = 0; g < gestureActions.length; g++) {
            gestureActions[g] = GestureMapping.actionFor(prefs, g);
        }
    }

    /** Scheme A pure-gesture shortcuts driven by the user's gesture->action map. */
    private void handlePureGestures(int gesture, boolean valid, boolean pinched,
                                    boolean pressed, boolean released, boolean dragging,
                                    long nowNs) {
        if (gesture < 0 || gesture >= gestureActions.length) gesture = 0;
        if (gesture != holdGesture) {
            holdGesture = gesture;
            holdStartNs = nowNs;
            holdFired = false;
        }
        final int action = gestureActions[gesture];
        final boolean blocked = !valid || pinched || pressed || released || dragging;
        if (gesture == GestureMapping.G_NONE || action == GestureMapping.ACT_NONE || blocked) {
            return;
        }
        if (!holdFired && nowNs - holdStartNs >= SHORTCUT_HOLD_NS) {
            holdFired = true;
            Log.i(TAG, "pure gesture " + GestureMapping.gestureLogName(gesture)
                    + " -> " + GestureMapping.actionLabel(action));
            HandAccessibilityService svc = HandAccessibilityService.get();
            if (svc != null) {
                svc.performMappedAction(action);
            } else {
                Log.w(TAG, "pure gesture: accessibility service not bound");
            }
        }
    }

    /**
     * Returns whether a drag is currently active. Runs on the inference thread.
     *
     * The displayed cursor is latched while pinched (so a click lands where it
     * was aimed), so drag detection and drag motion use the unlatched live
     * position instead.
     */
    private boolean handleGesture(boolean valid, float x, float y,
                                  float liveX, float liveY, boolean liveValid,
                                  boolean pressed, boolean released, boolean pinchedNow) {
        if (pressed && valid) {
            pressActive = true;
            dragStarted = false;
            pressX = x;
            pressY = y;
            mapper.setFollowLive(false);
        }
        if (pressActive && pinchedNow && liveValid) {
            float dx = liveX - pressX;
            float dy = liveY - pressY;
            float dist = (float) Math.hypot(dx, dy);
            HandAccessibilityService service = HandAccessibilityService.get();
            if (!dragStarted && dist > dragThresholdPx) {
                dragStarted = true;
                mapper.setFollowLive(true);
                if (service != null) {
                    service.dragStart(pressX, pressY);
                    service.dragMove(liveX, liveY);
                }
            } else if (dragStarted) {
                if (service != null) service.dragMove(liveX, liveY);
            }
        }
        if (released && pressActive) {
            HandAccessibilityService service = HandAccessibilityService.get();
            float ex = liveValid ? liveX : x;
            float ey = liveValid ? liveY : y;
            if (dragStarted) {
                if (service != null) service.dragEnd(ex, ey);
            } else if (valid) {
                if (service != null) service.tap(pressX, pressY);
            }
            pressActive = false;
            dragStarted = false;
            mapper.setFollowLive(false);
        }
        return dragStarted;
    }

    /**
     * P1-7: try the attached glasses' own factory calibration over HID first,
     * validate it with the native parser, and only fall back to the bundled
     * test-unit calibration if the locator does not answer or is invalid.
     */
    private File resolveCalibration() {
        String fallbackReason = "USB 未授权";
        UsbDevice dev = device;
        if (usbManager != null && dev != null && usbManager.hasPermission(dev)) {
            try {
                status = "读取眼镜出厂标定…";
                LocatorCalibration.Result result = LocatorCalibration.read(usbManager, dev);
                if (result != null && result.data.length > 0) {
                    File hidFile = new File(getFilesDir(), "calibration_hid.bin");
                    try (FileOutputStream out = new FileOutputStream(hidFile)) {
                        out.write(result.data);
                    }
                    float baseline = NativeBridge.nativeValidateCalibration(hidFile.getAbsolutePath());
                    if (baseline > 0f) {
                        calibrationSource = String.format(Locale.ROOT,
                                "眼镜 HID 出厂标定（%d B / %d 块 / %s / 基线 %.5f m）",
                                result.data.length, result.chunkCount, result.dialectName(), baseline);
                        Log.i(TAG, "calibration source=HID bytes=" + result.data.length
                                + " chunks=" + result.chunkCount
                                + " dialect=" + result.dialectName()
                                + " deviceHash=" + result.hashHex()
                                + " baseline=" + baseline);
                        return hidFile;
                    }
                    fallbackReason = String.format(Locale.ROOT, "HID 标定校验失败(%.1f)", baseline);
                } else {
                    fallbackReason = "HID 未返回标定";
                }
            } catch (Throwable t) {
                fallbackReason = "HID 读取异常: " + t;
            }
            Log.w(TAG, "HID locator calibration unavailable (" + fallbackReason + "); fallback to bundled asset");
        }
        File assetFile = copyAsset(CALIB_ASSET);
        if (assetFile != null) {
            float baseline = NativeBridge.nativeValidateCalibration(assetFile.getAbsolutePath());
            calibrationSource = String.format(Locale.ROOT,
                    "APK 内置测试眼镜标定（回退：%s；基线 %.5f m）", fallbackReason, baseline);
            Log.w(TAG, "calibration source=asset " + calibrationSource);
        } else {
            calibrationSource = "标定加载失败（" + fallbackReason + "）";
        }
        return assetFile;
    }

    private File copyAsset(String name) {
        File target = new File(getFilesDir(), name);
        if (target.exists() && target.length() > 0) return target;
        try (InputStream in = getAssets().open(name);
             FileOutputStream out = new FileOutputStream(target)) {
            byte[] buffer = new byte[1 << 16];
            int n;
            while ((n = in.read(buffer)) > 0) {
                out.write(buffer, 0, n);
            }
            Log.i(TAG, "copied asset " + name + " -> " + target.length() + " bytes");
            return target;
        } catch (Throwable t) {
            Log.e(TAG, "copyAsset " + name + " failed", t);
            return null;
        }
    }

    private void fail(String message) {
        error = message;
        status = "错误: " + message;
        Log.e(TAG, "FAIL: " + message);
        if (!stopRequested) {
            stopRequested = true;
            mainHandler.post(new Runnable() {
                @Override
                public void run() {
                    stopTracking();
                    stopSelf();
                }
            });
        }
    }

    private void stopTracking() {
        if (!running && readerThread == null && inferThread == null) {
            mainHandler.post(new Runnable() {
                @Override
                public void run() {
                    overlay.hide();
                }
            });
            return;
        }
        stopRequested = true;
        running = false;
        synchronized (uvcGate) {
            calibrationResolved = true;
            uvcGate.notifyAll();
        }
        UvcCamera cam = camera;
        if (cam != null) cam.stop();
        synchronized (frameLock) {
            frameLock.notifyAll();
        }
        HandAccessibilityService service = HandAccessibilityService.get();
        if (service != null) service.cancelDrag();
        try {
            prefs.unregisterOnSharedPreferenceChangeListener(prefListener);
        } catch (RuntimeException ignored) {
        }
        joinQuietly(readerThread, 800);
        joinQuietly(inferThread, 1200);
        readerThread = null;
        inferThread = null;
        camera = null;
        pressActive = false;
        dragStarted = false;
        tracked = false;
        pinched = false;
        dragging = false;
        mainHandler.post(new Runnable() {
            @Override
            public void run() {
                overlay.hide();
            }
        });
        status = error.isEmpty() ? "已停止" : status;
        if (Build.VERSION.SDK_INT >= 24) {
            stopForeground(STOP_FOREGROUND_REMOVE);
        } else {
            stopForeground(true);
        }
    }

    private static void joinQuietly(Thread thread, long timeoutMs) {
        if (thread == null) return;
        try {
            thread.join(timeoutMs);
        } catch (InterruptedException ignored) {
            Thread.currentThread().interrupt();
        }
    }
}
