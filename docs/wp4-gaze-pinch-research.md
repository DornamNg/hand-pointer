# WP4 前置调研：主流 XR 的 gaze + pinch 交互与对本项目的借鉴（2026-12-17 15:32–16:10）

> 目的：在动手 WP4（CF20 全功能动作映射与交互设计）之前，先看主流平台（Apple visionOS、Android XR、Meta Quest / Meta VR Glasses）在「凝视 + 捏合」范式下如何做交互，回答两个问题：
> ① 有哪些可直接借鉴到 CV10 + Monado 的优化点；
> ② 既然不再用全裸手模拟 CF20 的全部动作，CF20 的其余功能是否改用「稳定手势分类 + 自定义映射」（即 hand-pointer 手势光标的方式）来驱动。
>
> **结论摘要**：主流平台已收敛到同一套范式——**视线负责瞄准、捏合负责确认**，hover 只做高亮不触发动作，目标要大且可吸附，系统级动作走「掌心/手腕 + 捏合保持」或菜单，自定义手势要少、要稳定、要可发现。我们的 gaze（头显 IMU）+ pinch 与 Android XR AXRIF 的“头部瞄准”配置、Meta 的 Look and Pinch 同构；**CF20 剩余动作应使用我们的稳定手势分类 + 自定义映射**，但建议按「核心手势 / 快捷手势 / 菜单兜底」三层收敛，而不是把 18 项动作全塞进手势。

---

## 1. 主流平台做法

### 1.1 Apple visionOS / Apple Vision Pro

- **瞄准与确认分离**：注视目标时系统画 hover 高亮，拇指-食指互点 = 点击/选择（等价于点按 iPhone 或点击鼠标）；hover 只做反馈，不触发任何动作。
- **核心手势**：捏合点击；捏住拖移 = 移动/慢速滚动；捏住 + 手腕快速滑动 = 快速滚动；双手捏合 = 缩放/旋转。
- **系统入口放在手掌**：注视手掌 → 出现按钮（主屏幕视图）；翻转手掌 → 状态栏/控制中心；注视状态栏并捏合左右移动 = 调音量；捏住某项目 = 更多选项（Safari 链接预览等）。
- **舒适性**：做手势时手可放在腿上或桌上（头显朝下的相机可见）；间接输入（小动作放大），避免长时间举臂；直接触控仅用于近距离键盘/3D 物体。
- **UI 设计建议**：目标至少间隔 60 pt（边距 ≥16 pt）、尽量圆角；避免在注视目标附近出现动态/闪烁干扰；内容放在 ≥1 m 舒适距离；用系统标准组件。
- **自定义手势**：必须易解释、易执行、**不能与系统标准手势冲突**（否则用户会误触系统动作）；只有标准手势无法表达时才定义；需要教学。

### 1.2 Android XR（Google）

**系统手势（Google 支持页）**：

| 动作 | 手势 |
|---|---|
| 指向 | 用手/视线瞄准（AXRIF 支持“凝视 + 捏合”：眼睛瞄准 + 手选择；**可配置为头部瞄准代替眼睛瞄准**） |
| 选择 | 食指 + 拇指捏合 |
| 移动/滚动/平移 | 双指捏合并拖动 |
| 缩放 | 双手同时捏合、相互靠近/拉开 |
| 前往启动器 | 掌心朝向自己，食指 + 拇指捏合并保持，然后松开 |
| 圈定即搜（Circle to Search） | 掌心朝向自己，捏合并保持直到激活 |
| 返回 | 掌心朝向自己，捏合并保持，**向左移动**，松开 |
| 最近使用应用 | 掌心朝向自己，捏合并保持，**向右移动**，松开 |
| 主屏幕 | 掌心朝上，两指捏合（可配置左右手） |
| 手势导航菜单 | 随时可打开（返回 / 启动器 / 最近任务） |

- **AXRIF（Android XR Interaction Framework）**：支持多模态输入——XR 控制器（远处指向）、**凝视 + 捏合**（默认眼动，可换头部瞄准）、手刺（直接戳）、手部光线投射（手势远处指向）、鼠标；内置模态切换。
- **设计原则**：自定义手势要易学、易记、可重复执行且舒适——**不要要求大幅手部移动或频繁抬臂**；手势最好模拟真实动作；**与系统手势相似会造成冲突或误触发系统功能**；任何交互都要有视觉/音频反馈；手势导航菜单可兜底。

### 1.3 Meta Quest / Meta VR Glasses（Look and Pinch）

- **Look and Pinch（无控制器设备的默认输入）**：眼动负责瞄准、捏合负责确认；对 2D 面板应用由系统处理（应用只收到标准触摸事件），**hover 高亮由系统渲染、应用不接收 hover**；**不显示眼动光标**（光标与注视不重合会造成“追光标”的负面循环）。
- **眼动的容错手段**：滤波（抑制扫视/固视抖动）、**磁吸（snapping，把注视点吸到附近可交互元素）**、**角度尺寸**（48dp ≈ 3° 视角，目标 ≥48dp；Meta VR Glasses 同样要求命中目标 ≥48dp×48dp、窗口默认 800×500dp）。
- **Quest 手追手势**：指向 + 捏合 = 选择/打开；捏合拖动 = 上下左右滚动；**手掌举到与眼齐平 + 拇指食指捏合保持（直到 Oculus 按钮填满）= 通用菜单**；直接触控（Direct Touch）：单指点击/滚动、拇指食指抓窗移动；注视手掌 + 捏合 = 快速操作菜单。
- **手腕按钮（Quest v66 PTC）**：在左右手腕显示虚拟 Meta 按钮/设置按钮——掌心朝向自己短捏 = 开关菜单、长捏 = 回正、另一手短捏 = 设置；**目的是减少手追误触菜单**。
- **微手势（Interaction SDK）**：拇指滑动、手指点按等，用于在移动/滚动 UI 时降低重复动作的疲劳。
- **Meta 开发者建议**：主要操作尽量直接（捏合/抓取/触摸）；次要操作能简化/自动化就简化；**增大目标尺寸并扩大碰撞体到可见控件之外**；**为追踪丢失做准备（追丢时捏合会松开，要纳入设计）**；`捏合/抓取/触摸`之外的自定义手势必须做新手引导；在需要精度/触觉/更大追踪范围时控制器仍是更好选择；Interaction SDK 也允许**用头显姿态模拟眼动注视**（Quest 3 无眼动时测试用）。

### 1.4 横向对比

| 维度 | visionOS | Android XR | Meta Quest / Look and Pinch |
|---|---|---|---|
| 瞄准源 | 眼动 | 眼动（AXRIF 可换**头部瞄准**） | 眼动 / 头显姿态模拟 |
| 确认 | 拇指-食指互点 | 捏合 | 捏合 |
| 连续类 | 捏合拖移；捏合+手腕快滑；双手缩放旋转 | 捏合拖动；双手缩放 | 捏合拖动滚动；双手手势 |
| 系统动作 | 注视手掌/翻转手掌、状态栏 | 掌心朝向自己 + 捏合保持 + 左/右移；掌心朝上 + 捏合 | 掌心举到眼前 + 捏合保持（进度环）；手腕按钮 |
| 目标/容错 | 60pt 间距、16pt 边距、圆角 | 手势少而稳、不冲突 | 滤波 + 磁吸 + 角度尺寸 48dp≈3°；hover 只反馈；追丢释放捏合 |
| 可发现性 | 系统组件 + 手掌按钮 | 手势导航菜单兜底 | 进度环 + 手腕按钮 + 引导 |

## 2. 对本项目的启示

### 2.1 已经对齐（保持）

1. **aim = 视线、commit = 捏合**：我们 WP3 的 gaze（头显 1000 Hz IMU 在 `at_ns`）+ pinch = `select/trigger`，正是 Android XR AXRIF 的“头部瞄准”模式与 Meta Look and Pinch 的同构实现；不需要改回手部直接瞄准。
2. **hover 不触发动作**：`select` 上升沿才点击；视线移动只用于指示。
3. **追丢处理**：Meta 明确建议把“追丢时捏合自动松开”纳入设计；我们 450 ms 过期 + `select=false` 已符合。
4. **不显示眼动光标**：我们显示的是头瞄射线 + 圆环（可见且可控），与 Meta 的隐私/眼动理由不同，保留。

### 2.2 可借鉴并落到 Monado CV10（按性价比排序）

| 借鉴点 | 来源 | 现状 | 可落地的改法 |
|---|---|---|---|
| **hover 高亮 + 目标扩边/磁吸** | visionOS hover、Meta 滤波/磁吸/角度尺寸、Meta“扩大碰撞体” | 启动器只有射线 + 圆环，未见命中卡片的 hover 高亮/吸附（`pointerTarget` 只做矩形命中） | 启动器：命中目标提亮/放大或圆环变色；命中矩形外扩若干 mm/角度；可选“视线吸附到最近卡片中心/边缘” |
| **可选手腕微调** | visionOS “眼睛定位 + 手势精修”；AXRIF 多模态 | 手势直接做 aim 噪声大已弃用 | 在 gaze 方向上加**低增益、带死区、强平滑**的手腕相对偏移（默认关，或仅 hover 无目标/2D 小目标时启用） |
| **hold 进度环 / 状态反馈** | Quest 掌心捏合“按钮填满”、Circle to Search、visionOS dwell | 无保持类动作；WP4 若要手势保持触发，需要反馈 | 任何 hold 手势（0.4–0.5 s）配进度环或 HUD 提示；捏合成功给脉冲/高亮 |
| **掌面 / 手腕虚拟按钮** | visionOS 注视手掌出按钮；Quest v66 手腕按钮 | 无（Monado 运行时无法向任意 app 叠加系统 UI，只能在启动器/HUD 内做） | 作为后续备选：启动器内“掌心朝向相机 → 显示 Back/Home/Menu/音量小按钮 → 捏合选择”；**需先实测 MediaPipe 在 CV10 上对掌心朝向的识别稳定性** |
| **手势分层与冲突禁忌** | visionOS 自定义手势原则、Android XR foundations、Meta 引导要求 | hand-pointer 已有 7 类稳定手势 + 自定义映射经验，但 18 项全映射不适合 VR | 见 §3：收敛为 4–6 个高价值快捷手势 + 菜单兜底；0.4–0.5 s 稳定 + 静止 + 冷却 + 可关闭/可重映射 |
| **微手势（拇指滑动等）** | Quest Interaction SDK microgestures | 15 Hz + 规则分类器暂不支持 | 留到 L3 之后（更高帧率/精度再评估） |

### 2.3 CV10 的硬件/运行时约束（不能照搬的部分）

- **没有眼动追踪**：视线只能由头显姿态（1000 Hz IMU）近似，精度与省力程度不如眼动；因此**更依赖 snapping/大目标/目标间距**，不要设计需要精确瞄准小控件的 UI。
- **前置相机视野**：CV10 相机在眼镜前方，手必须放在眼镜前/侧前方可见范围内；**无法照搬“手放在腿上/桌上”**（visionOS/Quest 的相机朝下可见）。手势都要求前方小幅完成，避免大幅抬臂。
- **15 Hz 亮帧 + 50–90 ms 延迟 + 深度噪声**：只适合离散事件（捏合、稳定手势）与低频相对位移，不适合连续精细角量。
- **OpenXR 应用只认 controller action**：Monado 虚拟 CF20 是系统与既有应用（3D 启动器、Wolvic、`hello_xr`）之间的唯一接口；系统级菜单/掌面 HUD 只能在启动器内实现（或以后做系统 overlay），不能假设应用支持 hand tracking 扩展。

## 3. CF20 动作映射：从“全裸手完整模拟 CF20”改为“核心 gaze+pinch + 稳定手势快捷映射”

**回答：是。** 不再需要用手部姿态复刻 CF20 的全部连续输入后，CF20 的非指针动作（Back/Home/Menu/音量±/Grip/触控板）最适合用我们已有的「稳定手势分类 + 自定义映射」来驱动——与 hand-pointer 手势光标的做法一致，但分层收敛：

### Tier 1：核心层（固定、零学习成本）
- **gaze + 捏合** → `SIMPLE_SELECT_CLICK` + `HUAWEI_TRIGGER_CLICK/VALUE`（已有；`trigger value` 可从 0/1 扩为 gap 映射的模拟量，按需）。
- **捏合保持 + 手部相对移动** → `HUAWEI_TRACKPAD` XY / touch（滚动/拖动；相对位移而非绝对位置，速率限幅 + 死区）。
- **握拳保持** → Grip。

### Tier 2：快捷手势层（复用 `OUT_GESTURE_STABLE` 7 类规则分类 + hand-pointer 映射经验）
建议先做 4–6 个高价值动作，宁少勿多：
- `Closed_Fist`（握拳）→ Back
- `Open_Palm`（张开手掌保持）→ Home
- `Victory` / `Thumb_Up` → Menu（按实测二选一，避免与音量冲突）
- `Thumb_Up` / `Thumb_Down` → 音量 + / −
- 触发条件：**稳定保持 0.4–0.5 s + 手静止（低速度门限）+ 非捏合状态 + 0.6 s 冷却**；只在手持续可见时生效；可关闭、可重映射（沿用 hand-pointer 自定义映射配置思路）。
- 视觉反馈：触发作数打点（用于误触率统计）；启动器若能显示 HUD 则加识别提示/进度环。

### Tier 3：菜单层（兜底，不靠记更多手势）
- 掌面/手腕小按钮或径向菜单（启动器内或后续系统 overlay）：放不常用动作（Menu/音量/Home/Back 的扩展项），保持可发现性。

### 技术接入点（预估改动很小）
- `handpointer_jni` 已输出 `OUT_GESTURE_RAW = 11`、`OUT_GESTURE_STABLE = 12`（`GestureStabilizer`）；`Cv10HandTrackingService` 的 `Sample` 增带 `gestureStable`（以及可选手腕相对位移），`readAim`/新增 JNI 方法传给原生层。
- `cv10_hand.c`：手势 → 对应 `XRT_INPUT_HUAWEI_*` 输入（30 个输入槽位现成），加 hold/cooldown/静止门限状态机；`hand_update_inputs` 按 pinch/手势分别驱动 `timestamp`。
- 风险：15 Hz + 规则分类器在快速移手/捏合时可能误判；必须用“静止 + 保持 + 冷却 + 非捏合”门限压制；门禁要求**误触率可测**（日志统计每次手势触发的真/假阳性）。

## 4. WP4 建议实施顺序

1. **启动器反馈优化 + 顺测**：hover 高亮 / 命中区外扩（可选 snap）；`hello_xr` select 顺测（补 WP3 门禁表）。
2. **手势快捷映射**：暴露 `GESTURE_STABLE` + hold/cooldown 状态机 → 接 Back / Home / Menu / 音量±；实机在 3D 启动器与 Wolvic 验证并统计误触率。
3. **捏合拖动 → 触控板**：`TRACKPAD` XY/touch（滚动、拖动）。
4. **定稿与配置化**：按误触率定稿映射表，提供开关与自定义映射；再评估掌面小菜单/径向菜单是否值得做。

## 5. 参考链接

- Android XR 手势支持页：<https://support.google.com/android-xr/answer/16639048?hl=zh-Hans>
- Android XR 设计基础（手势原则、反馈、冲突）：<https://developer.android.com/design/ui/xr/guides/foundations>
- Android XR 交互框架 AXRIF（凝视+捏合、可配置头部瞄准、手部光线投射）：<https://developer.android.com/develop/xr/interaction-framework?hl=zh-cn>
- Meta Look and Pinch for 2D apps（hover 只反馈、滤波/磁吸/角度尺寸 48dp≈3°）：<https://developers.meta.com/horizon/documentation/android-apps/gaze-and-hands>
- Meta VR Glasses（Look and Pinch、目标 ≥48dp、窄 FOV）：<https://prod.developers.meta.com/vr/documentation/android-apps/whats-new-in-glasses>
- Apple Vision Pro 手势支持（点击、拖移、手腕滑动、注视手掌、翻转手掌、音量）：<https://support.apple.com/zh-cn/117741>
- Apple HIG Eyes（hover、60pt 间距/16pt 边距、圆角、内容距离）：<https://developer.apple.com/design/human-interface-guidelines/eyes>
- Apple WWDC23 Design for spatial input（hover/自定义手势不冲突）：<https://developer.apple.com/videos/play/wwdc2023/10073/>
- Apple WWDC24 Explore game input in visionOS（直接 vs 间接输入、舒适性）：<https://developer.apple.com/cn/videos/play/wwdc2024/10094>
- Meta Quest 手势帮助（指向+捏合、捏合拖动、掌心捏合保持=菜单）：<https://www.meta.com/zh-cn/help/quest/520403995790369/>
- Meta Quest Direct Touch（直接触控、注视手掌+捏合=快捷菜单）：<https://www.meta.com/zh-hk/help/quest/804044858396824/>
- Meta 纯手部交互设计建议（增大目标/碰撞体、追丢、新手引导、头显姿态模拟注视）：<https://news.nweon.com/143893>
- Meta Quest v66 虚拟手腕按钮（减少误触）：<https://www.vrarworld.cn/redianzhuizong/7353.html>
