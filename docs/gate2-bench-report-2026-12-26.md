# Gate 2 端侧推理测试报告：Mercury（DetNet + KeyNet）@ Android arm64

- 报告日期：2026-12-26
- 被测对象：`Monado_CV10/tools/mercury-bench`（`mercury_bench` / `imgbench`）
- 关联文档：`docs/session-2026-12-25.md`、`docs/session-2026-12-26.md`、`docs/roadmap.md` §L3
- 关联提交：`Monado_CV10` `e823dce`（bench 骨架）、`47428fd`（NEON median3/CLAHE）、`ff91ef7`（NEON blackbar/normalize）、
  本次 EP 选项提交（`tools/mercury-bench: --ep cpu|xnnpack|nnapi`）；`hand-pointer` 文档提交见文末。

## 1. 测试目的与验收标准

Gate 2 的目标是把 Mercury 的两个 ONNX 模型搬到 Android arm64 端侧跑起来，并满足：

| 验收项 | 目标 | 本次结果 |
|---|---|---|
| 端到端单帧耗时 p50（pre + det + kpt_pre + kpt） | ≤ 20 ms | **CPU EP 9.8–10.0 ms；XNNPACK 7.75–7.91 ms** ✅ |
| 检测功能正确 | 命中且置信度与主机一致 | 100/100 命中，max_conf 0.9962（主机 0.9963） ✅ |
| 无 OpenCV / Monado 运行依赖（独立 bench） | 可单独交叉编译 | NDK r26d arm64 交叉编译通过 ✅ |

（首个测试时段 CPU EP 曾测到 13.1 ms，仍满足目标；差异见 §5 说明。）

## 2. 测试环境与材料

### 2.1 设备与工具链

| 项 | 值 |
|---|---|
| 设备 | OPPO PGEM10（Find X7），Snapdragon 8 Gen 2，8 核（`cpu0-7` 在线） |
| 系统 | Android（ColorOS，arm64-v8a） |
| 推理库 | ONNX Runtime 1.22.0，`onnxruntime-android` AAR（`jni/arm64-v8a/libonnxruntime.so` 18,214,224 B，md5 `36360e7e…`） |
| 可用 EP（设备 `GetAvailableProviders()`） | `NnapiExecutionProvider`、`XnnpackExecutionProvider`、`CPUExecutionProvider` |
| 交叉编译 | Android NDK r26d（26.3.11579264），`aarch64-linux-android`，clang -O3 |
| 主机基线 | macOS x86_64，`~/hvrg/mercury-probe/env2` 的 ORT（仅 CPU EP） |
| 传输链路 | adb over Wi‐Fi → Tailscale（跨网段 `192.168.0.75` ↔ `192.168.1.103`，DERP 中继，约 5–10 KB/s；只影响推送，不计入设备计时） |

### 2.2 模型

| 模型 | 文件 | 大小 | 节点数 | opset | 输入 | 输出 |
|---|---|---:|---:|---:|---|---|
| DetNet | `grayscale_detection_160x160.onnx` | 7,299,956 B | 196 | 13 | `inputImg [1,1,160,160]` | `hand_exists/cx/cy/size`，各 `[1,2]` |
| KeyNet | `grayscale_keypoint_jan18.onnx` | 3,966,382 B | 178 | 13 | `inputImg [1,1,128,128]`, `lastKeypoints [1,42]`, `useLastKeypoints [1]` | `heatmap_xy [1,21,22,22]`, `heatmap_depth [1,21,22]`, `scalar_extras [1,8]`, `curls [1,10]` |

DetNet 算子：Conv×51、Clip×36、Add×10、Gemm×3、BatchNormalization×2、Slice×4、Sigmoid×1、Flatten×1（外加 Constant 权重）。
KeyNet 算子：Conv×45、Clip×30、Add×12、Gemm×5、ConvTranspose×1、AveragePool×3、Pad×3、Reshape×2 等。
两模型均为固定形状、FP32 输入输出。

### 2.3 输入帧与预处理

- 输入：`~/hvrg/captures/l3-20261221/l3_01_front_clean_35.hvrds` 的亮帧（曝光 ≥500 µs，行解交错）前 3 张，
  由 `scripts/extract_bright_frames.py` 解为 640×480 灰度原始帧（合计 921,600 B，md5 `ef7d8a0b…`）。
- 前端（`pre`）：`medianBlur 3×3` → `CLAHE(clip 3.0, 8×8 tiles)` → `blackbar` 等比缩到 160×160（4:1 + 上下黑边 20 px）→
  `normalize` 到均值 0.5 / σ 0.25。
- KeyNet 预处理（`kpt_pre`）：当前为轴对齐 ROI 裁剪 → 128×128 → normalize 的**近似**实现，不是 Mercury 的
  stereographic 采样；其耗时（0.02–0.06 ms）只作参考，正式集成时需替换。
- 每轮迭代 3 帧轮转；warmups 后连续计时 100 次，输出 p50 / p95 / mean。

### 2.4 推送包校验

设备 `/data/local/tmp/mb/gate2/` 解压后 md5 与本机逐一相等：

| 文件 | md5 |
|---|---|
| `mercury_bench`（旧版，本次 EP 对比用新版覆盖为 `mercury_bench_ep`，见 §4.5） | `ddec7e27…`（旧） |
| `libonnxruntime.so` | `36360e7e38fc69117acf3a99eb5baee9` |
| `models/grayscale_detection_160x160.onnx` | `a5abf688ae3306ef7dda40193598de6a` |
| `models/grayscale_keypoint_jan18.onnx` | `b7fa178dfb8275f4d7dc49db0bcb55f5` |
| `bright3.gray` | `ef7d8a0bd30e86b085edd9282a493fa3` |

## 3. 前端微基准（`imgbench`，设备端）

在推到整包之前，先用独立的 `imgbench`（640×480 ×3 张亮帧，100 次，`taskset 10` 绑 cpu4）验证前端各阶段：

| 阶段 | legacy 实现 | scalar 优化 | NEON |
|---|---:|---:|---:|
| median3 | 18.29 ms | 0.18 ms | 0.18 ms |
| CLAHE（hist / interp） | 3.73 ms | 1.55 ms（0.34 / 1.27） | 0.84 ms（0.34 / 0.56） |
| blackbar | 0.18 ms | 0.01 ms | 0.01 ms |
| normalize | 0.13 ms | 0.02 ms | 0.01 ms |
| **前端合计** | **22.35 ms** | **1.78 ms** | **1.05 ms（≈21×）** |

- 正确性：median 与参考 maxdiff=0；CLAHE NEON 与 scalar maxdiff=0、与旧浮点参考 maxdiff=1（舍入）；
  blackbar 逐像素一致（maxdiff=0）；normalize 与参考 maxabs=1.19e-7、NEON 与 scalar 一致。
- 主机端 `mercury_bench` 的 `pre` 也由 23.08 ms 降到 ~1.5 ms（x86，无 NEON，纯标量优化效果）。

## 4. 端到端设备实测（`mercury_bench`）

命令模板（设备侧）：

```sh
cd /data/local/tmp/mb/gate2
LD_LIBRARY_PATH=. taskset ff ./mercury_bench_ep \
  --models models --frames bright3.gray --iters 100 --warmups 10 \
  --ep cpu --threads 3
```

### 4.1 CPU EP：线程数扫描（`taskset ff` 全核，iters=100）

| ORT threads | pre p50 | det p50 | kpt_pre p50 | kpt p50 | **total p50** | total p95 | det 命中 |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 0.683 | 5.980 | 0.021 | 9.201 | 15.924 | 16.291 | 100/100 |
| 2 | 0.680 | 5.435 | 0.021 | 8.321 | 14.507 | 14.660 | 100/100 |
| **3** | **0.683** | **5.087** | **0.025** | **7.323** | **13.126** | **13.294** | 100/100 |
| 4 | 0.686 | 5.483 | 0.028 | 7.637 | 13.929 | 14.984 | 100/100 |

（单位 ms；这是 2026-12-26 下午第一次测试的值。max_conf 全程 0.9962。）

同日稍晚复测同一配置（CPU EP, threads=3）两次为 **9.83 / 10.05 ms**（det 3.83–3.97、kpt 5.40–5.52、pre 0.51–0.52），
说明设备频率/温度状态会造成 ~25% 的绝对差；同一时段相对比较仍稳定（见 §4.3）。

### 4.2 单核绑定 × 多线程的线程过订阅（重要陷阱）

`taskset 40`（绑 cpu6 单核）时：

| 配置（单核） | total p50 |
|---|---:|
| 默认线程 | 158.97 ms |
| threads=4 | 158.56 ms |
| threads=8 | 313.36 ms |
| threads=1 | 15.9 ms（另一时段，单线程基线） |

原因：ORT 线程池被限制在一个核上自旋/争抢。**结论：单核部署只能单线程；要用多线程必须放开所有核。**

### 4.3 执行提供程序对比（`taskset ff`，iters=100，warmups=10，两次重复）

| EP / 线程配置 | pre p50 | det p50 | kpt_pre p50 | kpt p50 | **total p50** | total p95 |
|---|---:|---:|---:|---:|---:|---:|
| CPU EP, threads=3（a/b） | 0.51 / 0.52 | 3.97 / 3.83 | 0.021 / 0.019 | 5.52 / 5.40 | **10.05 / 9.83** | 11.17 / 10.62 |
| **XNNPACK, ORT t=2 / xnn=2（a/b）** | 0.61 / 0.61 | 3.46 / 3.33 | 0.022 / 0.020 | 3.76 / 3.77 | **7.91 / 7.75** | 9.55 / 9.84 |
| XNNPACK, ORT t=1 / xnn=1 | 0.61 | 2.90 | 0.019 | 5.21 | 8.76 | 8.94 |
| XNNPACK, ORT t=3 / xnn=3 | 0.86 | 3.78 | 0.027 | 4.44 | 9.47 | 15.27 |
| XNNPACK, ORT t=4 / xnn=4（iters=30） | 0.99 | 6.05 | 0.034 | 10.51 | 17.10 | 25.30 |
| XNNPACK, ORT t=8 / xnn=8（iters=30） | 1.06 | 17.58 | 0.049 | 16.34 | 37.13 | 50.43 |
| NNAPI（iters=30） | 6.07 | 21.12 | 0.142 | 60.24 | 88.83 | 139.57 |

- 所有配置 det 命中 100/100，max_conf 0.9962，功能一致（bench 仅校验检测置信度，未逐点比对关键点坐标）。
- XNNPACK 路径按官方建议设置 `session.intra_op.allow_spinning=0` 并传 `intra_op_num_threads=xnn_threads`。
- 该表中 CPU（0.51 ms pre、3.8 ms det）明显快于 §4.1 的 0.68/5.1，是同日设备状态变化导致的绝对差，
  因此只看同表内对比：**XNNPACK 2 线程比 CPU 3 线程 total 约快 20%，其中 KeyNet 约快 31%（3.76 vs 5.4 ms），
  DetNet 约快 12%；但线程数 ≥4 后明显劣化（线程池争用/大小核调度）。**

### 4.4 NNAPI 结论

- 设备端可用但**不可用**：total 88.8 ms（约慢 9×），p95 139.6 ms；其中 `pre` 都被拖到 6 ms（CPU 竞争）。
- 背景：Google 在 Android 15 弃用 NNAPI NDK API，ONNX Runtime 1.21 起把 NNAPI EP 标记为 deprecated；
  本机走 NNAPI 的后端大概率仍是 CPU 参考/驱动实现，或大量算子回退。
- 不建议进入主路径，仅保留 `--ep nnapi` 作为后续复测入口。

### 4.5 host 参考（x86 CPU EP）

| 阶段 | 优化前 | 优化后 |
|---|---:|---:|
| pre（median+CLAHE+blackbar+normalize） | 23.08 ms | 1.51 ms |
| det | 1.30 ms | 1.28–1.30 ms |
| kpt | 2.32 ms | 2.32 ms |
| total | 26.76 ms | 5.19–5.24 ms |

模型推理本身没有优化，收益全部来自前端优化。

## 5. 结果分析

1. **Gate 2 速度目标达成**：最优稳定配置（XNNPACK 2 线程）total p50 = **7.75–7.91 ms**，p95 ≤ 9.9 ms；
   CPU EP（3 线程）为 9.83–10.05 ms。相对 15 Hz 帧预算（66.7 ms）余量充足，也低于 Gate 2 的 20 ms 门槛。
2. **模型推理是大头**：XNNPACK 2 线程下 det 3.3–3.5 ms + kpt 3.76 ms，合计 ~7.1 ms，占 total 约 90%；
   前端 `pre` 已压到 0.6 ms。
3. **XNNPACK 还有空间但有限**：XNNPACK EP 仅覆盖 Conv / ConvTranspose / Gemm / AveragePool 等算子，
   模型里的 Clip×36、Add×10、BatchNorm、Slice、Sigmoid、Flatten 等仍走 CPU，图被切成多个分区，
   带来 CPU↔XNNPACK 间数据搬运与调度开销。若做图手术（Conv+Clip 融合等）可能再挤出一些，但收益预期为个位数 ms 以内。
4. **NNAPI 已过时且实测更慢**，不作为方向；骁龙 NPU 的官方路线是 QNN EP（`onnxruntime-android-qnn` AAR 在 Maven 有 1.22.0），
   但 QNN HTP 后端只支持量化模型（INT8/INT16，需 x86 侧做 QDQ 量化），且需要额外打包 `libQnnHtp.so` 等库。
   这属于“还能不能再降”的下一阶段选项，不是当前必需。
5. **测量注意事项**：
   - 设备频率/温度状态会造成 ±25% 的绝对差异，跨时段对比需同时段交错复测；
   - 多线程必须全核（`taskset ff`），单核绑定时只能单线程；
   - 本次只有 3 张 l3_01 亮帧循环，未测冷启动、12 段全量回放与量化精度回归。

## 6. 结论与建议

| 项 | 结论 |
|---|---|
| Gate 2 端侧 p50 ≤ 20 ms | **通过**（CPU 9.8–10.0 ms；XNNPACK 7.75–7.9 ms） |
| 推荐默认配置 | XNNPACK EP，ORT intra-op threads=2，XNNPACK pool=2，`allow_spinning=0`，全核运行 |
| 降级配置 | CPU EP threads=3（不依赖 XNNPACK，约 10 ms） |
| 不采用 | NNAPI（89 ms，已废弃） |
| 可选后续 | ① 模型图手术减少 CPU 回退分区；② QNN EP 量化路线（A/B 需量化精度回归）；③ 接入 Monado_CV10 `hg_sync` 后用真实 stereographic 预处理与 12 段回放复测 |

## 7. 复现步骤

```sh
# 1) 主机：构建 + 单元校验（需要 ORT host 包）
cd ~/hvrg/Monado_CV10/tools/mercury-bench
cmake -S . -B build -G Ninja -DONNXRuntime_ROOT_DIR=$HOME/hvrg/mercury-probe/env2
cmake --build build

# 2) 交叉编译（NDK r26d，ORT Android AAR 由 scripts/fetch_ort_android.sh 解出）
./scripts/build_android.sh

# 3) 提取亮帧
python3 scripts/extract_bright_frames.py \
  ~/hvrg/captures/l3-20261221/l3_01_front_clean_35.hvrds bright3.gray --limit 3

# 4) 推包（慢链路用分块脚本；测 EP 只推 strip+gzip 后的 bench 即可）
CHUNK_BYTES=262144 ./scripts/push_bench_android.sh /tmp/mb 192.168.1.103:5555 /data/local/tmp/mb/gate2

# 5) 设备运行（全核；EP 对比）
cd /data/local/tmp/mb/gate2
LD_LIBRARY_PATH=. taskset ff ./mercury_bench_ep --models models --frames bright3.gray \
  --iters 100 --warmups 10 --ep xnnpack --xnn-threads 2 --threads 2 --json xnn2.json
LD_LIBRARY_PATH=. taskset ff ./mercury_bench_ep --models models --frames bright3.gray \
  --iters 100 --warmups 10 --ep cpu --threads 3 --json cpu3.json
LD_LIBRARY_PATH=. taskset ff ./mercury_bench_ep --models models --frames bright3.gray \
  --iters 30 --warmups 5 --ep nnapi --json nnapi.json
```

## 8. 遗留与后续

- 把 XNNPACK/CPU 推理与 NEON 前端接入 `Monado_CV10` 的 `hg_sync`，替换 Java MediaPipe 服务；保留 MediaPipe 回退开关。
- KeyNet 的真实 stereographic 预处理替换轴对齐近似后再复测 `kpt_pre` 与关键点精度。
- 12 段 L3 回放（端侧）做检出/捏合/手性回归。
- 推送链路仍是 Tailscale DERP（~5–10 KB/s），真机验证需要 USB 或同网段。
- 后续研究清单（QNN/HTP、XNNPACK 图手术与混合线程、复测规范）见 `docs/l3-gate2-ep-followup.md`。
