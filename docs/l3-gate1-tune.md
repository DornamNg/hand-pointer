# L3 Gate 1 微调离线实验：15 Hz 平滑系数与捏合 3D 间距/尺度（2026-12-23）

> 关联：`docs/l3-gate1-results.md`（Gate 1 评测，两项待修项）、`docs/session-2026-12-23.md`、
> `~/hvrg/captures/l3-20261221/gate1/`（12 段 Mercury JSONL 与 probe 日志，本次实验只读复用）。
> 脚本（`~/hvrg/mercury-probe/`）：`tune_gate1_smooth.py`（1€ 参数网格）、`tune_gate1_motion.py`（运动偏差）、
> `tune_gate1_aniso.py`（按轴/深度平滑）、`tune_gate1_pinch.py`（捏合规则网格）。
>
> **一句话**：两项待修都定位到同一个根因——**指尖深度（z）噪声**。① 02 远距离 aim 抖动 0.43° 主要是
> `INDEX_TIP − WRIST` 的 z 分量噪声（同一段 2D aim 只有 0.105°，3D 4×），全局压低 min_cutoff 能压到 0.2°
> 但运动偏差涨 1.8×；按轴把 z 单独压低（xy 1.0/0.05，z 0.10–0.15/0.05）可到组 A 0.13–0.23°、运动代价仅 1.18–1.24×。
> ② 说捏合漏检是 3D 拇指-食指间距被 |Δz| 撑大（02 真实捏合 g2=28.7 mm 与 MediaPipe 27.9 mm 一致，g3 却 63.6 mm，
> Δz 56 mm）；**改为同时满足「平面间距比 r2<0.48 且 3D 间距比 r3<0.58」**（保留 median3/回差/不应期）→ 组 A 捏合
> **12/12**（原 9/12），09/11/12 **0 误触**（原 0），10 2/2；无需改模型权重即可用后处理修复，但组 B（手背/侧向）仍 0。

---

## A. 15 Hz 平滑系数（OneEuro 参数扫描）

**口径**：对 12 段 Mercury JSONL 的 wrist / palm centre(0.5·(WRIST+MIDDLE_PROXIMAL)) / index tip 套产品同型
`OneEuroFilter3(min_cutoff, beta, d_cutoff=1.0)`（15 Hz 亮帧真实时间戳：设备帧号/45 fps，掉亮帧仍连续 1 个亮帧间隔）；
静止对 = |Δwrist|<0.5 mm 且 |Δpalm|<0.5 mm；aim = INDEX_TIP − WRIST；单次噪声 /√2、aim 抖动 RMS/√2。
基线 = (1.0, 0.05)（Gate 1 评测口径）。运动代价 = 移动帧（原始掌心速度 >100 mm/s）上 p95 |滤波−原始| 掌心位移
相对基线的倍数；另测 aim 在移动帧上 p95 偏差。

### A1. 全局 min_cutoff 扫描（组 A 静止段 aim RMS / 运动代价）

| min_cutoff | beta | 01 | 02 | 03 | 04 | 组A palm p95 max | 运动 err95 倍率 01/02/03/04/09/10（均值） | 移动帧 aim p95 01 / 09（°） |
|---|---|---|---|---|---|---|---|---|
| **1.0** | 0.05 | 0.275 | **0.431** | 0.241 | 0.174 | 0.339 | 1.00 ×6（1.00） | 6.9 / 16.5 |
| 0.5 | 0.05 | 0.162 | 0.335 | 0.176 | 0.190 | 0.330 | 1.39/1.56/1.26/1.32/1.18/1.31（1.34） | 10.0 / 21.2 |
| 0.3 | 0.05 | 0.122 | 0.286 | 0.164 | 0.146 | 0.325 | 1.73/2.03/1.44/1.53/1.30/1.46（1.58） | 12.7 / 24.7 |
| 0.25 | 0.05 | 0.103 | 0.258 | 0.181 | 0.174 | 0.332 | 1.84/2.19/1.50/1.59/1.35/1.50（1.66） | 13.4 / 25.6 |
| 0.2 | 0.05 | 0.123 | 0.217 | 0.183 | 0.164 | 0.339 | 1.96/2.37/1.56/1.67/1.41/1.57（1.76） | 14.1 / 26.7 |
| 0.15 | 0.05 | 0.104 | 0.200 | 0.166 | 0.139 | 0.331 | 2.11/2.56/1.62/1.75/1.48/1.60（1.85） | 14.8 / 28.9 |

- 要把 02 压回 ~0.20° 需要 min_cutoff ≈ 0.15（即 15 Hz 下等效系数约 0.15–0.2 档），但移动帧偏差 / 运动 aim p95 涨到 **1.85×**
  （01 6.9°→14.8°、09 16.5°→28.9°），**相当于明显增加跟手延迟**（0.15 Hz 对应 τ≈1.06 s；现 1 Hz τ≈0.16 s）→ 不建议单靠全局下调。
- 同步把 beta 从 0.05 提到 0.2–2.0：静止端几乎不改善（静止速度≈0，cutoff≈min_cutoff），运动代价略降（mc=0.2, β=2 时
  运动 err95 倍率均值 1.23–1.36×）但 02 仍 0.29° → 单参数调不出「静止 0.15–0.2° 且不拖运动」。
- 交叉相关测 aim 延迟：baseline 与各候选最佳对齐 lag 均 = 0 亮帧（噪声主导，分不出额外帧延迟）；延迟成本以移动帧偏差计更可靠。
- 与「15 Hz `enable_framerate_based_smoothing` 0.25×」的关系：产品内部滤波在 15 Hz 被乘 0.25×（等效更弱/更接近原始输出）。
  本表是**在光探针原始输出上**的离线等效实验；若把 15 Hz 系数按 60 Hz 设计归一（去掉 0.25×），等效相当于把
  内部平滑拉向表中 min_cutoff 0.25–0.5 行（组 A aim 0.10–0.34°），仍不能单独把 02 压到 0.2° 以下（除非 0.15 档 + 运动代价 1.85×）。

### A2. 根因：aim 抖动主要是 z（深度）分量

同一批静止对、同一静止判定，只换 aim 向量定义（单位 °，RMS/√2）：

| 片段 | 原始 3D | 原始 2D(x,y) | 原始 3D z×0.5 | 原始 3D z×0.25 | OE1.0 3D | **OE1.0 2D** | OE0.25 3D | OE0.25 2D |
|---|---|---|---|---|---|---|---|---|
| 01 | 0.520（n=7） | 0.103 | 0.283 | 0.168 | 0.275（n=46） | **0.134** | 0.086 | 0.044 |
| 02 | —（n=0） | — | — | — | **0.431**（n=16） | **0.105** | 0.265 | 0.044 |
| 03 | 0.175（n=1） | 0.091 | 0.118 | 0.098 | 0.241（n=30） | **0.121** | 0.136 | 0.088 |
| 04 | 0.455（n=5） | 0.151 | 0.265 | 0.186 | 0.174（n=69） | **0.100** | 0.101 | 0.056 |

- 去掉 z 分量后，**02 的 aim 抖动 0.431° → 0.105°（4×）**，01/03/04 也都降到 0.10–0.13°，与 MediaPipe 0.13–0.27° 同量级，
  且**不动任何平滑系数、零运动代价**。z 分量噪声在 52 cm（02）与低光（03）被深度估计放大（与 §B 的 |Δz| 同一来源）。

### A3. 按轴平滑（xy 保持 1.0/0.05，仅 z 降截止）

| mc_xy / beta | mc_z | 01 | 02 | 03 | 04 | 运动 err95 倍率 均值/最大 | 01 移动帧 aim p95（°） |
|---|---|---|---|---|---|---|---|
| 1.0 / 0.05 | 1.0（基线） | 0.275 | 0.431 | 0.241 | 0.174 | 1.00 / 1.00 | 6.9 |
| 1.0 / 0.05 | 0.35 | 0.197 | 0.334 | 0.169 | 0.137 | 1.08 / 1.21 | 10.1 |
| 1.0 / 0.05 | 0.20 | 0.190 | 0.262 | 0.172 | 0.149 | 1.15 / 1.38 | 12.1 |
| **1.0 / 0.05** | **0.15** | **0.194** | **0.229** | **0.162** | **0.140** | **1.18 / 1.48** | 12.9 |
| 1.0 / 0.05 | 0.10 | 0.190 | 0.218 | 0.149 | 0.130 | 1.24 / 1.68 | 13.7 |
| 0.5 / 0.05 | 0.15 | 0.120 | 0.223 | 0.159 | 0.153 | 1.45 / 1.84 | 14.2 |

- 只压 z 平滑即可把 02 拉到 0.22–0.26°（组 A 最大 0.26），代价远小于全局压 min_cutoff（1.18× vs 1.85×）；
  若再加 xy 0.5 可到 0.22° 但代价 1.45×。**仍达不到 0.15–0.2° 的根因在深度噪声本身**。

### A4. 建议（待你确认后再改 `Monado_CV10` / Mercury 配置）

1. **先归一 15 Hz 平滑系数**（去掉 `enable_framerate_based_smoothing` 的 0.25×，或按 60 Hz 设计对齐到 15 Hz）；
   按上表，等效落到 min_cutoff≈0.5–1.0 之间是温和档（静止 aim 0.16–0.28°，运动代价 ≤1.34×）。
2. **按轴平滑**：对 z（深度）用更低截止（如 0.15–0.2 Hz），xy 保持 1.0/0.05；或对 aim 的 z 分量单独平滑。
   离线可达组 A 0.14–0.23°、运动 err95 1.18–1.24×。
3. **根因在模型**：z 噪声同时导致 aim 抖动与捏合 3D 间距虚高（§B），Gate 1 微调（DetNet/KeyNet）应加入
   指尖深度一致性 / 2.5D 监督或用更多 15 Hz 亮帧训练数据；仅靠输出滤波只能到 ~0.2° 档且牺牲跟手。
4. 若产品可接受「指针方向由 2D 像面 + 单独深度」重新定义，2D aim 抖动天然 0.10–0.13°，可作 Gate 2 交互层备选。

---

## B. 捏合 3D 间距与尺度（离线后处理标定）

**事实**（12 段，Mercury 26 关节：WRIST=1、THUMB_TIP=5、INDEX_TIP=10、MIDDLE_PROXIMAL=12）：
- 捏合时 `g3 = |thumb_tip − index_tip|`（3D）被**拇指尖与食指尖的深度差 |Δz|** 撑大；`g2 =` 同两点的像面 (x,y) 距离。

| 片段/捏合 | g3 最小（mm） | g2 最小（mm） | Δz（mm） | MediaPipe gap 最小（mm） | palm_len（mm） |
|---|---|---|---|---|---|
| 01 三次 | 25.2 / 35.4 / 35.1 | 25.0 / 33.5 / 31.7 | 2.4 / 10.5 / 15.1 | 25.3 | 102.0 |
| **02 第一次** | **63.6** | **28.7** | **56.7** | 27.9 | 112.8 |
| **02 第二次** | **57.3** | **30.0** | **48.8** | 27.9 | 112.7 |
| 02 第三次 | 39.1 | 22.2 | 32.2 | — | 112.7 |
| **03 第一次** | **41.1** | 40.9 | 1.9 | 24.2（MediaPipe 25.3） | 95.1 |
| 03 第二/三次 | 43.0 / 39.8 | 42.4 / 37.9 | 6.7 / 7.9 | 24.2 | 95.0 |
| 04 三次 | 24.9 / 28.1 / 26.6 | 24.5 / 25.6 / 24.7 | 4.7 / 11.8 / 9.9 | 23.9 | 107.4 |
| 10 两次 | 18.2 / 17.3 | 3.4 / 14.8 | 3.9 / 5.3 | 16.9 | 98.6 |

- **02 的两次「漏检」是深度差假象**：像面间距 28.7/30.0 mm 与 MediaPipe 27.9 mm 完全一致，但 Δz=49–57 mm 把 g3 撑到 57–64 mm。
- 03 第一次是浅捏合（g3/g2 40.9 mm），只差 1 帧（b105）未被 median3 保留。
- 反向约束（不该触发）：11 并指段 b96–107 g2/p3 0.51–0.54、g3/p3 0.51–0.56（g2 52 mm）；11 遮挡段 b137–145 g2/p3 0.43–0.46
  但 g3/p3 0.59–0.62（Δz 37–42 mm）；12 双掌重叠 b84–87 g2/p3 0.46–0.51、g3/p3 0.80–0.87（Δz 63–71 mm）；09 快挥 g2/p3 ≥0.545。

### B1. 候选规则网格（state machine 同 probe 默认：median_window=3、enter/release 回差 0.10、release_confirm_frames=2、refractory_frames=6）

脚本 `tune_gate1_pinch.py` 全网格扫描；真值 = 套件脚本（01–04 各 3 次、10 2 次、09/11/12 0 次；组 B 05–08 各 3 次仅参考）：

| 规则 | 组 A 全中 | 09/11/12 误触 | 10 | 组 B | 备注 |
|---|---|---|---|---|---|
| 基线 r3<0.48（Gate 1 现状） | 3/4（01 3、02 1、03 2、04 3） | 0 | 2 ✓ | 0/4 | 02 漏 2、03 漏 1 |
| 单指标 r2<0.48 | **4/4**（02 3、03 3） | **1（11）** | 2 ✓ | 1/4 | 11 遮挡段 r2 0.448–0.463 持续 → 误触 |
| r3 截尾 Δz≤15 mm, enter 0.50 | 4/4 | 1（11） | 2 ✓ | 1/4 | 同上 |
| **r2<0.48 且 r3<0.58（组合）** | **4/4（3/3/3/3）** | **0** | **2/2** | 0/4 | **推荐** |
| 组合 r2<0.49 且 r3<0.585 | 4/4 | 0 | 2 | 0/4 | 同档 |
| 组合 r2<0.48 且 r3<0.59 | 4/4 | 1（11，b138–145） | 2 | 0/4 | 临界 |
| 组合 r2<0.46 且 r3<0.58 | 3/4（03 2） | 0 | 2 | 0/4 | 03 余量不足 |

- **组合规则**：`r2 = g2 / palm3 < 0.48` **且** `r3 = g3 / palm3 < 0.58` 才进入 pinch；release 条件改为 `r2 > 0.58` 或 `r3 > 0.68` 持续 2 帧再确认释放；
  必须保留 median3（去掉 median 则 12 在 b63 单帧误触 1 次）；对 r2 门限 0.48–0.49、r3 门限 0.57–0.585、回差 0.08–0.12 均稳健。
- 物理含义：r2 检查「像面上是否真合拢」，r3 检查「3D 是否合拢」，两者同时满足才判捏合 → 深度噪声（Δz 大）不再造成漏检，
  同时把「像面接近但 3D 不合拢」的遮挡/重叠（11、12）挡掉。
- 组 B（05–08 手背/侧向）Mercury 仍 0/3（g2 45–64 mm、Δz 28–37 mm）：手背时拇指被手背遮住，KeyNet 返回的拇指尖位置本身不对；
  这是模型层问题（Gate 1 微调 DetNet/KeyNet），后处理无法修；组 B 按套件只记基线、不设门槛。

### B2. 掌长尺度（palm_len = WRIST→MIDDLE_PROXIMAL）

| # | 01 | 02 | 03 | 04 | 05 | 06 | 08 | 09 | 10 | 11 |
|---|---|---|---|---|---|---|---|---|---|---|
| Mercury（mm） | 102.0 | **112.8** | 95.1 | 107.4 | 107.8 | 107.4 | 101.1 | 101.5 | 98.6 | 103.5 |
| MediaPipe（mm） | 91.8 | 89.6 | 83.8 | 92.1 | 84.5 | 84.1 | 88.3 | 93.3 | 89.0 | 81.7 |
| 偏差 | +11% | **+26%** | +13% | +17% | +28% | +28% | +15% | +9% | +11% | +27% |

- 偏差 +9–28%，与距离/姿态均相关但不单调（03 在 42.6 cm 为 95.1、04 在 35 cm 为 107.4、07 侧向仅 88.7）→ **不能只靠距离归一**；
  建议 Gate 1 微调时把掌长/深度尺度作为校准项（或按每只手已知掌长在标定时归一），后处理阶段暂不动 palm_len（组合规则已用比值，误差被部分抵消）。

---

## C. 结论与建议下一步

1. **后处理可立即收下（不用改权重）**：
   - pinch 规则：**r2<0.48 且 r3<0.58**（median3 + 回差 0.10 / release 确认 2 帧 / 不应期 6 帧）→ 组 A 捏合 12/12、09/11/12 零误触、10 2/2；
   - aim：**按轴平滑 z（0.15–0.2 Hz）**或归一 15 Hz 的 0.25× 系数，组 A aim 可到 0.14–0.26°（02 由 0.43° 到 0.22–0.26°）；
     2D aim 本身 0.10–0.13°（供 Gate 2 交互层备选）。
2. **需要你确认后才动 `Monado_CV10`**（按你的要求今天先不改）：`enable_framerate_based_smoothing` 归一/系数、z 轴单独平滑、pinch 规则两比值;
   以及是否把 `num_frames_before_display` 下调评估一起做。
3. **Gate 1 模型微调清单（需另采训练数据）**：指尖深度一致性（修 Δz 大 → aim 抖 + 捏合 3D 虚高）、组 B 手背拇指尖、掌长尺度；
   训练数据另采（换日期/光照/手型/背景），套件永远只作测试集。
4. 本实验脚本与输出：`~/hvrg/mercury-probe/tune_gate1_*.py`（读 `~/hvrg/captures/l3-20261221/gate1/`）。

---

## D. 落地记录（2026-12-23 晚）

按「先落地双比值规则 + z 轴滤波」实施，改动全部在 `hand-pointer`（`Monado_CV10` 按此前约定未动）：

1. **双比值捏合门（`core/include/hand_pointer/pinch_state_machine.h` / `core/src/pinch_state_machine.cpp`）**
   - 默认 `use_dual_ratio_gate = true`：`image-plane gap/palm < enter_ratio` 且 `3D gap/palm < enter_ratio_3d` 才按下；
     释放取两者之比「或」（任一超过 release 阈值），保留 median3、回差 0.10、release 确认 2 帧、不应期 6 帧、绝对毫米回退（palm 不可用时）。
   - **阈值换算**：Gate 1 的 0.48/0.58 是按 Mercury 的 `wrist→middle-MCP` 掌长标定的；`hand-pointer` 的 `palm_length_m`
     是 `wrist→index-MCP`（MediaPipe landmark 0→5），在 12 段数据上比前者长 3.4%（实测 1.034×），所以默认阈值按比例收紧为
     **0.465/0.565（像面）**、**0.56/0.66（3D）**。在 12 段上用该掌长的可行域：像面 enter 0.446–0.491、3D enter 0.546–0.569。
   - 旧行为可回退：`use_dual_ratio_gate = false`（probe 参数 `--single-ratio-gate`）；新增 probe 参数 `--enter-ratio-3d=`、`--release-ratio-3d=`。
   - **验证**：用真实 C++ `PinchStateMachine` 回放 `gate1/*.jsonl`（生产式：所有亮帧含缺失帧、真实时间戳、真实掌宽/食指伸展门、`palm_length_m` 用 wrist→index-MCP）：
     01/02/03/04 = 3/3/3/3 次按下；10 = 2/2；09/11/12 = 0；05–08 = 0（组 B 模型层限制，按套件不设门槛）。

2. **z 轴独立平滑（`core/include/hand_pointer/one_euro_filter.h` / `core/src/one_euro_filter.cpp`）**
   - `OneEuroFilterConfig` 新增 `depth_min_cutoff_hz`（默认 0.15 Hz），x/y 仍用 `min_cutoff_hz`（默认 1.0 Hz）、`beta = 0.05`、
     导数截止 1.0 Hz；app JNI（`handpointer_jni.cpp`）与 probe replay 默认构造的 `OneEuroFilter3` 自动生效。
   - 单元测试：同一步阶下 z 位移 < x 位移；把 z 截止设为与 x/y 相同则响应对称。

3. **测试**：`cmake --build /tmp/hp-build && ctest` → 19/19 通过；新增双比值 3 个用例（深度差导致 3D 间距虚高的真实捏合、遮挡段
   像面近但 3D 不合拢必须拒绝、释放的「或」条件）与 z 轴平滑用例。

### D.1 落地后的 MediaPipe 路径离线预检（2026-12-23 19:30）

- 已重编 arm64 `hand-pointer-probe`（`~/hvrg/build/hand-pointer-android`，含双比值门 + z 轴滤波）。
- 手机当前 adb 不在线（`adb devices` 空、`192.168.3.4:5555` 超时），**设备侧 12 段 MediaPipe 回放尚未跑**。
- 用既有 probe 日志（旧滤波输出，xy 不受 z 轴参数影响）喂真实 C++ `PinchStateMachine` 做离线预检：
  旧规则（`--single-ratio-gate`）逐段精确复现文档基线（01–06=3、07=2、08=1、09=0、10=2、11=1、12=4）；
  新双比值规则：01–07 与 09/10/11 次数不变，**08 1→2**（更接近脚本 3 次），**12 4→9**（两臂重叠段
  r2 0.39–0.46、r3 0.50–0.56 的帧被 0.56 的 3D 门放进来；D 组可选、MediaPipe 原本已误触 4 次）。
- 结论：双比值门阈值是按 Mercury 分布标定的，直接用于 MediaPipe 会增加重叠/遮挡误触；
  MediaPipe 生产路径（JNI app）要么保持单 3D 比值门，要么用真机回放重新标定其双比值阈值，后再切换。

### D.2 真机验证（2026-12-23 20:25，手机 192.168.1.103）

- 手机用 192.168.1.103 连上后已推送新 `hand-pointer-probe`（md5 `2b7c3b7d…`），MediaPipe 后端 `hvr_mediapipe_hand_backend.so`
  以 gzip 压缩传回并解压校验（md5 `13e1ab74…`，与本地一致）。
- 但这条链路带宽只有 ~13–35 KB/s（2 MB adb push 耗时 61 s；7.2 MB gz 耗时 543 s），L3 的 `.hvrds` 每段 369 MB
  （gzip 后仍 ~130 MB）不可传输：12 段真机回放**没法在这条链路下做**，需要 USB 或同局域网重连。
- 先用手机上现成的 `hand7.hvrds` / `hand8.hvrds` 做了新旧二进制真机 A/B（同一后端、同一命令）：
  - hand7：旧/新 `processed=190 accepted=189 both_rate=0.9947 ray_gap_median_mm=2.826 presses=3 releases=2` 完全一致；
    逐帧比对 x/y 完全相同、z 不同（确认 z 轴滤波在设备端生效），按下帧 137/175/199 → 135/177/199。
  - hand8：旧/新 `both_rate=0.6486 ray_gap=2.901 presses=2 releases=1` 完全一致（反向对照，无重叠手场景）。
- 结论：新二进制在设备端可运行，无重叠手场景下 MediaPipe 输出指标/点击次数不变；L3 套件（尤其 12 双手重叠）的
  真机确认仍需等快链路。

### D.3 落地后续：MediaPipe JNI 保持单门 + Monado_CV10 移植（2026-12-23 晚）

**1) MediaPipe 生产路径加保护（`hand-pointer`）**
- `android/handpointer-app/native/handpointer_jni.cpp`：JNI 的 `Pipeline::pinch` 显式用
  `use_dual_ratio_gate = false`（MediaPipe 保持 2026-12-23 前的单 3D 比值门 0.48/0.58）。
  原因见 D.1：双比值阈值按 Mercury 深度噪声标定，直接用在 MediaPipe 上会把 12 双手重叠误触从 4 次放大到 9 次。
- 重新编译 `libhandpointer_jni.so`（md5 `b17e68e8…`，含 z 轴滤波默认 0.15 Hz），并同步到
  `Monado_CV10/src/xrt/targets/openxr_android/src/main/jniLibs/arm64-v8a/libhandpointer_jni.so`。
  `ctest` 19/19 通过。

**2) Monado_CV10 移植（Mercury 路径）**
- **z 轴后置滤波**：`src/xrt/tracking/hand/mercury/hg_depth_filter.hpp`（`DepthOneEuroFilter`，与
  `hand_pointer::OneEuroFilter3` 的 z 轴逐位一致，对比测试 maxdiff = 0）；`hg_sync.cpp` 在
  `u_hand_joints_apply_joint_width` 之后对 26 个关节的 `position.z` 逐个滤波（x/y 不动），手丢失时 reset。
  新增 env：`MERCURY_DEPTH_SMOOTHING`（默认 1）、`MERCURY_DEPTH_MIN_CUTOFF`（默认 0.15 Hz，u_var 可调）。
- **双比值捏合门**：`src/xrt/tracking/hand/mercury/hg_pinch.hpp`（`PinchGate`，因果 median3、latch/armed、
  release 确认 2 帧、不应期 6 帧、缺失帧 coasting + 450 ms 强制释放、手指未伸直/掌长不可用回退 45/55 mm；
  掌长取 `wrist → middle proximal`，门限 0.48/0.58 按、0.58/0.68 放）。接入 `ht_ctrl_emu.cpp`
  `cemu_device_update_inputs`（每个新 hand 时间戳喂一次，替换 2 cm/4 cm 绝对阈值 `decide()`；
  `CEMU_LEGACY_PINCH=1` 可回退旧逻辑做 A/B）；`drv_cemu` 链接 `tracking-includes`。
- **A/B 旋钮**（默认保持现值，待真机）：`MERCURY_FRAMERATE_SMOOTHING`（默认 0，置 1 即启用 15 Hz 系数
  归一 0.25×）与 `MERCURY_NUM_FRAMES_BEFORE_DISPLAY`（默认 10；A/B 可设 4–6）。
- **验证**：`hg_pinch.hpp` 回放 `gate1/*.jsonl` 12 段（`~/hvrg/mercury-probe/hg_pinch_dump.py` +
  `hg_pinch_test.cpp`）：01–04 = 3/3/3/3，10 = 2/2，09/11/12 = 0，05–08 = 0（组 B 模型层限制）。
  编译：Android arm64 `drv_cemu`（含 `hg_pinch.hpp`/`ht_ctrl_emu.cpp`）通过；宿主侧 `t_ht_mercury`
  （含 `hg_depth_filter.hpp`/`hg_sync.cpp`，macOS 下仅临时把 `u_var_add_u64(size_t*)` 换成 i64 绕过
  macOS 的 `size_t != uint64_t` 类型差）通过。
- **待办**：真机 A/B（Mercury 端到端画面/延迟、`MERCURY_FRAMERATE_SMOOTHING=1`、
  `MERCURY_NUM_FRAMES_BEFORE_DISPLAY=5`、`CEMU_LEGACY_PINCH=1`）；整包 Monado APK 重编与上机。

### D.4 Monado_CV10 arm64 debug APK 重编（2026-12-24 17:13）

- 命令（`~/hvrg/Monado_CV10`，需把 conda env 的 `glslangValidator` 放进 PATH，否则 CMake 在 `cmake/SPIR-V.cmake` 报
  `glslangValidator required` 失败）：
  `PATH="$HOME/hvrg/mercury-probe/env2/bin:$PATH" JAVA_HOME=$HOME/hvrg/jdk17/Contents/Home ANDROID_HOME=$HOME/Library/Android/sdk ./gradlew "-Pcv10Abi=arm64-v8a" :src:xrt:targets:openxr_android:assembleOutOfProcessDebug`
- 产物：`src/xrt/targets/openxr_android/build/outputs/apk/outOfProcess/debug/openxr_android-outOfProcess-debug.apk`
  （53,922,015 B，md5 `a73aafdd93e069e5de8dd8734e397954`，sha256 `3ad203add15ba5a95fc98b444fbf3c21326d228f8943b4b2aa2b41e3213e5316`）。
- 包内 `arm64-v8a/libhandpointer_jni.so` md5 = `b17e68e8d7d52152e7adab5c03510af7`（= 新 JNI，MediaPipe 单 3D 捏合门 + z 滤波
  `depth_min_cutoff_hz=0.15`），与 `jniLibs` 同步一致。注意：Android 端当前手追服务走 MediaPipe JNI；Mercury 路径（`hg_sync.cpp`
  的 z 后置滤波与 `ht_ctrl_emu.cpp` 的双比值门）要等 Gate 2 把 Mercury 接进 Android 才在端上生效。
- 未安装上机（真机 A/B 仍等快链路/USB）；APK 未签名 debug 产物。

## E. 15 Hz 补帧/帧生成可行性评估（2026-12-25 00:05，结论：不做）

**问题**：能否像 DLSS-FG / FSR FG 那样在 15 Hz 亮帧之间生成中间帧（补到 30/45 Hz）再送 tracker，绕过 15 Hz 采样上限？判断：**不能解决根因，实时链路不采用；状态空间的「补帧」已落地，像素空间帧生成不做。**

1. **帧生成不产生新信息**：DLSS-FG / FSR-FG 是渲染管线内部的显示平滑技术，依赖引擎运动矢量/深度/HUD mask，在两帧已渲染画面之间插一张「看起来顺滑」的图，提高观感流畅而非采样率、不降延迟，伪影是明示可接受的代价。相机链路没有运动矢量/深度，只剩光流/RIFE 类插值；手指快速自遮挡、交叉、非刚体形变处必然鬼影/断指，landmarker 会把合成纹理当真关节，跟踪误差反而更大。
2. **实时插值来不及，外推没有信息量**：插值必须拿未来帧（t=33 ms 的中间帧至少等 66 ms 后的下一张亮帧，平白 +66 ms 延迟）；单帧外推无新增观测，本质是预测——直接在关节/姿态域做恒速/恒加速外推 <0.1 ms、无伪影，无需先生成图再跑 42–52 ms 推理。
3. **暗帧无信号**：暗帧曝光 121 µs 基本全黑（固件「1 亮 2 暗」给手柄 IR A-frame），45 fps 流里有效帧只有 15 张；补到 45 Hz 等于 2/3 的帧凭空生成。
4. **算力预算不够**：有手单帧推理 p50 42–52 ms，已占 66.7 ms 帧预算 50–80%；30 Hz 输出意味着 33 ms 内跑完「生成 + 检测」，Adreno 740 上必然丢帧或延迟劣化。

**替代路径（做/继续做）**：
- 状态域补帧：`CursorOverlay` 15 Hz→VSync 外推+平滑（session-2026-12-16 §18.1 已做，用户反馈「光标平滑了很多」）；Mercury 侧 `MERCURY_FRAMERATE_SMOOTHING` / `MERCURY_NUM_FRAMES_BEFORE_DISPLAY` A/B 旋钮。
- 关节/腕部 α-β 或恒速预测，按渲染时刻外推；捏合等离散状态不外推，保持滞回/确认。
- 压单帧推理耗时（ROI、跳过 palm detect），缩短预测时域，外推误差自然减小。
- 待办：在 `tune_gate1_motion.py` 回放上补「姿态外推 vs 当前 OneEuro」的 jitter/lag 量化曲线。

**边界**：离线数据增强可做帧插值/超分，但不进实时链路。
