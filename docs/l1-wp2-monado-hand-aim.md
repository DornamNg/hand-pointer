# L1 WP2：手追进 Monado 进程，连续 aim pose（2026-12-17 11:35–11:59）

> 对应 `docs/report-bare-hand-cf20-2026-12-16.md` §4 WP2：在 `~/hvrg/Monado_CV10` 内新增手追模块（参考 `Cv10KitTrackingService` 的服务/JNI 框架），把 P1-6 的 UVC 读线程 + `hvr_mediapipe_hand_backend.so` + `hand_landmarker.task` + HID 出厂标定接进 Monado 进程，经 JNI 向原生层输出手部状态。
> **结论：门禁 ✅ 通过** —— 手在画面内时，Java 服务层约 15 Hz 连续发布 aim 样本（含 pinch/gap），Monado 原生层设备 `'Huawei CV10 bare-hand controller'`（id=7，右手）约 15 Hz 连续输出 tracking-origin 空间的 aim pose（`CV10HandNative: aim samples=30/60/90/120/150 pos=(…) forward=(…) pinch=… gap=…mm`），捏合位可随手指开合翻转。暂未接按钮/触控板（WP3）。

---

## 1. 产物

| 项 | 值 |
|---|---|
| 源码 | `~/hvrg/Monado_CV10`（`v0.1.4-rc.14-0-g2a4d767` + WP2 改动，见 §2） |
| 构建命令 | 同 WP1：`./gradlew --console=plain --max-workers=6 "-Pcv10Abi=arm64-v8a" "-Pcv10LauncherPreview=true" :src:xrt:targets:openxr_android:assembleOutOfProcessDebug` |
| APK | 63,697,838 B，SHA-256 `69a3a5be44445bd7caa7926d6e184cade26d1c188c8502e1dcf0f2d43cf04669` |
| 归档副本 | `~/hvrg/Monado_CV10/build/cv10-apks/Monado-CV10-0.1.4-rc.14-preview-hand-arm64-debug.apk`（+ `SHA256SUMS.txt`） |
| 包名 | `org.cv10.monado.out_of_process.launcher_preview`（同 WP1，可与官方 Monado CV10 并存） |
| 新增打包内容 | `lib/arm64-v8a/{libhandpointer_jni.so 7,423,032 B, libhvr_mediapipe_hand_backend.so 27,992,256 B, libopencv_java4.so 20,897,272 B, libc++_shared.so 1,822,720 B}`、`assets/cv10-hand/hand_landmarker.task`（7,819,105 B）、`classes*.dex`（含 `NativeBridge`、`Cv10HandUvc`、`Cv10HandTrackingService`） |
| 设备验证 | `192.168.3.4:5555`（OPPO PGEM10 / Android 16），2026-12-17 11:43–11:59；日志存档 `docs/assets/2026-12-17-l1-wp2/aim-log.txt` |

## 2. 实现清单

### 2.1 hand-pointer 侧（前置改动）

- `~/hvrg/hand-pointer/android/handpointer-app/native/handpointer_jni.cpp`：`OutIndex` 末尾新增 `kOutWristX = 20, kOutWristY = 21, kOutWristZ = 22`，在有观测分支写入 `observation->wrist.position_m`（左相机光学系，米）。aim 原点按 `docs/pointer-frame-contract.md` 取 wrist（原管线只输出 palm / index_tip）。
- `~/hvrg/hand-pointer/android/handpointer-app/src/org/hvrg/handpointer/NativeBridge.java`：同步新增 `OUT_WRIST_X/Y/Z = 20/21/22`。
- 重新构建 `~/hvrg/build/hp-android-app/libhandpointer_jni.so`（7,423,032 B），复制到 Monado 工程。

### 2.2 Monado_CV10 Java 侧（`src/xrt/targets/openxr_android/src/main/`）

| 文件 | 作用 |
|---|---|
| `java/org/hvrg/handpointer/NativeBridge.java`（新建） | 从 hand-pointer 复制：加载 `c++_shared` / `opencv_java4` / `hvr_mediapipe_hand_backend` / `handpointer_jni`，声明 `nativeCreate/nativeValidateCalibration/nativeProcess/nativeDestroy` 与 `OUT_*` 常量（含 WRIST）。 |
| `java/org/freedesktop/monado/openxr_runtime/Cv10HandUvc.java`（新建） | 从 hand-pointer `UvcCamera.java` 移植的 UVC 读线程：PROBE/COMMIT（interval 222222）、16 个异步 bulk（32768 B）、kernel 风格帧重组、meta magic 校验、`exposure_us <= 500` 暗帧过滤，只把亮帧交给 sink；`stats` 计数。 |
| `java/org/freedesktop/monado/openxr_runtime/Cv10HandTrackingService.java`（新建，前台服务，`foregroundServiceType="camera"`） | ① HID interface 2 读 `Cv10KitCalibration.read(LOCATOR)` 并**先释放 HID**（BUG-05 顺序门闩）；② 写 `filesDir/cv10-hand/calibration_hid.bin`，`nativeValidateCalibration` 校验基线 0.10–0.15 m；③ `ensureModel` 把 asset `cv10-hand/hand_landmarker.task` 复制到 `filesDir/cv10-hand/`（按 7,819,105 B 校验）；④ `nativeCreate(model, calib)`；⑤ `Cv10HandUvc.open` + 读线程；⑥ 推理循环：取亮帧 → `nativeProcess` → 当 `tracked` 时用 wrist/index_tip 计算 aim（见 §3）并发布 `Sample{timeNs, origin, quat, pinched, gapMm}`；⑦ `static long readAim(float[] out, long[] poseTime)` 供 JNI 轮询：`out[0..2]`=HMD-local 原点、`out[3..6]`=四元数 (x,y,z,w，-Z 朝前)、`out[7]`=pinch、`out[8]`=gap mm，返回 `System.nanoTime()` 域采样时间戳（>250 ms 过期返回 0）；⑧ 每 2 s 打 `aim tracked:` 摘要、每 5 s 打 `stats`。 |
| `java/org/freedesktop/monado/openxr_runtime/Cv10KitActivity.java` | 新增按钮「Start bare-hand tracking · 启用裸手追踪」「Stop bare-hand tracking · 停止裸手追踪」与状态文本；`HidAction.HAND` 走 CAMERA 权限 + USB 权限广播；与 `Cv10KitTrackingService.busy()` 互斥。 |
| `AndroidManifest.xml` | 声明 `Cv10HandTrackingService`（`exported=false`，`foregroundServiceType="camera"`）。 |
| `jniLibs/arm64-v8a/*`、`assets/cv10-hand/hand_landmarker.task` | 手追原生库与模型（见 §1）。 |

### 2.3 Monado_CV10 原生侧（`src/xrt/drivers/`）

| 文件 | 改动 |
|---|---|
| `android/cv10_hand.c` / `cv10_hand.h`（新建） | `cv10_hand_requested()` 调 `Cv10HandTrackingService.trackingRequested()Z`；`cv10_hand_device_create(head)` 创建 `XRT_DEVICE_SIMPLE_CONTROLLER`（`XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER`，`serial=Huawei-CV10-Bare-Hand`，`tracking_origin = head->tracking_origin`，3 个输入：`SIMPLE_AIM_POSE`、`SIMPLE_GRIP_POSE`、`SIMPLE_SELECT_CLICK`）。worker 每 4 ms 调 `readAim([F[J)J`；取到时间戳后在该时间戳上取 `xrt_device_get_tracked_pose(head, XRT_INPUT_GENERIC_HEAD_POSE, pose_ns)`，把 HMD-local 位置/四元数旋转到头显姿态下并加上头显位置（合成到 tracking-origin 空间），推入 `m_relation_history`；`update_inputs` 中 AIM/GRIP 的 `active/timestamp` 与 SELECT 的 `value.boolean`（fresh && pinched）按 250 ms 过期；无样本时清空历史。 |
| `android/cv10_device.h` | 新增 `#define CV10_HAND_TRACKING_SERVICE "org/freedesktop/monado/openxr_runtime/Cv10HandTrackingService"`。 |
| `android/android_prober.c` | `out_xdevs[0]`（头显）与 kit 分支之后：`if (cv10_hand_requested()) { out_xdevs[count++] = cv10_hand_device_create(out_xdevs[0]); return count; }`（位于 CF20/手机分支之前）。 |
| `src/xrt/drivers/CMakeLists.txt` | `drv_android` 源列表追加 `android/cv10_hand.c android/cv10_hand.h`。 |

## 3. 坐标、标定与时间

- **HID 出厂标定**（实机读到 990 B，protocol `Android`）：`cam0 tbc = (0.6282, 0.7529, -0.1278, 0.1493 | -0.0001, -0.0814, 0.0025)`，`cam1 tbc = (0.7516, 0.6288, 0.1552, -0.1251 | 0.0042, 0.0401, 0.0032)`；`nativeValidateCalibration` 返回基线 0.12160 m（0.10–0.15 通过）。
- **相机系 → HMD 局部系**（`CameraToHmd.fromCameras`）：
  - 约定 `p_body = R(tbc)·p_cam + t(tbc)`（body = HMD SLAM 体坐标系）；
  - body → HMD 为绕 Z 轴 -90°：`v_hmd = (v_body.y, -v_body.x, v_body.z)`，四元数 `(0, 0, -√0.5, √0.5)`；
  - 相机原点居中后 `cam0 → HMD t = (-0.0608, 0.0021, -0.0004)`（日志输出），两相机基线 0.122 m 与标定一致；
  - 校验：cam0 光轴在 HMD 中 ≈ `(-0.380, -0.064, -0.923)` → 偏航 22.4°（向左外偏，与 `docs/pointer-frame-contract.md` 的「左目向外偏航 22.6°」一致）；cam0 位于 HMD 左侧（x=-0.061）→ 管线使用的左相机 = cam0。
- **aim 定义**（每帧）：`origin = wrist.position_m`（左相机光学系 → HMD-local）；`forward = normalize(index_tip − wrist)`；四元数 `-Z` 沿 forward、`+Y` 尽量朝上（`x = normalize(up × z)`，`up=(0,1,0)`）；`pinched = OUT_PINCHED > 0.5`；`gap = OUT_GAP_MM`。
- **时间戳**：UVC 帧元数据 `timestamp@META_OFFSET`（设备 ns 域）按到达时刻 `System.nanoTime()` 换算偏移映射到 `System.nanoTime()` 域；样本时间戳随 `readAim` 返回，原生 worker 用它取同刻头显姿态并入历史。
- **实测延迟**：`aim tracked: … latency=46–54 ms`（帧完成 → 样本发布，含 MediaPipe 推理），15 Hz 帧间隔 66.7 ms；**尚未**对齐到 Monado 预测显示时间（无外推/一帧缓冲），留 WP3/WP6。

## 4. 实机门禁记录（2026-12-17 11:43–11:59）

1. **服务层**（11:43:19 启动，pid 15206）：
   - `CV10HandService: HID calibration: bytes=990 protocol=Android camera0 tbc=(0.6282, 0.7529, -0.1278, 0.1493 | -0.0001, -0.0814, 0.0025)`；
   - `HPPipeline: calibration validate ok: bytes=990 baseline=0.12160 m`；`CV10HandService: calibration baseline=0.12160 m, camera->HMD t=(-0.0608, 0.0021, -0.0004)`；
   - `HPPipeline: calibration ok … model=…/hand_landmarker.task` → `pipeline created`；
   - `CV10HandUvc: claimInterface(id=1, force=true) = true`、`negotiated maxFrame=615680 maxPayload=32768 interval_us=222222`、`queued async bulk requests=16 size=32768`；亮帧 ~15 Hz（`bright=73 dark=145` / 5 s，1 亮 2 暗），`mismatch=0`。
   - 手入画（11:43:31–48）：`stats frames=455 tracked=224 … L=2 R=1 live=1`（tracked 持续增长，≈15 Hz 中 ~70% 帧有手）；`aim tracked: origin=(0.012–0.082, -0.077–0.053, -0.273–-0.379) forward=(…) pinch=0/1 gap=8.2–112.4mm latency=46–84ms`，其中 11:43:44–46 出现 `pinch=1 gap=8.2mm / 14.3mm`（捏合可识别）；手移出后 `live=0`、`tracked` 不再增长。
2. **原生层**（11:44:21 启动 `hello_xr`）：
   - Monado `p_create_system: 2: 'Huawei CV10 bare-hand controller' (id=7)`、`right: Huawei CV10 bare-hand controller (Huawei-CV10-Bare-Hand)`；`hello_xr` `OXR: Right: 'Huawei CV10 bare-hand controller'`。
   - 首轮发现 `hand_worker` 内 `U_LOG_I` 未出现在 logcat（原因未深究），改用 `__android_log_print(ANDROID_LOG_INFO, "CV10HandNative", …)`；最终构建 11:58:10 输出 `CV10HandNative: bare-hand aim device created`。
   - 最终验证（11:58:46–55，手在画面内）：
     ```
     CV10HandNative: aim samples=30  pos=(0.165, 1.420, -0.396) forward=(-0.407, 0.881, -0.242) pinch=0 gap=106.1mm
     CV10HandNative: aim samples=60  pos=(0.176, 1.422, -0.398) forward=(-0.366, 0.881, -0.299) pinch=0 gap=109.9mm
     CV10HandNative: aim samples=90  pos=(0.184, 1.421, -0.422) forward=(-0.512, 0.691, -0.510) pinch=1 gap=13.5mm
     CV10HandNative: aim samples=120 pos=(0.135, 1.422, -0.394) forward=(-0.449, 0.872, -0.198) pinch=0 gap=113.8mm
     CV10HandNative: aim samples=150 pos=(0.124, 1.443, -0.356) forward=(-0.189, 0.926, -0.328) pinch=0 gap=99.1mm
     ```
     每 2 s 约 +30 样本（≈15 Hz）；位置稳定在 tracking-origin 的 `y≈1.42 m`（头显高度）、头前 0.36–0.42 m；`pinch` 随捏合翻转（samples=90 时 `pinch=1 gap=13.5mm`），与 Java 侧 `aim tracked` 同步。日志存档 `docs/assets/2026-12-17-l1-wp2/aim-log.txt`。
3. **设备收尾**：`am force-stop` hello_xr 与 Monado preview、停 `Cv10HandTrackingService`；重启 `org.hvrg.handpointer/.HandTrackingService`（`HPPipeline: calibration ok baseline=0.12160 m`、`HPUvc: claimInterface(id=1, force=true) = true`、`queued async bulk requests=16`），恢复日常手势光标。

## 5. 门禁状态

| 项 | 状态 |
|---|---|
| 手追模块接入 Monado 工程（UVC 直读 + MediaPipe + HID 标定 + JNI） | ✅ |
| 手在画面内连续输出 aim pose（服务层） | ✅ 约 15 Hz，含 pinch/gap，延迟 46–54 ms |
| Monado 原生层设备创建并连续输出 aim pose（`hello_xr` 可见右手控制器） | ✅ 约 15 Hz，tracking-origin 位置/朝向/捏合位 |
| 按钮/触控板/trigger 等其余 CF20 动作 | 未接（WP3/WP4） |
| 时间戳对齐预测显示时间（外推/缓冲） | 未做（当前为帧完成时刻 + 250 ms 过期），WP3/WP6 |
| 与 6DoF locator 服务并存 | 未做（KitActivity 中 HAND 与 kit 服务互斥）；WP6 同一 UVC 帧复用 |

## 6. 已知问题 / WP3 入口

1. **aim 方向约定**：本轮 `forward` 为腕→食指尖（按帧契约），实测随手势变化（手指上举时 `+Y≈0.9`）；WP3 接射线前建议再按「食指伸直前指」核对符号/轴向与「当前视线偏置」（CF20 射线原点握持前 69 mm / 上 20 mm，见 `cv10_pose_models.h`）。
2. **时间对齐**：`Sample.timeNs` 为 UVC 帧完成并映射到 `System.nanoTime()` 的时刻；`cv10_hand.c` 用它取同刻头显姿态并写 `m_relation_history`，查询时按 `at_ns` 插值；尚未按 `xrt_device_get_tracked_pose` 的预测显示时间做外推，15 Hz 阶梯在 90 Hz 显示下可能可见。
3. **日志**：原生层使用 `__android_log_print`（tag `CV10HandNative`，每 2 s 一条），未用 `U_LOG_I`（`hand_worker` 内 `U_LOG_I` 在 logcat 不可见，原因未深究）。
4. **单设备/单右**：目前只创建右手 `XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER`；左手、角色交换与手势映射（Home/Back/Volume/Menu/Grip/触控板）在 WP3/WP4。
5. **APK 体积**：+`libhvr_mediapipe_hand_backend.so`(28 MB) + `libopencv_java4.so`(21 MB) + `libhandpointer_jni.so`(7.4 MB) + 模型(7.8 MB)，APK 54.3 MB → 63.7 MB。

## 7. 复现命令

```bash
# 1) 构建 APK（同 WP1）
export JAVA_HOME=~/hvrg/jdk17/Contents/Home ANDROID_HOME=~/Library/Android/sdk
export PATH=~/hvrg/tools/glslang/bin:$PATH
cd ~/hvrg/Monado_CV10
./gradlew --console=plain --max-workers=6 "-Pcv10Abi=arm64-v8a" "-Pcv10LauncherPreview=true" \
  :src:xrt:targets:openxr_android:assembleOutOfProcessDebug

# 2) 装机（先停 hand-pointer 手追服务释放相机）
adb push ~/hvrg/Monado_CV10/build/cv10-apks/Monado-CV10-0.1.4-rc.14-preview-hand-arm64-debug.apk /data/local/tmp/monado-hand.apk
adb shell "su -c 'am stopservice -n org.hvrg.handpointer/.HandTrackingService; pm install -r /data/local/tmp/monado-hand.apk'"

# 3) 启动：Cv10KitActivity → 滚动到底部 → START BARE-HAND TRACKING（先授权相机/USB）
adb shell "su -c 'pm grant org.cv10.monado.out_of_process.launcher_preview android.permission.CAMERA; am start -n org.cv10.monado.out_of_process.launcher_preview/org.freedesktop.monado.openxr_runtime.Cv10KitActivity'"
# 屏幕 1440×3168 下按钮中心：START y≈2739，STOP y≈2931（x=720）

# 4) 启动 hello_xr 观察原生层日志
adb shell am start -n org.khronos.openxr.hello_xr.opengles/android.app.NativeActivity
adb logcat -s CV10HandNative:I CV10HandService:I CV10HandUvc:I
```

收尾：`am force-stop org.khronos.openxr.hello_xr.opengles`、`am stopservice …Cv10HandTrackingService`、`am force-stop org.cv10.monado.out_of_process.launcher_preview`，再 `su -c 'am start-foreground-service -n org.hvrg.handpointer/.HandTrackingService'`。
