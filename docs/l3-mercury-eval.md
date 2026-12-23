# L3 候选评估：Mercury / Meta Quest 手追 / 其他路线（2026-12-18）

> 范围：CV10 裸手追踪的下一代算法选型（L3）。基于本地探针实测（`~/hvrg/mercury-probe/`、
> `docs/roadmap.md`、`docs/cv10-hardware-notes.md`、`docs/hand-tracking-pipeline.md`）与
> 2026-12 公开资料（Monado Mercury、Abundance Orion、Meta MEgATrack、TUM 2026、FOSDEM 2027）。
>
> **结论**：① 不追 Meta Quest（闭源 + 硬件绑定，不可移植）；② L3 主线 =
> **Mercury + CV10 图像前端 + 真机亮帧微调**（`mercury_train`），不是零样本换 Mercury；
> ③ MediaPipe 保留为回归基线并做 ROI/跳过 palm detect 的快速优化；④ Orion（2026-12
> 开源双目模型）作离线教师/观察项；⑤ 自训轻量双目模型列 L4 天花板。
>
> **范围更新（2026-12-18）**：L2（双手）已决定跳过，直接进 L3；左手入画/左右手判定测试并入 Gate 0（采集套件第 10 段），双手素材仅作数据留存（第 12 段，不参与 L3 判定）；15 Hz 已核实非 USB 带宽瓶颈（固件 1 亮 2 暗调度）。

---

## 1. 约束与现状基线

| 项 | 值 | 依据 |
|---|---|---|
| 采样天花板 | **亮帧 15 Hz**（总流 45 fps，固件 1 亮 2 暗；亮帧曝光约 10 ms、暗帧 121 µs） | `docs/cv10-hardware-notes.md`；USB 带宽核算：45 fps × 615,680 B ≈ 27.7 MB/s（HS 480 Mbps 链路未饱和，限制在固件曝光调度） |
| 图像 | 每目 640×480 灰度、逆光剪影、红外条纹、鱼眼 KB4 | `docs/cv10-hardware-notes.md` §1 |
| 几何 | 基线 121.60 mm，右目相对左目外偏 44.9°（工作体积左目 50–65°、右目 10–15°） | `docs/hand-tracking-pipeline.md` §1.3 |
| 当前后端 | MediaPipe HandLandmarker（GPU），每眼 raw/CLAHE 两套 tracker | `docs/hand-tracking-pipeline.md` §1.2 |
| 当前表现 | 检出 accepted 250/250（手 7/手 8）；p50 推理 有手 **42–52 ms** / 无手 30–33 ms；3D 重复性 p95 掌心 0.30 mm / aim 0.175° | `docs/roadmap.md` L3 候选节、`docs/session-2026-12-16.md` |
| 帧预算 | 15 Hz → **66.7 ms/亮帧**（推理在关键路径：`recv2result ≈ infer`） | `docs/roadmap.md` L3 候选节 |
| 主要痛点 | 手背/侧向（edge-on）与逆光剪影易掉；手追姿态的 3D 深度噪声；推理吃掉帧预算约 60–75% | `docs/l1-wp3-monado-virtual-cf20.md` §2 |

**任何算法都突破不了 15 Hz 采样**；换算法能换的是：检出率/鲁棒性（edge-on）、3D 一致性与抖动、
单帧延迟（推理时间）和集成形态。评估一律按这四个维度对齐。

---

## 2. Mercury 评估

### 2.1 架构：它相对 MediaPipe 改了什么

- 来源：Monado 光学手追 `t_ht_sync_mercury`（`src/xrt/tracking/hand/mercury/`），两个 ONNX 模型：
  `grayscale_detection_160x160.onnx`（DetNet，7.3 MB，160×160 灰度）与
  `grayscale_keypoint_jan18.onnx`（KeyNet，4.0 MB）。
- 管线（`hg_sync.cpp` / `hg_model.cpp`）：DetNet 在可选的两目上检测手（**锁定后每帧只跑
  KeyNet，失锁才重跑检测**，检测相机按帧交替）→ 每目 crop 跑 KeyNet 输出关键点热图 **+ 深度热图**
  （在 stereographic 域预测，`make_keypoint_depth_heatmap_output`）→ 21 个关键点驱动
  26 自由度运动学模型（Levenberg-Marquardt 拟合）→ 历史时序与跨目一致性检查。
- **口径修正**：Mercury 输出 **21 个关键点**（`joints_ml_to_xr[21]`，与 MediaPipe 同为 21 点口径），
  26 是运动学模型的自由度；此前 roadmap 写的「26 关节」应更正。
- 与 MediaPipe 的本质差别：
  1. **双目原生**：两眼共同估计、共用标定与深度预测；MediaPipe 是两眼各自 2D + 事后三角化。
  2. **检测转跟踪**：稳态不跑检测网络，只跑关键点网络并用上一帧姿态预测定位 crop。
  3. **运动学模型**：骨骼长度/关节约束内建，时序平滑与遮挡外推是模型的一部分。

### 2.2 预期收益

| 维度 | 预期 | 依据 / 前提 |
|---|---|---|
| edge-on / 侧向鲁棒性 | **高（最大收益）** | 检测转跟踪 + 深度热图 + 跨目一致性；社区 Leap-Jetson 移植给 Mercury 模型加了 stereo repair / follow（两目不一致时用更可信一眼的 3D 手投影定位另一目 crop、一致时跳过检测），远侧向镜头 3D 出帧 260→1114/2300，跟随修复 526→66，单帧省时 18–46% |
| 3D 一致性与抖动 | 中高 | KeyNet 输出深度热图 + 21 点 3D + LM 运动学拟合；MediaPipe 仅 2D 点 + 事后三角化（现有 `ray_gap` 门控已是补丁） |
| 单帧延迟 / 算力 | **高** | 两模型共 ~11 MB；x86 CPU 整链 8–15 ms/帧（早期探针 15.4 ms/65 fps，后续 8–10 ms/93–117 fps 口径）；对比 MediaPipe 手机 42–52 ms。ARM 端预计 15–25 ms（CPU）/更低（QNN）→ 关键路径省 20–30 ms |
| Monado 原生集成 | 高 | 原生 `t_ht_sync_mercury` 直接进 Monado_CV10，可去掉 Java 服务→JNI→虚拟 CF20 的推理桥（虚拟设备与映射层保留） |
| 帧率 | **无改善** | 15 Hz 亮帧上限不变（这是相机固件约束） |

### 2.3 本地实测与证据（`~/hvrg/mercury-probe/PROBE-NOTES.md`）

`hand7.hvrds`（600 帧，亮帧曝光 10083 µs / 暗帧 121 µs，1:2 交替），Mac x86_64 CPU：

| 输入 | 前 200 帧最大检测置信度 | 端到端 3D 出帧 | 备注 |
|---|---|---|---|
| 原始灰度 | 0.4192 | 0 / 600 | 低于 Mercury 检测门限（探针版硬编码 0.92，HEAD 可配） |
| `medianBlur(3) + CLAHE(3.0, 8×8)` | **0.9342** | 300 帧里 **4 帧** | 仍不可用；且 `--bright-only` 因 43 ms 时间戳跳变 0 检出，混喂仅 4/300 |

- 自报速度：x86 CPU 8–10 ms/帧（两模型）；`docs/roadmap.md` 早期表记 65 fps（15.4 ms/帧）——口径不同，均为桌面 x86，不能直接外推 ARM。
- 左右手判定相反：探针判为左手，MediaPipe 判为右手（`side3d=R`）。
- 关键点模型质量未验证：只验到「手掌检测可信」，KeyNet 在红外增强图上的 21 点精度、到 aim/pinch/gesture 的映射均未量过。

### 2.4 零样本不可行的四道坎

1. **图像域不匹配（最大）**：Mercury 训练域是 Index 可见光灰度（960×960，手占画面 1/3）；
   CV10 是 640×480 逆光剪影，手宽约 40 px、手与背景亮度接近，红外条纹把轮廓切碎。
   图像前端（去条纹 + 局部对比度）是必需项，且单独做增强仍只有 4/300 帧。
2. **帧调度/时序**：Mercury 假设每帧有效（`num_frames_before_display = 10`、按帧计数/时间戳推进），
   只喂 15 Hz 亮帧会因时间戳跳跃触发 0 检出；需改 `hg_sync` 状态机（仅亮帧推进、内部时间按
   66.7 ms 缩放，或把亮帧补齐成其期望的节奏）。
3. **左右手判定相反**：必须查清是左右目顺序还是 handedness 判据差异（直接影响三角化方向），
   不查清不能上。
4. **端侧工程**：Android arm64 ONNX Runtime + OpenCV 裁剪（或手写 medianBlur/CLAHE）+
   带 4 处补丁的 Monado 源码（macOS 补丁见 `PROBE-NOTES.md` §4；Android 需另验）；包体预计 +15–25 MB。

### 2.5 关键加分：Mercury 是可训练的

- 官方训练管线 `mercury_train`（Monado `utilities/hand-tracking-playground`）：FOSDEM 2027
  演讲《Training a VR hand tracking model with Mercury》（Christoph Haag）给出完整流程——
  用大模型（NVIDIA EgoHand-v1）自动标注数据 → 配置 → 训练 → 回 Monado 使用。
- TUM 2026 论文《Fine-Tuning Hand Tracking Models for Cross-Device Generalization in Extended
  Reality》验证了「换头显域后微调 Mercury」的可行性（并用 SAM 3 做自动标注）；同时明确
  「Meta 的 MegaTrack 代码从未公开，Mercury 是公开复现」。
- 含义：L3 的确定性回报不来自「零样本换算法」，而来自 **用自采 CV10 亮帧微调 DetNet/KeyNet**
  （MediaPipe / Orion / EgoHand-v1 做教师，人工抽检），把「4/300」的域不匹配变成可控的域适应工程。

---

## 3. Meta Quest 手追算法评估

- **来源**：Quest 2/3 手追的公开源头是 **MEgATrack**（Han et al., *Monochrome Egocentric
  Articulated Hand-Tracking for Virtual Reality*, ACM TOG 39(4), 2020，Facebook Reality Labs）：
  4 路单色鱼眼相机 + DetNet（手检测）+ KeyNet（关键点）+ 26 自由度运动学模型 + detection-by-tracking。
  后续 Hand Tracking 2.x、Wide Motion Mode 等产品化版本闭源。
- **不可获得**：Meta 不发布模型权重或可移植 SDK；第三方只能在自己的 Quest 设备上通过 OpenXR
  读手部关节（`XR_EXT_hand_tracking`，以及 Quest 专用的 `XR_META_hand_tracking_wide_motion_mode`）。
  Meta 的公开仓库（Interaction SDK / Unreal、Unity 样例）都是消费手追数据的上层交互示例，不含手追网络。
- **即使拿到也难复现**：其体验优势来自 4 路鱼眼每帧输入 + 60–90 Hz 传感器 + 专用 CV 算力 +
  千万级私有标注数据；CV10 只有 2 目、15 Hz 亮帧，且 4 路视觉的好处无法发挥。
- **可借鉴的只有方法学**：失锁才跑检测、跟帧只跑 KeyNet、运动学约束、跨目一致性——
  **Mercury 已吸收这些**（开源复现）。
- **结论**：不纳入 L3 候选；不存在「把 Quest 算法装到 CV10」的路径。

---

## 4. 其他候选

### 4.1 A. MediaPipe 瘦身（立刻可做，低风险）

- 锁定后按上一帧 2D/3D 位置裁 ROI，只跑 landmark 子图 / 跳过 palm detect（约占单次 landmarker
  的 1/3）；配 QNN/GPU delegate。
- 预期：有手 p50 42–52 ms → 30–35 ms（目标 ≤25 ms），端到端省 10–20 ms；**不解决 edge-on**。
- 代价：需改 MediaPipe Bazel backend（Tasks API 不暴露跳过 palm 的开关），一轮构建 40–90 min；
  公式先 Python 对齐（`docs/roi-tracking-premises.md`）。
- 定位：快速收益 + 长期回归基线，与 L3 并行、不冲突。

### 4.2 B. Orion（Abundance，2026-12 开源）——观察 / 离线教师

- 首个面向**头戴标定双目**的开源手追模型：orion-s 40.9M（RTMDet-s 检测 8.86M + StereoFTL3D
  关节模型 32.0M）、orion-tiny 36.9M；输出每手 21 关节、米制 3D；用 20 个工地 3,662 只标注手
  评测检出 94.8%（详解见 Hugging Face `abundancerobots/orion`）；官方贴文 58M 头版检出 95.8%、
  指尖中位误差 6.28 mm（**该 58M 权重未发布**）。
- 速度：A100 上 orion-s 89.4 双目 fps（RTX 5090 133.7）→ 40M 参数 + PyTorch/RTMDet 栈，对
  Snapdragon 8 Gen 3 的 66.7 ms 预算偏重，且训练域是 RGB 工业场景而非 640×480 逆光 IR。
- 许可：**代码 Apache-2.0，权重 CC BY-NC-SA 4.0（非商用）**。
- 定位：不替换线上；可做离线教师（伪标签/蒸馏）或一次性离线量化 bench，观察后续版本。
  若未来做自研模型，其「双目 + 佩戴者手部 + 检测器配对」设计可参考。

### 4.3 C. 自训轻量 CV10 专用双目模型（L4 天花板）

- 目标：3–8M 参数、128×128×2 输入的关键点模型（或单阶段检测+关键点），QNN INT8 部署。
- 路径：用 MediaPipe / Mercury / Orion 做教师自动标注 + 人工抽检 → 在 CV10 亮帧上训练。
- 收益：域内最优、权重可商用、延迟 <10 ms；代价：数据采集（多手型/光照/edge-on/遮挡，数千帧
  起）+ 训练工程 3–6 周起。放 L4，并作为「Gate 1 两周未过」时的退路。

### 4.4 D. 商业 SDK（不纳入）

Ultraleap Hyperion（绑定其相机模组/光学）、Snapdragon Spaces 手追（绑定高通 XR 设备/运行时）、
PICO / Meta 手追（绑定各自头显）：均不可移植到 CV10（OPPO 手机 + USB UVC 双目），排除。

### 4.5 E. 相机固件提亮帧率（阻塞，不作为 L3 前提）

1 亮 1 暗 = 22.5 Hz / 2 亮 1 暗 = 30 Hz：需相机模组固件（当前未获取：`flash.bin` 是眼镜主板固件，
模组 `12d1:3a09` 无 DFU/OTA 入口）；即便可改，推理必须先压到 ≤33–44 ms 才吃得下 22.5–30 Hz。
详见 `docs/cv10-hardware-notes.md` §1。

### 4.6 F. 已评估不纳入（2026-12-17，维持）

SGBM/StereoBM 稠密深度掩码；驱动层限制曝光 <10 ms；纯静态手势检测替代 21 点；2–3 帧防抖与静态
规则手势分类（已有 `GestureStabilizer`/`GestureClassifier`/`release_confirm_frames=2`）。

---

## 5. 方案对比总表

| 候选 | 可获取性 | edge-on / 鲁棒 | 延迟 / 算力 | 工程成本 | 风险 | 结论 |
|---|---|---|---|---|---|---|
| **Mercury + 微调** | 开源（Monado, BSL-1.0 代码；模型可训练） | 潜力高（需前端+微调） | 高（x86 8–15 ms；ARM 待测） | 中高（前端/调度/ORT/训练） | 域适应与 KeyNet 质量 | **L3 主线** |
| Meta Quest（MEgATrack 系） | **不可获取**（闭源、限定 Quest） | — | — | — | — | **排除**，只借鉴方法学 |
| MediaPipe 瘦身（ROI/跳检测） | 已有 | 不变（弱项仍在） | 中（p50 42–52→30–35 ms） | 中（改 Bazel backend） | 构建耗时长 | **并行快赢 + 基线** |
| Orion（orion-s/tiny） | 开源权重**非商用** | 高（双目 3D，工业域） | 低（A100 89 fps；手机重） | 高（转换+域适配） | 许可、速度 | 观察 / 离线教师 |
| 自训轻量双目模型 | 完全自有 | 最高（域内） | 最高（目标 <10 ms） | 高（3–6 周+数据） | 数据量与周期 | **L4 退路/天花板** |
| 商业 SDK（Ultraleap/Spaces 等） | 绑定硬件 | — | — | — | 不可移植 | 排除 |
| 固件提帧率 | 无固件入口 | — | — | — | 阻塞 | 不作为前提 |

---

## 6. 推荐路线与 Go/No-Go Gates

1. **Gate 0（1–2 天，现有 `mercury_probe` + 回放集）**
   - 修左右手/眼序；只亮帧状态机（只在亮帧推进、内部时间按 66.7 ms 缩放）；
     `medianBlur(3)+CLAHE(3.0,8×8)` 前端；
   - 在 `hand7`/`hand8`/`c3fix` + 新采套件 `docs/l3-capture-suite.md`（12 段：正常/edge-on/左手/动态/遮挡/双手）上量：检出率、
     21 点 3D 重复性（掌心 p95 0.30 mm / aim 0.175° 量级）、aim 抖动；
   - **通过线**：检出 ≥ MediaPipe 当前水平（100%）；若不过，确认差距来自域还是调度。
2. **Gate 1（3–5 天，微调）**
   - 用 `mercury_train` + 自动标注（MediaPipe / Orion / NVIDIA EgoHand-v1）+ 人工抽检，
     微调 DetNet（必要时 KeyNet）；
   - **通过线**：全回归集检出 ≥ MediaPipe、3D p95 ≤ MediaPipe 回归值、edge-on 明显优于 MediaPipe、
     左右手全对。
3. **Gate 2（1–2 周，端侧）**
   - Android arm64 ONNX Runtime（CPU 先跑通，再 QNN/GPU delegate），实测 p50 目标 ≤20 ms；
   - 并入 Monado_CV10 的 `t_ht_sync_mercury`（替换 Java 服务推理；虚拟 CF20 设备与映射层在 L3 阶段保留为兼容层、交互模型不动），
     保留 MediaPipe 回退开关；L3 之后的交互模型演进见 roadmap L3.5 节（双轨：虚拟 CF20 + `XR_EXT_hand_tracking`）。
4. **止损线**：Gate 1 两周内达不到 → L3 收益只剩延迟，退回「MediaPipe 瘦身（A）+ 自训（C/L4）」
   路线，不追加 Mercury 投入。

---

## 7. 证据与来源

本地：
- `~/hvrg/hand-pointer/docs/roadmap.md`（L3 节、L3 候选方向补充）
- `~/hvrg/hand-pointer/docs/cv10-hardware-notes.md`（相机/曝光/帧率/USB 带宽）
- `~/hvrg/hand-pointer/docs/hand-tracking-pipeline.md`（L0 管线、几何与质控）
- `~/hvrg/hand-pointer/docs/l1-wp3-monado-virtual-cf20.md`（15 Hz / 推理耗时 / gaze+pinch 结论）
- `~/hvrg/mercury-probe/PROBE-NOTES.md`（探针实测、4 处源码补丁、模型清单）
- `~/hvrg/mercury-probe/monado/src/xrt/tracking/hand/mercury/hg_model.cpp`（`joints_ml_to_xr[21]`、
  深度热图输出、DetNet/KeyNet 调用）、`hg_sync.cpp`（检测转跟踪、`num_frames_before_display`）

公开：
- Monado 手追文档：<https://monado.freedesktop.org/handtracking>
- Monado Mercury 模型/训练：FOSDEM 2027《Training a VR hand tracking model with Mercury》
  （<https://fosdem.org/2027/schedule/event/fosdem-2027-13148-training-a-vr-hand-tracking-model-with-mercury/>）
- TUM 2026《Fine-Tuning Hand Tracking Models for Cross-Device Generalization in Extended Reality》
  （<https://cvg.cit.tum.de/_media/members/mayom/students/aarushi-slides.pdf>）
- Leap-Jetson 社区移植（Mercury 模型 + stereo repair/follow 数据）：
  <https://www.scivora.io/articles/leap-jetson-original-leap-motion-controller-hand-tracking-on-nvidia-jetson-gpus-2026>
- MEgATrack（Han et al., ACM TOG 39(4), 2020，DOI 10.1145/3386569.3392452）；
  Meta OpenXR SDK 手追/扩展（仅 Quest）：
  <https://developers.meta.com/vr/documentation/native/native-openxr-sdk-sample/>
- Abundance Orion：<https://huggingface.co/abundancerobots/orion>
  （代码 Apache-2.0，权重 CC BY-NC-SA 4.0）

---

## 8. 对现有 roadmap / 口径的修正

1. Mercury 输出 **21 个关键点**（驱动 26 自由度运动学模型），不是「26 关节输出」；验收里的
   「输出 26 关节可映射到 L1 的 aim pose」改为「21 关键点 + 26 自由度骨架可映射到 L1 的 aim pose」。
2. L3 不是「换个算法库」：图像前端 + 帧调度 + **微调** 才是主体工程量；
   零样本探针数据（4/300）只说明域不匹配，不代表 Mercury 上限。
3. 「Meta Quest 算法」不是可用候选（闭源 + 硬件绑定），只作为方法学参考。
