# 裸手等价于 CF20 手柄：可行性与实现评估报告

- 编号：AS-2026-12-16-CF20
- 日期：2026-12-16
- 对象：华为 VR Glass（CV10）+ 手机（OPPO PGEM10，Android 16）
- 关联：`docs/roadmap.md` 的 L1（已按本报告改写）、`docs/test-report-2026-12-16-p1-6.md`、`docs/android-capture-runbook.md` §9.36
- **重要更正（2026-12-16 15:32 用户指正）**：CV10 Projector（`org.cv10.mirror`，**CV10 投屏 v0.1.9**，源码 `RayforLoy/CV10-projector`，GPL-3.0）**本身内置 CF20 支持**：BLE `Cv10ControllerLink` → `Cv10ControllerReport` → `ControllerMouse` / `ControllerAim` / `ControllerTouchpad`，并自带 `MouseAccessibility`（「CV10 空鼠」无障碍服务）。连真实 CF20 时 Projector 会画出**原生 3D 射线**，瞄准确认点击、按住拖动、触控板滚动、Home/返回/音量均可工作。因此本报告此前“Projector 不消费 CF20、无需修改 Projector”的说法不准确：裸手要在 Projector 得到同样的原生射线/按键，需要 **fork/修改 CV10-projector**（把手追输入接入其 `ControllerMouse`/`ControllerAim`，替换或并行于 BLE 输入），或保留现有独立 APK 的 2D overlay 光标方案（不是原生射线）。Monado 虚拟 CF20 仅对消费 OpenXR 输入的 Monado 应用生效，**不会**自动出现在自行读 BLE CF20 的 Projector 中。
- **决定（2026-12-16 16:51，用户决定）**：**CV10 Projector 的裸手接入虚拟 CF20（fork CV10-projector 接入裸手输入，取原生准星/射线与按键语义）先搁置，等完成 L2 甚至 L3 之后再回头考虑继续。** 理由：① 路线 P 约 4–7 个工作日（含缓冲 1–2 周），最大不确定性在 Projector 构建链（SDK 36 / build-tools 36、GPL-3.0 fork、独立 applicationId）与手追嵌入的权限/相机生命周期；② 经核对 Projector 的“原生射线”是镜片畸变 shader 里的准星圆点（`MirrorRenderer` `cursor` uniform），输入为 `ControllerMouse`（yaw/pitch ±42°/±32° 映射 + 0.28 平滑）→ `MouseAccessibility`，与现有独立 APK 的 2D overlay（指针/捏合/拖动/返回/Home 已验证）体验差距有限；③ L1 主线收敛为 Monado_CV10 虚拟 CF20，Projector 侧继续由现有 APK 承担。详见 `docs/session-2026-12-16.md` §13。
- **范围更正（2026-12-16 14:03 用户确认）**：仅 CF20 3DoF 单手柄；只做 **握持/瞄准姿态、指向射线、确认/选择（捏合/扳机）、返回、Home**。音量由眼镜实体键负责、回正不需要（绝对映射无累积漂移）；触控板/菜单/电量/角速度/6DoF 套装不在范围。收窄后的修正见 §9。

---

## 0. 结论摘要

**可行，没有原理性障碍；整体难度评为「中偏高」。**

已具备的基础：裸手双目手势追踪已经在真机上跑通（免 root UVC 取流、21 点、三角化、捏合状态机、15 Hz），并已在 CV10 Projector 投屏场景实机验证了「2D 指针移动 + 捏合点击 + 捏合拖动」；Monado_CV10 的完整源码公开，且已有 CF20 输入驱动与整套 OpenXR 动作路径可参照。

但「手就相当于 CF20」要拆成三块看，难度不同：

| 工作块 | 难度 | 说明 |
|---|---|---|
| ① CV10 Projector 上补齐 CF20 等价操作 | **中低** | 现有 APK 扩展：加返回、Home、音量、滑动/滚动、指针回正；沿用无障碍注入，不动 CV10 Projector |
| ② 在 Monado CV10 里变成虚拟 CF20 | **中等** | 主要工程量：在 Monado 内接入现有手势管线、新增一个虚拟控制器设备，暴露与 CF20 相同的姿态与动作路径，让 OpenXR 应用零改动 |
| ③ CF20「全部功能」的可靠手势语义 + 稳定性/延迟 | **中偏高** | 最大不确定性，不在算法原理，而在交互设计：15 Hz 亮帧上限、手边缘/遮挡检出率、多按键的手势区分与误触、无实体触觉反馈 |

**范围先对齐（重要）**：本报告按 **CF20 = 华为 VR Glass 随附的 3DoF 单手柄** 评估：触控板（上下/左右滑动、单击确认）、扳机、Home（单击回主页，长按约 1 秒回正）、返回、音量、电池/电量、角速度；已核实的协议**不提供振动输出**。若你指的是**6DoF 游戏套装的手柄**（摇杆、抓握键、A/B 键等），功能清单更大，需另行补充映射，但架构与本报告相同。

**推荐路线**：一套手势追踪底层，两条输出端——
1. **Monado CV10 内**：把手追接入它的进程，新增「虚拟 CF20」输入设备（与真实 CF20 同 profile/路径），提供给 3D 启动器和所有 OpenXR 应用；
2. **独立 APK**：在现有 P1-6 基础上扩展为 CV10 Projector / 2D 全功能输入。

先打通「Monado 里出射线 + 捏合选择」最小闭环，再补齐 CF20 全部按键/触控板，最后统一做 Projector 全动作与稳定性验收。

---

## 1. CF20 功能清单与两个使用场景

### 1.1 CF20 的已确认能力

来源：华为官方《HUAWEI VR Glass 手柄按键及指示灯状态说明》与 Monado_CV10 README（CF20 交互实现说明）。

| CF20 部件/能力 | 行为 | Monado CV10 的暴露方式 |
|---|---|---|
| 姿态 | 3DoF（9 轴 IMU，方向）；运行时结合肩腕模型给出握持/瞄准姿态 | `aim/pose`、`grip/pose`；角速度由连续四元数求导；手柄激光起点在握持处前 69 mm、上 20 mm |
| 触控板 | 上下/左右滑动；单击确认 | `XR_HUAWEI_controller_interaction`：触控板按压/触摸/XY；简单手柄 profile 把触控板确认与扳机合并为 `select/click` |
| 扳机 | 扳机键（二值；应用可自定义） | 二值 `trigger` + 简单手柄 `select/click` |
| 主页键 | 单击回主页；长按约 1 秒回正 | Home 动作 + 运行时 `LOCAL/LOCAL_FLOOR` 回正 |
| 返回键 | 返回上一级 | Back 动作 |
| 音量键 | 调节音量 | Volume 动作 |
| 电量/指示灯 | 连接、配对、低电提示 | 电量上报（OpenXR 侧/运行时 UI）；手没有对应硬件 |
| 振动 | — | 已核实 CF20 固件仅提供输入，运行时不声明振动输出 |
| 交互 profile | — | CF20 对应用暴露 `khr/simple_controller` 与 `XR_HUAWEI_controller_interaction`（`google/daydream_controller` 是手机触控板的，不是 CF20） |

### 1.2 两个场景里「像 CF20」的含义

| 场景 | 现在的输入方式 | 目标（裸手 = CF20） |
|---|---|---|
| **Monado CV10**（3D 启动器 + 第三方 OpenXR 应用） | 手机触控板、CF20 蓝牙手柄、实付 6DoF 套件 | 手追作为虚拟 CF20：射线指向 + 确认/扳机/触控板/Home/返回/音量/回正，应用无需改 |
| **CV10 Projector**（投屏手机画面到眼镜） | 手机触摸屏；CV10 投屏内置 CF20 BLE + 原生射线/空鼠（`ControllerMouse`/`ControllerAim`/`MouseAccessibility`）；P1-6 APK 另有 2D overlay 光标+无障碍方案 | 修正：CF20 在 Projector 有原生输入路径（原生射线+按键）；裸手等价需 fork CV10-projector 接入虚拟 CF20 输入；独立 APK 方案已实现指针/点击/拖动/返回/Home（2D 光标，非原生射线） |

---

## 2. 现有基础（可直接复用）

| 资产 | 现状与实测证据 | 对本目标的直接价值 |
|---|---|---|
| 免 root UVC 取流 | `android/usb-probe` 与 P1-6 APK 已真机验证：43–45 fps，亮:暗≈1:3，亮帧 ~15 Hz，`mismatch≈0`；HID locator 自动读本机出厂标定（990 B，基线 0.1216 m） | Monado 路径与 Projector 路径共用同一采集源 |
| 21 点手势管线 | 双目光流 → 拆帧 → `kBoth` 起步 → P1-9 启动自检锁定 → 三角化 21 点 → `HandPairer` → OneEuro 滤波 → 捏合状态机 | Monado 路径直接接入；已有世界坐标（相机系）下的 3D 掌位/指位 |
| 2D 指针 + 点击/拖动 | P1-6 APK 真机通过 16 条用例：绝对映射 + 头帧 yaw 修正 + FOV 灵敏度（默认 18° ≈×2.94）；捏合锁存/拖动跟实时位置；`AccessibilityService.dispatchGesture` 实际命中控件 | Projector 块已过半；3D 射线可复用同一套滤波、捏合、失败恢复策略 |
| 手势分类与稳定器 | 管线内已有 `GestureClassifier` + `GestureStabilizer`（7 类静态手势 + 捏合） | 为 Home/Back/Volume/Menu 等多动作提供候选词汇，但需要评估误触与边缘视角稳定性 |
| 标定 | `dataset/calibration/calibration.bin`（出厂，KB4 鱼眼 + Tcm 外参，双目标定）；HID 自动读；标定解析 JNI | 手部 3D → HMD/OpenXR 空间转换的基础 |
| Monado_CV10 参考 | 源码公开（基于 Monado ce2b721；`src/xrt/drivers/android`、`src/xrt/targets/openxr_android`）；已有 CF20 输入、交互 profile、射线、回正、模型渲染；`Cv10KitTrackingService` 已有一套「外接相机→原生层」的 Java/JNI 服务框架可参考 | 不需要重写运行时；可照 CF20 的路径新增「手 = 虚拟 CF20」设备 |

**关键限制**：现有手势 API 输出的是 2D 光标与捏合，不是 OpenXR 控制器状态；尚无手部朝向输出、无虚拟 CF20 设备、无 Monado 工程集成。

---

## 3. CF20 功能 → 裸手实现差距表

难度标记：低 / 中 / 高（指「要做得可靠」的难度）。

| CF20 功能 | 现状 | 裸手实现方案 | Monado | Projector | 难度 |
|---|---|---|---|---|---|
| 握持/瞄准姿态（aim/grip pose） | 有掌心 3D 与手腕/指尖点；无正式朝向输出 | 由腕-掌-指方向构造 aim 朝向，掌心法线构造 grip；相机系→HMD/OpenXR 系变换 + OneEuro + 时间对齐/预测 | 虚拟设备 `aim/pose`、`grip/pose` | 无需（用 2D 映射，已有） | 中 |
| 指向射线 | 现有 2D 投影，不是 VR 射线 | 射线原点=掌心/握持点+偏移，方向=aim −Z；加世界空间射线稳定与回正 | 与 CF20 一致的射线行为（启动器已有环/射线绘制，自动受益） | 2D 光标（已有） | 中 |
| 确认/选择（`select/click`） | 已有捏合状态机（2D 已验证） | 捏合按下/释放映射 `select/click`（并作为 trigger）；防抖/误触阈值现成 | 需把捏合状态通过 JNI 传给原生设备；在启动器与 hello_xr 验证 | 已有 | 低-中 |
| 扳机（trigger） | 无 | 初版与捏合共用（`khr/simple_controller` 本就合并）；华为 profile 的独立 trigger 可同源或加区分手势 | 需要暴露 `trigger` 值 | 等价为确认/点击 | 低 |
| 触控板 XY/触摸/点击 | 无 | 方案 A：手掌/指尖在「触控板模式」下做相对位移映射 XY；方案 B：快速横/纵滑动触发 swipe；触摸=手在有效区，点击=捏合 | 暴露 `/input/trackpad` + touch/click；启动器翻页可测 | 映射为滚动/滑动手势 | **中-高**（语义设计） |
| Home（短按） | 无 | 候选：张开手掌保持/握拳保持 + 驻留确认，或屏幕/VR 径向菜单选择；Projector：`GLOBAL_ACTION_HOME` | Home 动作 | 全局 Home | 中 |
| 返回（Back） | 无 | 候选：双指/胜利手势/握拳，同上；Projector：`GLOBAL_ACTION_BACK` | Back 动作（启动器关闭菜单可测） | 全局返回 | 中 |
| 音量（+/-） | 无 | 候选：拇指上/下（管线已有 Thumb_Up/Down）或菜单；Projector：音量键 | Volume 动作 | 系统音量 | 中 |
| 菜单/握持（menu/grip） | 无 | 菜单=手势/菜单；握持=握拳或持续捏合；需要与 Home 等区分 | `menu`、`grip` | 菜单/长按（可映射） | 中 |
| 回正（长按 Home） | 2D 有 `reset` 概念；无回正动作 | 维持长手势（1 s）或菜单项：重置射线/指针朝向；Monado 侧重设水平朝向 | 对应 `LOCAL/LOCAL_FLOOR` 回正 | 指针居中/回正 | 低-中 |
| 电量 | 无 | 模拟（如 100%/按追踪质量）或隐藏 | 上报固定值 | 无意义 | 低 |
| 角速度 | 无 | 由连续 aim/grip 四元数差分求角速度 | 暴露角速度（可选） | 不需要 | 低-中 |
| 振动 | — | CF20 本身无振动输出，无需实现 | — | — | 无（可加轻量视觉反馈） |
| 左右手/角色 | 单手 | 默认右手；可配置左/右手与角色交换 | 与 CF20 同手路径 | 单手即可 | 低 |

**结论**：指针、确认、拖动/捏合、射线这些「核心交互」难度中等；真正拉高整体难度的是**触控板/Home/Back/Volume/Menu 等多动作在裸手上的可发现性与误触控制**，以及**15 Hz 跟踪在 VR 射线下的平滑度与边缘/遮挡鲁棒性**。

---

## 4. 需要做什么（工作包）

### WP1：Monado_CV10 源码构建基线（先过门槛）

- 获取 `RayforLoy/Monado_CV10` 源码（基于 Monado ce2b721，含 `src/xrt/drivers/android` 与 `src/xrt/targets/openxr_android`）。
- 工具链：官方构建文档写的是 Windows（JDK 17、Python 3、Android SDK Platform 35、Build Tools 34、NDK 26.3.11579264、CMake 3.22、Eigen 5、glslangValidator）。本机已有 JDK 17 与 NDK r26d（26.3.11579264）；**还缺 SDK Platform 35、Build Tools 34、CMake/Eigen/glslangValidator**，需要补齐并在 macOS 上验证 Gradle/NDK 构建。
- 构建 arm64-v8a 包；注意本机构建签名与官方发布包不同，**不能覆盖安装官方 Monado CV10**；需用预览包名 `org.cv10.monado.out_of_process.launcher_preview` 或另改 applicationId 作为实验包，且保证 16 KB 页对齐。
- **门禁**：能装上并启动 3D 启动器 + `hello_xr`，画面/头追正常。
- **进度（2026-12-17 05:30）**：✅ 构建门禁已过——macOS 上从源码构建出 `v0.1.4-rc.14` Preview Debug APK（`org.cv10.monado.out_of_process.launcher_preview`，arm64-v8a，28,693,822 B，SHA-256 `1415b683…33d1`，16 KiB 对齐、debug 签名通过）；**2026-12-17 11:21 实机门禁 ✅ 通过**：装机（备份官方预览包后卸载重装 debug 构建）→ USB HID 授权 → Broker 选 Monado CV10 → `hello_xr` 双目出画 + 3D 启动器双目出画（`OpenXR controller render model loaded: 400 triangles`）+ IMU 头追 1000 Hz 流正常（`CV10 valid IMU samples=…`）；6DoF locator 的 Camera2 EXTERNAL 路径本机不可用（已知，见 runbook §9），本门禁头追为 IMU 3DoF。详见 `docs/l1-wp1-monado-build-gate.md` §5.1。

### WP2：把手势管线接进 Monado 进程

- 在 Monado_CV10 工程内新增手追模块（可参考现有 `Cv10KitTrackingService` 的服务/JNI 框架）：
  - `Cv10KitCamera` 的 Camera2 EXTERNAL 在本机不可用（EXTERNAL=0），**换成 P1-6 的 UVC 读线程**（UsbManager 授权 + UVC 协商 + 异步 bulk + 帧重组）；
  - 复用现有 C++ 核心与 `hvr_mediapipe_hand_backend.so` + `hand_landmarker.task` + 自动读取 HID 出厂标定；
  - 输出手部状态结构（tracked、aim/grip 位置与四元数、捏合/扳机、触控板 XY/touch、按钮、时间戳），经 JNI 提供给 Monado 原生层。
- 坐标与时间：相机系 → HMD/OpenXR 局部系（用出厂标定 Tcm/外参 + 头显姿态 + 当前视线偏置）；时间戳对齐到 Monado 预测显示时间（需实测延迟，可能需要一帧缓冲/外推）。
- **门禁**：手在画面内时能连续输出 aim pose（暂不接按钮）。
- **进度（2026-12-17 11:59）**：✅ **门禁已通过**。Monado_CV10 新增 `Cv10HandUvc` + `Cv10HandTrackingService`（前台服务：HID 读标定并释放 → 校验基线 0.12160 m → asset 模型 → `handpointer_jni` 推理 → HMD-local aim 样本，`readAim([F[J)J` 供 JNI 轮询）与原生 `cv10_hand.c`（`Huawei CV10 bare-hand controller`，id=7 右手；worker 每 4 ms 轮询并在样本时间戳合成头显姿态入 `m_relation_history`；250 ms 过期；AIM/GRIP/SELECT 三输入）。实机：服务层 ~15 Hz（tracked 224 帧/15 s，pinch=1 gap 8.2 mm 可识别，延迟 46–54 ms）；`hello_xr` 启动后 Monado 创建右手裸手设备，原生层 `CV10HandNative: aim samples=30/60/90/120/150`（≈15 Hz，tracking-origin `y≈1.42 m`、头前 0.36–0.42 m，pinch 随捏合翻转）。坐标：`p_body = R(tbc)p_cam + t(tbc)`，body→HMD 绕 Z -90°，cam0=左相机（外偏航 22.4°）。详见 `docs/l1-wp2-monado-hand-aim.md`；APK `69a3a5be…4669`（63,697,838 B）。未做：按钮/触控板（WP3）、预测显示时间对齐/外推（WP3/WP6）。

### WP3：在 Monado 中新增「虚拟 CF20」输入设备

- 在 Monado 原生驱动层（参考真实 CF20 设备实现与 `src/xrt/drivers/android`）新增一个 xrt_device（或扩展输入源），暴露与 CF20 相同的：
  - 姿态：`aim/pose`、`grip/pose`（以及角速度）；
  - 交互配置：`khr/simple_controller`、`XR_HUAWEI_controller_interaction`；
  - 动作路径：`select/click`、`trigger`、`trackpad`（XY/touch/click）、Home、Back、Volume、Menu、Grip；
  - 生命周期：250 ms 过期失效、会话/角色切换通知、与手机/CF20 的角色分配逻辑兼容（接入手输入后按现有策略占右手或可配置）。
- 先以「手输入设备」形式加入，不破坏现有手机/CF20 输入；可在设置里切换「输入来源：手势 / CF20 / 手机」。
- **门禁**：3D 启动器里射线可指向控件、捏合触发选择；`hello_xr` 的 `select` 可触发；应用无需任何改动。
- **进度（2026-12-17 15:20）**：✅ **3D 启动器门禁已通过（gaze + pinch 收尾）**。`cv10_hand.c` 升级为 `XRT_DEVICE_HUAWEI_CONTROLLER` 虚拟 CF20（30 输入：既有 AIM/GRIP/MODEL/SELECT/TRIGGER/TRACKPAD/HOME/BACK/VOLUME/MENU/GRIP + touch profile；捏合驱动 select 与 trigger click/value）；瞄准改为 **gaze + pinch**：`AIM` 在查询时刻（`at_ns`）用 1000 Hz 头显姿态指向视线点（头前 1.45 m，与启动器面板距离一致），射线起点仍是手腕；15 Hz 手部姿态只做 wrist 锚点、grip/模型姿态与捏合事件（450 ms 过期，速度平滑 + `m_relation_history` 外推）；`android_prober.c` 手追运行时裸手虚拟 CF20 接管右手、否则回退 CF20/手机；顺带修复 `cv10_worker` IMU 滤波器时间戳断言（改用单调 `mapped`）。实机（15:13–15:20）：设备 `'Huawei CV10 bare-hand CF20 controller'`（id=7，`inputs=30`，`OXR Right`）；手部 ~15 Hz `pinch` 翻转正常；3D 启动器注视卡片 + 捏合成功打开 Wolvic（15:17:14 进程启动，用户确认"选择成功"）。`hello_xr` select 未在最终版单独复测（WP2 已识别为 Right，同一 select 路径）。早期 v1/v2（wrist→index 方向、头→手腕 + 1.6× 俯仰增益）因 15 Hz + 50–90 ms 延迟 + 深度噪声导致阶梯/抖动/丢手而废弃。APK 63,702,701 B，SHA-256 `2d6b133a…c95b`；详见 `docs/l1-wp3-monado-virtual-cf20.md`；日志 `docs/assets/2026-12-17-l1-wp3/aim-log.txt`。未做：其余 CF20 动作（WP4）、左手/角色切换、输入源设置切换、`hello_xr` 复测。

### WP4：CF20 全功能动作映射与交互设计

- 固定一份「动作—手势」映射表（不是只做确认/选择）：
  - 指针/射线：食指伸展或手掌朝向自然指向；捏合=确认/扳机；
  - 触控板 XY/touch/click：建议「指针模式」与「触控板模式」隔离（如张开手掌/双击切换），或手在有效区内的相对位移映射；启动器翻页可验证；
  - Home/Back/Volume/Menu/Grip：优先考虑 **手势快捷键 + 可视化径向菜单** 的混合方案。纯手势（张开手掌、握拳、胜利、拇指上下等）速度快但误触风险高、可发现性差；径向菜单可靠但多一步选择。建议做原型后按实测误触率定稿，并允许用户自定义映射。
- 视觉反馈：点击脉冲/模式指示/丢失提示（Monado 启动器已有射线/光标；Projector 已有 overlay，可扩展一个小状态角标）。
- **门禁**：CF20 功能清单逐项在启动器与至少一个第三方 OpenXR 应用里可触发，误触率可测。
- **进度（2026-12-17 16:10）**：📋 **前置调研完成（未动代码）**。调研 visionOS / Android XR（AXRIF）/ Meta Quest（Look and Pinch）的 gaze + pinch 交互，结论：① 主流已收敛为「视线瞄准、捏合确认、hover 只反馈不提交、目标大且可磁吸、系统动作走掌心/手腕 + 捏合保持或菜单」；我们的 gaze（头显 IMU）+ pinch 与 AXRIF“头部瞄准”配置、Meta Look and Pinch 同构；② 可借鉴落地：启动器 hover 高亮 + 命中区外扩/磁吸（当前只有射线+圆环）、hold 进度环反馈、可选手腕微调（低增益/死区/强平滑）、掌面小菜单（后续备选；CV10 无眼动、前向相机看不到腿上的手，需在眼镜前方完成）；③ **CF20 剩余动作改为「稳定手势分类 + 自定义映射」**（复用 `OUT_GESTURE_STABLE` 与 hand-pointer 自定义映射经验），分层收敛：Tier1 核心 gaze+pinch / 捏合拖动→trackpad / 握拳→Grip；Tier2 快捷手势 4–6 项（握拳→Back、Open_Palm→Home、Victory/Thumb→Menu/音量±，0.4–0.5 s 稳定 + 手静止 + 非捏合 + 0.6 s 冷却，可关闭/可重映射）；Tier3 掌面/径向菜单兜底。实施顺序：启动器反馈 + `hello_xr` 顺测 → 手势快捷映射 → 捏合拖动 trackpad → 误触率定稿/配置化。详见 `docs/wp4-gaze-pinch-research.md`。

### WP5：CV10 Projector 全功能等价操作（独立 APK 扩展）

- 在现有 `android/handpointer-app` 上增加：
  - 返回（`GLOBAL_ACTION_BACK`）、Home（`GLOBAL_ACTION_HOME`）、音量加/减（AudioManager/音量键）、滑动/滚动（`dispatchGesture` 滑动或 `ACTION_SCROLL`）、指针回正；
  - 相应手势/菜单入口与状态指示；
  - 保持不遮挡、不抢触摸（现有 overlay 已设置 `FLAG_NOT_TOUCHABLE|FLAG_NOT_FOCUSABLE`、alpha 0.79）。
- **更正（15:32）**：CV10 Projector 原生支持 CF20（BLE + 射线 + `ControllerMouse`）；若要与 CF20 原生射线/交互等价，需 fork `CV10-projector` 接入裸手虚拟 CF20 输入（复用其 `ControllerAim`/`ControllerMouse`）。独立 APK 方案为 2D overlay + 无障碍（已验证整屏镜像/横屏生效），不是原生射线。
- **门禁**：B 站全屏、设置列表、普通 App 中：指针/点击/拖动/返回/Home/音量/滚动均可复现。

### WP6：鲁棒性、延迟与验收

- 手丢失/边缘/遮挡：失效与重捕获策略（短暂保持→释放→重新捕获；回正）；
- 平滑与预测：OneEuro 已有，需为 VR 射线增加速度自适应平滑/预测，处理 15 Hz→70/90 Hz 显示的步进感；
- 延迟测量：UVC 时间戳→推理→动作→显示各环节打点，目标参考 < 80 ms（现状未量化）；
- 稳定性：长时运行、相机偶发中断恢复、与 Monado 现有输入（手机/CF20）切换不崩；
- 与相机共用：若同时启用 Monado 的 6DoF 头追/原厂套件（也需要同一相机/定位器），需要把同一 UVC 帧同时送给两套管线；只用眼镜 IMU 做头追 3DoF 时无冲突。

---

## 5. 难度评估

### 5.1 分项评分

| 维度 | 评分 | 依据 |
|---|---|---|
| 原理可行性 | **高**（可行） | 采集、手势、2D 交互已真机闭环；Monado 源码与 CF20 驱动参考都在；OpenXR profile 机制成熟 |
| Monado 集成工作量 | **中** | 需补构建链 + 写虚拟设备/JNI + 坐标时间变换；不需要重写运行时或应用 |
| Projector 全动作 | **中低** | 现有 APK 加全局动作与少量手势/菜单，风险小 |
| 手势语义/误触/可发现性 | **中高** | 裸手没有实体按键与触控板，多个动作必须共享手势空间；需要多轮实机调试与用户测试 |
| 跟踪质量与延迟 | **中高** | 15 Hz 亮帧上限（暗帧无手部信息）；边缘/侧向手检出率低；3D 精度/延迟尚未量化；会影响射线抖动与点击时机 |
| 与真实 CF20 的体感差距 | **客观存在** | 无触觉反馈、无物理按键确认感、15 Hz vs CF20 高回报率；能做到「功能等价」，不能承诺「游戏级手感等价」 |

### 5.2 综合判断

- **只做「Monado + Projector 里指向射线 + 捏合确认」**：难度 **中等**，是一到两个集成里程碑能出可演示结果的范围。
- **做齐全 CF20 所有功能并稳定可用**：难度 **中偏高**。不是算法做不到，而是把实体控制器的按键语义搬到裸手上需要产品设计、误触调参、跟踪稳定性与原生集成四件事同时成立。
- 建议把 L3 Mercury 视作后续鲁棒性增强（尤其边缘/侧向检出），**不必等 L3 再开工 L1**；Mercury 若落地，可直接接到同一接口后面。

---

## 6. 主要风险与对策

| 风险 | 影响 | 对策 |
|---|---|---|
| 15 Hz 亮帧上限 + 遮挡/边缘漏检 | 射线抖动、丢手、点击时机不准 | 预测/平滑（OneEuro+外推）、失效/重捕获状态机、必要时提高推理速度；后续接 L3 Mercury |
| 多动作手势误触/记不住 | 体验差、误操作 | 少手势 + 径向菜单/模式切换；驻留+释放确认；可自定义；HUD 反馈；先做原型测误触率再定稿 |
| Monado 构建链不熟 | 无法进入集成 | 先做 WP1 门禁；补齐 SDK 35/Build Tools 34/CMake/Eigen/glslang；先出预览包跑通 hello_xr |
| 自签包与官方包冲突 | 不能覆盖安装 | 用预览包名或独立 applicationId；需要时卸载官方预览包，保留稳定版对照 |
| 相机与 Monado 6DoF 定位共用 | 抢占接口/0 帧（类似 BUG-05） | 固定 HID→UVC 顺序；同一 UVC 帧复用给两套管线；明确单一相机所有者 |
| 坐标/时间错位 | 射线偏、延迟大 | 用出厂标定做严格坐标链；时间戳对齐预测显示时刻；实测打点校准 |
| 「全部功能」范围歧义（CF20 vs 6DoF 手柄） | 需求偏移 | 本报告先按 CF20（3DoF）清单；若也要 6DoF 手柄功能，补摇杆/AB/握持映射，架构不变 |
| 与 L2 双手冲突 | 后续返工 | L1 先单手机制（默认右手）；接口按左右手角色设计，L2 直接扩展 |

---

## 7. 验收测试矩阵（建议）

| 编号 | 场景 | 操作 | 通过标准 |
|---|---|---|---|
| A1 | Monado 3D 启动器 | 手在画面内移动/指向 | 射线连续跟随、无明显跳变；丢失时指针明确失效/恢复 |
| A2 | Monado 3D 启动器 | 捏合（快速/慢速/连续） | 选择命中控件；按下/释放可测；误触率记录 |
| A3 | Monado 3D 启动器 | 触控板手势/菜单/Home/返回/音量/长按回正 | 与 CF20 同效果逐项通过 |
| A4 | OpenXR `hello_xr` 或测试 App | 绑定 `khr/simple_controller` / `XR_HUAWEI_controller_interaction` | 应用无需改，`select`/姿态/后续动作可读 |
| A5 | CV10 Projector | 普通 App / 设置 / 全屏横屏视频 | 指针、点击、拖动、返回、Home、音量、滚动/回正全部可用，overlay 可见不挡触摸 |
| A6 | 延迟与稳定 | 连续操作 + 长时运行 | 延迟实测记录（目标 < 80 ms）；无崩溃/掉帧/失联；手丢失后可恢复 |
| A7 | 兼容性 | 与手机/CF20 输入切换 | 角色/来源切换正常，不冲突不崩 |

---

## 8. 建议实施顺序与待确认点

**建议顺序（按风险先过门禁）**：

1. **范围定稿**：确认 CF20（3DoF）还是同时含 6DoF 套件手柄；确定动作—手势/菜单方案。
2. **WP1**：Monado_CV10 源码在 Mac 构建出可运行预览包（最大未知工程风险，先过）。
3. **WP2 + WP3 最小闭环**：手追进 Monado → 虚拟 CF20 出射线 + 捏合选择，3D 启动器与 `hello_xr` 可验证。
4. **WP4**：补齐触控板、Home、返回、音量、菜单、回正与视觉反馈，做误触/可发现性迭代。
5. **WP5**：独立 APK 补齐 Projector 全动作（可与 WP4 并行，工作量小）。
6. **WP6**：延迟/稳定性/多场景验收，更新测试报告与 roadmap 状态。

**需要你确认的 3 个决策点**：

1. 「CF20 所有功能」是否只指 **CF20 单手柄**（触控板/扳机/Home/返回/音量），还是也要覆盖 **6DoF 游戏套装手柄**（摇杆/握持/A/B）？
2. 非指针按键（Home/返回/音量/触控板）你更倾向 **纯手势快捷动作**（快、但要记手势、可能误触）还是 **手势 + 径向菜单/模式切换**（可靠、多一步）？建议先用原型对比再定。
3. 是否接受在 **Monado_CV10 实验预览包 / 独立构建包** 上验证（因为自签包不能覆盖官方安装包）？稳定版可保留作对照。

---

## 9. 范围收窄后的修正（2026-12-16 14:03，用户确认）

### 9.1 范围与难度重评

| 项 | 原报告 | 收窄后 |
|---|---|---|
| CF20 范围 | 全部 3DoF 功能 | 仅 **握持/瞄准姿态、指向射线、确认/选择（捏合/扳机）、返回、Home** |
| 不做 | — | 音量（眼镜独立实体键）、回正/居中（绝对映射无累积漂移，不需长按 Home 回正）、触控板 XY/触摸/点击、菜单/握持键、电量/角速度、6DoF 套装手柄 |
| 整体难度 | 中偏高 | **中**：Projector 补齐返回/Home 为低；Monado 集成（WP1–WP3）中等为主；交互语义风险明显下降（只剩 返回/Home 两个非指针动作） |
| 最大风险 | 多动作手势语义+15Hz/边缘鲁棒性 | 转为 Monado 集成工程与 15Hz 下的射线平滑/丢失恢复；手势语义降为次要 |

### 9.2 非指针动作的两类实现方案（图例已给用户，待原型对比选定）

| 方案 | 做法 | 优点 | 代价 |
|---|---|---|---|
| A. 纯手势 | 每个动作配一个固定手势/保持（如 捏合=确认、握拳=返回、张开掌保持=Home），直接触发 | 快、无中间界面 | 要记手势；自然动作（握拳/张手）易误触；可发现性差 |
| B. 手势 + 径向菜单 | 一个触发手势（如握拳保持 0.4 s）在指针/射线旁弹出环形菜单（返回/Home），指向 + 捏合确认 | 不用记多个手势、误触低、易扩展 | 多一步（约 0.5–1 s） |

建议：L1 先做 A 的最小版本（接入快、验证动作通路），同时把 B 做成可切换选项做原型对比，按误触率与主观体验定稿。**进展（2026-12-16 14:43）**：方案 A 已实现进 APK（Victory 保持 ≥0.45 s → 返回；Closed_Fist 保持 ≥0.45 s → Home；屏蔽拖动/捏合/无追踪；待实机手势复验）；B 保留不做。

### 9.3 构建包与 GitHub fork 路线

- 开发期：本地自签包**不能覆盖**官方 Monado CV10 安装（签名不同），需用预览包名（如 `org.cv10.monado.out_of_process.launcher_preview`）或另改 `applicationId`（如 `org.hvrg.monado.cv10`）做实验包，16 KB 页对齐；官方稳定版保留作对照。
- 完成后：在 GitHub **fork `RayforLoy/Monado_CV10`** 并建特性分支承载改动（虚拟 CF20 设备 + 手追接入 + 必要构建脚本），改动收敛在独立驱动/设备模块，方便跟踪上游更新与提 PR；发布用正式 keystore 签名的 release 包附在 fork 的 Releases，或以 fork 分支构建说明替代官方包。Monado 为开源项目，fork 与再分发需保留原许可与声明。
- 建议改动保持“可插拔”：手追走独立 service/库，虚拟 CF20 设备按 Monado 既有 controller profile 注册，尽量不改启动器与应用。

### 9.4 3D 精度 / 端到端延迟量化：现状与收益

| 项 | 现状 | 说明 |
|---|---|---|
| 3D 精度 | **重复性已量化（2026-12-16，见 `docs/report-3d-latency-2026-12-16.md`）**：静止段掌心中心单帧 p50 0.15 / p95 0.30 mm，指尖 0.41 / 1.01 mm，aim 静止抖动 0.175°（1 m 处 3.1 mm，动作中保守上界 0.854°）；`ray_gap_median` 2.83 mm、`palm_len` 噪声 1.66 mm、棋盘重投影 P95 0.163 px。**绝对准确度仍未测** | 一致性/重复性≠绝对误差；绝对误差需棋盘 3D 真值或外部跟踪（约半天） |
| 延迟 | **host 侧已打点（2026-12-16）**：亮帧间隔 66.7 ms；回放有手 compute p50 52.6 / p95 68.6 ms；live `recv2draw` p50 59.1 / p95 69.5–73.4 ms，`recv2result` p50 51.7 / p95 59.6–64.1 ms，`wait` 0.3 ms、`result2main` 0.6 ms；估算物理手势→onDraw ≈ 92 ms 中位 / 最坏 ≈127 ms | 仍缺：15 Hz 采样等待（均值 33 ms 已计入）、眼镜 HDMI/面板显示链路延迟、触摸注入→UI 可见延迟未打点 |

**已做（2026-12-16 轻量版，详见 `docs/report-3d-latency-2026-12-16.md`）**：重复性亚毫米、aim 静止 0.175°（动作中 0.85° 保守）、host 管线 59 ms 中位 + 15 Hz 采样 33 ms 均值；结论L1需平滑/预测、目标不宜过小、<80ms 仅在帧到达到绘制口径成立。绝对 3D 准确度与显示链路延迟仍需后续补测。原备选收益分析保留如下：：
- 决定射线平滑/预测策略与是否够用：VR 射线对方向抖动和延时比 2D 光标敏感；若 3D 误差在 1 m 处达数厘米，小目标会点不中，需要在 L1 里加滤波/预测/两点校准或缩小可选目标。
- 提供 L1 验收（延迟 < 80 ms、抖动可接受）与 CF20 体感对比的客观数字；避免“体感还行”但无法回归。
- 指导 L2 双手缩放/旋转精度需求与后续 L3 Mercury 的收益评估。
- 方法：UVC 帧时间戳与推理/绘制/注入事件打点（logcat 或专用调试通道）测端到端分布；3D 绝对精度可用已知平面/标定板或指尖触屏落点做真值对照（复用现有标定与截屏）。不影响现有功能，仅加观测。

### 9.4b 绝对 3D 准确度第一层结果（2026-12-16 15:50，✅ 已完成）

- `calib-check --accuracy`（新）：6 视角棋盘 3D 重建残差 RMS **0.56–1.52 mm** / P95 **0.99–2.92 mm** / max 1.26–3.77 mm（20–39 cm）；深度尺度 −2.2%～+3.1%（与出厂 Tcm 外参 LOO 旋转 0.71° 一致）；详见 `docs/report-3d-latency-2026-12-16.md` §6。第二层（手部 landmark 绝对准确度）留待 L2。

### 9.5 备选或补充操控方式（除虚拟 CF20 外）

| 方案 | 适用场景 | 评价 | 结论 |
|---|---|---|---|
| 虚拟 CF20 设备（本方案） | Monado CV10 | 对应用零改动、兼容 3D 启动器与现有 OpenXR 应用，最通用 | **Monado 基线必做** |
| fork CV10-projector 接入裸手手追（复用其 ControllerAim/ControllerMouse） | CV10 Projector 原生射线 | 可得到与 CF20 相同的原生射线/瞄准确认/按键/触控板语义；需按 GPL-3.0 开源改动 | **搁置（2026-12-16 16:51 决定，待 L2/L3 之后回头考虑）**；L1 期间 Projector 侧用独立 APK 2D overlay |
| 头部/视线射线 + 捏合点击（gaze ray） | Monado CV10 | 射线由 HMD IMU 驱动，稳定且不受 15 Hz 手部抖动；手只负责捏合/返回/Home，手臂不累；但指向感是“看哪指哪”，不如手自然 | 作为可选模式/备选，若手部射线抖动大再加 |
| 原生手部追踪（`XR_EXT_hand_tracking` 关节）+ 捏合 | Monado CV10 / L2 | 更丰富（抓取/手势），支持的应用少，启动器不一定消费 | L2 时再考虑与虚拟 CF20 双输出 |
| 近场直接触控（poke） | Monado CV10 启动器 | 直观但要抬臂，15 Hz 下精度差 | 可作辅助，不替代射线 |
| 手势捷径（无光标滑动手势） | Projector | 免光标操作但可发现性差 | 仅作为补充 |
| 相对位移/加速（P2-14） | Projector 2D | 减少手部摆幅，属现有映射调优 | 与 L1 独立，可并行 |

**结论**：虚拟 CF20 路线在兼容性与工作量上仍是最优基线；gaze ray 与原生手部关节是可选增强，不必替代基线。

### 9.6 为什么不应跳过 L1 直接 L2

- L2 需要同一套 Monado 集成（构建链、UVC 进 Monado、虚拟输入设备、坐标/时间对齐），无 L1 也要先做这些；L1 收窄后是最小验证门槛（射线+捏合+返回/Home）。
- L2 额外需要：双手检测与配对（当前管线为单手）、`side_conflicts` 修复、双手手势语义（抓取/缩放/旋转）——难度显著高于收窄后的 L1。
- 结论：**L1 是 L2 的技术前置**，按 L1 最小闭环 → L2 推进更稳妥；但 L1 的视野可以按 L2 需要设计成单手/双手通用接口，避免返工。

---

## 附录 A：关键参考与落点

- 现有 2D APK 与管线：`android/handpointer-app/`（`HandTrackingService`、`CursorMapper`、`CursorOverlay`、`HandAccessibilityService`、`UvcCamera`、`native/handpointer_jni.cpp`）；核心在 `core/`。
- Monado_CV10 接入分析：`docs/android-capture-runbook.md` §9.36（`Cv10KitCamera`→UVC、`Cv10KitHands` 替换、`Cv10KitTrackingService.readHand` 10-float 接口、坐标/手性注意）。
- CF20/套件协议研究：`/Users/dornamwu/WorkBuddy/2026-12-10-18-40-16/repo-research/fetched/` 下 `r1_docs__reference__monado-cv10__README.md`、`r3_controller__kit-6dof-protocol.md`、`r3_controller__oem-controller-switching.md`。
- 初始目标交接：`~/hvrg/hand-tracking-agent-handoff.md`（虚拟控制器：Aim/Grip/select/click）。
- 本机 P1-6 实测：`docs/test-report-2026-12-16-p1-6.md`（含 UVC、HID 标定、2D 光标与无障碍注入的最终结果）。

## 附录 B：为什么不是「直接改几行」

- 现有 APK 的最终输出是 Android 输入事件，**进不了 OpenXR 运行时的 3D 输入路径**；Monado 应用读的是控制器 pose/action，不是屏幕触摸。
- CF20 的「Touchpad XY / 扳机 / Home / 返回 / 音量」在裸手上没有一一对应的物理动作，必须设计语义映射并验证误触。
- 15 Hz 亮帧上限与边缘/遮挡检出率决定了 VR 射线不会天然达到实体手柄的流畅度，需要预测/恢复策略与实测接受度。
