# 轻量 3D 精度 / 延迟量化报告

- 编号：TR-3D-LAT-2026-12-16
- 日期：2026-12-16（14:33–14:46）
- 对象：华为 VR Glass（CV10，`12d1:3a09`）+ 手机 OPPO PGEM10（Android 16 / SDK 36）
- 关联：`docs/roadmap.md` L1、`docs/report-bare-hand-cf20-2026-12-16.md` §9.4、`docs/test-report-2026-12-16-p1-6.md`

## 0. 结论摘要

| 维度 | 结果 | 判定 |
|---|---|---|
| 3D 重复性（过滤后掌心中心） | 静止段单帧噪声 p50 **0.15 mm / p95 0.30 mm**（一阶差分/√2）；全段 0.39 mm | 好，远优于 45 mm 门（约 100× 余量） |
| 3D 重复性（指尖 index tip） | 静止段 p50 0.41 / p95 1.01 mm；全段 2.69 mm（含真实动作） | 指尖噪声约为掌心的 3–6× |
| 尺度一致性 | `palm_len` 均值 94.62 mm，单帧噪声 1.66 mm；`ray_gap` 中位 2.83 mm（p90 7.55 / p95 9.82 mm） | 与 §9.23 一致（1.4–1.7 mm） |
| 射线方向抖动（aim，过滤后） | 静止段单帧 **0.175°** → 1 m 处约 **3.1 mm**；全段（含手势动作）保守上界 0.854° → 14.9 mm | 可用；动作中段含真实运动 |
| 绝对 3D 准确度 | **第一层已完成（棋盘几何真值）**：6 视角 3D 重建残差 RMS 0.56–1.52 mm / P95 0.99–2.92 mm / max 1.26–3.77 mm；但深度尺度 −2.2%～+3.1%（逐视图，20–39 cm）；**第二层（手部 landmark 绝对准确度）留待 L2** | 几何三角化精度毫米级；尺度/深度受出厂 Tcm 外参（LOO 旋转 0.71°）制约，见 §6 |
| 亮帧节拍 | 间隔 p50 **66.7 ms**（15.0 Hz），p95 66.9–67.3 ms | 15 Hz 硬上限；采样等待均匀 0–67 ms（均值 33 ms） |
| 单帧处理（设备端） | 回放 hand7 有手：p50 **52.6 ms** / p95 68.6 ms（post-lock）；live 无手同量级 48–53 / 59–64 ms | 占 66.7 ms 预算约 77–80% |
| Host 管线（帧到达→进入绘制） | 清净负载：p50 **59.1 ms** / p95 **69.5–73.4 ms**（recv2result p50 51.7 / p95 59.6–64.1） | 中位稳定；负载高时 p95 升至 77–94 ms |
| 估算物理手势→绘制调用 | 平均采样等待 33 ms + 59 ms ≈ **92 ms**（最坏相位 ≈126 ms）；不含眼镜显示/扫描延迟 | 与 P0-1「90 ms 量级」估计一致；<80 ms 目标只有从帧到达到绘制才成立（约 59 ms） |

## 1. 方法

### 1.1 3D 精度（重复性）
- 数据：`/data/local/tmp/hand-pointer/hand7.hvrds`（190 个亮帧，189 帧被接受），使用当前 ARM 设备端 probe 回放：`backend-smoke <model> <calibration> --replay hand7.hvrds`（默认启动自检，锁 `variant_L=clahe variant_R=clahe`，`post_lock_hz=16.42`，`ray_gap_median=2.83 mm`，`accepted=189/190`）。
- 输出为产品路径过滤后的 `wrist / index / palmc / aim`（OneEuro 滤波后）；`palm_len_mm`、`ray_gap_mm` 来自单帧原始几何。
- 噪声估计：相邻帧差 RMS / √2（静帧一阶差分）；静止段筛选条件：连续帧且 `|Δwrist| < 0.5 mm` 且 `|Δgap| < 1 mm`（73 对，占 39%）。

### 1.2 延迟
- **设备端计算**：probe `backend->process()` 墙钟计时（回放有手帧，post-lock 176 帧），已验证与 live 无手检测耗时同量级。
- **Live UVC→绘制**：给 debug APK 加轻量打点（`HandTrackingService` / `CursorOverlay` → 日志 `timing ...`，每 5 s 汇总 p50/p95/max，样本 ~75 帧/桶）：
  - `wait`：UVC 帧完整到达（`offerFrame` 的 `System.nanoTime`）→ 推理线程取走；
  - `infer`：`NativeBridge.nativeProcess` 墙钟；
  - `recv2result`：帧到达 → native 返回；
  - `result2main`：native 返回 → 主线程 runnable 执行；
  - `recv2draw`：帧到达 → `CursorView.onDraw` 开始；
  - `interval`：相邻亮帧到达间隔。
- 环境：手机无手在摄像头前（live 全程 `tracked=false`；有手路径用回放覆盖）；`scrcpy/QQ/mirror` 后台负载高时另计一组。

## 2. 3D 精度结果（hand7 回放，设备端）

| 指标 | 结果 |
|---|---|
| 接受率 | 189 / 190 = 99.5%（`both_rate=0.995`） |
| `palm_len_mm` | mean 94.62 / median 93.95 / p95 100.42；一阶差分噪声 1.66 mm |
| `ray_gap_mm` | median 2.83 / mean 3.69 / p90 7.55 / p95 9.82 / max 20.39 |
| 掌心中心 3D 噪声（过滤后，全段） | 单轴 0.22/0.22/0.23 mm；3D 0.39 mm |
| 掌心中心（静止段） | p50 0.15 / p95 0.30 mm |
| 手腕（静止段） | p50 0.20 / p95 0.34 mm |
| 食指指尖（静止段） | p50 0.41 / p95 1.01 mm（全段 2.69 mm） |
| aim 方向抖动（静止段，相邻帧夹角） | p50 0.188° / p95 0.440°；RMS/√2 = 0.175° → 1 m 处 3.1 mm |
| aim 方向抖动（全段，含真实手势/移动） | p50 0.296° / p95 2.926°；RMS/√2 = 0.854° → 1 m 处 14.9 mm（保守上界） |

**解读**：过滤后的掌心/腕 3D 重复性处于亚毫米级；制约 VR 射线精度的主要是**指尖 landmark 噪声与 aim 方向抖动**：静止时约 0.175°（1 m 处 3.1 mm），快速手势/移动时显著增大（p95 接近 3°）。L1 射线若需在 2–3 m 处命中 ~50 mm 目标，静态足够，动态需要平滑/预测并接受更宽松的目标尺寸。

**边界**：以上为**重复性（precision）**，不是**绝对准确度（accuracy）**。绝对误差未测；`ray_gap` 与掌长不随距离变只是间接证据。补测需棋盘真值三角化（`calib-check` 加 3D 输出，约半小时）或外部跟踪器。

## 3. 延迟结果

### 3.1 设备端回放计算（hand7，有手，ARM）
- `proc_ms_p50=53.3 / p95=71.3 / max=88.4`（含启动期）
- post-lock（176 帧）：**p50 52.6 / p95 68.6 ms**；`post_lock_hz=16.42`；

### 3.2 Live 管线（清净负载，14:41:33–14:42:18，9 桶 ≈680 帧）

| 段 | p50（各桶范围） | p95（各桶范围） |
|---|---|---|
| interval（亮帧到达间隔） | 66.7 ms | 66.9–67.3 ms（max 70.1） |
| wait（到达→取走） | 0.3 ms | 0.6–0.9 ms |
| infer（nativeProcess） | 47.8–53.2（中位 51.1） | 59.3–63.5 |
| recv2result | 48.4–53.5（中位 51.7） | 59.6–64.1 |
| result2main | 0.5–0.6 ms | 0.9–1.2 ms |
| recv2draw（→ onDraw 开始） | 56.3–60.8（中位 59.1） | **69.5–73.4 ms** |

### 3.3 高后台负载对照（14:44:32–14:45:12，loadavg≈14，scrcpy/QQ/mirror 并行）
- 中位仍稳定：infer p50 49.9–56.1 ms，recv2draw p50 58.2–68.1 ms；
- 尾部变差：infer p95 62.6–79.7 ms，recv2draw p95 77.0–115.4 ms，`wait` p95 可达 21–46 ms（偶发排队）。
- 结论：15 Hz 预算下推理占 ~51 ms，系统负载会吃掉余量（66.7 − 51 ≈ 15 ms），后台占用高时会出现偶发排队/超时。

### 3.4 端到端估算（未含眼镜显示链路）

```
物理动作 ── 采样等待：0–66.7 ms（均匀，均值 33.3 ms）── 亮帧曝光/传输完成(t_recv)
t_recv ── native 处理：p50 51.7 / p95 60–64 ms ── 结果
       ── 主线程 + 绘制调度：~7–9 ms ── onDraw 开始
       ── SurfaceFlinger/HDMI/眼镜显示：未测（边界）
```
- 平均估算：33.3 + 51.7 + 7.4 ≈ **92 ms**（到 onDraw 开始）；最坏相位 ≈ 66.7 + 52 + 8 ≈ **127 ms**。
- 若只从「帧到达」起算：p50 ≈ **59 ms**、p95 ≈ **70–73 ms**。
- 注：onDraw 开始 ≠ 屏幕发光；眼镜 HDMI 镜像与面板扫描延迟未计入。

## 4. 对 L1 的含义

1. **射线方向**：静止段 0.175° 抖动对应 1 m 处 3.1 mm，静态指向够用；动态手势/边缘时抖动显著上升，L1 需要 OneEuro/预测平滑，启动器可选目标不宜过小（或在 aim 上再加稳定窗口）。
2. **延迟预算**：每帧 compute ~51 ms 已占 15 Hz 周期 67 ms 的 77%；若要压低端到端延迟，重点在减推理（或只在更少帧跑关键点）与预测外推，而非再优化拷贝/主线程（`wait` 0.3 ms、`result2main` 0.6 ms 可忽略）。
3. **15 Hz 采样等待**平均 33 ms 是最大固定成本；预测/外推（用上一帧速度补偿显示时刻）是 L1 最值得做的减感手段。
4. **绝对精度**：若要声称“射线打哪儿准”，需补棋盘 3D 真值（约半天）。当前只有重复性与一致性证据。

## 5. 本次改动与复现

- probe：`probe/native/main.cpp` 增加 per-frame `backend->process()` 计时并在汇总行输出 `proc_ms_p50/p95/max`、`locked_n`、`locked_proc_ms_p50/p95`（不影响管线输出）。
- APK（debug）：`HandTrackingService` / `CursorOverlay` 增加 `timing` 日志（`TimingStats.java`），每 5 s 打印一次；`HandTrackingService` 同时接入方案 A 纯手势（见下）。
- 复现：
```bash
adb push build/hp-android-r26/hand-pointer-probe /data/local/tmp/hand-pointer/hand-pointer-probe-1216
# 需要同步最新 hvr_mediapipe_hand_backend.so（本地 Dec 15 bazel-bin 产物）
adb shell "LD_LIBRARY_PATH=/data/local/tmp/hand-pointer /data/local/tmp/hand-pointer/hand-pointer-probe-1216 backend-smoke \
  /data/local/tmp/hand-pointer/hand_landmarker.task /data/local/tmp/hand-pointer/calibration.bin \
  --replay /data/local/tmp/hand-pointer/hand7.hvrds"
# live：安装本次 debug APK，启动 HandTrackingService，然后
adb logcat -d -v time | grep -E "HPHandService.*timing"
```
- **方案 A（Projector 返回/Home 纯手势）已实现进同一 APK（2026-12-16 14:43）**：
  - `Victory`（剪刀手）保持 ≥0.45 s → `GLOBAL_ACTION_BACK`；
  - `Closed_Fist`（握拳）保持 ≥0.45 s → `GLOBAL_ACTION_HOME`；
  - 捏合/按压/拖动/未追踪时屏蔽，单次锁存（手势离开后复位）；日志 `pure gesture BACK/HOME`、`global back/home ok=`。
  - 状态：已编译安装（APK 14:43，23,323,773 B，SHA-256 `42140866e422bbbff67a0a547d290ed05c73cfd5e71658dfac9c8685d855ebd5`），服务运行正常；**真实手势触发待实机复验**（本次自动采集时手不在画面内）。


## 6. 绝对 3D 准确度第一层：棋盘几何真值（2026-12-16 15:50）

**方法**：在 `tools/calib_check/main.cpp` 新增 `--accuracy`：对同一帧棋盘的左右目角点经已标定双目几何各自 `unproject` → 射线求交三角化（left-camera 系）→ 与棋盘已知格点 `(col×25 mm, row×25 mm, 0)` 作相似对齐（Kabsch + 最优尺度）→ 输出 3D 残差 RMS/P95/max、尺度因子、平均深度与射线间隙。使用现有 6 个棋盘录制（`/Users/dornamwu/hvrg/captures/board-20261208-1515/captures/*.hvrds`），每段自动选角点最多的一帧；出厂标定 `dataset/calibration/calibration.bin`（990 B，基线 121.6 mm）。默认畸变 `shader_k0k1k3k4`，外参 `as_recorded / left_to_right`。

| 视角 | 角点对 | 平均深度 (m) | 3D RMS (mm) | P95 (mm) | Max (mm) | 尺度 | 尺度偏差 | ray gap RMS (mm) | 左目重投影 P95 (px) | 右目外参 P95 (px) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| board-center | 54 | 0.3850 | 1.368 | 2.536 | 2.756 | 0.97794 | −2.206% | 0.730 | 0.435 | 1.794 (PASS) |
| board-near | 52 | 0.2019 | 0.557 | 0.985 | 1.255 | 1.03138 | +3.138% | 1.968 | 0.546 | 4.938 (FAIL) |
| board-left-edge | 54 | 0.3170 | 0.985 | 1.771 | 2.384 | 0.98566 | −1.434% | 1.197 | 0.465 | 1.855 (PASS) |
| board-pitch-up | 53 | 0.2737 | 0.804 | 1.481 | 2.270 | 1.02694 | +2.694% | 1.408 | 0.788 | 3.205 (FAIL) |
| board-yaw-left | 54 | 0.3325 | 0.956 | 1.612 | 2.828 | 1.02467 | +2.467% | 0.729 | 0.357 | 2.251 (FAIL) |
| board-yaw-right | 54 | 0.3395 | 1.515 | 2.916 | 3.774 | 1.02179 | +2.179% | 0.830 | 0.267 | 2.166 (FAIL) |

**结论**
- 使用现有出厂标定 + 双目三角化，棋盘几何的 3D 形状精度为 **RMS 0.56–1.52 mm（P95 0.99–2.92 mm，最大 3.77 mm）**；视场内左右目重投影 P95 0.27–0.79 px（畸变模型 `shader k0k1k3k4` 稳定）。
- **深度尺度逐视角 −2.2%～+3.1%**（20–39 cm 处约 ±4–9 mm 深度误差）：与既有 Tcm 外参不确定度（6 姿态留一旋转 0.71°、平移 4.27 mm；右目外参重投影 6 视角中仅 2 视角 <2 px）一致；不是棋盘格检测噪声（重投影 <0.8 px）。
- **边界**：假设打印格距 25 mm 且棋盘平整；打印缩放/纸张弯曲直接进入尺度与残差。此层只验证**相机几何/三角化**绝对准确度（对射线方向和手掌深度有意义），不包含 MediaPipe landmark 自身定义偏差（表面点 vs 关节中心）。
- **第二层（手部 landmark 绝对准确度）按用户决定记入文档、留待 L2**：需物理棋盘+手指触碰已知格点采集（约 5 分钟），用同一套三角化对比指尖 3D 与棋盘格点真值；届时同时补量化 UI 注入→可见延迟与显示链路。

**复现**：
```bash
BIN=/Users/dornamwu/hvrg/build/hand-pointer/hand-pointer-calib-check
DIR=/Users/dornamwu/hvrg/captures/board-20261208-1515/captures
for f in board-center board-near board-left-edge board-pitch-up board-yaw-left board-yaw-right; do
  $BIN --dataset $DIR/$f.hvrds --calibration dataset/calibration/calibration.bin --accuracy --summary
done
```
