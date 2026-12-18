package org.hvrg.handpointer;

import android.Manifest;
import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;

import java.util.Locale;

public class MainActivity extends Activity {
    static final String ACTION_USB_PERM = "org.hvrg.handpointer.USB_PERM";
    static final int REQ_CAMERA = 1;
    static final float MIN_SENSITIVITY = 0.47f;
    static final float MAX_SENSITIVITY = 4.5f;

    final Handler main = new Handler(Looper.getMainLooper());
    UsbManager usbManager;
    TextView statusText;
    TextView sensLabel;
    SeekBar sensBar;
    Button startButton;
    SharedPreferences prefs;
    boolean startAfterGrant;
    boolean usbPermissionRequested;
    final Spinner[] gestureSpinners = new Spinner[GestureMapping.ASSIGNABLE_GESTURES.length];
    boolean mappingReady;

    final BroadcastReceiver usbReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            String action = intent.getAction();
            if (ACTION_USB_PERM.equals(action)) {
                boolean granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false);
                usbPermissionRequested = false;
                toast(granted ? "USB 已授权" : "USB 授权被拒绝");
                if (granted && startAfterGrant) {
                    startAfterGrant = false;
                    startTracking();
                }
            }
            refreshStatus();
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        usbManager = (UsbManager) getSystemService(Context.USB_SERVICE);
        prefs = getSharedPreferences(HandTrackingService.PREFS, MODE_PRIVATE);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        setContentView(buildUi());
        IntentFilter filter = new IntentFilter(ACTION_USB_PERM);
        filter.addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED);
        filter.addAction(UsbManager.ACTION_USB_DEVICE_DETACHED);
        registerReceiver(usbReceiver, filter);
        main.post(statusPoller);
    }

    View buildUi() {
        float d = getResources().getDisplayMetrics().density;
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding((int) (16 * d), (int) (16 * d), (int) (16 * d), (int) (16 * d));

        TextView title = new TextView(this);
        title.setText("华为 VR Glass 手势光标");
        title.setTextSize(20);
        root.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText("UVC 取流 + 双目手势追踪 + 悬浮光标 + 点击/拖动注入\n按下面顺序授权后点「启动手势光标」");
        subtitle.setTextSize(12);
        subtitle.setPadding(0, (int) (4 * d), 0, (int) (8 * d));
        root.addView(subtitle);

        root.addView(makeButton("① 相机权限", v -> requestCamera()));
        root.addView(makeButton("② 连接眼镜（USB 授权）", v -> requestUsbPermission()));
        root.addView(makeButton("③ 悬浮窗权限", v -> openOverlaySettings()));
        root.addView(makeButton("④ 开启无障碍服务（点击/拖动）", v -> openAccessibilitySettings()));

        startButton = makeButton("▶ 启动手势光标", v -> onStartStop());
        root.addView(startButton);

        sensLabel = new TextView(this);
        sensLabel.setTextSize(13);
        sensLabel.setPadding(0, (int) (12 * d), 0, 0);
        root.addView(sensLabel);

        sensBar = new SeekBar(this);
        sensBar.setMax(Math.round((MAX_SENSITIVITY - MIN_SENSITIVITY) * 100));
        float fov = CursorMapper.migrateStoredFov(
                prefs.getFloat(HandTrackingService.PREF_FOV, CursorMapper.DEFAULT_FOV_DEG));
        float factor = CursorMapper.sensitivityFactor(fov);
        int progress = Math.round((factor - MIN_SENSITIVITY) * 100);
        sensBar.setProgress(Math.max(0, Math.min(sensBar.getMax(), progress)));
        sensBar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                float f = MIN_SENSITIVITY + progress / 100f;
                float fovDeg = CursorMapper.fovForSensitivity(f);
                prefs.edit().putFloat(HandTrackingService.PREF_FOV, fovDeg).apply();
                updateSensLabel(fovDeg);
            }

            @Override
            public void onStartTrackingTouch(SeekBar seekBar) {
            }

            @Override
            public void onStopTrackingTouch(SeekBar seekBar) {
            }
        });
        root.addView(sensBar);
        updateSensLabel(fov);

        // ---- Gesture guide + user-customisable gesture -> action map ----
        TextView guideTitle = new TextView(this);
        guideTitle.setText("手势说明");
        guideTitle.setTextSize(15);
        guideTitle.setPadding(0, (int) (16 * d), 0, 0);
        root.addView(guideTitle);

        TextView guide = new TextView(this);
        guide.setTextSize(12);
        guide.setLineSpacing(0f, 1.12f);
        guide.setPadding(0, (int) (4 * d), 0, 0);
        guide.setText("· 捏合（拇指+食指）：点击；捏住并移动：拖动（固定）\n"
                + "· 张开手掌 Open_Palm：移动光标（固定，不参与快捷动作）\n"
                + "· 握拳 Closed_Fist：默认 → Home（保持约 0.5 秒）\n"
                + "· 剪刀手 Victory：默认 → 返回（保持约 0.5 秒）\n"
                + "· 食指上指 / 拇指向上 / 拇指向下 / 六：可在下方自定义\n"
                + "可识别 7 种预设手势（21 点规则分类，不是单独手势模型；None=未识别）。\n"
                + "快捷动作需保持约 0.5 秒；捏合/按压/拖动中不触发，手势离开后复位。");
        root.addView(guide);

        TextView mapTitle = new TextView(this);
        mapTitle.setText("自定义手势 → 功能（保持约 0.5 秒触发）");
        mapTitle.setTextSize(14);
        mapTitle.setPadding(0, (int) (12 * d), 0, (int) (2 * d));
        root.addView(mapTitle);

        for (int i = 0; i < GestureMapping.ASSIGNABLE_GESTURES.length; i++) {
            final int gesture = GestureMapping.ASSIGNABLE_GESTURES[i];
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(0, (int) (4 * d), 0, 0);

            TextView label = new TextView(this);
            label.setTextSize(13);
            label.setText(GestureMapping.ASSIGNABLE_LABELS[i] + "\n"
                    + GestureMapping.ASSIGNABLE_TIPS[i]);
            row.addView(label, new LinearLayout.LayoutParams(
                    0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

            Spinner spinner = new Spinner(this);
            ArrayAdapter<String> adapter = new ArrayAdapter<>(this,
                    android.R.layout.simple_spinner_item, GestureMapping.ACTION_LABELS);
            adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
            spinner.setAdapter(adapter);
            spinner.setSelection(
                    GestureMapping.actionIndexOf(GestureMapping.actionFor(prefs, gesture)), false);
            spinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
                @Override
                public void onItemSelected(AdapterView<?> parent, View view, int position, long id) {
                    if (!mappingReady) return;
                    final int pos = Math.max(0, Math.min(position, GestureMapping.ACTION_IDS.length - 1));
                    final int action = GestureMapping.ACTION_IDS[pos];
                    if (GestureMapping.actionFor(prefs, gesture) == action) return;
                    prefs.edit().putInt(GestureMapping.key(gesture), action).apply();
                    toast(GestureMapping.gestureLogName(gesture) + " → "
                            + GestureMapping.actionLabel(action));
                }

                @Override
                public void onNothingSelected(AdapterView<?> parent) {
                }
            });
            row.addView(spinner, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT,
                    LinearLayout.LayoutParams.WRAP_CONTENT));
            root.addView(row);
            gestureSpinners[i] = spinner;
        }

        root.addView(makeButton("恢复默认手势映射（剪刀手=返回，握拳=Home）", v -> {
            GestureMapping.resetDefaults(prefs);
            mappingReady = false;
            for (int i = 0; i < GestureMapping.ASSIGNABLE_GESTURES.length; i++) {
                final int g = GestureMapping.ASSIGNABLE_GESTURES[i];
                if (gestureSpinners[i] != null) {
                    gestureSpinners[i].setSelection(
                            GestureMapping.actionIndexOf(GestureMapping.defaultAction(g)), false);
                }
            }
            mappingReady = true;
            toast("已恢复默认映射");
        }));
        mappingReady = true;

        statusText = new TextView(this);
        statusText.setTextSize(12);
        statusText.setPadding(0, (int) (12 * d), 0, 0);
        root.addView(statusText);

        ScrollView scroll = new ScrollView(this);
        scroll.addView(root);
        return scroll;
    }

    Button makeButton(String text, View.OnClickListener listener) {
        Button button = new Button(this);
        button.setText(text);
        button.setAllCaps(false);
        button.setOnClickListener(listener);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = (int) (6 * getResources().getDisplayMetrics().density);
        button.setLayoutParams(lp);
        return button;
    }

    void updateSensLabel(float fovDeg) {
        float factor = CursorMapper.sensitivityFactor(fovDeg);
        sensLabel.setText(String.format(Locale.ROOT,
                "灵敏度 ×%.2f（水平 FOV %.1f°，越大越快；默认 ×2.94 / 18°）", factor, fovDeg));
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshStatus();
    }

    @Override
    protected void onDestroy() {
        try {
            unregisterReceiver(usbReceiver);
        } catch (RuntimeException ignored) {
        }
        main.removeCallbacks(statusPoller);
        super.onDestroy();
    }

    void requestCamera() {
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.CAMERA}, REQ_CAMERA);
        } else {
            toast("相机权限已授权");
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        boolean ok = grantResults.length > 0 && grantResults[0] == PackageManager.PERMISSION_GRANTED;
        toast(ok ? "相机权限已授权" : "相机权限被拒绝");
        refreshStatus();
        if (ok && startAfterGrant) {
            startFlow();
        }
    }

    UsbDevice findDevice() {
        if (usbManager == null) return null;
        for (UsbDevice d : usbManager.getDeviceList().values()) {
            if (d.getVendorId() == UvcCamera.VID && d.getProductId() == UvcCamera.PID) {
                return d;
            }
        }
        return null;
    }

    void requestUsbPermission() {
        UsbDevice dev = findDevice();
        if (dev == null) {
            toast("未检测到眼镜相机 (12d1:3a09)");
            return;
        }
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            toast("请先授权相机权限（USB 视频设备需要）");
            requestCamera();
            return;
        }
        if (usbManager.hasPermission(dev)) {
            toast("USB 已授权");
            if (startAfterGrant) {
                startAfterGrant = false;
                startTracking();
            }
            return;
        }
        if (usbPermissionRequested) {
            toast("正在等待 USB 授权弹窗…");
            return;
        }
        usbPermissionRequested = true;
        Intent intent = new Intent(ACTION_USB_PERM).setPackage(getPackageName());
        PendingIntentCompat.request(usbManager, dev, intent, this);
        refreshStatus();
    }

    void openOverlaySettings() {
        if (Settings.canDrawOverlays(this)) {
            toast("悬浮窗权限已授权");
            return;
        }
        Intent intent = new Intent(Settings.ACTION_MANAGE_OVERLAY_PERMISSION,
                Uri.parse("package:" + getPackageName()));
        startActivity(intent);
    }

    void openAccessibilitySettings() {
        startActivity(new Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS));
        toast("在「无障碍 → 已下载的应用」里开启「手势光标」");
    }

    void onStartStop() {
        if (HandTrackingService.running) {
            startService(new Intent(this, HandTrackingService.class)
                    .setAction(HandTrackingService.ACTION_STOP));
            toast("正在停止…");
        } else {
            startFlow();
        }
    }

    void startFlow() {
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            startAfterGrant = true;
            requestCamera();
            return;
        }
        if (!Settings.canDrawOverlays(this)) {
            startAfterGrant = true;
            toast("请先开启悬浮窗权限");
            openOverlaySettings();
            return;
        }
        UsbDevice dev = findDevice();
        if (dev == null) {
            startAfterGrant = false;
            toast("未检测到眼镜相机 (12d1:3a09)");
            return;
        }
        if (!usbManager.hasPermission(dev)) {
            startAfterGrant = true;
            requestUsbPermission();
            return;
        }
        startAfterGrant = false;
        if (!HandAccessibilityService.isReady()) {
            toast("提示：无障碍未开启，光标会动但不会点击/拖动");
        }
        startTracking();
    }

    void startTracking() {
        Intent intent = new Intent(this, HandTrackingService.class);
        startForegroundService(intent);
        refreshStatus();
    }

    void refreshStatus() {
        if (statusText == null) return;
        boolean camera = checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED;
        boolean overlay = Settings.canDrawOverlays(this);
        boolean a11y = HandAccessibilityService.isReady();
        UsbDevice dev = findDevice();
        StringBuilder sb = new StringBuilder();
        sb.append("相机权限: ").append(camera ? "✓" : "✗").append('\n');
        sb.append("悬浮窗: ").append(overlay ? "✓" : "✗").append('\n');
        sb.append("无障碍: ").append(a11y ? "✓ 已开启" : "✗ 未开启（无法点击/拖动）").append('\n');
        if (dev == null) {
            sb.append("眼镜相机: ✗ 未检测到 12d1:3a09\n");
        } else if (usbManager != null && usbManager.hasPermission(dev)) {
            sb.append("眼镜相机: ✓ 已连接并授权\n");
        } else {
            sb.append("眼镜相机: ! 已连接，未授权 USB\n");
        }
        sb.append("服务: ").append(HandTrackingService.status).append('\n');
        sb.append("标定: ").append(HandTrackingService.calibrationSource).append('\n');
        if (HandTrackingService.running) {
            sb.append(String.format(Locale.ROOT,
                    "追踪: %s   捏合: %s   拖动: %s   推理: %.1f Hz\n",
                    HandTrackingService.tracked ? "✓" : "—",
                    HandTrackingService.pinched ? "是" : "否",
                    HandTrackingService.dragging ? "是" : "否",
                    HandTrackingService.inferHz));
            sb.append(String.format(Locale.ROOT,
                    "手势: %s   指尖间距: %.1f mm\n",
                    gestureName(HandTrackingService.gestureStable),
                    HandTrackingService.gapMm));
            sb.append(String.format(Locale.ROOT,
                    "自检: %s   L=%s  R=%s\n",
                    selfCheckName(HandTrackingService.selfCheckCode),
                    modeName(HandTrackingService.leftMode),
                    modeName(HandTrackingService.rightMode)));
            sb.append(String.format(Locale.ROOT,
                    "帧: accepted %d / processed %d / dropped %d\n",
                    HandTrackingService.acceptedTotal,
                    HandTrackingService.processedTotal,
                    HandTrackingService.droppedFrames));
            sb.append(String.format(Locale.ROOT,
                    "光标: %.0f, %.0f\n",
                    HandTrackingService.cursorX, HandTrackingService.cursorY));
        }
        if (!HandTrackingService.error.isEmpty()) {
            sb.append("错误: ").append(HandTrackingService.error).append('\n');
        }
        statusText.setText(sb.toString());
        startButton.setText(HandTrackingService.running ? "■ 停止手势光标" : "▶ 启动手势光标");
    }

    static String gestureName(int code) {
        switch (code) {
            case 0: return "None";
            case 1: return "Closed_Fist";
            case 2: return "Open_Palm";
            case 3: return "Pointing_Up";
            case 4: return "Thumb_Down";
            case 5: return "Thumb_Up";
            case 6: return "Victory";
            case 7: return "ILoveYou";
            default: return "-";
        }
    }

    static String selfCheckName(int code) {
        switch (code) {
            case 0: return "待判定";
            case 1: return "采样中";
            case 2: return "已锁定";
            case 3: return "部分锁定";
            case 4: return "保持双眼双变体";
            case 5: return "未判定(等待手部，自动重试中)";
            default: return "-";
        }
    }

    static String modeName(int mode) {
        switch (mode) {
            case 0: return "both";
            case 1: return "clahe";
            case 2: return "raw";
            default: return "-";
        }
    }

    void toast(String text) {
        Toast.makeText(this, text, Toast.LENGTH_SHORT).show();
    }

    final Runnable statusPoller = new Runnable() {
        @Override
        public void run() {
            refreshStatus();
            main.postDelayed(this, 250);
        }
    };

    /** Small helper so the main file does not need another import just for PendingIntent flags. */
    static final class PendingIntentCompat {
        static void request(UsbManager usbManager, UsbDevice dev, Intent intent, Context context) {
            android.app.PendingIntent pi = android.app.PendingIntent.getBroadcast(
                    context, 0, intent, 0x02000000 /* FLAG_MUTABLE */);
            usbManager.requestPermission(dev, pi);
        }
    }
}
