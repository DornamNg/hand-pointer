# L3 Gate 0 结果：Mercury 探针修复与 hand7 / hand8 / c3fix 实测（2026-12-21）

> 关联：`docs/l3-mercury-eval.md` §6 Gate 0、`docs/roadmap.md` L3 节、`docs/l3-capture-suite.md`、
> `~/hvrg/mercury-probe/PROBE-NOTES.md`（2026-12-21 修正节）、`docs/report-3d-latency-2026-12-16.md`（指标口径）。
>
> **一句话**：Gate 0 的「探针修复 + 指标」已完成——之前「Mercury 零样本 0/600、增强 4/300、左右手判反、
> `--bright-only` 0 检出」的结论**全部作废**，根因是探针把行交错的 payload 当成两个平面切分（喂了错位重影图）。
> 修正后 `enhance + bright-only + 门限 0.7`：hand7 亮帧 **190/190（100%，预热 10 帧后）检出、判右手**；
> 加与 MediaPipe 同款 OneEuro 后掌心/wrist 重复性与 MediaPipe 持平，指尖/aim 抖动约 1.8×。
> 判定：**Gate 0 Go（有条件）**——进入 Gate 1 微调；12 段套件实拍仍待设备在线。

---

## 1. 修复与新增

| 项 | 内容 |
|---|---|
| **根因修复（`probe.cpp`）** | `hvrds` 615,680 B payload = 480 行 × 1280 B（每行 640 B 左目 + 640 B 右目）+ 1280 B 元数据。旧探针按 `payload[0:307200]` 左目、`payload[307200:614400]` 右目切分，等于把前 240 行交错行纵向压扁成「左目」、后 240 行成「右目」、后 240 行真实图像丢弃。改为逐行解交错（与 `core/src/stereo_unpacker.cpp`、`tools/hand_tracking/capture.py` 一致） |
| **`--jsonl <path>`** | 逐帧输出 26 关节 3D（左目系，米）、左右手标志、曝光、时间戳；供离线指标计算 |
| **`eval_gate0.py`** | 读 JSONL：亮帧检出率、左右手计数、3D 重复性（wrist / 掌心 / index tip 的 `|Δ|/√2` p50/p95；aim 相邻帧夹角 p50/p95/RMS√2），可选 `--oneeuro` 复现产品路径 `OneEuroFilter3`（min_cutoff 1.0 / beta 0.05 / d_cutoff 1.0）；口径同 `report-3d-latency-2026-12-16.md`（掌心 = 0.5·(wrist+middle_proximal)，aim = index_tip − wrist） |
| **文档** | `~/hvrg/mercury-probe/PROBE-NOTES.md` 加「2026-12-21 修正」节，旧实测节标作废 |

**旧结论作废对照**：原图 0/600、增强 4/300、左右手判反、`--bright-only` 时间戳跳变 0 检出——均为错图假象。
**修正后不需要改 `hg_sync` 帧调度**：`--bright-only` 直接可用。

## 2. 检出率与左右手

配置：`--enhance --bright-only`，检测门限默认 0.7（`hg_sync.cpp` 已从 0.3 改为 0.7，环境变量 `MERCURY_MIN_DETECTION_CONFIDENCE` 可覆盖），统计预热 10 个亮帧之后。Mac x86 CPU，单帧约 12.3 ms（含 `medianBlur(3)+CLAHE(3.0,8×8)`，hand7 200 帧 2.46 s）。

| 片段 | 亮帧 | 检出（预热后） | 左右手（Mercury） | MediaPipe 对照 | 备注 |
|---|---|---|---|---|---|
| **hand7** | 200 | **190/190（100%）** | 右手 190/190 ✓ | accepted 189/190 | 干净正面对照；wrist ≈ (0.18, −0.19, −0.13) m，掌心距左目 0.30–0.32 m，尺度合理 |
| **c3fix** | 40 | **30/30（100%）**（总 31） | 右手 31/31 ✓ | — | 距离 0.47 m |
| **hand8** | 232 | **220/222（99.1%）**（总 94.8%） | **左手 220/220 ✗** | both_rate 64.9%（素材问题：过曝/贴边/右目雾化） | DetNet 判反：输出骨架的 3D 手性（index_mcp / pinky_mcp / thumb_tip）与 hand7 同为正值（p50 +0.164，205/220 为正）→ 几何上是右手，是 DetNet 左右手通道错 |
| **live-20261214-112817** | 326 | 132/316（41.8%） | 右手 132/132 | 未跑 | 抽样画面多为剪影/无明显手（live 会话素材），低检出更像「手不在可检区域」，缺 MediaPipe 对照 |

**门限敏感性（hand7，enhance + bright-only）**：

| 门限 | 0.3 | 0.4 | 0.5 | 0.6 | 0.65 | **0.7** | **0.75** | 0.8 | 0.85 | 0.9 |
|---|---|---|---|---|---|---|---|---|---|---|
| 亮帧检出 | 126 | 180 | 181 | 181 | 181 | **190** | **190** | 182 | 155 | 135 |

- 右手通道置信度在 0.6–0.9 波动，**0.7–0.75 窗口很窄**；0.3 时左手虚假通道（0.30–0.33）偶发过门，
  触发 `stop_everything_if_hands_are_overlapping` 反复清锁（每次清锁还要再等 `num_frames_before_display=10` 帧）→ 掉到 63%。
- 原图（不增强）在 `th=0.3` 只有 157 帧「左手」低置信检出（0.3–0.5），`th≥0.5` 为 0 → 增强前端是必需项。

## 3. 3D 重复性与 aim 抖动（hand7）

| 指标（静止段） | MediaPipe 产品路径（OneEuro，189/190 accepted） | Mercury 原始输出 | Mercury + OneEuro（同参数） |
|---|---|---|---|
| 静止段对数（占比） | 73（39%） | 7（3.7%） | 96（50.8%） |
| 掌心中心 p50 / p95 | **0.15 / 0.30 mm** | 0.27 / 0.34 mm | **0.18 / 0.31 mm** |
| wrist p50 / p95 | 0.20 / 0.34 mm | 0.28 / 0.32 mm | 0.18 / 0.30 mm |
| index tip p50 / p95 | 0.41 / 1.01 mm | 1.27 / 2.41 mm | 0.80 / 1.80 mm |
| aim 夹角 p50 / p95 | 0.188° / 0.440° | 0.59° / 1.06° | 0.32° / 0.73° |
| aim 抖动 RMS/√2 | **0.175°** | 0.52° | 0.31°（1 m 处约 5.4 mm） |

全段（含动作，相邻检出对）：

| 指标（全段） | MediaPipe 产品路径 | Mercury 原始 | Mercury + OneEuro |
|---|---|---|---|
| aim 夹角 p50 / p95 | 0.296° / 2.926° | 1.59° / 4.27° | 0.48° / 1.96° |
| aim RMS/√2 | 0.854° | 1.67° | 0.66° |
| index tip p50 / p95 | 2.69 mm（全段） | 3.80 / 9.78 mm | 1.08 / 4.99 mm |

其他片段（Mercury 原始静止段 / +OneEuro）：hand8 掌心 0.135/0.322 → 0.135/0.328 mm、aim RMS√2 0.182° → 0.323°；
c3fix 掌心 0.245/0.319 → 0.202/0.321 mm、aim RMS√2 0.278° → 0.114°（c3fix 为捏合片段，样本少）。
hand8 更近（0.287 m）且右目更居中，静止段比 hand7 更稳；hand7 静态对只占 3.7% 说明其原始输出抖动更大。

**尺度**：Mercury 掌长（wrist→middle_proximal）hand7 104.1 mm / hand8 95.3 mm / c3fix 99.0 mm，
MediaPipe hand7 为 94.6 mm —— 关节定义/手大小模型有差异，Gate 1 微调时一并核对。

## 4. 关键发现与风险

1. **检出率达标**（hand7/c3fix 100%），但门限窗口窄（0.7–0.75）：DetNet 置信度未校准 → Gate 1 微调 DetNet 时
   用正确标注（含左右手）重训，或加几何手性覆盖。
2. **左右手不能只信 DetNet 类别**：hand8 判反；建议在输出层用 3D 手性（与 `HandPairer` 的 `chirality` 同公式）纠正/校验，
   掌面退化（捏合）时回退类别。c3fix 捏合时手性幅值塌到 −0.1 左右（公式本身在拇指靠近食指时趋 0），阈值要设下限。
3. **15 Hz 下 Mercury 内部平滑偏弱**：`enable_framerate_based_smoothing` 把 `smoothing_factor` 乘 `(1/60)/dt`，
   15 Hz 只有 60 Hz 的 0.25×。可选调参：关闭帧率缩放或按 15 Hz 归一，有望把 tip/aim 抖动拉回 MediaPipe 水平。
4. **手性/尺度/眼序**：眼序正确（右手 3D 位置合理、掌心距 0.30 m 与录制距离一致）；尺度 +10% 待 Gate 1 核对。
5. **`num_frames_before_display=10`**：清锁后要连续 10 帧才输出（15 Hz 下 0.67 s 黑窗）；Gate 1 后可按 15 Hz 评估是否下调。

## 5. Gate 0 判定与下一步

- **判定：Go（有条件）** → 进入 Gate 1。理由：检出与 MediaPipe 持平（干净片段 100%）、3D 重复性同滤波后掌心/wrist 持平、
  单帧 12.3 ms（Mac x86，含增强）远低于 66.7 ms 预算；条件是解决门限窗口与左右手判定，并补 12 段套件。
- **未完成的 Gate 0 项**：12 段采集套件实拍（设备离线，`adb devices` 为空；连上后先 `--push-only --su` →
  `tools/live_view.py` 短录 60 帧验证实时预览 → 按 `docs/l3-capture-suite.md` 录 12 段）→ 用同一 `eval_gate0.py` 出全套数字。
- **可选调参（Gate 0/1 之间）**：15 Hz 平滑系数；手性覆盖（探针默认门限已于 2026-12-21 改为 0.7）。

## 6. 复现命令

```bash
cd ~/hvrg/mercury-probe
cmake --build build --target mercury_probe

# hand7：增强 + 仅亮帧（默认门限 0.7），输出 JSONL 并出指标
./build/mercury_probe \
  ~/hvrg/captures/hand7.hvrds --enhance --bright-only --frames 600 --every 100000 \
  --jsonl /tmp/h7_mercury.jsonl
python3 eval_gate0.py /tmp/h7_mercury.jsonl --oneeuro --label "hand7 Mercury + OneEuro"

# 其他片段：hand8.hvrds / hand-pointer/captures/c3fix.hvrds / live-20261214-112817.hvrds 同理
```
