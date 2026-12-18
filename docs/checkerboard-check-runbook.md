# 棋盘重投影校验 runbook

`hand-pointer-calib-check` 用一张打印棋盘判定两件互相独立的事：

1. `calibration.bin` 里的鱼眼系数**属于哪一种映射**（shader 的 `k0,k1,k3,k4`，还是 `k0..k3`）；
2. `Tcm` 记录的是**哪种外参约定**（原样 / F 共轭，左→右 / 右→左）。

判定依据是重投影误差，不是偏好：把左目检测到的棋盘解成平面位姿，再把同一块棋盘按候选外参投到右目，与右目实测角点比对。**P95 < 2 px 通过**。

它只做「接受或否决假设」，不做参数优化——重新拟合系数需要多视角 bundle adjustment，是后续独立一步。

一次采集不够。`scripts/board-session.sh` 把「采集 → 校验 → 汇总」串成一次会话，用多个位置的**一致性**下结论，而不是靠单个视角的运气。

---

## 1. 拍板子的要求（决定成败）

这一节比命令重要。实测结论：

| 板子位置 | 两套系数映射的残差 |
| --- | --- |
| 画面中心（角点最外 30°） | 两者都 ≈ 0.13 px，**差 1.0 倍，分不开** |
| 推向外侧（角点最外 65°） | 正确 0.16 px，错误 1.51 px，**差 9 倍** |

原因是两套映射只差 `θ⁷`、`θ⁹` 两项，在小角度上几乎重合。所以：

- **板子的远端必须伸到画面边缘**，角点最外 ≥ 50°（工具在 <40° 时会打 `note` 提示这次测量没有意义）。
- 25 mm 方格、9×6 内角点（10×7 格）最合适；在 0.25–0.4 m 距离上占画面 100 px 以上。
- 哑光纸打印，别用相纸——红外补光在光面纸上会反光，角点直接消失在饱和区。
- 板子贴硬底板，不要用手举着软纸，弯了之后平面假设就破了。
- **两只眼都要完整看到整块板**。右目少一角点时，角点编号与板坐标的对应关系就不再唯一，外参会被算成几十像素的错误——工具会告警，但那次采集已经废了。
- **至少 3 个位置**：中心一次（验证模型在光轴附近不崩），另外两次分别偏向画面的两条不同的边。想再稳一点就三条边各来一次。

采集本身就一句：

```bash
./scripts/android-capture.sh --frames 200 --su --name board-corner
```

亮帧率约 1/3，200 帧里有 60 多帧可用，工具自己挑角点最全的那一帧。

---

## 2. 一次完整的验收会话

```bash
./scripts/board-session.sh --su
```

它按 `--positions` 的列表逐个位置提示你摆板子（回车开始，输入 `s` 跳过），每个位置做一次采集 + 一次校验，最后给一个整体结论，并写出 `summary.md` 与 `summary.tsv`。

```text
[session]
  captures/board-center.hvrds        200 帧原始数据
  logs/board-center.capture.log      采集过程
  logs/board-center.check.log        完整校验输出
  summary.tsv                        每个位置一行的原始数字
  summary.md                         给人看的报告
```

常用参数：

| 参数 | 作用 |
| --- | --- |
| `--positions LIST` | 位置列表，默认 `center,left-edge,right-edge` |
| `--board RxC` | 内角点数，默认 `9x6` |
| `--square-mm MM` | 方格边长，默认 25 |
| `--frames N` | 每个位置采多少帧，默认 200 |
| `--su` | 通过 `su` 打开摄像头节点（`0660` 时需要） |
| `--check-only --session DIR` | 不重拍，只把已有数据重新算一遍 |
| `--min-discriminative N` | 需要几个位置真的分出胜负才算 PASS，默认 1 |
| `--no-pause` | 不等待回车（自动化或已知摆位时） |
| `--dry-run` | 只打印将要执行的命令 |

**同一批数据可以反复算**：`--check-only` 会用 `$SESSION/captures/board-<位置>.hvrds` 重跑，改参数、改板子尺寸、改 `--min-discriminative` 都不必重拍。

### 结论怎么来

| 会话结论 | 条件 | 退出码 |
| --- | --- | --- |
| `PASS` | 没有位置 FAIL，所有位置选同一个映射和同一个外参，且至少 `--min-discriminative` 个位置把次优假设甩开 ≥ 3 倍 | `0` |
| `INCONCLUSIVE` | 都自洽，但没有任何位置真正分开两套假设（通常是只拍了中心） | `3` |
| `FAIL` | 有位置 P95 ≥ 2 px，或不同位置选出了不同的假设 | `1` |
| `NO DATA` | 一个位置都没拿到可用测量 | `4` |

「不同位置选了不同假设」是最有价值的一种失败：它说明至少有一个视角是巧合。单个视角的 `PASS` 只是筛查。

---

## 3. 单个位置怎么跑

```bash
./build/hand-pointer/hand-pointer-calib-check \
    --dataset ../captures/board-corner.hvrds \
    --calibration dataset/calibration/calibration.bin \
    --columns 9 --rows 6 --square-mm 25
```

常用参数：

| 参数 | 作用 |
| --- | --- |
| `--columns` / `--rows` | **内角点**数量，不是格子数。9×6 内角点对应 10×7 格 |
| `--square-mm` | 方格边长。只影响解出的距离，**不影响 P95**（尺度被位姿吸收） |
| `--frame K` | 指定第 K 帧，默认在 `--scan` 帧里挑角点最多的 |
| `--scan N` | 最多检查多少亮帧（默认 40） |
| `--exposure-min US` | 低于此曝光的帧跳过（默认 500，与 `kCv10BrightFrameExposureUs` 一致） |
| `--dump FILE` | 导出逐角点残差 CSV，画误差分布用 |
| `--summary` | 在末尾追加一段 `key=value`，给脚本解析用 |

退出码：`0` 通过，`1` 不通过，`2` 参数错误，`3` 这次视角分不开假设（不是失败，是没结论）。

---

## 4. 输出怎么读

```text
frame        1   exposure 21175 us   a_frame 0
left   corners 54/54   lattice 9x6   candidates 62
right  corners 54/54   lattice 9x6   candidates 60
             widest corner 65.0 deg off axis

== left eye: intrinsics + distortion ==
mapping                      p95     rms     max  used  miss
shader k0 k1 k3 k4         0.163   0.101   0.175    54     0   <- used
ablation k0 k1 k2 k3       1.509   1.070   1.998    54     0

== right eye: extrinsics through the left pose ==
mapping              handedness   direction   flip      p95     rms  used  baseline  rotation
shader k0 k1 k3 k4   as-recorded  left->right none  no match
shader k0 k1 k3 k4   flip yz      left->right rows     0.263   0.142    54   121.6mm  179.26deg
shader k0 k1 k3 k4   flip yz      right->left rows     5.245   4.439    54   121.6mm  179.26deg
```

要点：

- `corners N/M`：`N` 必须等于 `M`。少了说明板子出画、糊了，或 `--columns/--rows` 报错了。
- `lattice`：工具自己长出来的晶格尺寸。若等于 `(rows, columns)` 说明晶格轴与板轴转置了，工具会自动换取向，不用管。
- `flip`：两个探测器对同一块板的**编号方向**可能相反（一个从左上角开始，另一个从左下角开始）。这不是错误，工具会用左目解出的位姿把编号对回去，只搜索编号、不搜索位姿。出现 `rows` / `cols` / `both` 都正常，不需要干预。
- `used`：参与拟合的角点数。比 `corners` 少说明有角点被判为离群。
- `miss`：声明了但画面里没有的角点，正常应为 0。
- `no match`：按这组外参，棋盘根本投不到右目画面里——**这本身是证据**，`as-recorded` 在实测里就一直是 `no match`，因为 `Tcm` 那个 179° 旋转会把棋盘甩到相机背后。

---

## 5. 判定标准

| 结论行 | 含义 |
| --- | --- |
| `PASS` | P95 < 2 px **且** 另一套映射差 ≥ 3 倍，且最外角点 ≥ 40° |
| `INCONCLUSIVE` | P95 好看，但这个视角分不开假设。换位置重拍 |
| `FAIL` | 两套都 > 2 px。标定文件本身有问题，或板子不平/格子数报错 |
| `SKIPPED` | 右目没有可用角点，外参这一项没评 |
| `margin` | 选中的假设比次优好多少倍。低于 3 倍不要采信 |

一个位置两行都 `PASS` 才叫这个位置通过；会话级 `PASS` 还要求多个位置指向同一个答案。这时可以确定：

- 系数映射 = `shader k0 k1 k3 k4`；
- 外参 = `F` 共轭 + 左→右，即 `R' = F R F^T`、`t' = F t`，`F = diag(1,-1,-1)`。

---

## 6. 失败对照

| 现象 | 原因 | 处置 |
| --- | --- | --- |
| `only N corners found` | 板子不在画面、太小、糊、或格子数报错 | 调 `--exposure-min 0` 试试暗帧；确认板子落进视野；核对 `--columns/--rows` 是内角点 |
| `no frame with exposure >= 500` | 全是暗帧，或曝光字段解析错了 | 先跑 `tools/cv10_dataset.py validate` 看曝光分布 |
| 两套映射 `margin` < 3 | 视角太靠中心 | 把板子推向画面边角，重拍 |
| 所有外参都 `no match` | 右目没检测到板子，或 `--square-mm` 与真实不符到离谱 | 看 `right corners` 那一行 |
| 右目 `corners` 少于左目 | 板子有一部分出了右目画面 | 重拍，两只眼都要完整覆盖；外参这一项此时不可信 |
| 外参 P95 几十像素但看得到角点 | 右目只看到局部，编号对不回去 | 同上，把板子往画面中间收一点再推远 |
| `used` 明显少于 `corners` | 角点检出了但不像棋盘角（板子弯了/反光） | 重拍，硬底板，避开高光 |
| 左右 `lattice` 尺寸不同 | 一只眼只看到了板子的一部分 | 重拍，让两只眼都完整覆盖 |
| 不同位置选了不同映射 | 至少一个视角是巧合 | 三个位置都重新拍一遍，别只改其中一个 |

---

## 7. 没有硬件时的自检

### 完整链路

```bash
ctest --test-dir ../build/hand-pointer -R checkerboard --output-on-failure
```

它会用真实标定参数把棋盘渲染成 640×480 灰度图（同一套鱼眼模型），再完整跑一遍检测与求解，断言：

- 24/24 角点检出，晶格 6×4；
- 精确模型 P95 < 0.35 px，位姿误差 < 1.5° / 3 mm；
- 错误映射 P95 > 1 px 且比正确模型差 5 倍以上；
- 被裁掉一部分的板子仍能解出 < 0.35 px；
- 声明更大的板子时，缺失角点被正确计数；
- **双目**：把板子按 `F R F^T` 渲到两只眼，外参 P95 < 0.5 px；故意把晶格编号反向，测出来还是同一个外参；反向外参则差 3 倍以上。

### 造一段假的会话

`hand-pointer-synth-board` 用真实 `calibration.bin` 渲染出双目 `.hvrds`，可以直接喂给会话脚本，把整条「采集→校验→汇总」的接线跑通（不需要手机）：

```bash
../build/hand-pointer/hand-pointer-synth-board \
    --out /tmp/synth/captures/board-center.hvrds --theta-deg 0 --frames 4
../build/hand-pointer/hand-pointer-synth-board \
    --out /tmp/synth/captures/board-left-edge.hvrds --theta-deg 30 --distance-m 0.31 --frames 4
../build/hand-pointer/hand-pointer-synth-board \
    --out /tmp/synth/captures/board-right-edge.hvrds --theta-deg 45 --distance-m 0.30 --frames 4

./scripts/board-session.sh --check-only --session /tmp/synth --board 6x4
```

它渲染用的是工具随后要求解的那套模型，所以**只能验证接线，不能验证标定准不准**——这是它的全部用途。合成数据里 ±45° 只有一侧两只眼都能看到整块板，另一侧右目视场是空的，这不是故障。

---

## 8. 它不做什么

- **不细化标定**。只回答「这两套系数哪套对」，不给新系数。要拟合得先采多视角角点，再做 bundle adjustment。
- **单视角不能定系数**。平面位姿重拟合会把平滑的畸变误差吸收成一点缩放/平移，所以错误映射的残差（1.5 px）比原始偏差（远端约 16 px）小一个量级。多次不同位置的结果才有一致性可言。
- **`--square-mm` 写错不影响结论**。棋盘整体尺度与位姿平移是同一自由度，P95 看不出来，只有输出的距离会错。
- **没有真值就无法验证绝对精度**。这里验证的是「模型自洽 + 外参方向正确」，不是「标定到达了某个绝对精度」。
