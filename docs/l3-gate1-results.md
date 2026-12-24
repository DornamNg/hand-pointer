# L3 Gate 1 评测结果：12 段采集套件上 Mercury vs MediaPipe（2026-12-23）

> 关联：`docs/l3-capture-suite.md` §7（Gate 1 通过线）、`docs/l3-gate0-results.md`（Gate 0 与指标口径）、
> `docs/session-2026-12-23.md`、`~/hvrg/captures/l3-20261221/MANIFEST.md`（12 段套件与 sha256）、
> `~/hvrg/mercury-probe/eval_gate1.py`（本报告复现脚本）。
>
> **一句话**：在 12 段只读测试集上，**检出/手性/edge-on/3D 重复性四项达标**（组 A 预热后全部 100% ≥ MediaPipe；
> 07/08 侧向 99.5%/98.4% vs MediaPipe 31.6%/44.5%；左右手 12/12 全对；组 A 静止段掌心 p95 0.31–0.34 mm 与
> MediaPipe 0.29–0.34 mm 持平）；**两项不达标**：① 组 A 捏合检出 9/12（02 远距离漏 2 次、03 浅捏合漏 1 次，
> 3D 拇指-食指间距偏松 40–64 mm）；② 02（52 cm 远距离）aim 抖动 RMS 0.43° vs MediaPipe 0.13°（约 3×）。
> 误触没有新增（09/11/12 Mercury 均 0 次，MediaPipe 在 11/12 有 1/4 次误触）。
> **判定：Gate 1 有条件通过**——检出/手性/edge-on/重复性过线，捏合 3D 尺度与远距离 aim 平滑进微调清单。

---

## 1. 口径与数据来源

- **测试集**：`~/hvrg/captures/l3-20261221/` 12 段定稿（01–12，含 D 组 12；冻结后只读）。
- **Mercury**：`./build/mercury_probe <clip.hvrds> --enhance --bright-only --every 100000 --jsonl <out>`
  （默认检测门限 0.7；`medianBlur(3)+CLAHE(3.0,8×8)`；26 关节 XRT 序：WRIST=1、THUMB_TIP=5、INDEX_TIP=10、MIDDLE_PROXIMAL=12）。
  预热前 10 个亮帧不统计（同套件规则）。2026-12-23 全部 12 段重跑（`/tmp/g1/<clip>.jsonl`）。
- **MediaPipe**：设备侧 `hand-pointer-probe backend-smoke … --replay`（C++ 产品路径，含变体自检；输出 `both_rate`、
  `ray_gap_median_mm`、`presses/releases`、`side_conflicts`、每帧 wrist/palmc/index/aim）。12 段全部有 probe 日志
  （07 于 2026-12-23 17:05 补跑：`/tmp/g1/l3_07.probe.txt`，processed=190 accepted=60 both_rate=31.6% ray_gap 2.64 mm
  presses 2/releases 2 side_conflicts 4 side3d_left 15，自检 L/R 均 undetermined → mode both/both）。
- **重复性口径**（同 `eval_gate0.py`）：掌心 = 0.5·(WRIST + MIDDLE_PROXIMAL)；aim = INDEX_TIP − WRIST；
  每对噪声 = |Δ|/√2；静止对 = |Δwrist| < 0.5 mm 且 |Δpalm| < 0.5 mm；aim 抖动 = 相邻帧 aim 夹角 RMS/√2。
  同时给出原始输出与同参数 OneEuro（min_cutoff 1.0 / beta 0.05 / d_cutoff 1.0）两套数字；MediaPipe 的 probe 输出
  未加产品侧 OneEuro，故本表对 MediaPipe 也套同一 OneEuro 以便对照（15 Hz 合成时间戳）。
- **捏合事件**：Mercury 用 3D 拇指尖-食指尖间距 / 掌长（palm_len = WRIST→MIDDLE_PROXIMAL）过门，
  状态机镜像 probe 默认参数（median_window=3、enter_ratio=0.48、release_ratio=0.58、release_confirm_frames=2、refractory_frames=6）。
  MediaPipe 用 probe 自带 `presses/releases`。

## 2. 检出率与左右手（Gate 1 通过线 1/2/3）

| # | 组 | 片段 | 亮帧 | Mercury 检出（预热后） | MediaPipe both_rate | 差值 | Mercury L/R/both | 手性 |
|---|---|---|---|---|---|---|---|---|
| 01 | A | front_clean_35 | 200 | **190/190（100%）** | 100.0%（190/190） | 0 | R=191 | ✓ 右手 |
| 02 | A | front_far_50 | 201 | **191/191（100%）** | 100.0%（191/191） | 0 | R=192 | ✓ 右手 |
| 03 | A | front_lowlight（21175） | 201 | **191/191（100%）** | 100.0%（191/191） | 0 | R=192 | ✓ 右手 |
| 04 | A | front_backlit | 200 | **190/190（100%）** | 96.8%（184/190） | +3.2 pt | R=190 | ✓ 右手 |
| 05 | B | back_of_hand_35 | 200 | **190/190（100%）** | 100.0%（190/190） | 0 | R=191 | ✓ 右手 |
| 06 | B | back_of_hand_50 | 199 | **189/189（100%）** | 100.0%（189/189） | 0 | R=190 | ✓ 右手 |
| 07 | B | side_45_left | 200 | **189/190（99.5%）** | 31.6%（60/190） | **+67.9 pt** | R=189 | ✓ 右手 |
| 08 | B | side_45_right | 201 | **188/191（98.4%）** | 44.5%（85/191） | **+53.9 pt** | R=188 | ✓ 右手 |
| 09 | C | fast_motion | 200 | 160/190（84.2%） | 89.5%（170/190） | −5.3 pt | R=161 | ✓ 右手 |
| 10 | C | left_hand | 200 | **190/190（100%）** | 100.0%（190/190） | 0 | **L=191, R=0** | ✓ **左手全对** |
| 11 | C | partial_occlusion | 201 | 177/191（92.7%） | 45.0%（86/191） | +47.7 pt | R=177（+L=29 遮挡手 b138–166） | ✓ 右手 |
| 12 | D | two_hands | 200 | 178/190（93.7%） | 100.0%（190/190） | −6.3 pt | **L=179 R=179 both=179** | ✓ 双手 |

- 说明：01–12 预热前 10 亮帧（约 0.67 s）不计；09 缺的 30 帧是出画段（b110–139）；12 缺的 12 帧是两掌重叠段（b64–75，被去重抑制）。
- 10 左手全程只出 L（R=0），hand7（Gate 0）右手 190/190 ✓ → **左右手判定全对**（通过线 3 ✓）。
- 组 A 四段预热后 100% ≥ MediaPipe（通过线 1 ✓）；组 B 05/06 MediaPipe 已饱和 100%，07/08 侧向提升 54–68 个百分点（通过线 2 ✓）。

## 3. 3D 重复性与 aim 抖动（Gate 1 通过线 4，组 A 静止段）

静止对 = |Δwrist| < 0.5 mm 且 |Δpalm| < 0.5 mm；+OE = 套同参数 OneEuro。

| # | 片段 | 指标 | Mercury 原始 | Mercury +OE | MediaPipe 原始 | MediaPipe +OE |
|---|---|---|---|---|---|---|
| 01 | front_clean_35 | 静止对 n（占比） | 7（3.7%） | 48（25.3%） | 19（10.1%） | 47（24.9%） |
| | | 掌心 p50 / p95（mm） | 0.246 / 0.332 | **0.209 / 0.329** | 0.218 / 0.305 | 0.114 / 0.317 |
| | | wrist p50 / p95（mm） | 0.253 / 0.323 | 0.211 / 0.328 | 0.225 / 0.327 | 0.167 / 0.336 |
| | | index tip p50 / p95（mm） | 1.385 / 2.784 | 0.537 / 1.345 | 0.324 / 3.168 | 0.147 / 2.245 |
| | | aim p50 / p95（°） | 0.652 / 1.203 | 0.251 / 0.631 | 0.130 / 1.490 | 0.066 / 0.972 |
| | | aim RMS/√2（°） | 0.520 | **0.278** | 0.368 | 0.274 |
| 02 | front_far_50 | 静止对 n（占比） | 0（0%） | 16（8.4%） | 6（3.2%） | 44（23.2%） |
| | | 掌心 p50 / p95（mm） | — | **0.235 / 0.324** | 0.229 / 0.321 | 0.247 / 0.338 |
| | | wrist p50 / p95（mm） | — | 0.260 / 0.333 | 0.286 / 0.335 | 0.235 / 0.341 |
| | | index tip p50 / p95（mm） | — | 0.994 / 2.557 | 0.556 / 1.125 | 0.372 / 0.801 |
| | | aim p50 / p95（°） | — | 0.440 / 1.151 | 0.232 / 0.471 | 0.115 / 0.296 |
| | | aim RMS/√2（°） | — | **0.431** | 0.212 | 0.133 |
| 03 | front_lowlight | 静止对 n（占比） | 1（0.5%） | 31（16.2%） | 6（3.2%） | 32（16.8%） |
| | | 掌心 p50 / p95（mm） | 0.292 / 0.292 | **0.227 / 0.339** | 0.178 / 0.211 | 0.139 / 0.315 |
| | | wrist p50 / p95（mm） | 0.321 / 0.321 | 0.198 / 0.327 | 0.236 / 0.262 | 0.215 / 0.327 |
| | | index tip p50 / p95（mm） | 0.308 / 0.308 | 0.529 / 1.075 | 0.773 / 1.052 | 0.339 / 3.831 |
| | | aim p50 / p95（°） | 0.247 / 0.247 | 0.203 / 0.568 | 0.395 / 0.554 | 0.202 / 2.090 |
| | | aim RMS/√2（°） | 0.175 | **0.239** | 0.288 | 0.602 |
| 04 | front_backlit | 静止对 n（占比） | 5（2.6%） | 69（36.5%） | 29（15.8%） | 78（42.6%） |
| | | 掌心 p50 / p95（mm） | 0.274 / 0.297 | **0.205 / 0.311** | 0.136 / 0.294 | 0.153 / 0.291 |
| | | wrist p50 / p95（mm） | 0.242 / 0.294 | 0.226 / 0.327 | 0.233 / 0.315 | 0.180 / 0.337 |
| | | index tip p50 / p95（mm） | 1.256 / 2.384 | 0.424 / 1.024 | 0.397 / 0.669 | 0.187 / 2.267 |
| | | aim p50 / p95（°） | 0.400 / 0.987 | 0.156 / 0.443 | 0.170 / 0.337 | 0.076 / 0.838 |
| | | aim RMS/√2（°） | 0.455 | **0.174** | 0.171 | 0.216 |

- **掌心 p95（+OE）**：Mercury 0.311–0.339 mm vs MediaPipe 0.291–0.338 mm → 四段都在同一量级（差 ≤ 0.03 mm），**不退化 ✓**。
- **掌心 p50（+OE）**：Mercury 0.205–0.235 mm vs MediaPipe 0.114–0.247 mm → 01/03 略高（+0.07–0.09 mm），02/04 持平或更好。
- **aim RMS/√2（+OE）**：01 0.278 vs 0.274、03 0.239 vs 0.602（低光下反而更好）、04 0.174 vs 0.216 → 持平或更好；
  **02（52 cm 远距离）0.431° vs 0.133°（约 3×）明显偏高** → 不达标项。
- 其他段（组 B/C/D）静止段 +OE 掌心 p95 0.32–0.35 mm、aim RMS 0.21–0.63°，量级一致；09 全段（含快挥）aim p95 19.4° 为运动本身。

## 4. 捏合事件（Gate 1 通过线 5）

| # | 片段 | 期望捏合（MediaPipe presses） | Mercury presses | Mercury gap_min（mm） | ratio_min | MediaPipe gap_min（mm） | 判定 |
|---|---|---|---|---|---|---|---|
| 01 | front_clean_35 | 3/3 | **3**（b113/128/142） | 25.2 | 0.247 | 25.3 | ✓ |
| 02 | front_far_50 | 3/3 | **1**（b151） | 39.1 | 0.347 | 27.9 | ✗ 漏 2（前两次 gap 最小 63.6/57.3 mm，ratio 0.56/0.51） |
| 03 | front_lowlight | 3/3 | **2**（b118/135） | 39.8 | 0.419 | 24.2 | ✗ 漏 1（第一次 gap 41.1 mm，ratio 0.432 仅 1 帧，中值滤波后未过门） |
| 04 | front_backlit | 3/3 | **3**（b116/130/144） | 24.9 | 0.232 | 23.9 | ✓ |
| 05 | back_of_hand_35 | 3/3 | 0 | 58.0 | 0.538 | 15.9 | 组 B 基线（手背遮挡拇指，3D 间距偏松） |
| 06 | back_of_hand_50 | 3/3 | 0 | 62.4 | 0.581 | 8.8 | 组 B 基线 |
| 07 | side_45_left | 2/3 | 0 | 52.5 | 0.576 | 23.1 | 组 B 基线 |
| 08 | side_45_right | 1/3 | 0 | 61.3 | 0.603 | 25.4 | 组 B 基线 |
| 09 | fast_motion | 0（不捏合） | **0** | 61.3 | 0.599 | 67.9 | ✓ 无误触 |
| 10 | left_hand | 2/2 | **2**（b92/104） | 17.3 | 0.176 | 16.9 | ✓（左手） |
| 11 | partial_occlusion | 0（不捏合；MP 误触 1） | **0** | 52.8 | 0.512 | 39.9 | ✓ 无误触 |
| 12 | two_hands | 0（不捏合；MP 误触 4） | **0** | 47.4 | 0.475 | — | ✓ 无误触（中值滤波后无过门） |

- **无误触新增**：09/11/12 三段不捏合场景 Mercury 0 次（MediaPipe 在 11/12 因重叠/并拢 gap 退化误触 1/4 次）。
- **组 A 漏检 3/12**：02 远距离 2 次（3D 拇指-食指间距只合拢到 57–64 mm，MediaPipe 27.9 mm）、03 低光浅捏合 1 次（41.1 mm vs 24.2 mm）。
  根因是 **Mercury 3D 拇指-食指间距在远距离/浅捏合下系统性偏松**（与 Gate 0 观察一致），且 palm_len 偏大（见 §5）使 ratio 门限进一步抬高。

## 5. 掌长尺度（palm_len = WRIST→MIDDLE_PROXIMAL）

| # | 01 | 02 | 03 | 04 | 05 | 06 | 08 | 09 | 10 | 11 |
|---|---|---|---|---|---|---|---|---|---|---|
| Mercury（mm） | 102.0 | **113.6** | 94.9 | 107.6 | 107.8 | 107.4 | 102.7 | 101.5 | 97.4 | 103.5 |
| MediaPipe（mm） | 91.8 | 89.6 | 83.8 | 92.1 | 84.5 | 84.1 | 88.3 | 93.3 | 89.0 | 81.7 |
| 偏差 | +11% | **+27%** | +13% | +17% | +28% | +28% | +16% | +9% | +9% | +27% |

- Mercury 掌长普遍偏大 9–28%，且**随距离/手背/遮挡增大**（02 最远 +27%、05/06 手背 +28%、11 遮挡 +27%）→ 单目 3D 尺度随深度膨胀。
  这同时解释了 02 的捏合 ratio 门限（0.48×113.6 = 54.5 mm）偏高、以及远距离 aim 抖动被放大。

## 6. 逐条判定（`docs/l3-capture-suite.md` §7）

| # | Gate 1 通过线 | 结果 | 依据 |
|---|---|---|---|
| 1 | 组 A 检出 ≥ MediaPipe | **PASS** | Mercury 100% ×4 vs MediaPipe 100/100/100/96.8% |
| 2 | 组 B edge-on 检出提升明显 | **PASS** | 07 99.5% vs 31.6%（+67.9 pt）、08 98.4% vs 44.5%（+53.9 pt）；05/06 双方已 100% |
| 3 | 左右手判定全对 | **PASS** | 10 左手 L=191/R=0；01–09/11 右手全对；12 双手 L=R=179；hand7 右手 ✓ |
| 4 | 3D 重复性/aim 不退化 | **部分** | 掌心 p95 0.31–0.34 mm 持平；aim 01/03/04 持平或更好；**02 远距离 0.431° vs 0.133° 偏高 3×** |
| 5 | pinch 不新增误触（组 A 3 次/段） | **部分** | 误触 0 新增（09/11/12 全 0）；**组 A 捏合 9/12（02 漏 2、03 漏 1）** |

**结论：Gate 1 有条件通过。** 检出、手性、edge-on 收益、掌心重复性均达标；进入微调阶段要解决：

> **进展（2026-12-23 晚 → 12-24）**：微调清单第 1、2 项的后处理部分已落地并移植到 `Monado_CV10`：
> - `hand-pointer`：默认双比值捏合门（像面 0.465/0.565 且 3D 0.56/0.66，按 wrist→index-MCP 掌长换算）+
>   `OneEuroFilterConfig::depth_min_cutoff_hz=0.15`；`Monado_CV10` 的 Mercury 侧新增 `hg_depth_filter.hpp`（z 轴 0.15 Hz 后置滤波）
>   与 `hg_pinch.hpp`（Mercury 掌长 0.48/0.58、0.58/0.68 双比值门，接入 `ht_ctrl_emu.cpp`，提交 `18bb70b`），
>   提供 `MERCURY_DEPTH_SMOOTHING` / `MERCURY_DEPTH_MIN_CUTOFF` / `MERCURY_FRAMERATE_SMOOTHING` /
>   `MERCURY_NUM_FRAMES_BEFORE_DISPLAY` / `CEMU_LEGACY_PINCH` 旋钮。
> - MediaPipe 生产路径（`hand-pointer` JNI 与 `Monado_CV10` 的 `libhandpointer_jni.so`）显式保持单 3D 比值门（0.48/0.58）：
>   离线预检显示双比值门会把 MediaPipe 的 12 双手重叠误触从 4 次放大到 9 次（见 `l3-gate1-tune.md` §D.1）。
> - 验证：Mercury 回放 01–04 3/3/3/3、10 2/2、09/11/12 零误触；`Monado_CV10` arm64 `drv_cemu` 与宿主 `t_ht_mercury` 构建通过。
>   详见 `docs/l3-gate1-tune.md` §D。**仍待**：真机 A/B（z 滤波手感、帧率系数、`num_frames_before_display`、捏合回退对照）与模型层微调。
1. **3D 捏合间距/尺度校准**（DetNet/KeyNet 微调或加后处理：远距离/手背/浅捏合的拇指-食指 3D 间距偏松 15–35 mm，palm_len 偏大 9–28%，且随深度膨胀）——直接影响 02/03 的捏合召回与 ratio 门限；
2. **15 Hz 平滑系数**（`enable_framerate_based_smoothing` 现为 0.25×；02 远距离 aim 抖动 0.43° 需压到 ~0.15–0.2°）；
3. 手性覆盖（3D 几何手性覆盖 DetNet 类别）与 `num_frames_before_display=10` 下调评估（Gate 0 遗留）。

> **微调离线实验已完成（2026-12-23 傍晚，`docs/l3-gate1-tune.md`）**：两项都定位到指尖深度 z 噪声。
> ① 按轴平滑 z（xy 1.0/0.05、z 0.15/0.05）→ 组 A aim 0.14–0.23°、运动偏差仅 1.18×；单靠全局降 min_cutoff 需 0.15 且运动偏差 1.85×。
> ② 捏合规则改为「像面间距比 r2<0.48 **且** 3D 间距比 r3<0.58」（median3 + 回差 + 确认）→ 组 A 捏合 12/12、09/11/12 零误触。
> 以上离线结论的后处理部分（z 轴滤波 + 双比值门）已于 2026-12-23/24 落地到 `hand-pointer` 与 `Monado_CV10`（`Monado_CV10` 提交 `18bb70b`）；
> 模型层部分（指尖深度一致性、组 B 手背/侧向、掌长尺度）仍需 `mercury_train` 微调与真机 A/B。

## 7. 复现命令

```bash
cd ~/hvrg/mercury-probe
mkdir -p /tmp/g1
for c in l3_01_front_clean_35 l3_02_front_far_50 l3_03_front_lowlight l3_04_front_backlit \
         l3_05_back_of_hand_35 l3_06_back_of_hand_50 l3_07_side_45_left l3_08_side_45_right \
         l3_09_fast_motion l3_10_left_hand l3_11_partial_occlusion l3_12_two_hands; do
  ./build/mercury_probe ~/hvrg/captures/l3-20261221/$c.hvrds \
    --enhance --bright-only --every 100000 --jsonl /tmp/g1/$c.jsonl > /tmp/g1/$c.log 2>&1
done

# MediaPipe probe 日志（设备侧回放；07 的日志缺失，脚本用 MANIFEST 值）：
#   adb push <clip>.hvrds /data/local/tmp/hand-pointer/replay.hvrds
#   adb shell "su -c 'LD_LIBRARY_PATH=/data/local/tmp/hand-pointer /data/local/tmp/hand-pointer/hand-pointer-probe \
#     backend-smoke /data/local/tmp/hand-pointer/hand_landmarker.task /data/local/tmp/hand-pointer/calibration.bin \
#     --replay /data/local/tmp/hand-pointer/replay.hvrds'" > /tmp/g1/<clip>.probe.txt

python3 eval_gate1.py        # 输出 /tmp/g1/gate1_report.txt 与 gate1_summary.json
```

**数据缺口**：无（07 的 MediaPipe probe 日志已于 2026-12-23 17:05 手机重新连上后补跑，数值与 MANIFEST 记录一致：
60/190、2.64 mm、presses 2/releases 2；其余 11 段为本次重新解析的 probe 日志 `/tmp/l3_01.probe.txt` 等）。
