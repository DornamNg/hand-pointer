# 阶段路线：L0 → L3

这四个阶段是**交付形态**的分级，不是算法分级。同一套手追能力，逐步从「Mac 上的参考实现」推进到「眼镜上、在 monado 里、双手交互」。

定义由用户 2026-12-14 15:00 给出，此文档为唯一权威版本。

---

## 总览

| 阶段     | 一句话                                                                                                                                                                                                                                                                                               | 运行位置 | 状态                                                    |
| ------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---- | ----------------------------------------------------- |
| **L0** | Mac 上的 Python 参考管线，出光标 + 捏合                                                                                                                                                                                                                                                                       | Mac  | ✅ 已固化                                                 |
| **L1** | 裸手 = CF20 精简版（3DoF）：monado CV10 与 CV10 Projector 中握持/瞄准姿态、指向射线、确认/选择（捏合）、返回、Home（2026-12-16 14:03 范围收窄；音量/回正/触控板/菜单/6DoF 套装不在范围）。**2026-12-16 16:51 决定：CV10 Projector 原生射线（fork CV10-projector 接入裸手虚拟 CF20）先搁置，待 L2 甚至 L3 完成后再回头考虑；L1 期间 Projector 侧沿用独立 APK 的 2D overlay（指针/捏合/拖动/返回/Home 已验证）** | 眼镜   | ✅ 主线完成（WP1–WP5，2026-12-18：Monado_CV10 虚拟 CF20 + 手势映射，PR #3 / Release v0.1.4-rc.14-hand-wp5；WP6 打磨与左手/输入源切换留后续） |
| **L2** | 用 monado CV10 时，手势在 VR 空间里**双手**控制和交互                                                                                                                                                                                                                                                             | 眼镜   | ⏸ 跳过（2026-12-18 决定）：直接进 L3；仅保留左手入画测试/双手素材，并入 L3 套件（10/12 段） |
| **L3** | 换成更适合双目黑白摄像头的 monado Mercury 算法                                                                                                                                                                                                                                                                   | 眼镜   | 🟡 进行中：12 段采集套件已收齐（2026-12-23，`MANIFEST.md`）；Gate 1 有条件通过（`docs/l3-gate1-results.md`）；后处理微调（z 轴滤波 + 双比值捏合门）已落地 hand-pointer 与 Monado_CV10（2026-12-23/24，MediaPipe 保持单 3D 门）；下一步真机 A/B + 模型层微调 → Gate 2 端侧 bench 已通过（2026-12-26：XNNPACK 2 线程 7.8 ms / CPU 3 线程 9.9 ms p50）；待接 `hg_sync` 原生路径 |
| **L3.5** | L3 之后的**交互模型演进**（非新交付阶段）：Mercury 26-DoF 骨架 → 指节级捏合/抓握模拟、掌面菜单/手腕按钮、双手缩放；输出双轨（虚拟 CF20 兼容层 + `XR_EXT_hand_tracking` 原生手追） | 眼镜 | ⬜ 未开始（L3 后，2026-12-21 讨论定稿） |

> **L3.5**（2026-12-21 新增）不是新的交付阶段，是 L3 之后的交互模型演进线，详见 L3.5 节；L3 阶段交互模型与输出契约不动。

**关键约束**：L1/L2/L3 全部运行在**眼镜（Android/arm64）**&#x4E0A;，不是 Mac。所以从 L1 开始，**NDK 交叉编译是硬前提**。

> **NDK 已于 2026-12-14 15:40 装好并验证**（r26d，`~/Library/Android/sdk/ndk/android-ndk-r26d`）。  
> 已实证：probe 可交叉编译上机运行；MediaPipe 后端 `.so` 可用 bazel 重建，  
> 且与旧产物**功能等价**（同一回放 `ray_gap_median_mm` 两边都是 4.30284）。  
> 详见 `docs/android-capture-runbook.md` §9.1.3 / §9.1.4。

---

## L0：参考管线（已固化）

- **位置**：`tools/hand_tracking`（Python，需要 numpy + opencv + mediapipe）
- **入口**：`python3 -m tools.hand_tracking <clip.hvrds> --trace x.jsonl --video x.mp4`
- **状态**：参数于 2026-12-09 实测定死，不再用临时脚本拼装
- **作用**：**数值真值**。C++ 侧的三角化与它对齐到 0.5 mm，所以 L0 的结果可以直接当 L1 的验收基准

**不解决**：绝对映射、遮挡恢复、双手。

详见 `docs/hand-tracking-pipeline.md`。

---

## L1：裸手等价于 CF20 手柄（monado CV10 + CV10 Projector）

**目标（2026-12-16 14:03 范围收窄，用户确认）**：不用实体 CF20（仅 **3DoF 单手柄**，不含 6DoF 游戏套装手柄），裸手覆盖 CF20 的核心子集即可：

- **monado CV10（OpenXR 运行时 / 3D 启动器 / 第三方 OpenXR 应用）**：产生握持/瞄准姿态（`aim/grip pose`）与指向射线，捏合触发确认/选择（`select/click`，扳机同源）。
- **CV10 Projector（投屏手机画面）**：等价操作为指针移动、捏合确认/点击、拖动、返回、Home。
- **明确不做**：音量（眼镜本身有独立实体按键）、回正/指针居中（绝对映射无累积漂移，每个手势位置即绝对坐标，无需 CF20 长按 Home 回正；若后续做相对位移+离合 P2-14 再另设重置）、触控板 XY/触摸/点击、菜单/握持键、电量/角速度、6DoF 套装手柄（摇杆/握持键/A/B）。

| 项    | 内容                                                                                                                                                           |
| ---- | ------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| 运行位置 | 眼镜（Android arm64）：Monado CV10 内集成（虚拟 CF20 设备）+ 独立手势光标 APK（CV10 Projector / 2D，已有指针/点击/拖动，加返回/Home）                                                           |
| 输入   | CV10 双目光流（免 root UVC 亮帧 ~15 Hz）+ 现有 21 点手势管线                                                                                                                 |
| 输出   | Monado：OpenXR `aim/grip pose` + CF20 同款动作路径（`select/click`、`trigger`、`back`、`home`）；Projector：Android 指针/点击/拖动 + `GLOBAL_ACTION_BACK` / `GLOBAL_ACTION_HOME` |
| 前置依赖 | **NDK**（已解除）；Monado_CV10 完整源码（基于 Monado ce2b721，可构建）；现有 P1-6 APK 与 C++ 手势管线                                                                                  |

**验收**（可测，逐条）：

1. Monado CV10 中手追作为虚拟 CF20 被运行时识别，应用绑定的 `khr/simple_controller` / `XR_HUAWEI_controller_interaction` 动作可用（aim/grip、select/click、back、home），不崩、不掉帧
2. aim/grip 射线随手腕/指尖连续变化，抖动可接受；手丢失/边缘进入有明确失效与恢复
3. 捏合 → `select/click` 按下 + 释放，误触发率可测
4. 返回与 Home：在 3D 启动器（或 `hello_xr` 测试应用）中稳定触发，误触率可测；手势语义定稿（纯手势 vs 手势+径向菜单，2026-12-16 已给图例对比，待原型实测选定）
5. CV10 Projector 中：指针、捏合点击、拖动（已验证）+ 返回、Home 可用，且不遮挡/不冲突（**由现有独立 APK 的 2D overlay 承担**；Projector 原生射线/fork 路线按 2026-12-16 16:51 决定搁置至 L2/L3 之后）
6. 端到端延迟与稳定性有实测（目标参考 < 80 ms，受 15 Hz 亮帧/推理限制需实测；3D 精度/端到端延迟尚未量化，量化收益见评估报告 §9.4）

**评估报告**：`docs/report-bare-hand-cf20-2026-12-16.md`（2026-12-16；范围收窄后整体难度降至「中」：主要工程量仍是 Monado 集成，交互语义风险因只剩 返回/Home 明显降低；构建包路线：开发期用独立包名校验，完成后以 GitHub fork 分支承载改动，见报告 §9.3）

**Projector 原生 CF20 能力更正（2026-12-16 15:32）**：CV10 投屏（`org.cv10.mirror` v0.1.9，源码 `RayforLoy/CV10-projector` GPL-3.0）内置 CF20 BLE 输入（`Cv10ControllerLink` → `ControllerMouse`/`ControllerAim`/`MouseAccessibility`），连真实 CF20 有原生射线与全部按键。裸手要在 Projector 获得原生射线需 **fork CV10-projector** 接入虚拟 CF20 输入（与 Monado 的虚拟 CF20 是两套独立输入：Projector 不读 Monado OpenXR）；现有独立 APK 是 2D overlay 方案（已验证点击/拖动/返回/Home）。L1 验收相应扩为“Monado 虚拟 CF20 + CV10-projector 接入手追（原生射线）”两条线。

**范围决定（2026-12-16 16:51，用户决定）**：**Projector 的裸手接入虚拟 CF20（fork CV10-projector，获取原生准星/射线 + 原生按键语义）先搁置，等完成 L2 甚至 L3 之后再回头考虑继续**。理由与评估：路线 P 约 4–7 个工作日（含缓冲 1–2 周），最大不确定性在 Projector 构建链（需 SDK 36/build-tools 36、GPL-3.0 fork、独立 applicationId）与手追嵌入的权限/相机生命周期；而 Projector 的“原生射线”经核对实为镜片畸变 shader 里的准星圆点（`MirrorRenderer` `cursor` uniform），输入经 `ControllerMouse`（yaw/pitch ±42°/±32° 映射 + 0.28 平滑）→ `MouseAccessibility`，与现有独立 APK 的 2D overlay 体验差距有限。因此 **L1 范围调整为：Monado CV10 虚拟 CF20 为 L1 主线；CV10 Projector 侧由现有 APK（2D overlay + 无障碍 + 手势映射，已验证）承担，不做 fork**。待 L2/L3 完成、且确有 Projector 原生射线需求时再评估重启（评估细节见 `docs/report-bare-hand-cf20-2026-12-16.md` §9.5 与 `docs/session-2026-12-16.md` §13）。

**轻量 3D 精度/延迟量化（2026-12-16，✅ 已做，`docs/report-3d-latency-2026-12-16.md`）**：

- 3D 重复性（ 过滤后）：静止段掌心中心单帧 p50 0.15 / p95 0.30 mm；指尖 0.41 / 1.01 mm；`ray_gap` 中位 2.83 mm；`palm_len` 噪声 1.66 mm（与 §9.23 一致）。aim 方向抖动静止段 0.175°（1 m 处 3.1 mm），全段含动作保守上界 0.854°（14.9 mm）。**绝对 3D 准确度仍未测**（需棋盘 3D 真值，约半天）。
- 延迟：亮帧间隔 p50 66.7 ms（15 Hz）；设备端回放有手 compute p50 52.6 / p95 68.6 ms（post-lock）；live 管线 `recv2draw` p50 59.1 / p95 69.5–73.4 ms（清净负载；高负载 p95 77–115 ms）；`wait` 0.3 ms、`result2main` 0.6 ms。加 15 Hz 采样平均等待 33 ms，估算物理手势→onDraw ≈ 92 ms 中位 / 最坏 ≈127 ms（不含眼镜显示链路）。L1 建议：平滑+预测补偿 15 Hz 采样等待；目标尺寸/延迟验收按实测调整。
- 方案 A 已实现并扩展（APK 15:44）：**手势说明 + 自定义手势→功能映射**。7 种预设名称（规则分类自 21 点，非独立手势模型）：Closed_Fist/Open_Palm/Pointing_Up/Thumb_Up/Thumb_Down/Victory/ILoveYou（+None）；捏合固定点击/拖动，Open_Palm 固定光标不参与映射；其余 6 种可映射到 18 项动作（返回/Home/最近任务/通知栏/快捷设置/锁屏/截屏/音量±/媒体播放暂停/上下曲/四向滑动/电源菜单/无），默认 握拳=Home、剪刀手=返回，保持约 0.5 s 触发。动作派发经 debug 注入全部通过（`ok=true`/swipe completed）；真实手势触发待实手复验。
- **绝对 3D 准确度第一层已完成（15:50，`calib-check --accuracy`）**：6 视角棋盘 3D 重建残差 RMS 0.56–1.52 mm / P95 0.99–2.92 mm / max 3.77 mm（20–39 cm）；深度尺度 −2.2%～+3.1%（Tcm 外参不确定度 0.71° 主导）；第二层手部 landmark 绝对准确度留待 L2。

**L1 WP2 手追进 Monado 进程 · 连续 aim pose（2026-12-17 11:59，✅ 门禁通过）**：`~/hvrg/Monado_CV10` 新增 Java `Cv10HandUvc`（UVC 直读，16 异步 bulk / 帧重组 / 亮帧过滤）+ `Cv10HandTrackingService`（前台服务：HID interface 2 读出厂标定并先释放 → 基线校验 0.12160 m → asset 模型 → `handpointer_jni` 推理 → 相机系经 `tbc` + body→HMD(-90° Z) 变到 HMD-local aim 样本，`readAim([F[J)J` 静态 JNI 输出 origin/quat/pinch/gap/时间戳，250 ms 过期）+ `Cv10KitActivity` 按钮/`AndroidManifest` 声明；原生 `cv10_hand.c/.h`（`Huawei CV10 bare-hand controller` 右手设备，AIM/GRIP/SELECT 三输入，worker 4 ms 轮询、按样本时间戳取头显姿态合成到 tracking-origin 入 `m_relation_history`）+ `android_prober.c` 接线 + `CMakeLists.txt`；hand-pointer 侧 `handpointer_jni.cpp`/`NativeBridge.java` 新增 wrist 输出（索引 20–22）并重编 `libhandpointer_jni.so`。实机（11:43–11:59）：服务层 ~15 Hz 连续输出（tracked 224 帧 / 15 s，pinch=1 gap 8.2 mm，延迟 46–54 ms）；`hello_xr` 启动后 Monado 创建裸手设备（id=7），原生层 `CV10HandNative: aim samples=30/60/90/120/150`（≈15 Hz，tracking-origin `y≈1.42 m`、头前 0.36–0.42 m，pinch 翻转正常）。APK 63,697,838 B，SHA-256 `69a3a5be…4669`（归档 `Monado-CV10-0.1.4-rc.14-preview-hand-arm64-debug.apk`）；日志 `docs/assets/2026-12-17-l1-wp2/aim-log.txt`，详见 `docs/l1-wp2-monado-hand-aim.md`。未做：按钮/触控板（WP3）、预测显示时间对齐/外推（WP3/WP6）、左手与角色交换（WP3/L2）。

**L1 WP3 Monado 虚拟 CF20 输入设备（2026-12-17 15:20，✅ 3D 启动器门禁通过；gaze + pinch 收尾）**：`cv10_hand.c` 升级为 `XRT_DEVICE_HUAWEI_CONTROLLER`（`'Huawei CV10 bare-hand CF20 controller'`，id=7 右手，30 输入与物理 CF20 同布局；捏合驱动 `SIMPLE_SELECT_CLICK` 与 `HUAWEI_TRIGGER_CLICK/VALUE`，其余动作占位待 WP4）；瞄准改为 **gaze + pinch**：`AIM` 在查询时刻（`at_ns`）取 1000 Hz 头显姿态指向视线点（头前 1.45 m），射线起点仍为手腕（历史外推）；15 Hz 手部姿态只做 wrist/grip/模型姿态与捏合事件（450 ms 过期、速度平滑、`m_relation_history` 外推）；`android_prober.c` 手追运行时裸手虚拟 CF20 接管右手、否则回退 CF20/手机；顺带修复 `cv10_worker` IMU 滤波器时间戳断言（改用单调 `mapped`）。实机（15:13–15:20）：`bare-hand CF20 device created (inputs=30)`、`OXR Right: 'Huawei CV10 bare-hand CF20 controller'`；手部 ~15 Hz `pinch` 翻转；3D 启动器注视卡片 + 捏合成功打开 Wolvic（用户确认"选择成功"）；`hello_xr` select 未在最终版单独复测（同一 select 路径）。早期 v1/v2 手部直接瞄准（wrist→index、头→手腕 + 1.6× 俯仰增益）因 15 Hz + 50–90 ms 延迟 + 深度噪声废弃。APK 63,702,701 B，SHA-256 `2d6b133a…c95b`（归档 `Monado-CV10-0.1.4-rc.14-preview-hand-arm64-debug.apk`）；日志 `docs/assets/2026-12-17-l1-wp3/aim-log.txt`，详见 `docs/l1-wp3-monado-virtual-cf20.md`。未做：其余 CF20 动作（WP4）、左手/角色切换、输入源设置切换、`hello_xr` select 复测。

---

**L1 WP1 Monado_CV10 构建门禁（2026-12-17 05:30，✅ 构建通过；2026-12-17 11:21 实机门禁 ✅ 通过）**：`~/hvrg/Monado_CV10`（`v0.1.4-rc.14-0-g2a4d767`）在本机 macOS 构建成功，产出 Preview Debug APK `org.cv10.monado.out_of_process.launcher_preview`（arm64-v8a，28,693,822 B，SHA-256 `1415b683…33d1`，debug 签名 v2 通过，6 个 `.so` LOAD 对齐 0x4000 = 16 KiB 页兼容），归档 `~/hvrg/Monado_CV10/build/cv10-apks/Monado-CV10-0.1.4-rc.14-preview-arm64-debug.apk`。工具链补齐：SDK Platform 35 + Build-Tools 34.0.0（腾讯镜像）、NDK r26d 建版本名软链 `26.3.11579264`、Eigen 5.0.0（SDK CMake 配置到 `~/hvrg/tools/eigen-build`）、glslang 16.7.0、Gradle 8.12、Python 3.13（脚本需 ≥3.10 的 `str | None`）；`~/.gradle/init.d` 把 dl.google.com 重定向到阿里云 google 镜像；仓库本地改动 3 处（`local.properties`、`gradle.properties` 加 `android.builder.sdkDownload=false`、`openxr_android/build.gradle` 加 `-DPython3_EXECUTABLE`）。**实机门禁（2026-12-17 11:14–11:21，设备 192.168.3.4:5555）✅**：备份并卸载设备上 2026-12-14 官方预览包（`~/hvrg/backup/monado-preview-20261214-official.apk`，`dd780c9d…30c0`）→ 装本机 debug 构建 → 授权 HUAWEI GLASS HID → Broker 勾选 Monado CV10 → `hello_xr` 双目出画（`docs/assets/2026-12-17-l1-wp1/glasses-hello-xr.png`）→ 3D 启动器双目应用网格出画（`glasses-spatial-launcher.png`，`OpenXR controller render model loaded: 400 triangles`）→ IMU 头追 1000 Hz 连续流（`MonadoCV10: CV10 valid IMU samples=… deviceNs=…`，偶发 missed frame 1.7–5.5 ms，无崩溃）；6DoF locator 的 Camera2 EXTERNAL 路径本机不可用（已知），本门禁头追 = IMU 3DoF。详见 `docs/l1-wp1-monado-build-gate.md` §5.1。

---

## L2：VR 空间双手交互（⏸ 2026-12-18 决定跳过，直接进 L3）

> **决定（2026-12-18，用户确认）**：**不做 L2 作为独立阶段，直接进入 L3**。L2 的双手 VR 交互降级为产品 backlog，待 L3（或换 tracker）落地后再评估，避免在 15 Hz + MediaPipe 推理 42–52 ms 的现有后端上做返工。
>
> **理由**：① 15 Hz 亮帧 + 推理已占帧预算 60–75%，双手要 per-hand 推理/配对，现有后端吃不下；② L1 的 gaze+pinch + 7 手势自定义映射已覆盖单手核心交互；③ 双手交互的体验上限受跟踪后端（edge-on / 左手 / 3D 抖动）限制，先换后端收益更大。
>
> **保留并并入 L3 的事项**：① 左手入画/左右手判定鲁棒性 → 套件第 10 段 + Gate 0 左右手/眼序修复；② 双手素材 → 套件第 12 段（可选，不参与 L3 判定）；③ `side_conflicts` 修复、per-hand `both_rate` → 延后到恢复 L2 时；④ 第二层手部 landmark 绝对准确度 → 延后（L3 微调时一并量）。

**目标（恢复 L2 时）**：在 monado CV10 里用**双手**在 VR 空间里控制和交互。

| 项        | 内容                                                    |
| -------- | ----------------------------------------------------- |
| 与 L1 的差别 | 单手 → 双手；射线上加手势语义（抓取、缩放、旋转）                            |
| 前置依赖     | L1 完成（✅）；**L3 完成（跟踪后端稳定）后再做** |

**验收（恢复 L2 时沿用）**：

1. 双手同时 tracked（当前单手 both_rate 概念要扩展成 per-hand）
2. 左右手判定稳定（MediaPipe `side_conflicts` 0–10，需要降到稳定）
3. 至少一种双手手势可复现（如双手拉开 = 缩放）

**已知风险**：`side_conflicts` 在手快速移动时会翻转（实测 4–10 次/500 帧）；恢复 L2 时先解决。

**与 L1 的关系（2026-12-16）**：L2 与 L1 共用同一套 Monado 集成（UVC 进 Monado 进程、虚拟输入设备、坐标/时间变换），且需要把现有单手管线扩成双手检测/配对并修复 `side_conflicts`；所以先做已收窄的 L1 最小闭环（射线+捏合选择+返回/Home）风险最低，不建议直接跳 L2。

---

## L3：Mercury 替换 MediaPipe（评估结论 2026-12-18）

**状态（2026-12-21 下午）**：🟡 **Gate 0 探针修复 + 首轮指标完成（Go，有条件；`docs/l3-gate0-results.md`）**。已修正 `mercury_probe` 的 payload 行交错解包 bug（旧「0/600、4/300、左右手判反、`--bright-only` 0 检出」均为错图假象）；`enhance + bright-only + 门限 0.7` 下 hand7 亮帧 **190/190（100%，预热 10 帧后）检出、判右手**，c3fix 30/30（100%），hand8 220/222（99.1%，但 DetNet 判成左手——几何手性同 hand7，需手性覆盖）；加 OneEuro 后掌心 0.18/0.31 mm、aim RMS/√2 0.31°（MediaPipe 0.15/0.30 mm、0.175°，约 1.8×）；单帧 12.3 ms（Mac x86，含增强）。此前已完成：评估 `docs/l3-mercury-eval.md`（2026-12-18）；采集套件 `docs/l3-capture-suite.md`（12 段，含实时预览录制、QC 与冻结规则，2026-12-19）；实时预览+录制工具（probe `--preview-port` + `tools/live_view.py`，主机验证通过，**真机待测**）。未完成：12 段套件实拍（设备离线，需连机 + 人工摆姿）；15 Hz 平滑系数/手性覆盖调参；**L2 已跳过**（见 L2 节）。

**状态（2026-12-23 傍晚）**：**12 段采集套件全部收齐**（`~/hvrg/captures/l3-20261221/`，01–12 + MANIFEST + sha256，另存 `gate1/` 复现数据）；**Gate 1 评测完成、有条件通过**（`docs/l3-gate1-results.md`，脚本 `~/hvrg/mercury-probe/eval_gate1.py`）：组 A 预热后检出 100%×4（≥ MediaPipe 100/100/100/96.8%）、组 B 07/08 侧向 99.5%/98.4% vs 31.6%/44.5%、左右手 12/12 全对、组 A 静止段 +OneEuro 掌心 p95 0.31–0.34 mm 与 MediaPipe 持平；**待微调两项**：① 3D 捏合间距在远距离/浅捏合偏松（02 漏 2 次、03 漏 1 次，组 A 捏合 9/12；palm_len 偏大 9–28% 且随距离膨胀）；② 02 远距离 aim 抖动 0.43° vs MediaPipe 0.13°。工具修复：`live_view.py` 预览锁饥饿 bug（sleep 移出锁外）；`eval_gate1.py` 新增。详见 `docs/session-2026-12-23.md`。

**状态（2026-12-23 夜 → 12-24）**：Gate 1 微调的后处理项已落地——`hand-pointer`（`PinchConfig` 双比值门 0.465/0.565 + 3D 0.56/0.66、`OneEuroFilterConfig::depth_min_cutoff_hz=0.15`）与 `Monado_CV10`（`hg_depth_filter.hpp` z 轴后置滤波、`hg_pinch.hpp` 双比值门接入 `ht_ctrl_emu.cpp`，提交 `18bb70b`）；MediaPipe 生产路径显式保持单 3D 门（避免 12 双手重叠误触 4→9），`libhandpointer_jni.so` 已重编并同步到 `Monado_CV10` jniLibs。仍待：真机 A/B（z 滤波、`MERCURY_FRAMERATE_SMOOTHING`、`MERCURY_NUM_FRAMES_BEFORE_DISPLAY`、`CEMU_LEGACY_PINCH`）、模型层微调（指尖深度一致性 / 组 B / 掌长尺度）、手性覆盖。

**状态（2026-12-26）**：**Gate 2 端侧 bench 完成、速度达标**（`docs/gate2-bench-report-2026-12-26.md`；工具 `Monado_CV10/tools/mercury-bench`）。OPPO PGEM10（骁龙 8 Gen 2，ONNX Runtime 1.22.0，固定输入，3 张 l3_01 亮帧 ×100 次）：图像前端 NEON 化后由 ~22 ms 降到 ~1 ms（median3 18.3→0.18、CLAHE 3.73→0.84、blackbar+normalize 0.31→0.02）；端到端单帧 p50：**CPU EP 9.8–10.0 ms（3 线程全核）、XNNPACK EP 7.75–7.91 ms（2 线程，推荐）**，p95 ≤ 9.9 ms，det 100/100 命中、max_conf 0.9962；首轮另测到 CPU 13.1 ms（设备频率/温度波动 ±25%）。坑：单核绑核 + ORT 多线程会过订阅（159 ms）；NNAPI 实测 88.8 ms 且 Android 15 起弃用，不采用；XNNPACK 仅覆盖 Conv/ConvTranspose/Gemm/Pool，Clip/Add/BN 仍回退 CPU（故只快约两成）。已实测可用 EP：`Nnapi/Xnnpack/CPU`；QNN（Hexagon HTP，需量化模型 + `onnxruntime-android-qnn` AAR）列为可选后续。**未做**：接入 `hg_sync`（替换 Java MediaPipe）、真实 stereographic KeyNet 预处理、12 段端侧回放、真机手追 A/B。后续研究方向（QNN/HTP、XNNPACK 图手术与混合线程、已排除项）见 `docs/l3-gate2-ep-followup.md`。**Step 1 完成（12-26 晚）**：`t_ht_mercury` 去 OpenCV（`hg_cv_compat.hpp` + `hg_image_ops` NEON 前端，检测默认增强）并在 Android arm64 编译通过，ORT 1.22 Android 已接入构建，APK 打包 `libonnxruntime.so` 与 `assets/mercury/*.onnx`（生产 JNI 尚未切换，待 Step 2）。

> **完整评估**：`docs/l3-mercury-eval.md`。结论：**不追 Meta Quest**（MEgATrack 系闭源、只能在 Quest 上通过 OpenXR 使用，无权重/SDK 可移植）；**L3 主线 = Mercury + CV10 图像前端 + 真机亮帧微调**（`mercury_train`），不是零样本换 Mercury；MediaPipe 保留为回归基线并并行做 ROI/跳过 palm detect 瘦身；Orion（2026-12 开源双目模型）作离线教师/观察项；自训轻量双目模型列 L4。15 Hz 亮帧采样上限不变。

**目标**：用 Monado 原生 Mercury 替换 MediaPipe 手追后端，换取 edge-on/侧向鲁棒性、3D 一致性、更低单帧延迟与 Monado 原生集成。

**口径修正**：Mercury 输出 **21 个关键点**（`joints_ml_to_xr[21]`，每目关键点热图 + 深度热图），驱动 26 自由度运动学 LM 拟合；不是 26 个输出关节。

| 项 | 内容 |
|---|---|
| 算法来源 | Monado `t_ht_sync_mercury`（`src/xrt/tracking/hand/mercury/`）+ 两个 ONNX 模型：`grayscale_detection_160x160.onnx`（DetNet，7.3 MB）、`grayscale_keypoint_jan18.onnx`（KeyNet，4.0 MB） |
| 机制 | 检测转跟踪（锁定后每帧只跑 KeyNet，失锁才重跑 DetNet；检测相机按帧交替）、stereographic 域关键点 + 深度热图、跨目一致性、21 点→26 DoF LM 运动学拟合 |
| 前置依赖 | NDK；图像前端；亮帧状态机；左右手/眼序核对；KeyNet 质量回归；Android ONNX Runtime + OpenCV 裁剪 |

**当前实测（2026-12-14 Mac x86 探针 `mercury_probe`；2026-12-18 核对源码）**：

| 指标 | Mercury | MediaPipe（手机） |
| --- | --- | --- |
| 速度 | 8–15 ms/帧（x86 CPU；两模型口径 8–10 ms，早期表 65 fps / 15.4 ms） | 有手 p50 42–52 ms / 无手 30–33 ms |
| 检出率（hand7 600 帧） | 原图 0/600（max conf 0.4192）；`medianBlur(3)+CLAHE(3.0,8×8)` 后 4/300（max conf 0.9342） | accepted 250/250（100%） |
| 左右手判定 | 判为左手 | 判为右侧（`side3d=R`） |

**约束核对（2026-12-18）**：15 Hz 不是 USB 带宽瓶颈——实测 `uvc≈45.0 fps`、`bright≈15.0`、`dark≈30.0`（严格 1:2），45 × 615,680 B ≈ 27.7 MB/s ≈ 222 Mbps（HS 480 Mbps 链路约一半，`mismatch/badHdr/err/overflow=0`）；15 Hz 来自固件「1 亮 2 暗」曝光调度 + 软件过滤暗帧（exposure ≤ 500 µs），主机侧不可改。

**必须先解决的问题（零样本不可行）**：

1. **图像域不匹配（最大）**：Mercury 训练域是 Index 可见光灰度（960×960，手占画面 1/3）；CV10 是 640×480 逆光剪影（手宽约 40 px、手与背景亮度接近、红外条纹切碎轮廓）。`medianBlur(3)+CLAHE(3.0,8×8)` 是必需项，但单独做增强仍只有 4/300 帧 → 需要**微调**。
2. **帧调度/时序**：Mercury 假设每帧有效（`num_frames_before_display = 10`）；只喂 15 Hz 亮帧因 43 ms 时间戳跳变 0 检出 → 需改 `hg_sync` 状态机（只在亮帧推进、内部时间按 66.7 ms 缩放）。
3. **左右手判定相反**：探针判左手、MediaPipe 判右手 → 查清是左右目顺序还是 handedness 判据不同（影响三角化方向），不查清不能上。
4. **关键点模型质量未验证**：只验到手掌检测；KeyNet 在红外增强图上的 21 点精度、到 aim/pinch/gesture 的映射未量过。
5. **Android arm64 交叉编译**：ONNX Runtime Android 预编译库 + OpenCV 裁剪（或手写 medianBlur/CLAHE）+ 带 4 处补丁的 Monado 源码（`mercury-probe/PROBE-NOTES.md` §4）；NDK r26d / 16 KB 对齐 / bazel 缓存已就绪；包体预计 +15–25 MB。

**关键加分：Mercury 可训练**：官方 `mercury_train`（FOSDEM 2027：用 NVIDIA EgoHand-v1 自动标注 → 训练 → 回 Monado）；TUM 2026 论文验证换头显域后微调 Mercury 可提升跨设备泛化（SAM 3 自动标注）。L3 的确定性回报来自「自采 CV10 亮帧 + MediaPipe/Orion/EgoHand-v1 自动标注 + 人工抽检 → 微调 DetNet/KeyNet」，把域不匹配变成可控的域适应工程。

**社区移植参考**：Leap-Jetson（`OomAngel/leap-jetson`）给 Mercury 加 stereo repair / follow（两目不一致用更可信一眼的 3D 手投影定位另一目 crop；一致时跳过检测）→ 远侧向 3D 出帧 260→1114/2300、跟随修复 526→66、单帧省 18–46%；说明跨目一致性对 edge-on 有效，Android 端可借鉴。

**L3 执行 Gates（Go / No-Go）**：

1. **Gate 0（1–2 天，现有 `mercury_probe`）✅ 探针修复 + 首轮指标完成（2026-12-21，Go 有条件；`docs/l3-gate0-results.md`）**：修 payload 行交错解包 bug；`medianBlur+CLAHE` 前端 + 仅亮帧 + 门限 0.7；在 `hand7`/`c3fix`/`hand8` 上量检出率与 3D 重复性（hand7 亮帧 190/190=100%、判右手；+OneEuro 掌心 0.18/0.31 mm、aim 0.31°，MediaPipe 0.15/0.30 mm / 0.175°）；`--bright-only` 无需改 `hg_sync` 调度；hand8 暴露 DetNet 左右手判反（几何手性可纠正）。**待补**：12 段套件 `docs/l3-capture-suite.md` 实拍（设备离线）后用 `eval_gate0.py` 出全套数字。
2. **Gate 1（3–5 天，微调）🟡 评测完成、有条件通过（2026-12-23，`docs/l3-gate1-results.md`）**：12 段套件实测检出/手性/edge-on/掌心重复性达标；**后处理已落地（12-23/24）**：z 轴 0.15 Hz 滤波 + 双比值捏合门（`hand-pointer` 与 `Monado_CV10`，MediaPipe 保持单 3D 门）；待修：真机 A/B（z 滤波手感/延迟、`MERCURY_FRAMERATE_SMOOTHING` 15 Hz 系数、`MERCURY_NUM_FRAMES_BEFORE_DISPLAY=10→4–6`、捏合回退对照）、模型层（捏合 3D 尺度/palm_len 偏大 9–28%、组 B 手背/侧向）、手性覆盖。方法：`mercury_train` + 自动标注 + 人工抽检微调 DetNet（必要时 KeyNet）。通过线：全回归集检出 ≥ MediaPipe、3D p95 ≤ MediaPipe 回归值、edge-on 明显优于 MediaPipe、左右手全对。
3. **Gate 2（1–2 周，端侧）🟡 端侧 bench 通过（2026-12-26，`docs/gate2-bench-report-2026-12-26.md`）**：Android arm64 ONNX Runtime 独立 bench 实测 p50 = CPU EP 9.8–10.0 ms（3 线程）/ XNNPACK EP 7.75–7.91 ms（2 线程），满足 p50 ≤ 20 ms；NNAPI 已弃用且实测 89 ms 不采用。剩余：接入 Monado_CV10 原生 Mercury（`hg_sync` + NEON 前端，替换 Java MediaPipe 服务；**虚拟 CF20 设备/映射层在 L3 阶段保留为兼容层，交互模型不动**），真实 stereo 预处理与 12 段回放，保留 MediaPipe 回退开关；QNN（Hexagon HTP，量化）与模型图手术列为可选后续；L3 之后按 L3.5 节双轨演进交互模型。
4. **止损线**：Gate 1 两周未达 → L3 收益只剩延迟，退回「MediaPipe 瘦身 + 自训轻量双目模型（L4）」，不追加 Mercury 投入。

**其他候选（详见 `docs/l3-mercury-eval.md` §3–§5）**：

- **Meta Quest / MEgATrack**：论文公开（4 路单色鱼眼 + DetNet/KeyNet + 26 DoF 运动学 + 检测转跟踪），产品版闭源、仅 Horizon OS/OpenXR 可用；CV10 只有 2 目 15 Hz，不可移植也无额外信息量 → 排除（方法学已被 Mercury 吸收）。
- **A. MediaPipe 瘦身（并行快赢）**：锁定后 ROI / 只跑 landmark 子图 / 跳过 palm detect（省约 1/3 推理）+ QNN/GPU delegate；p50 有手 42–52 → 30–35 ms（目标 ≤25 ms）。不解决 edge-on；保留为长期回归基线。
- **B. Orion（Abundance 2026-12 开源，观察/离线教师）**：orion-s 40.9M（RTMDet-s 8.86M + StereoFTL3D 32.0M）、orion-tiny 36.9M，21 关节米制 3D，3,662 只手检出 94.8%，A100 89.4 双目 fps；权重 **CC BY-NC-SA 4.0 非商用**、PyTorch/RTMDet 栈、RGB 工业域 → 不上端侧，只作伪标签/离线 bench 参考。
- **C. 自训轻量 CV10 双目模型（L4）**：3–8M 参数、128×128×2 输入、QNN INT8；用 MediaPipe/Mercury/Orion 当教师；域内最优且权重可商用，但需数据采集 + 3–6 周训练工程。
- **D. 商业 SDK**（Ultraleap Hyperion、Snapdragon Spaces、PICO/Meta）：绑定硬件/运行时，排除。
- **E. 相机固件提亮帧率（1亮1暗=22.5 Hz / 2亮1暗=30 Hz）**：阻塞项（见下）；即便可改，推理需先压到 ≤33–44 ms。
- **F. 自造双目 UVC 相机（OV7251，2026-12-18 评估，不进主线）**：传感器选型合适（global shutter mono VGA、850 nm 灵敏、120 fps），但 ¥200 只接近双模组物料：COTS 双 OV7251 USB2 模组 MOQ 3/面议，单目模组约 ¥230/个，USB3 双目（Leopard）$600+；硬约束是 Android `UsbManager` 不支持等时传输 → 免 root 必须 UVC bulk 端点（CV10 是定制 bulk；低价 UVC 模组多为 iso，只能 root+V4L2）；还须核对硬同步（FSIN）、Y8/YUY2 带宽、手动曝光、≥100–120° FOV、自标定、与眼镜共用 USB-C 的 DP-alt Hub。**结论：推理（42–52 ms）仍是下一瓶颈，先做 L3；仅当 15 Hz 成为阻塞项时买 1 块 COTS 双 OV7251 模组做 1 天验证。**

以下为 2026-12-17 的候选补充原始记录（已归并进 2026-12-18 评估，保留细节）：

**L3 候选方向补充（2026-12-17 10:54，用户决定：一并放入 L3，等 L3 再研究）**

除 Mercury 外，以下方向经 2026-12-17 复盘认为值得投入，统一排入 L3 评估（与 Mercury 做同一套回归对比，不单独插队）：

1. **单帧推理降延迟：ROI 裁剪 / 跳过 palm detect**
   - 现状：live `infer` p50 无手 30.5–32.9 ms、有手 42–52 ms（p95 53–73 ms）；15 Hz 帧预算 66.7 ms，`wait` p50 0.3 ms 说明推理能跑完，但推理在关键路径上（`recv2result ≈ infer`），降单帧耗时可直接降端到端延迟（如 50→25 ms 省 ~25 ms；采样等待均值 33 ms 不变）。
   - 方向：锁定后按上一帧 2D/3D（三角化）位置裁剪 ROI，改 MediaPipe graph 只跑 landmark 子图（跳过全图 palm detect），或直接复用 landmark-only 子图；现有 `roi_window.h` 仅做检测重试（`use_roi_retry=false`，hand8 只多救 1/222 帧），不是速度路径。
   - 验收：有手 `infer` p50 ≤ 25 ms，hand7/hand8/c3fix 回放 both_rate、3D 重复性（掌心 p95 0.30 mm / aim 0.175° 量级）、捏合/手势事件数不退化；若并入 Monado_CV10，需同步评估对 L1 aim pose 延迟的收益。

2. **轻量单阶段手部 21 点模型（YOLOv8n-pose / YOLOv11n-pose / NanoDet 类，INT8/FP16）**
   - 动机：单阶段检测+21 关键点比 MediaPipe Tasks 图轻，目标把有手单帧压到 15–25 ms；可走 GPU delegate（Adreno 740）或 QNN HTP（CV10-projector 已用 QNN 跑 MiDaS）。
   - 前置工作：COCO-pose 是人体不是手，需自采/标注或找公开 hand-pose 模型，并在 CV10 逆光/鱼眼/左右目亮度不一致数据上训练/微调；接入现有三角化/HandPairer/OneEuro/Pinch/Gesture/自检。
   - 验收：与 MediaPipe、Mercury 同表对比检出率、3D 重复性、aim 抖动、延迟、误触；**只做静态手势分类的 NanoDet/YOLOX 变体不取**（会丢连续指针/aim/捏合拖动）。

3. **相机模组固件提亮帧率（1亮1暗=22.5 Hz / 2亮1暗=30 Hz）——阻塞项**
   - 现状：`flash.bin` 是眼镜主板固件（STM32 DFU + VR_WALLEX，无 camera 代码），不是相机模组固件；`12d1:3a09` 模组无 DFU/OTA/厂商 bulk 接口，主机侧 UVC 改不了曝光与帧调度。
   - 需先获取相机模组固件（拆机读 SPI flash / 模组调试口 / 官方升级包）才能分析帧调度表与 AE 逻辑；即使可改，约束：AE 10 ms 曝光可进 22.2 ms 帧槽、21.2 ms 档不行；总帧率 45 fps 时 USB2 带宽 27.7 MB/s 不变；推理需 ≤33–44 ms 才能吃下 22.5–30 Hz；减少暗帧会降级/破坏原厂手柄 IR 追踪（只做裸手可接受）。
   - 与 L3 一并研究，不作为 L3 前提；详见 `docs/cv10-hardware-notes.md`。

**已评估不纳入（2026-12-17）**：SGBM/StereoBM 稠密深度掩码（鱼眼需校正、逆光剪影低纹理匹配差、CPU 10–30 ms，且现有标定三角化 3D 更准，p95 0.30 mm）；驱动层限制曝光 <10 ms（UVC `Auto Exposure=0(AUTO)`、手动被拒 EINVAL、写曝光 EPERM，固件 AE 不可控）；纯静态手势检测替代 21 点（丢 aim/拖动）；2–3 帧防抖与静态规则手势分类（已有 `GestureStabilizer`、`GestureClassifier`、`release_confirm_frames=2`）。

---

## L3.5：交互模型演进（L3 后，2026-12-21 讨论定稿）

> **定位**：不是新的交付阶段，而是 L3 之后的交互模型演进线。**L3 只换跟踪后端**（MediaPipe → Mercury），交互模型与输出契约在 L3 阶段不动，保证 Gate 0/1/2 指标与 MediaPipe 基线可比；Mercury 的 21 关键点 + 26-DoF 骨架到位后，再按本节升级交互。

### 三层拆分（2026-12-21）

| 层 | 现状 | L3 阶段 | L3 后（L3.5） |
|---|---|---|---|
| **跟踪后端** | MediaPipe HandLandmarker（每眼 raw/CLAHE 两套 tracker，42–52 ms） | **替换为 Mercury**（Gate 0/1/2） | 沿用 Mercury（或自训 L4） |
| **交互模型** | 头瞄 + 捏合（select/trigger）、捏合拖动 = trackpad、7 稳定手势 → Back/Home/Menu/音量± | 不动 | 指节级 pinch/grip 模拟量、更稳的 pinch 滞回、掌面菜单/手腕按钮、双手缩放（恢复 L2 时） |
| **输出契约** | 虚拟 CF20（30 输入，应用零改动） | **保留为兼容层** | 双轨：虚拟 CF20（默认/回退）+ `XR_EXT_hand_tracking` 原生 26 关节 |

**要点澄清**：
- 现在的「手势映射 CF20」是**输出契约/兼容层**，不是交互模型本身。主交互是「头瞄（1000 Hz IMU）+ 捏合（15 Hz 手追）」——与 Apple visionOS、Android XR（AXRIF 头瞄配置）、Meta Look-and-Pinch 同构（见 `docs/wp4-gaze-pinch-research.md`）；CF20 只是让只认 controller 的 OpenXR 应用（启动器、Wolvic）零改动可用的壳。
- 跟踪后端与交互模型是两层，可分开演进；L3 只换后端一个变量，避免「后端 + 交互」同时变导致指标不可比。

### 其他设备的手势交互为何不能整套照搬

| 设备 | 实际做法 | 对 CV10 的可行性 |
|---|---|---|
| **Meta Quest / PICO** | 原生 26 关节手追（`XR_EXT_hand_tracking`）；捏合=选择、捏合拖动=滚动、直接触控、掌心菜单、手腕按钮（Quest v66）、双手缩放旋转 | 依赖 60–90 Hz、4 路相机、专用 CV 算力；CV10 只有 15 Hz 亮帧 + 端到端约 90 ms，**直接触控/精细拖动会明显发涩**。可借鉴交互惯例（hover 只反馈、hold 进度环、追丢即松开、目标扩大/磁吸），WP4 已对齐大半 |
| **Valve Index** | **不是裸手**：手柄电容指追（只有手指 curl，无 3D 手姿），SteamVR Skeletal Input | 借鉴 skeletal input：手指 curl → grip/trigger 模拟量，正好是 Mercury 26-DoF 骨架能做的 |
| **Xreal One Pro**（2026-08 手势上线） | 需插 **Xreal Eye 单目摄像头** + X1 芯片端侧识别（手部检测/关键点/手势）；捏合=光标移动/点击/拖动、反手捏合=唤出面板、张掌→握拳=校准、竖拇指=自定义、掌心朝下翻腕=翻页；OSD「实验室」开启 + 教学，依赖光照 | 面向 3DoF 眼镜控 2D 界面，不暴露 26 点骨架给应用。可借鉴：小词表、可自定义、有教学与开关；不解决 6DoF VR 应用交互 |

**核心约束**：交互模型与输入带宽（帧率/延迟/有无眼动/相机数）强耦合。15 Hz 亮帧下「高频瞄准源（IMU 头瞄）负责连续指向、低频手追只负责离散确认（捏合）与姿态分类」最稳；Quest 式「手就是光标/手指就是触点」需要高频低延迟，CV10 给不了。

### 落地路径

- **A（L3 内，不动交互）**：Mercury 换后端，输出 21 关键点 + 26-DoF 骨架，继续喂虚拟 CF20；Gate 0/1/2 验收口径不变。
- **B（L3 后，仍在虚拟 CF20 契约内升级）**：骨架指节级 curl → grip/trigger 模拟量、更稳的 pinch 滞回（减少 15 Hz 下抖动/掉捏合）；骨架规则做手势分类（edge-on/手背比 MediaPipe 21 点更稳）；掌面菜单/手腕按钮；双指滚动、双手缩放（需恢复 L2/双手跟踪）。
- **C（并行/随后，原生手追路径）**：Monado 源码已有 `XR_EXT_hand_tracking`（`src/xrt/state_trackers/oxr/oxr_hand_tracking.c`），且 `src/xrt/drivers/ht/ht_driver.c` 直接调用 `t_hand_tracking_sync_mercury_create` 并实现 `get_hand_tracking` → Mercury 接入后可原生把 26 关节骨架给支持的应用；`XR_EXT_hand_interaction` 扩展在源码里有支持位（`extension_support.py` / `oxr_instance.c`，实际可用性待验证）；虚拟 CF20 保留为默认/回退。双轨：controller 应用走 CF20，手追原生应用走 `XR_EXT_hand_tracking`。
- **D（恢复 L2 时）**：双手交互（缩放/旋转/相对位移）。

**不做/边界**：不照搬 Quest 直接触控（15 Hz + 约 90 ms 不支持）；Index 是手柄指追不是裸手方案；Xreal 手势是 3DoF 眼镜的轻量词表，不解决 6DoF VR 交互；自定义手势收敛在 4–6 个高价值项 + 菜单兜底（沿用 WP4 结论）。

---

## 依赖关系

```
NDK  ──┬──> L1 (monado 插件)  ✅ WP1–WP5
       └──> L3 (Mercury 交叉编译)

L1 ✅ ──> L3（当前主线）──> L3.5（交互模型演进：CF20 契约内增强 + XR_EXT_hand_tracking 双轨）
L3 ──> L2（双手，⏸ 暂缓，L3 后评估）
L3 采集套件（12 段）──> Gate 0 / Gate 1
Mercury 图像前端+调度+微调 ──> L3
side_conflicts 修复 ──> L2（暂缓）
```

**NDK 是 L1–L3 的共同前置**，这也是为什么它值得先装：装它不是为了「加速」，而是解锁「在设备上跑自定义原生代码」的能力。

> 该项**已于 2026-12-14 解除**。当前 NDK 侧已具备的能力：改 `probe/native/main.cpp`（probe 侧逻辑）、  
> 改 `core/src/*.cpp` 并重建 `.so`（MediaPipe 后端侧）、编译 `tools/uvc-*.c`（相机控制）。  
> bazel 缓存已持久化到 `~/hvrg/.bazel-dornamwu`（5 GB），命中缓存时重建只需重新编译改动部分。

---

## 与「本阶段目标」的关系

用户 2026-12-14 定义的**本阶段目标**：

> 别人也能用；简单识别手势移动 2D 光标；捏合点击、捏合拖动；在 CV10 projector 投屏时可用。

这**不属于 L0–L3 任何一级**，而是一条平行的产品线——它不需要 monado，只需要眼镜上有一个能跑手追的 APK + 一个 2D 光标层。

| 需求                                                             | 归属                                                       |
| -------------------------------------------------------------- | -------------------------------------------------------- |
| 2D 光标 + 捏合点击/拖动                                                | 本阶段目标（独立产品线）                                             |
| 在 monado CV10 与 CV10 Projector 里当「CF20 手柄」：射线指向/选择 + CF20 全部功能 | L1（目标已扩写，评估见 `docs/report-bare-hand-cf20-2026-12-16.md`） |
| VR 双手交互                                                        | L2                                                       |
| Mercury 算法                                                     | L3                                                       |

两条线可以并行，但共享同一套底层：采集、拆帧、三角化、手部检测。

**本阶段目标的硬门槛是「别人也能用」**——现在依赖 `adb shell su -c` + KernelSU root，普通用户完全无法使用。打包 APK 是这条线的必经之路，与 NDK 无关（Java/Kotlin + JNI 也能调同一份 C++）。

---

## 任务清单（P0/P1/P2）

状态截至 **2026-12-14 16:50**。`归属` 列说明该任务服务哪条线：  
**产品线** = 本阶段目标（2D 光标 + 点击，不需要 monado）；**L1/L2/L3** = 对应阶段。


### 已完成（作为基线，不要重复做）

| 项                             | 结果                                                | 证据                                       |
| ----------------------------- | ------------------------------------------------- | ---------------------------------------- |
| 相机标定（KB4 鱼眼 + 双目外参）           | P95 0.163 px                                      | `docs/checkerboard-check-runbook.md`     |
| V4L2 采集（root 直读）              | **41.3 fps** 稳定（亮帧 13.9 fps）                      | 200 帧 / 4.849 s                          |
| 拆帧（行内交织）                      | 已修 + `stride_check` 断言保护                          | `docs/session-2026-12-14.md` §1          |
| 双目三角化                         | `ray_gap_median` **2.0–4.3 mm**                   | live / replay 各测                         |
| 捏合识别                          | **5/5**，Unity 收到 shot 1–5 序号连续零丢包                 | `docs/live-3c-2026-12-14.md`             |
| Unity 链路（UDP 47811 → 光标 + 点击） | 已通，射线可见、跟手                                        | 同上                                       |
| 3b 合成契约测试                     | 25/25 节点，**0.0000 cm**                            | `tools/unity_3b.py`                      |
| **NDK r26d + probe 交叉编译**     | 一次通过，四项静态校验全绿                                     | runbook §9.1.3                           |
| **MediaPipe `.so` 可重建**       | 54 min 40 s，与原产物功能等价                              | runbook §9.1.3                           |
| **21 点关键点**（2026-12-15）       | `lm21_avg=21`（c3fix / live3c），逐点 presence 门限 0.30 | `hand_observation.h` / `hand_pairer.cpp` |


### P0：让它真正可用

| # | 任务 | 现状 | 归属 | 依赖 / 备注 |
|---|---|---|---|---|
| 1 | **降延迟** 131 ms → < 80 ms | ✅ **已完成并体感验收：推理量减半，实时 1.65×** | 产品线 + L1 | 见下方专题 |
| 2 | **稳定性**：连续 30 分钟不掉 | ✅ **已验收（按用户意见提前结束记为通过）**：实时流 14.5 min / 12880 帧 / 14.8 Hz，无崩溃无重连；手在画面内右手连续段跟踪率 97.5% / 95.2%；捏合 122 按 / 117 放；稳定手势 7 类齐全 | 产品线 | 见下方「P0-2 稳定性记录」；中途换左手暴露 `wrong_side` 右手专属门，已加 `kAny` 默认策略 |
| 3 | **光标映射**：手位移 → 屏幕坐标 | ✅ **已定并验收**：B 映射（2D 光标）+ 头帧修正 + 灵敏度 0.47–3.0×；用户「非常跟手，反应很迅速」 | 产品线 | 见下方「P0-3」与「点击体验」小节 |
| 4 | **点击体验**：防抖 / 按下释放确认 / 误触抑制 | ✅ 正式 2D 光标已验收（`HandCursor2D.cs`，捏合锁存 + 松手/重捕获缓动 + 点击反馈 + 丢失按压不计）；`release_confirm` 1 vs 2 在 hand7/hand8 上无差异，默认保持 2，`rc=1` 实机手感更好作为已验证选项 | 产品线 | 见下方「点击体验」小节 |
| 5 | **手丢失恢复**：出画面后重捕获速度 | ✅ **已完成并体感验收**：重捕获 0.07–0.20 s；修复 `epi_px=1e12` 误报；光标 0.2 s 滑回「挺自然」 | 产品线 + L2 | 见下方「P0-5 手丢失恢复」小节；贴近镜片 <20 cm 的丢失为已知限制 |

**第 3 项是「能不能用」的关键**：README 说的是「转换成虚拟指针」，而当前实现只输出射线。
射线指向和手推动光标是两种交互范式，必须先定下来，否则 4 的调参没有意义。

#### P0-3 光标映射：A/B 实验记录（2026-12-15）

Unity 侧新增 `unity/CursorExperiment.cs`（OnGUI，不依赖相机），**两个光标同时画出来**对比：

| | 颜色 | 映射 | 依赖的量 |
|---|---|---|---|
| **A** | 橙色方块 | 射线打到 z=1.2m 平面 | **只有方向**（腕→食指尖） |
| **B** | 蓝色方块 | 手在画面里的归一化位置 `(x/z, y/z)` | **只有位置** |

（绿色线是 `PointerDebugDraw` 的 3D 射线，不参与对比，**不冻结**。）

**实测数据（Unity 实机，500 帧流，`both_rate` 0.59–1.00，`rate_hz` 14.7）**：

| 观察（用户） | 结论 |
|---|---|
| 两个都在动，B 比 A 略快一点点 | 都可用 |
| 两个跟手都差不多 | **光靠「跟手」分不出来** |
| 都没有明显毛病 | — |
| **捏合时两个都会移动** | ⚠️ **真问题**，见下 |

**关键发现：捏合会让两个光标都漂**。捏合改变手指几何——A 的方向（腕→食指尖）随食指弯曲而变，
B 的指尖位置直接移动。**两个方案都躲不过**，与选 A 还是 B 无关。

**修法（已实施）**：`freezeWhilePinched` —— 按下瞬间锁住位置，松手解锁。
用户实测反馈：蓝色点（B）能停住；橙色（A）需用重着色后再确认（此前 A 与绿色射线同色，看混了）。

**两个延迟的来源（已查明，非 bug）**：

| 现象 | 原因 | 能否改 |
|---|---|---|
| 捏下后「迟一点才停住」 | 捏合识别延迟：手指合拢到 gap 越过阈值，加上 median window | 识别延迟，锁存改不掉 |
| 松手后「迟一点才恢复」 | `PinchStateMachine::release_confirm_frames = 2`（约 136ms @14.7Hz） | 可用 `--release-confirm=1` 试 |

**灵敏度**：`horizontalFovDeg` 60° → 50°（用户认为「还行，先这样定」）。
**方向注意**：值**越小**光标越灵敏（归一化坐标除以 `tan(fov/2)`）。
**已立项**：做成 app 设置项 → P1-10。

**结论（2026-12-15 11:30，用户判断 + 确认）——不是二选一，按场景各用一个**：

| 方案 | 场景 | 类比 | 对应阶段 |
|---|---|---|---|
| **A 射线** | **VR 空间**：在 monado CV10 里指 VR 按钮 | 3DOF 手柄射线 | **L1**（L2 的双手射线同理） |
| **B 手的位置** | **2D 平面**：CV10 Projector 投屏手机画面时当鼠标 | 鼠标 / 触控板 | **产品线**（2D 光标） |

- L1 里其实不需要「打平面」——`PointerMapper` 的 `aim_origin + aim_forward` 本身就是 3D 射线，
  monado 里直接 `Raycast` 即可。
- 「A 需要重定中心」对 VR 场景不是问题（VR 里本来就要抬手指着按钮）。
- B 的优势是零学习成本：投屏 2D 界面时手移到哪光标就到哪。

#### P0-3 补充：A 几乎不在画面里（已查明，非 bug）

用户反馈「橙色方块几乎不出现，只有往右甩手才进画面」。原因是 **A 用「腕→食指尖」方向**，
而用户的自然姿态是**手指朝上**（实测 `aim.y ≈ +0.77`，朝上约 50°）。打到 1.2m 平面时
落点归一化坐标远超 ±1，被画出屏幕。**这不是 bug，是 A 的定义决定的**：A 要求用户真的指着屏幕。

若要让 A 在 2D 场景可用，需要加「重定中心」（用方向变化量而非绝对方向）；
在 VR 场景（L1）不需要，因为本来就要指着目标。

**待实机验证：漂移与复位（2026-12-15 12:33 用户提出）**

A 和 B 都是**绝对映射**（手在哪/指哪 → 光标就在哪），所以实际长时间使用**大概率都会漂**：

- **A**：手臂/手腕姿态变化、用户挪动身体 → 方向基准偏移，光标位置跟着偏
- **B**：手在画面里的绝对位置受坐姿、眼镜佩戴角度影响；手移出画面边缘后没法「抬起来再放回去」（不像鼠标能提起复位）

两者都需要某种**复位/重定中心**机制（按键/手势/自动）或改成**相对模式**（像鼠标：只用手位移增量）。
当前先保持现状，**到实机测试阶段再决定**用哪种方案。

#### 规则手势（附加项，清单第 4 项「点击体验」之外）：已完成首版（2026-12-15）

> 命名说明：清单第 4 项是「点击体验（防抖）」，规则手势是 21 点之后新增的附加能力，不属于 P0-4。

21 点已扩完（`lm21_avg=21`），7 种 MediaPipe 预设手势先用**规则判**（零额外推理），
不灵再考虑 `GestureRecognizer` 模型。

**实现**：`core/{include,src}/gesture_classifier.*`

- `classify_gesture(const HandObservation&)` 只用 21 点里的关节角度，不跑第二个网络。
- **手指伸直判据 = 中关节弯曲角**：食指/中指/无名指/小指在 PIP 处算 `MCP→PIP` 与
  `PIP→TIP` 的夹角，拇指在 IP 处算 `MCP(2)→IP(3)→TIP(4)` 的夹角；`< 45°` 视为伸直。
- 先用过「指尖到腕距离 / PIP 到腕距离 > 1.25」的比值判据，在 `c3fix.hvrds` 上
  握持的 Open_Palm 有 1/3 帧被判成 `None`（无名指比值在 0.99–1.40 间抖，张开的手指
  是侧向的，离腕距离比不随伸直单调）；换成弯曲角后同一段 27/30 帧稳定为 Open_Palm，
  剩下 3 帧无名指弯曲角 55–100°（确实弯了）。角度判据不受手掌朝向和手指张开程度影响。
- 分类顺序：ILoveYou（拇指+食指+小指）→ Victory（食指+中指）→ Pointing_Up（仅食指）
  → Open_Palm（四指全伸）→ 四指全屈时按拇指是否伸直分 Closed_Fist / Thumb_Up / Thumb_Down
  （y 向下，拇指尖 y < 腕 y 为 Up）。
- 结果里带 `FingerState`（五指是否伸直）和 `bend_deg[5]`（五指弯曲角，便于调阈值）。
- 单测 `tests/test_gesture_classifier.cpp`（合成手 8 项，全仓 `ctest` 17/17 通过）。

**探针输出**（`hand-pointer-probe backend-smoke`）：

- 每帧 accepted 行新增 `gesture=<MediaPipe 名> fingers=<t i m r p 的 0/1> gbend=<五指角度>`；
- 汇总行新增 `gestures=None:n,Closed_Fist:n,...`，各桶之和等于 `accepted`。

**实机回放验证**：

| 录制 | accepted | 结果 | 备注 |
|---|---|---|---|
| `c3fix.hvrds` | 30 | Open_Palm 27 / None 3 | 3 帧 None 均为无名指瞬时弯曲 55–100°；`lm21_avg=21`、`ray_gap_median_mm=4.30284` 与扩 21 点前一致，无回归 |
| `live3c.hvrds` | 40 / 316 | 各手势均出现，但逐帧抖动大 | 弯曲角大量落在 40–60°（正好骑在 45° 阈值上），同一段姿势在 Victory / Pointing_Up / ILoveYou / None 间跳；该录制接受率仅 12.6%，手在动 |

**结论与下一步**：

1. 规则判在清晰静止帧（c3fix）上可用；阈值 45° 对伸直（3–23°）和握拳（100–160°）区分明确。
2. 实时/运动帧上**必须加时间平滑**（多帧多数投票或带滞回的确认帧数，类似 `PinchStateMachine`
   的 enter/release 确认），否则单帧结果不可直接用于交互。建议下一步加 `GestureStabilizer`
   （窗口 3–5 帧 + 确认帧数），再用一段「逐个手势摆稳」的录制验收。
3. 阈值和确认帧数都要在实机测试阶段用真实手势再定；`live3c.hvrds` 只有 40 个 accepted 帧，
   样本不足以单独调参。

**时间平滑（`GestureStabilizer`，2026-12-15 已完成）**：`core/{include,src}/gesture_stabilizer.*`

- 默认：窗口 5 帧、确认 3 帧（严格多数，配置里会被钳到 `> 窗口/2` 防止并列）、且候选必须是最近连续 2 帧（`min_run_frames`，防 A/B/A/B/A 交替在窗口饱和后每帧翻转）；空洞 ≤ 450 ms 保持原手势（与捏合同一容差），超过才丢弃并清空窗口，回来要重新确认。`kNone` 也是普通候选。
- 探针每帧日志加 `gstable=` / `gvotes=`；汇总加 `gestures_stable=...`、`gesture_switches_raw=` / `gesture_switches_stable=`。
- 单测 `tests/test_gesture_stabilizer.cpp`（10 组场景）；全仓 `ctest` **18/18**。
- 回放（raw 切换 → stable 切换）：`c3fix` 7→1、`live3c` 27→3、`hand7` 22→6、`hand8` 1→1。
- Unity 显示：探针在报文末尾（landmarks 之后，index 75/76）追加原始/稳定手势码；`PointerReceiver.GestureRaw/GestureStable`；`HandCursor2D` 标签第 4 行 `gesture <稳定> (raw <原始>)`（骨架标签下移到 y=186）。

**拇指判据修正（2026-12-15，实机发现「握拳↔竖大拇指」互相翻）**

- 现象：3 轮手势实测（2000 帧，accepted 532）里 `Thumb_Up` 原始判出 124 帧，但握拳段在 `Closed_Fist ↔ Thumb_Up` 间来回翻。原因：拇指 IP 弯曲角在收拳（35–45°）和竖拇指（最高 57°）之间重叠，45° 阈值两头不讨好。
- 数据（1800 帧定向采集，accepted 625，7 段稳定握持）：

| 姿势 | `thumb_spread`（拇指尖到食指根 / 掌长） | 拇指 IP 弯曲角 |
|---|---|---|
| 握拳（拇指收在拳内） | **0.12–0.61**（中位 0.21–0.43） | 20–66° |
| 竖大拇指 | **0.80–0.97**（中位 0.89） | 1–57° |
| 大拇指向下 | **0.88–1.29** | 9–33° |

- 7 段握持纯度：旧规则（IP<45°）**66.6%** → 新规则（`spread ≥ 0.70`，掌部点缺失时回退 IP<45°）**97.8%**（残差都是姿势切换边缘帧）。
- 分类器新增诊断字段 `thumb_mcp_bend_deg` / `thumb_spread` / `thumb_axis_alignment`（探针日志 `gtmcp` / `gspread` / `gtalign`），单测加「拇指伸直但收在拳里 → Closed_Fist」。
- 确认采集（1200 帧，accepted 317）：握拳 8 s / 竖拇指 5 s / 握拳 4 s / 向下 4 s，稳定输出依次 `Closed_Fist`(121) → `Thumb_Up`(74) → `Closed_Fist`(60) → `Thumb_Down`(60)，raw 切换 26 → stable 5。

#### 点击体验（清单第 4 项）：2026-12-15 进展

**正式 2D 光标**：`unity/HandCursor2D.cs`（从实验脚本 `CursorExperiment.cs` 收敛）

- **B 映射**：手（默认食指尖）3D 点 → `(x/z, y/z)` → 按水平 FOV 映射屏幕，与射线方向无关。
- **捏合锁存** `freezeWhilePinched` 并入：按下瞬间锁住光标位置，松手才恢复。
- **灵敏度（P1-10）**：右上角滑条 + `[` / `]` 键 ±0.05× + `R` 复位；显示为相对 50° 的倍率
  （越大越快），底层仍是 `horizontalFovDeg`（越小越快），存 `PlayerPrefs`
  `hand_pointer.horizontalFovDeg`，重开 Unity 保持。
- **点击反馈**：点击处扩散方框 + 点击计数 + 按住时长；跟踪丢失时的按压单独计入
  `ignored(lost)`，不产生点击，避免「手不在画面里却记了一次点击」。
- **贴边**：`clampToScreen`（默认开），手移出画面光标停在边缘像鼠标，不消失；
  `tracked=false` 时光标变暗并保留最后位置。
- 场景：`ThreeB.Setup` 改为 `PointerReceiver + PointerTargetTest + HandCursor2D +
  HandSkeletonDraw`，不再默认挂绿色 3D 射线（2D 光标场景里会混淆；测 VR 射线时手动加
  `PointerDebugDraw`）。

**首轮实测反馈（2026-12-15 13:14，两轮实时流 3000 帧 ×2，presses 20/16）**：

| 项 | 反馈 | 处理 |
|---|---|---|
| 跟手 / 贴边 | 还算跟手、贴边自然 | 保持 |
| 灵敏度滑条 | 直观；**上限想加到 3 倍** | `fastestFovDeg` 25→17.5（≈3.0×） |
| 捏合锁存 | 停住及时；松手恢复比之前快，但松手后手挪了一点光标会**瞬移** | 加 `releaseBlendSeconds=0.15` 缓动（smoothstep），松手不再瞬移 |
| 手在两目中间却贴边 | 要移到左侧相机光标才从贴边回中 | **根因**：2D 光标用的是左目相机系，左目朝左偏 22.6°；手在两目中点时左目里 `x/z≈0.55`，超过 50° 的 `tan25°=0.47` 被 `clampToScreen` 贴边。修：`HandCursor2D.convertToHeadFrame=true`（旋转 22.6° + 减 `halfBaselineM` 移到两眼中点；**2026-12-15 更正**：`halfBaselineM` 原填 0.032 是误按 64 mm 瞳距的一半，实际摄像头基线 121.6 mm，应为 **0.0608**，见「P0-2 稳定性记录」） |
| 点击反馈 / 计数 | 未明确反馈 | 已实现：扩散方框 + 计数 + `ignored(lost)` + 按住时长 |

**21 点骨架显示（Unity）**：`HandSkeletonDraw.cs`。探针在 HVPP1 报文末尾追加 21×3 个
浮点（左目相机系米，未测量点为 0 0 0，报文 75 个字段约 650 字节，仍在 UDP MTU 内，旧接收端忽略多出
字段）；`PointerReceiver.CopyLandmarks()` 解析；骨架与 2D 光标走同一套头帧+FOV 投影。
白色手部轮廓需要分割 mask/边缘提取，难度和带宽都大得多，骨架是更划算的可见化方式。
> 坑：报文头是 **12** 个字段（`HVPP1 seq t flags ax ay az ox oy oz gap palm`），
> 第一版按 11 算导致解析错位、`HasLandmarks=false`（Unity 里 `skeleton 0/21`）。
> 已改为从 index 12 开始；用回放 c3fix 抓包验证 75 字段、landmark[0]==origin(wrist)。

**第二轮反馈（2026-12-15 13:25）**：贴边修复确认（手在正前方方块回中）；松手不再瞬移
（0.15s 缓动）但恢复跟踪仍「勉强接受」；骨架 0/21 为上面解析错位所致，已修。
松手延迟 A/B：用 `--release-confirm=1`（少等 1 帧 ≈ 67ms）再试一轮，观察是否出现单帧误释放。

**第三轮确认（2026-12-15 13:35）**：

- 白色 21 点骨架**已显示**，跟手正常（与蓝色光标同一套投影）。
- `--release-confirm=1` + `releaseBlendSeconds=0.15`：用户反馈「松手恢复快了一点，平滑了一点」，
  本轮未报告捏住时提前松手/误释放（presses 28 / releases 28 平衡）。
  探针默认仍是 `release_confirm_frames=2`（参考项目同值，防单帧抖动）；实机手感更好的
  `--release-confirm=1` 先作为已验证选项保留，等更长时间使用后再决定是否改默认。
- 至此 P0-3（2D 光标 B 映射）与清单第 4 项（点击体验首版）的产品线可用性达标：
  头帧映射 + 贴边 + 灵敏度 0.47–3.0× + 捏合锁存 + 松手缓动 + 点击反馈 + 21 点骨架。

**防抖 / 释放确认 A/B**（`--release-confirm=1` vs 默认 2，同一录制）：

| 录制 | rc=2 presses / releases | rc=1 presses / releases | 结论 |
|---|---|---|---|
| `hand7.hvrds` | 3 / 2 | 3 / 2 | 无差异 |
| `hand8.hvrds` | 2 / 1 | 2 / 1 | 无差异 |

现有录制里没有「单帧张开毛刺」，把确认帧降到 1 不省事件也不多事件；保持默认
`release_confirm_frames = 2`（参考项目同为 2，防 MediaPipe 单帧抖动误释放）。
hand8 的 `gap_mm=0` 退化帧本次未造成误触（presses=2），暂不加下限门。

#### P0-2 稳定性记录（2026-12-15）

实时流 14:48:18–15:02:52，原定 27000 帧（约 30 分钟）；用户认为已经足够、要求提前停止并记为通过：
实际 **12880 帧 / 约 14.5 分钟 / 14.8 Hz**（相机帧号 2 → 38984，约 44.8 fps 采帧）。探针被结束时没有打印汇总行，
以下数字由逐帧日志 `/tmp/p02_stability.log` 统计（脚本 `/tmp/p02_analyze.py`）。

| 指标 | 实测 | 说明 |
|---|---|---|
| 进程 | 无崩溃、无重连 | 全程单进程 PID 21523；仅 1 处相机帧号跳变（18422→18443，21 帧 ≈ 0.5 s），发生在手不在画面内的空窗期，未影响跟踪 |
| processed | 12880 帧 / 870 s = 14.8 Hz | 与 P0-1 后 14.7–14.9 Hz 一致 |
| tracked | 5946 / 12880（46.2%） | 分母含多段手不在画面内（0/0 候选）和换左手被 `wrong_side` 拒的时段 |
| 右手连续段跟踪率 | **97.5%**（585/600）/ **95.2%**（571/600） | 两段手稳定在画面内的连续 600 帧 |
| 丢失段 | 最长 1757 帧（约 117 s，手不在画面内）；1–2 帧短抖 165 次 | 手在画面内时没有出现中段卡死 |
| 捏合 | presses=122 / releases=117 | 5 次按下后手丢失未计释放（P0-4 行为），无重复计数 |
| 稳定手势 | Open_Palm 2929 / None 1089 / Closed_Fist 831 / Thumb_Up 761 / Pointing_Up 146 / Victory 145 / ILoveYou 45 | 7 类全部出现 |
| 门控拒绝（已跟踪帧） | holding 973 / index folded 343 / bad ray gap 328 / between thresholds 288 | 均为设计内门控 |

**中途换左手暴露的问题（用户反馈「识别和跟踪都变差」）**：

- 日志 i≈1600–2000 段 `chir3d` 为负（左手）、两目标签都是 L：`wrong_side` 拒了 187/400 帧，其余帧靠 `chirality_conflict`
  回退路径或掌面不可测勉强通过——**跟踪在约 50% 帧上闪断**，体感即「识别和跟踪都变差」。
- 根因：`SidePolicy::kGeometry`（原默认）的 `right_hand_sign=+1` 把左手当镜像拒绝（`hand_pairer.h` 注释明说
  「a right hand is the only one the product supports」，README 首版也只做右手）。
- 修复：新增 `SidePolicy::kAny` 并设为默认（probe 默认 `--side-gate=any`）：左右手都接受，侧别照常输出
  （几何可测时由掌面手性判；掌面退化时看两目标签是否一致，一致时按标签、不一致按右手；两目标签与三角形相反时以标签为准并置 `chirality_conflict`）。
  其余门控（极线、尺度、三角化、手势分类、捏合）与手别无关，原样适用。
- 验证：主机 18/18 通过（新增 `test_any_policy_accepts_either_hand`）；`hand8` 右手回放新旧策略逐字段一致
  （accepted=144、ray_gap=2.994 mm、side3d_left=0、side_conflicts=0）。
- **左手实机复核**（800 帧，14.8 Hz，`/tmp/left_live1.log`，`--side-gate=any` 默认）：`accepted=467`（58.4%），
  **`wrong_side` 0 次**（修复前同类左手段约 50% 帧被拒），`side3d_left=275`（几何判出的左手全部如实报 L），
  `ray_gap_median=1.256 mm`，捏合 `presses=7/releases=7`，稳定手势 Open_Palm 410 / Thumb_Up 20 / Closed_Fist 19 / None 18，
  `side_conflicts=10`（2%）；未跟踪帧中 `no_candidates` 313（手移出/未检出）、`scale_ratio` 14、`triangulation_invalid` 6，
  较长空窗 27/26/99/159 帧（末尾 159 帧 ≈ 10.7 s 是手离开画面）。**结论：左手与右手同一套管线可用。**
- **左手居中偏差修复**（用户反馈左手在两相机中间时方块稍偏右）：根因有两层——
  1. 光标映射的是食指指尖方向（食指在拇指侧，左右手镜像各偏约 1.7 cm）；改为映射**掌心**（腕与中指根中点，
     探针 One-Euro 滤波后随 HVPP1 字段 77–79 发送，`HandCursor2D.usePalmCenter` 默认开）；
  2. 更根本的是 `HandCursor2D.halfBaselineM = 0.032` 误按 64 mm 瞳距的一半填写，而 CV10 两摄像头基线是
     **121.6 mm**（`calibration.bin baseline_m=0.121599`），左目到两相机中点应为 **0.0608**。少了 28.8 mm
     使整个头帧原点偏左 2.9 cm，所有手整体右偏约 +0.19 归一化（≈9% 屏宽 @33 cm）。
  修正后实测（`/tmp/center_live4.log`，600 帧，探针 `palmc` 与 Unity `[cursor]` 日志一致）：
  **右手 -0.036**（约 48% 宽度，基本正中）、**左手 -0.08 ~ -0.14**（约 43–46% 宽度，略偏左 2–3 cm），
  用户确认「可以通过了」。顺带修复 `publish_pointer` 追加字段后未累加 `length` 的 bug
  （手势码 75/76 此前实际未发出）；抓包回放 `hand8` 验证 `fields=80`、`gesture_fields=[3,0]`、掌心坐标合理。

#### P0-5 手丢失恢复：丢失测试记录（2026-12-15）

实时流 2000 帧 ≈ 2 分 22 秒（约 67 ms/帧，14.7 Hz），按提示把手移出画面再移回，共 5 个丢失/恢复周期。

| 指标 | 实测 | 说明 |
|---|---|---|
| tracked | 214 / 2000 帧 | 其余为手不在画面内 |
| `no_candidates`（两眼都没检测到手） | 1674 帧 | 正常的出画面 |
| `epipolar_distance` | 107 帧（连续 1 段 ≈ 7.2 s） | 见发现 2，原因被误报 |
| `triangulation_invalid` / `scale_ratio` | 3 / 2 帧 | 可忽略 |
| 重捕获速度（首候选帧 → 接受帧） | **0.07–0.20 s** | 右眼先看到 → 双眼 → 接受；左眼总是最后看到手 |

**发现 1：重捕获本身不慢**。手回到共享视野后，从第一只眼看到手到配对成功只要 1–3 帧
（0.07–0.20 s），配对逻辑不需要为「回来」改什么；用户感觉到的「回来时跳」在光标侧。

**发现 2（已修）：107 帧「极线距离 1e12」**。那段 7.2 s 里两眼都以 0.96–0.99 置信度看到了手，
尺度比 0.77–0.98，但 `epi_px=1e+12`，被极线门硬拒：

- KB4 模型 θ 上限 1.25 rad（71.6°），`fx·rd(1.25)=326.9 px`，标定圆只覆盖到水平边缘；
  640×480 四个角（r≈403 px）是外推区（`cv10_fisheye_kb4.h` 注释已写明）。
- 手贴近左目时（腕在左目系 (0.24, 0.14, 0.09) m，偏轴 ≈71°）腕像素落到 r>327 px 的角区
  → `unproject` 失败 → `epipolar_distance_kb4` 返回 `kNoEpipolarMatchPx=1e12` → `HandPairer`
  按极线门硬拒，日志写成 `epipolar_distance`。
- host 复算确认：`x=0.238` 时左目腕像素 r=325 px，可三角化（即接受帧 1729）；`x≥0.26` 即超出模型，
  `epipolar_distance_px` 直接返回 1e12。
- **修复**：`StereoTriangulator::kEpipolarUnmeasurablePx` / `is_epipolar_measurable()` 公开；
  `HandPairer::diagnose_gates` 只在极线距离**可测**时才用它拒绝；不可测时放行到三角化门，
  由它给出真实原因（`triangulation_invalid: bad_landmark=wrist tri_reject=unproject_failed`）。
  结果仍是拒绝（腕无法反投影），但原因不再被误报，也不会误杀「左目可测而右目全深度落不进模型」的配对。
  新增单测 `test_unmeasurable_epipolar_falls_through_to_triangulation`；17 项 ctest 全绿。
- 该区域（手距镜片 <10 cm 且偏轴 >70°）在标定范围之外，**不做外推**。

**发现 3（Unity 侧，已改）：重捕获时光标从旧位置滑回**。`HandCursor2D` 新增
`reacquireBlendSeconds=0.2`：`!wasValid && hasCursor` 时从最后显示位置 smoothstep 到实时位置
（与松手缓动共用混合）；`LOST` 标签同时显示丢失时长（ms），便于实测。

**验证轮（2026-12-15 14:05–14:10，实时流 3000 帧，`--release-confirm=1`，`/tmp/p05_live.log`）**：

| 指标 | 实测 |
|---|---|
| tracked | 1375 / 3000 帧 |
| `epi_px=1e+12` | **0 次**（误报消除） |
| `no_candidates` | 1517 帧（手真的不在画面） |
| `triangulation_invalid` | 105 帧：`unproject_failed` 91（index_tip 84 / thumb_tip 7）、`reprojection_error` 13、`behind_camera` 3 |
| `scale_ratio` | 1 帧 |
| 点击 | presses 27 / releases 27 平衡 |
| 链路 | `reconnects=0`，`pump_overwritten=1776`（41 Hz 采集 / 14.9 Hz 推理下的正常覆盖） |
| 最长连续丢失 | 36 帧 ≈ 1.6 s（其余为 1–10 帧的视野边缘抖动） |

**用户实测反馈**：

- **手部跟踪非常跟手、反应很迅速**（本轮首次给出这一评价）。
- 手移出画面时方块停在原位置，手回归后方块随即从该位置继续移动，**感觉挺自然**（`reacquireBlendSeconds=0.2` 生效）。
- 贴近左镜头（约 15–20 cm）会卡住丢失，移回正常位置即恢复跟踪——与上面的标定圆边界一致，属**已知限制**（手距镜片过近且偏轴时腕/指尖像素落到 KB4 标定圆外，反投影失败），日志现在如实记为 `triangulation_invalid: unproject_failed`，不再误报。
- 捏合、灵敏度、21 点骨架均正常；`LOST` 毫秒数用户未留意（已实现）。
- 至此 **P0-5 完成**：重捕获 0.07–0.20 s、误报消除、光标滑回自然。

#### P0-1 降延迟：已完成的诊断

已排除的方向（不要再试）：

| 方向 | 结论 | 依据 |
|---|---|---|
| 相机帧率 | **不是瓶颈**。采集 41.3 fps、亮帧 13.9 fps，远高于推理 7.6 fps | 200 帧实测 |
| 关掉 IR 闪光同步 | **做不到**。`/dev/video2` 只有 6 个标准控件，无 XU | `uvc-ctrls` 上机枚举 |
| 换 CPU 后端 | **更慢**（6.88 vs 9.37 Hz）。replay 里 CPU 快 2.2×，live 里反而慢，因线程竞争 | 三方对照 |
| NNAPI / Hexagon NPU | 收益上限约 20 ms，且可能静默回落 CPU | 拆解 99 ms 预算得出 |

**当前最有效的单项改动：按眼分配变体（已实施并验证）。**

`use_clahe_variants` 原本让**每只眼**都跑 raw + CLAHE 两个 landmarker，即每帧 4 次推理。
2026-12-14 加了 per-view 诊断（`HP_DEBUG_VARIANT=1`）后才看清真实结构：
**两只眼需要的变体正好相反**，每帧有两个答案算出后就被丢掉。

| 眼（`image.left` / `.right`） | raw 变体 | CLAHE 变体 | 实际采用 |
|---|---|---|---|
| left | `n=0` | `n=1`，conf 0.78–0.96 | **CLAHE** |
| right | `n=1`，conf 0.59–0.85 | `n=0` | **raw** |

所以现在做成 `VariantMode`（`kBoth` / `kClaheOnly` / `kRawOnly`，构造时定死，不是运行期兜底
——间歇喂 tracker 会失去时间锁）。默认 `左=raw`、`右=CLAHE`，每帧 2 次推理。

**实测（`c3fix.hvrds`，30 帧，各跑 3 次取均值）**：

| 配置 | wall time | 相对 |
|---|---|---|
| `--with-raw`（旧，4 次推理） | 15.73 s | 1.00× |
| 默认 per-eye（2 次推理） | **8.19 s** | **1.92×** |

**实时实测（2026-12-14 17:3x，`/dev/video2` 直采 500 帧，同一姿态连续跑）**：

| 指标 | with-raw（旧） | per-eye（新） | 变化 |
|---|---|---|---|
| processed | 500 | 500 | — |
| accepted | 500 | 497 | −3 |
| **both_rate** | 1.000 | **0.994** | −0.6% |
| `ray_gap_median` | 1.2454 mm | **1.10854 mm** | **更好** |
| **`rate_hz`** | 8.92 | **14.69** | **1.65×** |
| `pump_overwritten` | 1379 | **498** | **−64%（丢帧少 2.8 倍）** |
| `side_conflicts` | 1 | **36** | ⚠️ **变差** |

折算成每帧处理耗时：**112 ms → 68 ms**。这是延迟里唯一被这次改动直接砍掉的部分，
端到端延迟大致 130 ms → 90 ms 量级，但**精确值要在 Unity 侧实测**，不能靠 replay 的 `rate_hz` 换算。

**体感验收（2026-12-15 10:28，Unity 实机，用户三条反馈）**：

| 问 | 答 |
|---|---|
| 射线跟手的滞后 | **"感觉是变成基本跟得上了"**（此前是「慢半拍，手慢一点才跟得上」） |
| 有没有抽动/跳变 | **"我好像没感觉出来"** |
| 平滑度 | **"有改善，感觉顺滑了"** |

那一轮的数据：`accepted=466/500`、`both_rate=0.932`、`ray_gap=1.60 mm`、`rate_hz=14.75`、
`pump_overwritten=416`、`side_conflicts=5`、捏合 `presses=4`（Unity 收到 shot 1–4，序号连续）。
**结论：P0-1 完成，L1 验收项 4（延迟 < 80 ms）达到可体感通过的程度。**

⚠️ **`side_conflicts` 从 1 涨到 36 是这次的真代价**，目前未解释。方向性猜测：两只眼现在跑的是
**不同变体**（左 raw、右 CLAHE），亮度/对比度处理不同会让同一只手的 handedness 判定更容易分歧；
旧路径两个变体都在跑，胜者选择里的「离上一帧更近」顺带压住了标签翻转。
对 `both_rate` 和 `ray_gap` 没有可见影响（都还更好），体感上也**没察觉**（用户答「没感觉出来」），
但**L2 的双手交互对此敏感**，接 L2 之前要查清。查法：`--side-gate=strict` 下跑同一段，
看冲突是否转化为配对失败。注：10:28 那轮 `side_conflicts=5`，说明这个数在真实手位下远低于
17:3x 那轮的 36，代价可能没有最初估计的那么大。

**质量：`c3fix` 上逐字段相同** —— `ray_gap_median_mm` 两边都是 **4.30284**、
`chir3d_median` 都是 0.28448、`both_rate` 都是 1。per-view 置信度也一模一样
（0.594 / 0.959 / 0.720），证明被删掉的那个变体确实从未被采用。

**代价（在「手位很差」的旧录像 `live3c.hvrds` 上测得）**：

| 配置 | accepted | both_rate | ray_gap | rate_hz |
|---|---|---|---|---|
| 旧 | 45/316 | 0.142 | 5.66 mm | 12.81 |
| 新 | 40/316 | 0.127 | **4.19 mm** | **20.54** |

即**吞吐 1.60×、难帧上少认 5 帧（相对 −11%）、三角化精度反而更好**。
原因是旧路径在两眼都有答案时能按「离上一帧更近」挑一个，现在只有一个答案可选。

**风险与回退**：`左=raw / 右=CLAHE` 是**这台 CV10 的硬件特性**（右目偏雾化，见 runbook §9.12），
不是通用规律。换机器或换佩戴方式若出现 `accepted=0`，用 `--with-raw` 立刻退回
「两眼都跑两个变体」的通用路径。**根治办法是启动自检，已立为 P1-9（见下）**。

保留的 A/B 开关：`--no-clahe`（两眼只用 raw）、`--clahe-only`、`--with-raw`、
`--fixed-per-eye`（等价旧写法 `--per-eye-variant`，固定 `左=raw / 右=CLAHE`，回放 A/B 用）。
默认已改为 **P1-9 启动自检**（见下）。**`--no-clahe` 必须保留**，删了就再也测不出 CLAHE 的贡献。

### P1：让别人也能用（产品化硬门槛）

| # | 任务 | 说明 | 归属 |
|---|---|---|---|
| 6 | **打包 APK** | ✅ **已完成并实机验证通过（2026-12-16）**：`android/handpointer-app/hand-pointer-app.apk`（org.hvrg.handpointer，最新版 2026-12-17 09:50，23,331,965 B，SHA-256 `82b3419a…c824`；含 P1-7 HID 自动读标定、BUG-05 HID→UVC 门闩、BUG-06 UVC `GET_DEF` 帧间隔协商修复、TimingStats 延迟打点、手势说明 + 自定义手势→动作映射 18 动作、P1-9 自检 undetermined 自动重试；手势映射与自检重试已实手验证 2026-12-16 17:03–17:05，BUG-06 已实机复验 2026-12-17 10:00）；16 条用例 + P1-7 实机验证通过，详见下方「P1-6 实机验证」「P1-6 补充修复」「P1-7」与 `docs/test-report-2026-12-16-p1-6.md`。原说明：现在全靠 `adb shell su -c`，普通用户无法使用。**采集路线已定（2026-12-15）：用免 root UVC 用户态取流替代 `/dev/video2`**（`android/usb-probe/` 已验证，runbook §9.35 ⑥⑦）。方向：APK 内 UVC 读线程（8 路异步 `UsbRequest` + 内核同款帧重组）→ 现有 `RawStereoFrame` / MediaPipe JNI 管线 + 2D 光标悬浮层 + AccessibilityService 点击/拖动（规格见下「P1-6 打包 APK」节，实现于 `android/handpointer-app/`）；可选并入 Monado_CV10（改法见 runbook §9.36） | 产品线 |
| 7 | **标定参数自动获取**（原「标定流程自动化」，2026-12-15 降级改写） | ✅ **已完成（2026-12-16 11:57 实机验证通过，并入 P1-6 APK）**：不再依赖打包标定——`LocatorCalibration.java` 从当前连接的 `12d1:3a09` HID 接口 2 读出本机出厂标定（端口自 Monado_CV10 `Cv10KitCalibration`/`Cv10KitHid`：64B 请求 `{02,81,80,0,dialect,cmd,seq}`，Android dialect `0x02` 优先、Windows `0x05` 回退；HASH `0x2a` 取 34B device.hash，CHUNK `0x29`×22 块拼 990B `calibration.bin`；本机 HID 只有 interrupt IN `0x89`，OUT 走 control `SET_REPORT 0x21/9`）。`HandTrackingService.resolveCalibration()` 写入 `files/calibration_hid.bin` 后用 JNI `nativeValidateCalibration()` 解析并校验基线（0.10–0.15 m）；成功则加载 HID 标定，读取/校验失败才回退 APK 内置测试眼镜 `calibration.bin` 并在日志与界面「标定:」状态行标出。**复验修复（12:45）**：重连手机后若 UVC 先于 HID 打开，HID 读取会超时且 UVC 收不到帧（BUG-05）；已加 `uvcGate` 门闩保证先读完 HID 再开 UVC（读标定 990 B / 22 块 / android / 基线 0.12160 m，UVC 43–45 fps `mismatch=0`，推理 15.1 Hz；详见测试报告 §10.3）。**实测（2026-12-16 11:57）**：`deviceHash=01733d0e46cbd927b7ae97a2e3be64e0ede69a318e85d7997a4ee7caf41bec08bb00` 与 `dataset/calibration/device.hash` 一致；990B 数据与 `dataset/calibration/calibration.bin` SHA-256 相同（`dcbd6cb9…3d1258b4`）；基线 `0.12159867 m`；与 UVC 同时打开无冲突（HID 先开、UVC 后 claim）；重启服务重复读取正常。**说明**：`device.hash` 已读出并记录，但尚无按设备白名单的期望哈希比对（多副眼镜互换精度尚未实测）；棋盘格 `calib-check`/`board-session.sh` 仍仅作开发者诊断/兜底；目标用户均为同款华为 VR Glass（CV10，不是华为 Vision Glass），无需面向用户的棋盘格流程 | 产品线 |
| 8 | **免 root 方案** | ✅ **已验证（2026-12-15）**：最小验证 APK `android/usb-probe/`（普通 uid、无 root）走通 UsbManager 授权 → `claimInterface(force=true)` 解绑 uvcvideo → UVC PROBE/COMMIT（YUY2 640×481）→ 8 个异步 `UsbRequest` 排队 bulk IN → 615,680 B 帧重组 → `releaseInterface` 后 `/dev/video2` 恢复取流（44.2 fps）。实测 26 MB/s、42.7 fps、连续 17 帧字节级正确（魔数/时间戳/亮暗帧节奏与 V4L2 一致）。**路线决策：不再用 `/dev/video2`，统一 UVC 取流**（V4L2 仅作对照/诊断）；后续并入 P1-6 APK。踩坑与协议细节见 runbook §9.35 ⑥⑦、Monado_CV10 接入见 §9.36 | 产品线 |
| 9 | **变体启动自检** | ✅ **已完成（2026-12-15）**：把写死的 `左=raw / 右=CLAHE` 换成运行期判定，见下节。换机、换佩戴、换固件都不会再出现 `accepted=0` 的静默失效。**2026-12-16 17:01 补充（✅ 实机验证）**：APK 端自检 `undetermined`（无手/有效帧不足）不再永久停 `kBoth`，每 ~2 s 自动重开 30 帧/2 s 窗口，手入画即自动锁定（17:02 无手 17 轮 retry → 17:03:10 round=18 手入画锁 `L=raw R=clahe lock_ms=95 status=2 legacy_match=1`） | 产品线 |
| 10 | **光标灵敏度可调** | ✅ **Unity 原型已完成**（2026-12-15）：`HandCursor2D` 右上角滑条（相对 50° 的倍率，越大越快）+ `[` `]` 键 ±0.05× + `R` 复位，值存 `PlayerPrefs`；已搬进 P1-6 APK 设置——**2026-12-16 默认改为 FOV 18°（≈×2.94），滑条 0.47–4.5×（FOV≈11.8°）**，留待 P2-14 增距改进。**注意方向**：值**越小**光标越灵敏（归一化坐标除以 `tan(fov/2)`），60°→50° 约快 24% | 产品线 |

### P1-9 变体启动自检（规格）

**为什么必须有**：`VariantMode` 按眼写死是在**这台** CV10 上实测出来的（左目靠 raw、右目靠 CLAHE），
属于硬件特性而非通用规律。换一台眼镜、换一个人佩戴（两眼亮度/雾化程度不同）、或固件改了曝光，
分配就可能翻转，而**失败模式是彻底检不出**——比精度下降严重得多，且用户不会意识到是配置问题。

**做法**（构造期决定，符合「一个变体要么每帧喂、要么根本不建」的约束）：

1. 启动后先用 `kBoth` 跑探测窗口，N 帧（建议 30，约 2 秒 @ 15 Hz）
2. 每帧记录每只眼 raw / CLAHE 各自是否产出候选，按眼累计胜次
3. 窗口结束按每只眼独立判定：
   - 某一变体胜率 ≥ 80% → 锁定该变体（`kClaheOnly` / `kRawOnly`）
   - 两者接近（40–60%）→ 保持 `kBoth`（这只眼两个都真有用，不能省）
   - 两者都是 0 → 说明是手位/距离问题，不是变体问题；保持 `kBoth` 并把状态报出来
4. 用锁定的模式**重建 detector**（`create()` 一次，代价是一次图初始化）
5. 探测失败（全程 0）时不要猜，退回 `kBoth` 并在状态里标明「未判定」

**验收**：

1. 在同一台 CV10 上判定结果与手测一致（左 raw / 右 CLAHE）
2. 故意把两眼分配换成相反的（模拟另一台机器），自检能自己纠正回来
3. 手不在画面里启动时，判定不误锁（应保持 `kBoth` 并标注未判定）
4. 判定耗时 ≤ 3 秒，且不影响后续帧率

#### P1-9 实现与验收（2026-12-15，✅ 完成）

**实现**（`core/include/hand_pointer/variant_self_check.h`、`core/src/variant_self_check.cpp`，
`MediaPipeSingleViewDetector::last_variant_report()` / `lock_variant()`，探针 `main.cpp`）：

- 探测窗口：默认两眼都建 `kBoth`，从循环开始最多 **30 帧或 2000 ms**（先到者为准；`kBoth` 约 8–9 Hz，
  2 s 窗口约 16–22 帧，足够 ≥ 8 帧有效样本）。
- 每帧每眼读取 `VariantFrameReport`（raw / CLAHE 各自是否产出候选），累计 `raw_hits / clahe_hits /
  both_hits / raw_wins / clahe_wins`。
- 判定（`decide_variant(stats, legacy_prefers_raw)`）：**覆盖率** = 该变体命中帧数 / 有效帧（至少一个变体检出的帧）。
  - 覆盖率 ≥ **80%** 的变体可锁定；两者都 ≥ 80% 时保留该眼的手测默认（左 raw、右 CLAHE），
    避免「手离得近时两个都能检出」因 1 帧差异把默认翻掉（近距离探到 100% 不代表远距离也稳）。
  - 两者都 < 80%（如各覆盖 40–60%）→ 保持 `kBoth`（两个都真有用）。
  - 有效帧 = 0（手不在画面）或 < 8 帧（窗口太短）→ 标 `undetermined`，保持 `kBoth`，不猜。
- 锁定方式：**原地 `lock_variant()`**，关闭并销毁落选变体的 landmarker（不再喂）；胜者 landmarker 从第 0 帧
  起每帧都在喂，**时间跟踪锁不丢**，锁耗时仅 ~0.1 s。
  - ⚠️ **原规格的「`create()` 重建 detector」实测不可行**：CV10 上每个 landmarker 初始化约 3 s，双眼重建
    `rebuild_ms = 6.2 s`（超 3 s 预算）；更严重的是新 landmarker 没有跟踪历史，重建后右目 CLAHE 掌检测器
    在 `c3fix.hvrds` 上**再也无法重新捕获**（重建后右目候选全 0，both_rate 掉到 0.33–0.63）。
    原地锁定同时解决耗时与丢跟踪两个问题。
- 探针开关：`--self-check`（默认）、`--fixed-per-eye` / `--per-eye-variant`（旧固定分配，回放 A/B）、
  `--swap-eyes`（验收 #2 用：交换两幅图像平面，自检应锁出相反分配；几何配对会失配，属预期）。
- 输出：`[variant-self-check]` 一行（每眼 `raw_hits / clahe_hits / both / raw_wins / clahe_wins / cov_raw /
  cov_clahe -> decision`，以及 `mode_L / mode_R / lock_ms / total_ms / status / legacy_match`）；
  汇总行新增 `variant_L / variant_R / self_check / post_lock_hz`。

**验收结果（2026-12-15，`/data/local/tmp/hp-r26`）**：

| # | 场景 | 结果 |
|---|---|---|
| 1 | 同一台 CV10 回放 `c3fix.hvrds`（默认自检） | 左 `raw_hits=26/26` → `lock_raw`；右 `clahe_hits=25/26` → `lock_clahe`；`legacy_match=1`；锁后 `accepted=30/30`、`both_rate=1`、`ray_gap_median=4.30284 mm`（与 `--fixed-per-eye` 逐字段一致） |
| 1 | 实机带手 250 帧 | 窗口 16 帧两眼 raw/CLAHE 均 16/16（手较近，两个变体都能检出）→ 按手测默认锁 `mode_L=raw mode_R=clahe`、`legacy_match=1`；`accepted=250/250`、`both_rate=1`、`ray_gap=0.748 mm`、`post_lock_hz=15.10` |
| 2 | 回放 `c3fix.hvrds --swap-eyes`（模拟相反分配） | 左 `clahe 29/30` → `lock_clahe`；右 `raw 30/30` → `lock_raw`；`legacy_match=0`，自检自动纠正；锁后两眼候选均正常（配对因平面交换失配，预期） |
| 3 | 实机无手启动（30 帧） | 两眼 25 帧全 0 → 双 `undetermined`、`mode_L=both mode_R=both`、`lock_ms=0`、`status=undetermined`，未误锁 |
| 4 | 耗时 / 帧率 | 实机 `window_ms=2066 + lock_ms=124 → total_ms=2190`（≤ 3 s）；回放 `total_ms=2245`；锁后 `post_lock_hz=15.10`（旧固定 per-eye 14.69），无帧率损失 |

单元测试：`tests/test_variant_self_check.cpp`（10 个用例：CV10 分配、相反分配、40–60 保持双变体、
80% 边界、无手未判定、双命中保留默认、双达标保留默认、默认失效时切换、有效帧不足、混合帧按并集覆盖率），

#### P1-9 补充：APK 端 `undetermined` 自动重试（2026-12-16 17:01，✅ 实机验证）

- **问题**：原实现在窗口判定 `undetermined` 后 `self_check_active=false`，两眼永远停在 `kBoth`（每眼 2 次推理，计算量加倍、延迟变差），若启动时手不在画面，必须重启服务才能再自检（用户 15:10 反馈「捏合不跟手」的根因之一）。
- **实现（`android/handpointer-app/native/handpointer_jni.cpp`）**：`Pipeline` 新增 `self_check_retrying` / `self_check_rounds`；`log_variant_lock()` 返回自检码并日志追加 `round=%d`。窗口结束判 `kSelfUndetermined` 时清空 `left_trial/right_trial`、`self_check_frames=0`、`started=now` 并立刻开下一轮（`lock_variant(kBoth)` 为 no-op，未关闭任何 worker，后续窗口可正常锁定）；重试期间 `self_check_code` 保持 5（UI 文案 `未判定(等待手部，自动重试中)`，不闪「采样中」），并打 `[variant-self-check] retry round=N window_ms=... (no usable hand; next window)`。锁定 / 部分锁定 / `keep_both` 仍终止自检（不变）。
- **实机验证（2026-12-16 17:02–17:03，APK 17:01，SHA-256 `34e4e4ad…71a9`）**：无手启动 → round 1–17 每 ~2.0 s 重试（`status=5 mode_L=both mode_R=both`，17 条 `retry round=`）；round 17 右目已见 `raw=7 clahe=7` 而左目 0 帧仍判 undetermined 继续重试；17:03:10.367 `round=18 frames=25 window_ms=2052 L(raw=23 clahe=23 -> lock_raw) R(raw=25 clahe=25 -> lock_clahe) mode_L=raw mode_R=clahe lock_ms=95 status=2 legacy_match=1`，之后无 retry。手入画到锁定约 2 s（≤1 个窗口）。
- **实手手势复验（17:03–17:05，同一会话）**：锁定后 3.7 s 即触发 Closed_Fist→Home；共 Closed_Fist→Home 2 次、Victory→Back 3 次、自定义 Thumb_Up→上滑 5 次、Thumb_Down→下滑 4 次，全部 `action ... ok=true` / `swipe_* completed`，0 失败；捏合 tap（66.5–132.4 ms）与拖动回归正常；锁后 14.1–15.3 Hz。详见 `docs/session-2026-12-16.md` §14 与测试报告 §11。
host `ctest` **19/19** 通过。后端 `.so` 已用 bazel 重编并推送（`llvm-nm` 确认 `last_variant_report` 符号存在）。


### P1-6 打包 APK（规格与实现，2026-12-15）

**目标（本阶段最终交付）**：普通用户装上 APK（无需 root、无需 adb），戴上**华为 VR Glass（CV10）**连手机，
开 CV10 Projector 投屏时，用手势控制 **2D 光标 / 鼠标**：
- 移动手 → 屏幕上的光标跟着移动（映射 B：手在图像里的位置 = 光标位置，Unity `HandCursor2D` 已验证「非常跟手」）
- 捏合 → 点击（tap）
- 捏住并移动 → 拖动（drag / 长按滑动）

**架构（4 大模块 + 数据流）**

```
USB(12d1:3a09) ──bulk 0x81──▶ UVC 读线程（8×UsbRequest + 帧重组，移植 android/usb-probe）
      │ 615,680 B/帧（亮帧 exp>500µs，约 15 fps）
      ▼ 最新帧槽（只保留最新，推理慢时丢旧帧不丢相机）
JNI 推理线程（libhandpointer_jni.so：hand_pointer_core + hvr_mediapipe_hand_backend.so）
      │ StereoUnpacker → StereoHandBackend(kBoth) → P1-9 启动自检原地锁定 → HandPairer(kFisheyeKb4, kAny)
      │ → OneEuroFilter3×4 → PinchStateMachine → GestureClassifier/Stabilizer → 掌心(腕0+中指根9)/2
      ▼ 每帧结果：tracked / pressed / released / pinched / 掌心3D(左相机系) / 手势
2D 光标映射（Java，照搬 Unity HandCursor2D）：头帧修正(yaw 22.6°) − 半基线 60.8 mm
      │ nx=(x/z)/tan(fov/2)，ny=(y/z)/(tan(fov/2)/aspect)，夹到 [-1,1] → 屏幕像素
      ├─▶ 悬浮光标层（TYPE_APPLICATION_OVERLAY，FLAG_NOT_TOUCHABLE|FLAG_NOT_FOCUSABLE）
      └─▶ 手势注入（AccessibilityService.dispatchGesture：捏合未移动→tap；捏住移动超阈值→willContinue stroke 拖动）
```

1. **UVC 取流**（直接移植 `android/usb-probe/` 已验证代码）：`UsbManager` 授权（运行时 `CAMERA` 权限 +
   `onResume` 延迟 1.5 s + `PendingIntent` `FLAG_MUTABLE`）→ `openDevice` → `claimInterface(1, force=true)`
   解绑 uvcvideo → UVC PROBE/COMMIT（`hint=1 fmt=1 frame=1 interval=222222 maxFrame=615680 maxPayload=32768
   clk=150000000`）→ 8 路异步 `UsbRequest`（32 KB direct buffer 常驻在飞，`requestWait()` 后立刻重排）→
   内核同款 bulk 帧重组（FID 翻转/EOF 判帧尾，ERR/保留位 payload 跳过，一帧 18×32768+26084=615,680 B）。
   读线程只做重组与投递，绝不阻塞在推理上；亮帧过滤 `exposure_us > 500`（暗帧是 IR 闪光帧，喂了也检不出）。
   启动丢前 2~3 帧（相机收敛）；无 `v4l2_buffer.sequence`，帧号/时间戳从元数据行取（`parse_cv10_metadata`）。

2. **JNI 接入现有 C++ 管线**（`libhandpointer_jni.so`，NDK r26d，CMake 目标 `handpointer_jni`）：
   - 链接 `hand_pointer_core` + `hvr_mediapipe_hand_backend.so`（bazel 产物，bazel 目标已含 hand_backend/image_conversion，
     JNI 侧用 `-l:libhvr_mediapipe_hand_backend.so` 精确文件名，打包时改名加 `lib` 前缀便于系统解压加载）；
     运行时依赖 `libopencv_java4.so`、`libc++_shared.so`；assets 打包 `hand_landmarker.task`（7.8 MB）+ `calibration.bin`。
   - 管线组装与 `probe/native/main.cpp::backend_smoke` 一致：`MediaPipeHandDetectorConfig`（`kBoth` 起步、
     `use_live_stream=true`、`use_gpu=true`、`min_hand_detection_confidence=0.5`）→ 左右各建一个
     `MediaPipeSingleViewDetector` → `StereoHandBackend` → P1-9 启动自检（≤30 帧且 ≤2000 ms，原地
     `lock_variant`）→ `HandPairer(StereoTriangulator(*calibration, kFisheyeKb4, 12.0), side_policy=kAny)` →
     `OneEuroFilter3`×4（wrist/index/thumb/palm）→ `PinchConfig` 默认（ratio gate、median_window=3、
     release_confirm_frames=2、max_missing_ms=450）→ `GestureStabilizer`。
   - 无观测帧：重置 4 个滤波器 + `pinch.update(missing)` + `gesture_stabilizer.update_missing()`，
     仍把 `released`（按 missing 超时释放）报给上层，避免拖动卡住。
   - JNI 接口（`NativeBridge`）：`nativeCreate(modelPath, calibrationPath)` / `nativeProcess(handle, frame, out)` /
     `nativeDestroy(handle)`；`out` 为固定长度 float[]（tracked/pressed/released/pinched、掌心 xyz、指尖 xyz 兜底、
     raw/stable 手势、gap_mm、accepted 计数等）。
   - 线程：独立推理线程 + 最新帧槽（容量 1，新帧覆盖旧帧），JNI 内不做任何 UI 操作。

3. **2D 光标悬浮层**（`CursorOverlay`）：
|  |  |
| --- | --- |
   - `WindowManager` + `TYPE_APPLICATION_OVERLAY`，全屏透明自定义 View，`FLAG_NOT_TOUCHABLE | FLAG_NOT_FOCUSABLE`
     （事件穿透，不抢 CV10 Projector 的触摸）；需 `SYSTEM_ALERT_WINDOW`。
   - 映射 B 照搬 Unity `HandCursor2D`：掌心 = 过滤后的腕(0) 与中指根(9) 中点（未测到则回退食指指尖）；
     左相机帧 → 头帧（yaw 22.6°，x'=cosθ·x−sinθ·z，z'=sinθ·x+cosθ·z）→ x −= 0.0608 m（基线 121.6 mm 的一半）；
     `nx=(x/z)/tan(fov/2)`、`ny=(y/z)/tan(fov/2/aspect)`，夹到 [-1,1] → `px=(nx*0.5+0.5)*W`、`py=(0.5−ny*0.5)*H`。
   - 捏合冻结（latch，点击落点不随捏合漂移）+ 松开 0.15 s smoothstep 过渡 + 重新捕获 0.2 s 过渡；
     灵敏度 0.47–3.0×（默认 1.0× = FOV 50°，值越小越灵敏）存 SharedPreferences（P1-10 搬进 app 设置）。
   - 视觉：蓝色方块 + 黑色衬底（任何内容上都可见），捏合变黄，丢失变橙；点击/拖动结束画白色涟漪。

4. **点击 / 拖动注入**（`HandAccessibilityService`，免 root）：
   - `AccessibilityService` + `canPerformGestures="true"`，`dispatchGesture()` 在主线程派发。
   - 状态机：捏合按下时记录位置、不立即发 tap；捏住期间光标移动超过阈值（约 16 dp）→ 开始拖动
     （`StrokeDescription(willContinue=true)` + 定时 `continueStroke()` 跟随光标，松开时以
     `willContinue=false` 结束）；松开时若从未拖动 → 在按下位置发 tap（约 60 ms stroke）。
   - 坐标即屏幕像素，与悬浮层同一坐标系（overlay 全屏同尺寸）。

5. **权限 / 上手 / 生命周期**：
   - Manifest：`CAMERA`、`SYSTEM_ALERT_WINDOW`、`FOREGROUND_SERVICE`、`FOREGROUND_SERVICE_CAMERA`（字面量）、
     `uses-feature android.hardware.usb.host required=false`；前台服务 `foregroundServiceType="camera"` + 常驻通知；
     `MainActivity` 提供权限引导（相机 → USB 授权 → 悬浮窗 → 无障碍，逐项状态与一键跳转）与灵敏度滑条、
     实时状态（tracked/pinched/gesture/fps/自检结果）。
   - 无障碍服务首次需用户在系统设置开启（Android 13+ 侧载应用可能需先「允许受限设置」）；调试可用
     `adb shell settings put secure enabled_accessibility_services org.hvrg.handpointer/.HandAccessibilityService`。
   - **标定（P1-7 降级内容）**：APK 首次启动把 assets 里的出厂 `calibration.bin` 复制到私有目录并校验
     （`parse_cv10_locator_calibration` 成功 + 基线 ≈ 0.1216 m）；**2026-12-16 11:57 已接入从当前眼镜 HID locator 读取**
     （协议同 Monado `Cv10KitCalibration.read(hid, LOCATOR)`，见 P1-7 行与 `LocatorCalibration.java`），`device.hash` 已读出记录（尚未做期望值比对）。

**实机验证点（在设备上逐条过）**：
1. 投影 + UVC 同时跑稳不稳（runbook §7 的门禁 45.2 fps / 亮帧 0 丢是用 V4L2 验的；UVC 需在投屏开启时复验）；
2. 悬浮光标层是否出现在 CV10 Projector 的投屏画面里（若投屏只镜像特定 layer 则需换方案，如 accessibility overlay）；
3. `dispatchGesture` 的 tap / 拖动在 CV10 Projector 界面是否生效、延迟与连续性如何、是否与 projector 自带手势冲突；
4. 整机手感：从手移动到光标动、从捏合到点击的端到端延迟（Unity 原型同一映射「非常跟手」）。

**目录与构建**：`android/handpointer-app/`（Java 源码 + `native/handpointer_jni.cpp` + `scripts/build_app.sh` 无 Gradle 构建，
同 `android/usb-probe` 的 aapt2/javac/d8/zipalign/apksigner 流程；native 用 NDK r26d 的 CMake 构建）。


#### BUG-06：重插眼镜后启动必现 0 帧（UVC probe 帧间隔协商，2026-12-17 09:50 修复，✅ 用户复验通过）

- **现象**：物理拔插眼镜线后打开 App 点「启动手势光标」（USB 授权确定），服务运行、HID 标定正常，但推理 0 Hz、`accepted 0`、无光标（`hp-uvc` 卡 `requestWait`，无帧）。手动 `echo 0/1 > /sys/bus/usb/devices/1-1.3/authorized` 重枚举可恢复。
- **根因（`usbmon` 抓包对比）**：重插后内核 `uvcvideo` 已绑定 `:1.0/:1.1`，但相机刚上电 `GET_CUR probe` 返回 `dwFrameInterval=333333`（30 fps），固件接受 `commit` 却不出流（bulk IN 一直 NAK）；重枚举后内核 `GET_DEF` 把 probe 设为 `222222`（45 fps），App 读到的就是 222222，所以能出帧。旧代码直接沿用 `GET_CUR` 的 interval。
- **修复（`UvcCamera.java`）**：`open()` 先发 `GET_DEF probe`（`0xA1/0x87`）取默认参数（失败才回退 `GET_CUR`），再 `SET_CUR probe` → `GET_CUR` → `commit`；日志新增 `interval_us=`。
- **APK**：2026-12-17 09:50，23,331,965 B，SHA-256 `82b3419a3f466adae7a7f070770c1c2a10eb44fed8f8f5e36b6786f82b1ec824`。
- **验证**：09:51 直接启动正常出帧 15.2 Hz；10:00 用户按原步骤物理重插 → 启动 → 授权 → 手势可用，不再需要手动重枚举。详见 `docs/session-2026-12-16.md` §17 与测试报告 §12。
#### P1-6 实现进展（2026-12-15 18:10，已构建，待实机验证）

**已落地文件**：
- `android/handpointer-app/native/handpointer_jni.cpp`：JNI 桥（`nativeCreate/nativeProcess/nativeDestroy`），
  管线同 `backend_smoke`（`kBoth` 起步 → P1-9 自检原地 `lock_variant` → `HandPairer(kFisheyeKb4, kAny)` →
  OneEuro×4 → `PinchStateMachine` → `GestureStabilizer`）；加载标定时校验基线 ∈ (0.10, 0.15) m；
  `out[]` 24 float（tracked/pressed/released/pinched、掌心 xyz、has_palm、指尖 xyz、手势 raw/stable、gap_mm、
  palm_len_mm、自检码、accepted/processed、左右变体模式）；时间戳回退时重置滤波。
- CMake `handpointer_jni` 目标（`HAND_POINTER_ANDROID_JNI=ON`，链 `hand_pointer_core` +
  `-l:libhvr_mediapipe_hand_backend.so`（symlink 带 lib 前缀，使 DT_NEEDED 与 APK 内文件名一致）+ `log`；
  16 KB 对齐）。
- Java（`org.hvrg.handpointer`）：`NativeBridge`、`UvcCamera`（移植 usb-probe：8 路异步 `UsbRequest` +
  uvc_video_decode_bulk 帧重组 + 魔数/曝光过滤）、`CursorMapper`（Unity `HandCursor2D` 映射 B 移植：
  掌心/头帧 22.6°/−60.8 mm/FOV 归一化/夹边/捏合冻结/0.15 s 释放 blend/0.2 s 重捕获 blend）、
|  |  |
| --- | --- |
  `CursorOverlay`（`TYPE_APPLICATION_OVERLAY` 全屏透明、`FLAG_NOT_TOUCHABLE|FLAG_NOT_FOCUSABLE`、
  `alpha=0.79` 避开 Android 12+ 0.8 触摸穿透门限；画光标/涟漪）、`HandAccessibilityService`
  （`dispatchGesture`：tap 60 ms；drag 用 `willContinue=true` stroke + 40 ms ticker `continueStroke` 跟随、
  松开 `willContinue=false` 收尾）、`HandTrackingService`（前台服务 camera 类型 + 通知；读线程/推理线程；
  最新帧槽；手势状态机：捏合按下记录点、移动超 16 dp 起拖、松开未拖动则 tap）、`MainActivity`（四步权限引导 +
  启动/停止 + 灵敏度滑条 0.47–4.5×（**2026-12-16 改：默认 FOV 18° ≈ ×2.94（相对旧 50°），最大 ×4.5 ≈ 11.8°**）存 `SharedPreferences` + 实时状态：追踪/捏合/手势/自检/帧计数/光标坐标/错误）。
- 构建：`./scripts/build_app.sh` 成功产出 `android/handpointer-app/hand-pointer-app.apk`（22 MB；
  libs：`libhandpointer_jni.so` 7.4 MB + `libhvr_mediapipe_hand_backend.so` 28 MB + `libopencv_java4.so` 20.9 MB +
  `libc++_shared.so` 1.8 MB；assets：`hand_landmarker.task` 7.8 MB + `calibration.bin`）。
  依赖库源文件暂存 `android/handpointer-app/libs/arm64-v8a/`（opencv 从设备 `/data/local/tmp/hand-pointer/` 拉回）。

**待做（实机）**：设备 `192.168.3.4:5555` 当时失联（Mac 网络切到 192.168.0.x，子网扫描无 5555 端口），
尚未安装验证。设备恢复后按上面 4 个验证点逐条过：
```bash
cd android/handpointer-app && ./scripts/build_app.sh
adb push hand-pointer-app.apk /data/local/tmp/hand-pointer-app.apk
adb shell "su -c 'pm install -r /data/local/tmp/hand-pointer-app.apk'"
adb logcat -c && adb shell "am start -n org.hvrg.handpointer/.MainActivity"
# 调试可先用 adb 开无障碍（Android 13+ 侧载应用若被「受限设置」拦住需在应用信息里允许）：
adb shell "settings put secure enabled_accessibility_services org.hvrg.handpointer/org.hvrg.handpointer.HandAccessibilityService"
adb logcat -d -v time | grep -E "HPPipeline|HPHandService|HPUvc|HPAccessibility|HPCursor"
```
已知待确认风险：① MediaPipe GPU delegate 在 app 进程内是否能正常初始化（失败则需回退 `use_gpu=false` 或排查 EGL）；
② `continueStroke` 拖动在 Android 16 上是否被系统接受（日志 `stroke cancelled` / `continueStroke failed` 可判）；
③ 全屏 overlay 在 CV10 Projector 投屏中是否可见且不挡触摸。

#### P1-6 补充修复（2026-12-16，✅ 已验证通过：横屏全屏修复 + 默认灵敏度 FOV 18°；增距改进留待后续）

- **问题（用户反馈）**：CV10 Projector 投屏整屏 + B 站全屏横屏视频时「没有光标、无法操控画面」，退出全屏回竖屏 App 界面才恢复。
- **根因**：全屏横屏后 display 旋转，`CursorOverlay` 原 frame 为 3008×1440（未覆盖 cutout），`CursorMapper` 仍用启动时竖屏的 1440×3168 与 `HandAccessibilityService` 仍用竖屏 clamp 1440×3168 → 横屏下 y>1440 的光标与注入大量落到屏外、x 也只能到 1440（横屏宽 3168），表现为无光标/点不中。
- **修复**：
  1. `CursorOverlay`：`layoutInDisplayCutoutMode=ALWAYS`（API 28+），横屏 overlay frame = 3168×1440（`dumpsys window` 确认 `Frames: ... frame=[0,0][3168,1440]`）。
  2. `HandTrackingService.syncScreenSize()`：每帧从 `display.getRealMetrics()` 更新 `mapper.screenW/H`（横屏 3168×1440 / 竖屏 1440×3168）。
  3. `HandAccessibilityService.refreshBounds()`：注入前在主线程按当前 `getRealMetrics()` 刷新 clamp 的 `maxX/maxY`。
- **验证（2026-12-16 11:16，用户确认当前版本验证通过）**：B 站全屏横屏下加调试标记 `DEBUG_MARK`（debuggable + `su -c am startservice -a org.hvrg.handpointer.DEBUG_MARK ...`，重启服务清除）：手机屏中心 (1584,720) 与眼镜投影屏左眼镜像画面中心均见蓝色光标点，截图存 `docs/assets/2026-12-16-p1-6/landscape-fullscreen-marker-*.png`；**P1-6 当前版本记为验证通过**。
- **默认灵敏度**：`CursorMapper.DEFAULT_FOV_DEG` 50°→**18°**（相对旧默认 ×2.94 ≈ ×3）；滑条上限 3.0→**4.5×**（FOV≈11.8°）；`CursorMapper.sensitivityFactor/fovForSensitivity` 改用 `BASELINE_FOV_DEG=50°` 为倍率基准；旧存储值恰为 50° 时迁移为 18°（`migrateStoredFov`）。本机 `shared_prefs` 已清为默认 18°。
- **提高光标移动距离的其它手段（2026-12-16 记入待后续改进，待选型，不阻塞当前验证通过）**：①速度自适应加速（快移 1.5–2.5× 增益，慢移精细）；②相对位移 + 离合（触控板式，手小幅移动可走全屏，需重置手势）；③手位中心偏移/临时归中；④独立垂直增益（竖屏高宽比 2.2，跨全高约 40°、跨全宽约 18°，可按需加大纵向，但斜线会略变形）。推荐后续先加①或②，见 P2 第 14 项。

#### P1-6 实机验证（2026-12-16 10:10–10:33，✅ 通过）

> 完整测试报告：`docs/test-report-2026-12-16-p1-6.md`（TR-2026-12-16-P1-6，16 条用例 / 指标 / 缺陷 / 证据截图）。

- **安装/启动**：`adb push` + `su -c pm install -r` 成功（`org.hvrg.handpointer`）；`pm grant CAMERA`、
  `appops set SYSTEM_ALERT_WINDOW allow`、`settings put secure enabled_accessibility_services ...` 后无障碍绑定
  （`capabilities=32` = canPerformGestures）；MainActivity 状态全部 ✓。
- **踩坑记录（Camera 12d1:3a09 缺席）**：首次启动只枚举到 `12d1:1092` 音频、`12d1:107e` HID、`2109:8888`，
  `/dev/video2` 不存在 → 服务正确报「未找到华为 VR Glass 相机」；后续 12d1:3a09 出现但 uvcvideo 只绑了
  `1-1.3:1.0`（VideoControl）没绑 `1-1.3:1.1`（VideoStreaming）→ V4L2/`v4l2-min` 取流挂死；`echo 0/1 >
  /sys/bus/usb/devices/1-1.3/authorized` 重枚举 1-1.3 后两个接口都绑上 uvcvideo，`v4l2-min 30` → 35.3 fps 正常。
  经验：**相机不出流先查 `1-1.3:1.1/driver` 是否指向 uvcvideo**；只动 1-1.3，不动 1-1 整 hub。
- **UVC + 推理**：总帧率 43–48 fps，亮:暗 ≈ 1:3（bright 33%），err payload 0；
  原生管线 `create()` ≈ 9–10 s（首启含复制 7.8 MB 模型），标定解析基线 0.12160 m ✔；
  P1-9 自检：窗口 29–30 帧 / ~2.0 s，`lock_ms=99–125 ms`，`mode_L=raw mode_R=clahe legacy_match=1`；
  锁后推理 **15.0 Hz**，`accepted/processed ≈ 87%`（1014/1167），连续 tracked。
  启动时手不在画面 → 自检 `undetermined`（status=5，保持 kBoth，仍 12–15 Hz，符合 P1-9「不猜」）。
- **悬浮光标**：display 0 与**眼镜投影屏**（display 24 = 3200×1600 HDMI `HUAWEIAV03`，镜像是手机整屏）上
  都可见（同位置，如 `光标 668,1651`）；通知栏/控制中心展开时会被系统窗盖住（TYPE_APPLICATION_OVERLAY
  在系统 UI 之下，预期）。
- **点击/拖动注入**：`tap completed` 多次且实际点中 app 内控件（滑条被点动/按钮生效）；
  真实手势捏合+移动触发 `drag start → drag continueStroke accepted → drag end`（一次从顶部拖出控制中心、
  一次拖动屏幕），调试动作 `DEBUG_DRAG` 在设置列表上成功滚动（`am startservice` 需 `su`，因为 service 未导出）。
- **验证中修的 3 个问题**：
  1. **拖动永远起不来**：`CursorMapper` 捏合时冻结光标（锁存），拖动检测用锁存坐标永远不超阈值 →
     增加实时映射 `liveX/liveY`（每次跟踪都更新）与 `followLive`（拖动时显示改跟实时位置），
     拖动阈值/移动用 live 位置；拖动结束恢复锁存/释放 blend。
  2. **UVC 长跑丢帧**：depth=8 时约 1.5 帧/s mismatch/badHdr（约 3%）；改 `QUEUE_DEPTH=16` +
     读线程 `THREAD_PRIORITY_URGENT_AUDIO` → 80 s / 4034 帧仅 +2 mismatch（0.05%）、err=0。
  3. 无障碍 `dispatchGesture` 每次 `continueStroke` 会回调上一 gesture 的 `onCancelled`（预期行为）→ 去掉误导
     告警日志；注入坐标按屏幕边界 clamp；拖动中日志打点（drag start/end/continueStroke accepted）。
- **测试副作用**：测试期间把灵敏度滑条意外点到 ×2.07，验证后已清 `shared_prefs` 复位为默认 ×1.00（FOV 50°）。
- **复验命令**：
  ```bash
  adb logcat -d -v time | grep -E "HPPipeline|HPHandService|HPUvc|HPAccessibility" | tail -15
  # 若相机 12d1:3a09 缺席或不绑定：
  adb shell "su -c 'echo 0 > /sys/bus/usb/devices/1-1.3/authorized; sleep 1; echo 1 > /sys/bus/usb/devices/1-1.3/authorized; sleep 2; ls -l /sys/bus/usb/drivers/uvcvideo | grep 1-1.3'"
  ```
- **留待后续**：① HID locator 读标定（本机仍用打包 calibration.bin 校验）；② 自检窗口手不在时的
  「重跑自检」入口；③ Monado_CV10 接入（§9.36）与 L3 Mercury。

### P2：增强（可选）

| # | 任务 | 对应阶段 |
|---|---|---|
| 11 | Mercury 替换 MediaPipe（鲁棒性 + 可能更快） | **L3** |
| 12 | 遮挡恢复（手被挡后继续） | L2 增强（⏸ 暂缓，L3 后） |
| 13 | 双手 | **L2**（⏸ 暂缓，L3 后；README 明确首版不做） |
| 14 | **灵敏度/增距改进**（2026-12-16 记录，待后续）：在默认 FOV 18°（×2.94）之外提高光标移动距离/降低手部摆幅 | 产品线增强 |

**P2-14 候选方案（待选型，先与原 FOV 18° 一起对比）**：
- A. 速度自适应加速：慢移 1× 精细定位、快移自动放大 1.5–2.5×；不改绝对映射，需调阈值/平滑。
- B. 相对位移 + 离合（触控板式）：按手腕相对位移移动光标，手到范围边缘用松开/握拳/移出画面重置；手部小幅移动即可走全屏，需新增重置动作并调点击/拖动组合。
- C. 手位中心偏移/临时归中：只改中心，不减少总行程。
- D. 独立纵向增益：竖屏高宽比 2.2（跨全宽约 18°、跨全高约 40°），可按需加大纵向，但斜向略变形。
- 相关实现位置：`android/handpointer-app/src/org/hvrg/handpointer/CursorMapper.java`（默认 `DEFAULT_FOV_DEG=18`、`BASELINE_FOV_DEG=50`、滑条 0.47–4.5×）与 `HandTrackingService`/`MainActivity`。

---

## 优先级判断

两条线共享同一套底层（采集、拆帧、三角化、手部检测），但**优先级取决于目标**：

| 若目标是 | 先做什么 | 理由 |
|---|---|---|
| **尽快有个能用的东西** | P0 的 **3 / 4 / 5** | 131 ms 延迟实测「慢半拍但跟得上」，不阻塞使用；而**没有光标映射和点击防抖，是根本没法用** |
| **把技术验证透** | P0-1 降延迟 | ✅ **已完成**（实时 1.65×，体感「基本跟得上」） |

**当前状态（2026-12-17 16:10）**：P0 全部完成（P0-1~P0-5，2026-12-15 收尾）；**P1-6 打包 APK ✅ 验证通过**（最终版 15:44，23,331,965 B，SHA-256 `7ffa5ff4…7dd0e`）；**P1-7 HID locator 自动读取本机出厂标定 ✅ 已接入并实机验证（2026-12-16 11:57；BUG-05 顺序门闩修复 12:45）**；P1-8 免 root ✅（2026-12-15）；P1-9 变体启动自检 ✅（2026-12-15）；P1-10 灵敏度可调 ✅（APK 默认 FOV 18° ≈×2.94、滑条 0.47–4.5×）。**下午新增**：L1 目标改写并收窄（裸手 = CF20 3DoF 精简手柄）与评估报告（`report-bare-hand-cf20-2026-12-16.md`）；3D 精度/延迟量化（`report-3d-latency-2026-12-16.md`，TR-3D-LAT-2026-12-16）；Projector 原生 CF20 更正；APK 手势说明 + 自定义映射（18 动作，`DEBUG_ACTION` 派发验证通过，真实手势待实手复验）；绝对 3D 准确度第一层（`calib-check --accuracy`，6 视角 RMS 0.56–1.52 mm、尺度 ±3%）；捏合变差诊断（自检 undetermined 停留 kBoth + 系统高负载，非算法回归）。**17:01–17:05 新增**：P1-9 自检 `undetermined` 自动重试已实现并实机验证（无手 17 轮 retry → 手入画自动锁 `L=raw R=clahe`）；实手手势映射复验通过（握拳→Home、剪刀手→返回、自定义 Thumb_Up→上滑 / Thumb_Down→下滑，全部 `ok=true`；APK 17:01 SHA-256 `34e4e4ad…71a9`）。 **2026-12-17 05:30 新增**：L1 WP1 Monado_CV10 构建门禁 ✅ 构建通过（Preview Debug APK arm64-v8a，28,693,822 B，SHA-256 `1415b683…33d1`，16 KiB 对齐、debug 签名校验通过；`docs/l1-wp1-monado-build-gate.md`），实机装机与 `hello_xr` 门禁待设备连接后补做。 **2026-12-17 09:50 新增**：BUG-06 修复（重插眼镜后启动必现 0 帧：UVC probe 帧间隔改用 `GET_DEF` 的 222222；APK 09:50 SHA-256 `82b3419a…c824`，用户 10:00 物理重插复验通过，session §17 / 测试报告 §12）。**16:51 决定**：CV10 Projector 的裸手接入虚拟 CF20（fork CV10-projector 取原生射线）**搁置，待 L2 甚至 L3 完成后再回头考虑**；L1 主线为 Monado_CV10 虚拟 CF20，Projector 侧沿用现有 APK 2D overlay。P2-14 增距改进留待后续；L1 集成（Monado_CV10）与 L2（含第二层手部 landmark 绝对准确度）、L3 未开始。 **2026-12-17 10:25 新增**：光标平滑（`CursorOverlay` VSync 插值 + 75 ms 外推 + τ=28 ms，APK 10:04 SHA-256 `98ea6afd…00bc`，用户反馈「光标平滑了很多」；session §18 / 测试报告 §13）；技术栈复盘（Omnivision 传感器，曝光=固件 AE 当前亮帧 10083 µs/暗帧 121 µs，MediaPipe v0.10.21 HandLandmarker GPU，单帧推理无手 p50 ~31–33 ms / 有手 42–52 ms）。 **2026-12-17 10:46 新增**：硬件信息汇总 `docs/cv10-hardware-notes.md`（6DoF 相机 USB 描述符/曝光/标定、眼镜拆机报告 70/90 Hz/FOV 90°/IPD 55–71 mm、`flash.bin`=眼镜主板固件非相机固件、6DoF IMU 1000 Hz、传感器推断 OV7251 未实证；session §19）。 **2026-12-17 10:54 新增**：L3 候选方向补充（ROI/跳过 palm detect 降单帧推理、轻量单阶段手部 21 点模型 YOLO-pose 类、相机模组固件提亮帧率阻塞项；SGBM 深度掩码/曝光限制/纯静态手势检测不纳入；详见 L3 节「L3 候选方向补充」）。 **2026-12-17 11:10 新增**：`HuaweiVRUpdater_10.0.0.312` 分析（官方眼镜主板 STM32 DFU 工具：`halliday.dfu` 10.0.1.357 镜像与 `flash.bin` `0x20000..0xe584e` 逐字节 100% 相同；`wallex.dfu` 为 C00B268 另一板型不可混刷；只写 `0x08020000`，无相机代码 → 对相机模组/提亮帧率无价值，仅作眼镜主板恢复通道与 AT 诊断命令参考；详见 `docs/cv10-hardware-notes.md` §2.1、session §20）。 **2026-12-17 11:21 新增**：L1 WP1 实机门禁 ✅ 通过（备份并卸载官方预览包 `dd780c9d…30c0` 后装本机 debug 构建 28,693,822 B；授权 HUAWEI GLASS HID、Broker 勾选 Monado CV10；`hello_xr` 与 3D 启动器双目出画（`OpenXR controller render model loaded: 400 triangles`）、IMU 头追 1000 Hz 连续流；6DoF locator Camera2 路径本机不可用属已知；详见 `docs/l1-wp1-monado-build-gate.md` §5.1、session §21）。 **2026-12-17 11:59 新增**：L1 WP2 门禁 ✅ 通过（手追进 Monado 进程：Java `Cv10HandUvc` + `Cv10HandTrackingService` + 原生 `cv10_hand.c` 右手裸手设备 id=7；服务层与原生层均约 15 Hz 连续输出 aim pose，含 pinch 位，延迟 46–54 ms；`hello_xr` 可见 `Huawei CV10 bare-hand controller`；APK 63,697,838 B SHA-256 `69a3a5be…4669`；详见 `docs/l1-wp2-monado-hand-aim.md`、session §22）。 **2026-12-17 15:20 新增**：L1 WP3 3D 启动器门禁 ✅ 通过（`Huawei CV10 bare-hand CF20 controller` 虚拟 CF20，id=7，inputs=30；gaze + pinch 瞄准 + 捏合 select；注视卡片捏合成功打开 Wolvic；APK 63,702,701 B SHA-256 `2d6b133a…c95b`；详见 `docs/l1-wp3-monado-virtual-cf20.md`、session §23；`hello_xr` select 待顺测）。 **2026-12-17 16:10 新增**：WP4 前置调研完成（未动代码）——主流 visionOS / Android XR（AXRIF 头部瞄准）/ Meta Look and Pinch 的 gaze+pinch 交互对比与借鉴（hover 高亮 + 命中区外扩/磁吸、hold 进度环、可选手腕微调、掌面菜单备选）；结论 CF20 剩余动作改用「稳定手势分类 + 自定义映射」三层收敛（Tier1 gaze+pinch / 捏合拖动→trackpad / 握拳→Grip；Tier2 4–6 个快捷手势 → Back/Home/Menu/音量±，0.4–0.5 s 稳定 + 静止 + 非捏合 + 冷却；Tier3 掌面/径向菜单兜底）；详见 `docs/wp4-gaze-pinch-research.md`、session §24。
`side_conflicts` 不必现在查——它只在 L2 双手场景下才真正咬人，且 10:28 实测只有 5 次。

**已定的路线**：先走 P0-1（改 `.so` 去 raw 变体），因为它同时服务于产品线和 L1 的延迟验收指标（< 80 ms）。
P0 全部完成（P0-2 于 2026-12-15 记为通过）；P1-6 于 2026-12-16 实机验证通过；P1-7 于 2026-12-16 接入 HID 自动读标定；P1-8 免 root 于 2026-12-15 验证；P1-9 于 2026-12-15 完成。
**相机采集路线（2026-12-15 起）**：不再用 `/dev/video2`，统一走免 root UVC 用户态取流（runbook §9.35 ⑥⑦）。
**下一步候选（2026-12-17 15:20 更新）**：① ~~真实手势复验自定义映射 + 自检 `undetermined` 自动重试入口~~ **✅ 已完成并实机验证（17:01 APK，session §14）**；② **L1 WP1 Monado_CV10 构建门禁**：~~源码构建~~ **✅ 已通过（2026-12-17 05:30，Preview Debug APK `1415b683…33d1`，`docs/l1-wp1-monado-build-gate.md`）**；~~实机门禁~~ **✅ 已通过（2026-12-17 11:21：装机 + 授权 + Broker + `hello_xr`/3D 启动器双目出画 + IMU 头追 1000 Hz；`docs/l1-wp1-monado-build-gate.md` §5.1）**；~~**L1 WP2 手追进 Monado 进程（连续 aim pose）**~~ **✅ 已通过（2026-12-17 11:59：服务层 + 原生层 ~15 Hz aim pose，pinch 位可用；APK `69a3a5be…4669`；`docs/l1-wp2-monado-hand-aim.md`）** → ~~**WP3 虚拟 CF20 设备（aim/grip 射线 + 捏合 = 扳机/select，`khr/simple_controller` + `XR_HUAWEI_controller_interaction`；门禁：3D 启动器射线指向控件 + 捏合选择、`hello_xr` select 触发）**~~ **✅ 3D 启动器门禁已通过（2026-12-17 15:20：gaze + pinch 收尾，设备 `Huawei CV10 bare-hand CF20 controller` id=7 inputs=30，注视卡片捏合成功打开 Wolvic；APK `2d6b133a…c95b`；`docs/l1-wp3-monado-virtual-cf20.md`；`hello_xr` select 待顺测）** → **下一步：WP4 CF20 全功能动作映射与交互设计**（2026-12-17 16:10 前置调研完成：主流 gaze+pinch 借鉴 + 三层手势映射方案，`docs/wp4-gaze-pinch-research.md`；实施顺序：① 启动器 hover 高亮/命中扩边 + `hello_xr` select 顺测 ② 暴露 `GESTURE_STABLE` + hold/cooldown 状态机 → Back/Home/Menu/音量± ③ 捏合拖动→trackpad ④ 误触率定稿/可自定义映射）；③ ~~CV10-projector fork 接入裸手虚拟 CF20 输入~~ **（搁置，L2/L3 之后回头考虑）**；④ P2-14 增距改进（速度自适应加速 / 相对位移+离合）；⑤ L2（双手、遮挡恢复、`side_conflicts`、第二层手部 landmark 绝对准确度）与 L3 Mercury（Go/No-Go 见上）、P1-6 遗留细化（长时稳定性、多眼镜验证、release 签名与权限引导）。
**2026-12-21 状态更新（覆盖上面 12-17 快照中 L2/L3 的表述）**：**L1 ✅ 主线完成**（WP4 gaze+pinch 交互增强 + WP5 可配置手势映射；2026-12-18 已提 PR #3 <https://github.com/RayforLoy/Monado_CV10/pull/3> 并发布 Release `v0.1.4-rc.14-hand-wp5`；WP6 鲁棒性/延迟打磨、左手与输入源切换留后续）；**L2 ⏸ 跳过**（2026-12-18 决定直接进 L3，仅保留左手入画测试 → 套件 10 段、双手素材 → 套件 12 段）；**L3 🟡 Gate 0 准备**：评估 `docs/l3-mercury-eval.md`、采集套件 `docs/l3-capture-suite.md`、实时预览+录制（probe `--preview-port` + `tools/live_view.py`，真机待测）已就绪；下一步 = 设备连上后先跑真机 60 帧预览录制验证 → 录 12 段套件 → 改 `mercury_probe` 出 Gate 0 数据；15 Hz 已确认非 USB 带宽瓶颈（固件 1 亮 2 暗调度）；DIY OV7251 双目相机评估为不进主线（见 L3 候选 F）；**L3.5 交互模型演进**已讨论定稿（2026-12-21，见 L3.5 节：L3 阶段交互模型不动、CF20 为兼容层，L3 后按指节级捏合/掌面菜单/原生 `XR_EXT_hand_tracking` 双轨演进）；**Gate 0 探针修复 + 首轮指标完成**（2026-12-21 下午，hand7 亮帧 190/190=100% 检出、判右手，详见 `docs/l3-gate0-results.md`）。
**项目目标**：始终是给**华为 VR Glass（CV10）**做手势追踪（不是华为 Vision Glass）；目标用户用同款眼镜，出厂标定按台从 HID locator 自动读取，不做用户侧棋盘格标定流程。
