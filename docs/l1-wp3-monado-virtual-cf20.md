# L1 WP3：Monado 虚拟 CF20 输入设备（gaze + pinch 收尾，2026-12-17 12:00–15:20）

> 对应 `docs/report-bare-hand-cf20-2026-12-16.md` §4 WP3：在 Monado 原生驱动层新增一台与 CF20 等价的虚拟输入设备，应用无需改动。
> **结论：门禁 ✅ 通过** —— 设备以 `XRT_DEVICE_HUAWEI_CONTROLLER`（`'Huawei CV10 bare-hand CF20 controller'`，id=7，右手）出现，绑定 `XR_HUAWEI_controller_interaction` / `khr/simple_controller`；3D 启动器里射线随视线平滑指向卡片，捏合（`select/click`）成功打开 Wolvic（15:17:14 进程启动，用户确认"选择成功"）。瞄准采用 **gaze + pinch**：方向来自 1000 Hz 头显 IMU（在预测显示时刻查询），15 Hz 手部姿态只做射线起点、握持/模型姿态与捏合事件。

---

## 1. 产物

| 项 | 值 |
|---|---|
| 源码 | `~/hvrg/Monado_CV10`（`v0.1.4-rc.14-0-g2a4d767` + WP1–WP3 改动，见 §3） |
| 构建命令 | `./gradlew --console=plain --max-workers=6 "-Pcv10Abi=arm64-v8a" "-Pcv10LauncherPreview=true" :src:xrt:targets:openxr_android:assembleOutOfProcessDebug` |
| APK | 63,702,701 B，SHA-256 `2d6b133a771f5f9ccc97648edf7043b60e45138287176bf06fe862e67534c95b` |
| 归档副本 | `~/hvrg/Monado_CV10/build/cv10-apks/Monado-CV10-0.1.4-rc.14-preview-hand-arm64-debug.apk`（`SHA256SUMS.txt` 已追加） |
| 包名 | `org.cv10.monado.out_of_process.launcher_preview` |
| 设备验证 | `192.168.3.4:5555`（OPPO PGEM10 / Android 16），2026-12-17 15:13–15:20 |
| 日志存档 | `docs/assets/2026-12-17-l1-wp3/aim-log.txt` |

## 2. 设计决定：为什么最终改成 gaze + pinch

WP3 早期版本沿用「手部姿态直接生成 aim 射线」，迭代了 3 轮参数（见下表），体感仍未达标：射线发飘/阶梯、手往下放指不到底部卡片、捏合时位置偏移、负载高时模型闪烁。根因是数据源上限，不是参数问题：

| 瓶颈 | 表现 | 换范式 / 调参能否解决 |
|---|---|---|
| 亮帧 15 Hz（曝光/帧调度在相机模组固件） | 瞄准方向每 66 ms 才更新，90 Hz 下阶梯感 | 调参不行；只能不用手做连续角量 |
| 推理 40–52 ms，端到端 50–90 ms（启动器负载下 77–160 ms，掉帧到 ~4 Hz） | 手已移动、射线滞后 | 调参不行 |
| `wrist/index_tip` 3D 深度噪声 | 方向抖动；指向姿态（手指朝下）掌部检测丢手 | 增益/平滑只会放大或拖沓 |
| `side_conflicts` 左右手翻转 | 影响双手身份/配对（当前单右手不受影响） | L2 范围 |

**gaze + pinch（VR 手追主流做法，类 Vision Pro「看哪儿 + 捏合」）**：
- **aim 方向**：`hand_pose(XRT_INPUT_SIMPLE_AIM_POSE)` 在查询时刻（OpenXR 预测显示时间 `at_ns`）直接取头显 1000 Hz IMU 姿态，瞄准 `head_pos + head_forward × 1.45 m`（3D 启动器面板距离）这一视线点；射线**起点仍是手腕**（`m_relation_history_get(at_ns)` 外推的 wrist 位置），所以视觉上射线从手发出，但方向由视线决定——**看着目标捏合即可选中**；
- **捏合 = 事件**：15 Hz 手部数据只负责 `pinch` 边沿（`select/click` 与 `trigger`），以及 grip/模型姿态；
- 优点：方向更新率 = 头追显示率（1000 Hz 采样 + 预测外推），无抖动/无阶梯；手部丢帧 450 ms 内不闪；应用侧仍看到标准 CF20，启动器/`hello_xr` 等无需改动。

早期迭代记录（供回溯）：

| 迭代 | aim 方案 | 结果 |
|---|---|---|
| v1 | `forward = normalize(index_tip − wrist)` | 指向下方需手指朝下，掌部检测丢手，射线卡平；捏合 jitter 带动射线 |
| v2 | 头→手腕方向 + 1.6× 俯仰增益 + 捏合瞬间锁定方向 + 450 ms 过期 + 速度平滑 | 可指到下方，但增益放大噪声、仍闪、仍难连续瞄准 |
| v3（最终） | **gaze + pinch**：aim 方向 = 头显姿态@`at_ns` 指向视线点；手只做射线起点/捏合 | 射线平滑跟随视线，捏合选择成功 |

## 3. 实现清单

### 3.1 Java 侧（`src/xrt/targets/openxr_android/src/main/java/org/freedesktop/monado/openxr_runtime/`）

- **`Cv10HandTrackingService.java`**（相对 WP2 简化）：
  - 推理循环只发布**手腕姿态 + 捏合**：`origin = CameraToHmd(wrist)`（HMD-local，米），`quat = aimQuaternion(normalize(index_tip − wrist))`（仅用于 grip / CF20 模型姿态；长度 ≤5 mm 时保持上一帧），`pinch = OUT_PINCHED > 0.5`，`gapMm = OUT_GAP_MM`，时间戳为 UVC 帧时间戳映射到 `System.nanoTime()` 域；
  - 删除 WP3 实验期的 `aimDirection()`（头→手腕 + 1.6× 俯仰增益）、增益/平滑/捏合锁定逻辑；
  - 日志改为 `hand tracked: wrist=(…) pinch=%d gap=%.1fmm latency=%.0fms`（每 2 s）；`stats` 不变。
  - 其余（HID 读标定并先释放 → 校验基线 0.12160 m → asset 模型 → `handpointer_jni` → UVC 16 异步 bulk → `readAim([F[J)J`，450 ms 过期）同 WP2。
- **`Cv10KitActivity.java` / `AndroidManifest.xml` / `Cv10HandUvc.java` / `NativeBridge.java`**：同 WP2（START/STOP BARE-HAND TRACKING 按钮、前台服务 `camera` 类型声明、UVC 直读、JNI 桥）。

### 3.2 原生侧（`src/xrt/drivers/android/`）

| 文件 | 改动 |
|---|---|
| `cv10_hand.c`（重写，WP2 设备升级为虚拟 CF20） | **设备身份**：`xdev->name = XRT_DEVICE_HUAWEI_CONTROLLER`，`device_type = RIGHT_HAND_CONTROLLER`，`str="Huawei CV10 bare-hand CF20 controller"`，`serial="Huawei-CV10-Bare-Hand"`，`tracking_origin = head->tracking_origin`，`position/orientation_tracking = true`；**输入表 30 个**（与 `cv10_controller.c` 物理 CF20 同布局）：`SIMPLE_SELECT_CLICK`、`SIMPLE_MENU_CLICK`、`SIMPLE_GRIP_POSE`、`SIMPLE_AIM_POSE`、`CV10_CF20_MODEL_POSE`、`HUAWEI_TRACKPAD_CLICK/TOUCH/XY`、`HUAWEI_HOME_CLICK`、`HUAWEI_BACK_CLICK`、`HUAWEI_VOLUME_UP/DOWN_CLICK`、`HUAWEI_TRIGGER_CLICK/VALUE`，以及 16 个 touch profile 输入（`XRT_INPUT_TOUCH_*`，与物理 CF20 列表一致）。 |
| | **worker**（每 4 ms）：`readAim` → 在样本时间戳 `pose_ns` 取 `xrt_device_get_tracked_pose(head, XRT_INPUT_GENERIC_HEAD_POSE, pose_ns)`，把 HMD-local 手腕位置/四元数合成到 tracking-origin；计算并平滑线/角速度（`alpha=0.4`）写入 relation 速度域；`m_relation_history_push_with_motion_estimation` 入历史；`pinch` 变化记录 `pinched_ns`；无样本 >450 ms 清历史；无样本/停止时重置。 |
| | **`hand_pose`**：`AIM` = gaze + pinch：`hand_apply_gaze_aim()` 在 `at_ns` 调 `xrt_device_get_tracked_pose(head, GENERIC_HEAD_POSE, at_ns)`（头追已做预测，`cv10_pose` 对远未来查询上限 +50 ms），取 `head_q`、`head_forward = rotate(head_q, (0,0,-1))`，`look = head_pos + head_forward × 1.45`，`forward = normalize(look − wrist_pos_at_ns)`；四元数由 `-Z = forward`、`+X = normalize(up × z)`、`+Y = z × x`（`math_quat_from_plus_x_z`）构造，roll 保持竖直；`GRIP` / `CV10_CF20_MODEL_POSE` = 历史中的手腕 relation（位置 + 手部四元数）；手样本不新鲜（>450 ms）时三个姿态都不输出（`XRT_SPACE_RELATION_ZERO`）。 |
| | **`hand_update_inputs`**：所有输入 `active = fresh`、`timestamp = pose_ns`；`SIMPLE_SELECT_CLICK`、`HUAWEI_TRIGGER_CLICK`、`HUAWEI_TRIGGER_VALUE` 由 pinch 驱动（`pinched` 时 trigger value=1.0），时间戳用 `pinched_ns`；其余 CF20 动作暂为 false/0（WP4 接手势映射）。 |
| | **gaze 常量**：`CV10_HAND_GAZE_DISTANCE 1.45f`（启动器 `panel_distance`），`CV10_HAND_STALE_NS 450 ms`，`CV10_HAND_POLL_NS 4 ms`。 |
| `cv10_hand.h` | 声明 `cv10_hand_requested()`、`cv10_hand_device_create(head)`。 |
| `cv10_device.h` | 新增 `CV10_HAND_TRACKING_SERVICE` 宏（WP2）。 |
| `android_prober.c` | kit 分支之后、CF20/手机控制器之前：`if (cv10_hand_requested()) { hand = cv10_hand_device_create(out_xdevs[0]); if (hand) { out_xdevs[count++] = hand; return count; } }` —— 手追服务运行时裸手虚拟 CF20 接管右手；否则回退现有 CF20/手机路径。 |
| `src/xrt/drivers/CMakeLists.txt` | `drv_android` 加 `android/cv10_hand.c android/cv10_hand.h`。 |
| `cv10_device.c`（顺带修复） | `cv10_worker` 中 `m_imu_3dof_update(&d->fusion, (uint64_t)mapped, …)`：改用单调 `mapped` 时间戳（原 `sample_ns` 在设备时钟复位时会让滤波器 FIFO 倒退，触发排序断言 `m_ff_vec3_f32_push` abort；WP3 测试期 14:03 复现并修复）。 |

### 3.3 绑定与兼容性

- `bindings.json` 的 `/interaction_profiles/huawei/controller` 将 `select/click`、`trigger`、`trackpad`、`home/back/volume/menu` 等映射到 `XRT_INPUT_HUAWEI_*` / `XRT_INPUT_SIMPLE_*`；`khr/simple_controller` 映射 `SIMPLE_SELECT_CLICK`、`SIMPLE_AIM/GRIP_POSE`。设备使用与物理 CF20 相同的输入名与 `XRT_DEVICE_HUAWEI_CONTROLLER` 身份，所以角色分配、渲染模型（`CV10_CF20_MODEL_POSE`）与交互配置解析无需改动。
- 3D 启动器：动作 `aim`（pose）+ `select`/`menu`（bool），按 `XRT_INPUT_SIMPLE_AIM_POSE` 的 `-Z` 射线与面板求交（面板距离 1.45 m），`select` 上升沿点击命中项。

## 4. 坐标与时间（gaze + pinch 版）

- **HMD-local 帧**：`x` 右、`y` 上、`-z` 前（与 OpenXR 一致）；`CameraToHmd` 同 WP2（`p_body = R(tbc)·p_cam + t(tbc)`，body→HMD 绕 Z -90°，两相机居中）。
- **grip / model**：`wrist` 位置（HMD-local → tracking-origin，在样本时间戳用头显姿态合成），四元数 = 手腕→食指尖方向（`-Z` 朝指向、`+Y` 朝上）。
- **aim（gaze）**：起点 = 历史外推到 `at_ns` 的 wrist 位置；方向 = 从 wrist 指向 `head_pos + head_forward × 1.45`。视线点距离 1.45 m 与启动器面板平面一致，因此**看着哪张卡片，射线就经过那张卡片**；其他距离界面有 (1.45−d)/1.45 × 手腕偏移 的小误差（手腕居中时 < 数 cm）。
- **时间戳**：手部样本时间戳 = UVC 帧设备时间映射到 `System.nanoTime()` 域（同 WP2，实测 `latency` 77–160 ms 为帧完成→样本发布，含推理与负载）；aim 方向在查询时刻取 `at_ns` 的头显姿态（`cv10_device` 以 1000 Hz IMU 历史 + 运动估计预测，未来上限 +50 ms），不依赖手部样本延迟；捏合事件按样本时间戳 `pinched_ns` 生效（事件延迟 ≈ 帧延迟，网格目标通常可接受）。
- **过期**：手部样本 >450 ms 未更新 → AIM/GRIP/MODEL 输出零 relation（射线/模型消失）、select 置 false；样本恢复后重新出现。
- **可选手腕微调**：当前关闭（`aim` 方向不含手部方向项）；如以后需要，可在 `hand_apply_gaze_aim` 里把 `forward` 与手腕→指尖方向做小权重混合。

## 5. 实机门禁记录（2026-12-17 15:13–15:20，设备 192.168.3.4:5555）

1. **服务启动**（15:13:55，pid 15333）：CAMERA 已授权；点击 START BARE-HAND TRACKING 后弹出 USB 权限框，确认后：
   - `CV10HandService: HID calibration: bytes=990 protocol=Android camera0 tbc=(0.6282, 0.7529, -0.1278, 0.1493 | -0.0001, -0.0814, 0.0025)`；`calibration baseline=0.12160 m, camera->HMD t=(-0.0608, 0.0021, -0.0004)`；
   - `CV10HandUvc: claimInterface(id=1, force=true) = true`，`negotiated maxFrame=615680 maxPayload=32768 interval_us=222222`，`queued async bulk requests=16 size=32768`；
   - 亮帧 ~15 Hz：`stats frames=77 tracked=0 uvc=233 bright=77 dark=156 mismatch=0`（1 亮 2 暗）。
2. **3D 启动器**（15:16:29 `Cv10SpatialLauncherActivity` resumed）：
   - `CV10HandNative: bare-hand CF20 device created (inputs=30)`；
   - `monado.p_create_system: 2: 'Huawei CV10 bare-hand CF20 controller' (id=7)`、`right: Huawei CV10 bare-hand CF20 controller (Huawei-CV10-Bare-Hand)`；
   - `OXR: Right: 'Huawei CV10 bare-hand CF20 controller'`（OpenXR 识别为右手控制器）。
3. **手部样本与捏合**（15:16:49–15:20）：
   - `CV10HandService: stats frames=2675 tracked=1959 uvc=9276 bright=3093 dark=6183 mismatch=23 selfCheck=3 L=0 R=1 live=1`（tracked 持续增长，≈15 Hz 下约 70% 帧有手）；
   - `CV10HandNative: hand samples=… wrist=(0.06–0.20, 1.35–1.42, -0.23–-0.35) pinch=0/1 gap=…mm`（每 2 s 约 +30 样本；`pinch` 随捏合翻转：如 15:17:15.671 `pinch=1 gap=53.9mm`、15:17:54 Java 侧 `wrist=(0.057, -0.123, -0.323) pinch=1 gap=4.2mm`）；
   - 射线平滑跟随视线（aim 由头显 1000 Hz 姿态在 `at_ns` 给出），不再出现 v1/v2 的阶梯与抖动。
4. **门禁：选择成功**：用户注视 `Hello XR`/卡片并捏合后，15:17:14.877 `am_proc_start: com.igalia.wolvic`（`VRBrowserActivity`），15:17:18.097 `wm_on_resume_called: VRBrowserActivity`；用户确认"选择成功"（打开 Wolvic）。
5. **未在最终版单独复测**：`hello_xr` select（WP2 已验证 `hello_xr` 识别该设备为 Right；它使用同一 `XRT_INPUT_SIMPLE_SELECT_CLICK` / `khr/simple_controller` 路径，留待 WP4 实机顺测并在本表补记）。
6. **设备收尾**：`am force-stop` Wolvic / hello_xr / Monado preview、停 `Cv10HandTrackingService`；重新授权 hand-pointer USB（`am start -n org.hvrg.handpointer/.MainActivity` → 点「② 连接眼镜（USB 授权）」→ 确定），`am start-foreground-service -n org.hvrg.handpointer/.HandTrackingService` 恢复日常光标（`HPPipeline: calibration ok baseline=0.12160 m`、`HPUvc: claimInterface(id=1, force=true) = true`、`stats frames=219 bright=73 dark=146 mismatch=0`）。日志摘录见 `docs/assets/2026-12-17-l1-wp3/aim-log.txt`。

## 6. 已知限制与后续

- **`hello_xr` select**：未在最终版单独复测（见 §5.5）。
- **只有右手 + select/trigger**：menu/back/home/volume/trackpad/grip 等 CF20 动作仍是占位（false/0），WP4 做手势映射；左手设备与角色切换、设置里切换「输入源：手势 / CF20 / 手机」未做。
- **捏合事件延迟**：事件时间戳仍带 15 Hz 帧 + 推理延迟（实测 `latency` 77–160 ms，启动器负载下偏高）；后续可减负载/优化推理（L3 方向）。
- **1.45 m 视线点常量**：与启动器面板距离一致；对更远/更近的界面（如 Wolvic 网页）由用户按可见射线闭环微调，暂不参数化。
- **手追服务重启后的 USB 授权**：安装新 Monado APK 或 USB 重连后，hand-pointer 需回 app 重新授权 USB（本次收尾遇到并已恢复）。

## 7. 复现命令

```bash
# 构建
export JAVA_HOME=~/hvrg/jdk17/Contents/Home ANDROID_HOME=~/Library/Android/sdk
export PATH=~/hvrg/tools/glslang/bin:$PATH
cd ~/hvrg/Monado_CV10
./gradlew --console=plain --max-workers=6 "-Pcv10Abi=arm64-v8a" "-Pcv10LauncherPreview=true" \
  :src:xrt:targets:openxr_android:assembleOutOfProcessDebug

# 装机 + 启动手追服务（KitActivity 底部按钮；首次需授权 CAMERA 与 USB 弹窗）
APK=~/hvrg/Monado_CV10/src/xrt/targets/openxr_android/build/outputs/apk/outOfProcess/debug/openxr_android-outOfProcess-debug.apk
adb push $APK /data/local/tmp/monado-hand.apk
adb shell "su -c 'pm install -r /data/local/tmp/monado-hand.apk'"
adb shell "su -c 'pm grant org.cv10.monado.out_of_process.launcher_preview android.permission.CAMERA; \
  am start -n org.cv10.monado.out_of_process.launcher_preview/org.freedesktop.monado.openxr_runtime.Cv10KitActivity'"
# 滚到底部点 START BARE-HAND TRACKING（device 1440x3168 时约 tap 720 2739），确认 USB 弹窗

# 启动 3D 启动器
adb shell "su -c 'am start -n org.cv10.monado.out_of_process.launcher_preview/org.freedesktop.monado.openxr_runtime.Cv10SpatialLauncherActivity'"
# 观察日志
adb logcat -s CV10HandNative CV10HandService CV10HandUvc
```
