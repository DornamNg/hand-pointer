
## ROI 跟踪：前提核对（2026-12-12 深夜）

### 三个硬事实，先于任何代码

1. **20 Hz 不可能，上限是 15 Hz。** `docs/android-capture-runbook.md:160` 已写死：
   亮帧严格 15 Hz（66.7 ms 一个槽位），暗帧 30 Hz，45 Hz 合计交付。
   「手追只有 15 Hz 这一组可用」。任何提速的天花板都是 15 Hz。

2. **"全图掌心检测"不是成本所在。** palm detector 的输入固定 192×192
   （`hand_detector.tflite`），全图还是 crop 都要先 resize 到 192 —— 两者的
   推理成本相同。`detect_in_region` 早就存在（`use_roi_retry`），注释里也写了
   它不划算。跳过 palm 省的是**那一次推理**（约占单次 landmarker 的 1/3），
   不是"省掉全图搜索"。

3. **177 ms 的延迟主要是"2 帧确认"，不是处理时间。**
   11 Hz 下一帧 88 ms，`release_confirm_frames = 2` → 176 ms。
   处理时间再快，也是 2 帧。

### 真实收益

| 项 | 现在 | 能做到 |
| --- | --- | --- |
| 处理时间 | ~90 ms/帧 | ~30 ms（4 次推理 → 2 次） |
| 帧率 | 11 Hz（处理 > 66.7 ms，丢帧） | **15 Hz**（不丢帧，撞上限） |
| 释放延迟 | 177 ms（2×88） | **133 ms**（2×66.7） |
| 要到 100 ms | — | 需 `release_confirm_frames` 2→1（语义变更，有误触风险） |

### 已经在做的

- 从 MediaPipe 源码抠出全部常数（不靠猜）：
  - ROI：`scale_x=scale_y=2.0`、`shift_y=-0.1`、`square_long=true`
  - 旋转：wrist → mean(index_pip, middle_pip, ring_pip)，目标 +90°
  - 输入：224×224、保留长宽比、float **[0,1]**、RGB
  - 变换顺序：先 shift（旋转系）→ square_long → scale
- `tools/roi_landmark_probe.py`：用官方 HandLandmarker 的结果当 ground truth，
  自己算 ROI → crop → 直接跑 `hand_landmarks_detector.tflite` → 反投影，
  对比重投影误差。**这是写 C++ 之前唯一的验证手段**（无设备、无 Bazel 时）。
- Python 环境（mediapipe + tensorflow 2.13）仍在装，装完就能跑这个对照。

### 为什么必须先验证

`Tasks API` 不暴露"跳过 palm"的开关，落地只有一条路：改 Bazel backend
（`third_party/mediapipe-src/hvr_backend/`），用 TFLite 直接跑 landmark 模型
+ 自己实现上面那套 crop/投影。每轮构建 **40–90 分钟**（runbook §9.1），
属性写错一次就是一轮。所以公式先在 Python 里对齐，再写 C++。

### 代价

- ~400 行 C++（crop 变换、TFLite runner、反投影、ROI 预测、失败回退）
- 1 轮 Bazel 构建（40–90 min）
- 设备验证（现在设备未连接）
