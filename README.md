# HVR 三点手追探针

首版只把右手腕、食指指尖、拇指指尖转换成虚拟指针，不输出完整手部骨架。

## 主机测试

```bash
cmake -S hand-pointer -B build/hand-pointer -DCMAKE_BUILD_TYPE=Debug
cmake --build build/hand-pointer
ctest --test-dir build/hand-pointer --output-on-failure
cd hand-pointer
python3 -m unittest tests.test_cv10_dataset
```

## 棋盘标定校验

`hand-pointer-calib-check` 用一段棋盘采集判定两件独立的事：`calibration.bin` 的鱼眼系数属于哪种映射，`Tcm` 记录的是哪种外参约定。依据是重投影 P95 < 2 px，不是偏好。

一次采集只够筛查，所以验收走会话脚本：逐位置提示摆板子，每个位置采集 + 校验，最后用多个位置的一致性下结论。

```bash
./scripts/board-session.sh --su            # 默认 center,left-edge,right-edge
./scripts/board-session.sh --check-only --session ../captures/board-20261208-1500
```

结果落在 `captures/board-<时间>/`：`summary.md`、`summary.tsv`、逐位置的采集日志与校验日志。退出码 `0` 通过 / `1` 失败 / `3` 没结论 / `4` 没有数据。

单个位置也可以直接跑：

```bash
./build/hand-pointer/hand-pointer-calib-check \
    --dataset ../captures/board-corner.hvrds \
    --calibration dataset/calibration/calibration.bin \
    --columns 9 --rows 6 --square-mm 25 --summary
```

板子的**远端必须伸到画面边缘**（角点最外 ≥ 50°）：贴近光轴时两套映射的残差都是 0.13 px，分不开；推到 65° 才拉开到 0.16 px vs 1.51 px。拍摄要求、结论含义、失败对照见 `docs/checkerboard-check-runbook.md`。

没有硬件时可以造一段假的会话把接线跑通（只验证流程，不验证标定）：

```bash
./build/hand-pointer/hand-pointer-synth-board --out /tmp/synth/captures/board-center.hvrds --theta-deg 0
```

## 手追参考管线

把一段采集跑成「三维手位 + 捏合点击 + 相对光标」的固化入口。参数是实测定的，别再拼临时脚本：

```bash
PY=/tmp/hpvenv/bin/python          # 需要 numpy + opencv + mediapipe
$PY -m tools.hand_tracking ../captures/hand7.hvrds --trace /tmp/hand7.jsonl --video /tmp/hand7.mp4
$PY -m unittest tests.test_hand_tracking -v     # 纯数学部分，不需要 mediapipe
```

输出末尾的 `detection` 与 `ray gap` 两行决定这段采集能不能用（`both ≥ 90%`、失配中位 `≤ 5 mm`）。判读规则、每一级的理由、与 `core/` 里 C++ 模块的对应关系见 `docs/hand-tracking-pipeline.md`。

捏合判据（三维毫米 + 锁存）在 `core/src/pinch_state_machine.cpp` 里有同构实现，调参数要两处一起改：`PinchConfig` 与 `tools/hand_tracking/gesture.py`。改完用 `--gaps-out` + `hand-pointer-pinch-replay` 对一遍点击帧，别只跑单测。

三角化必须用鱼眼模型：这台 kit 的右目轴向相对左目外偏 44.9°，工作体积在左目 50–65°、右目 10–15°，用针孔 + radtan 会把 25 cm 的手放到 55 cm（指距翻倍、指针方向偏 13°）。`StereoTriangulator` 的第二个参数就是 `StereoCameraModel::kFisheyeKb4`，probe 已经这么建；四组真实像素的重建点在 `tests/test_stereo_triangulator.cpp` 里钉着 Python 参考值。

## Android 原生探针

```bash
NDK=/path/to/android-ndk
cmake -S hand-pointer -B build/hand-pointer-android \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-26 \
  -DANDROID_STL=c++_shared \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF
cmake --build build/hand-pointer-android
```

推包、采集、设备内校验、取回、本机校验可以一键完成（`--dry-run` 只打印命令）：

```bash
./scripts/android-capture.sh --frames 200 --su
```

`/dev/video*` 若是 `0666` 则不需要 `--su`。完整流程、失败判定与权限三种处境见
`docs/android-capture-runbook.md`。

手工命令：

```bash
su -c 'cd /data/local/tmp && LD_LIBRARY_PATH=/data/local/tmp \
  ./hand-pointer-probe capture 600 /data/local/tmp/session.hvrds'
su -c 'cd /data/local/tmp && LD_LIBRARY_PATH=/data/local/tmp \
  ./hand-pointer-probe calibration /data/local/tmp/calibration.bin'
```

接入 MediaPipe 后端后，启用 CMake 选项：

```bash
-DHAND_POINTER_WITH_MEDIAPIPE=ON
-DMEDIAPIPE_BACKEND_LIBRARY=/absolute/path/to/hvr_mediapipe_hand_backend.so
```

可选 smoke 命令：

```bash
su -c 'cd /data/local/tmp && LD_LIBRARY_PATH=/data/local/tmp \
  ./hand-pointer-probe backend-smoke \
  /data/local/tmp/hand_landmarker.task \
  /data/local/tmp/calibration.bin 150'

# 回放一段录制（同一批帧跑 C++，用来和 Python 参考逐帧对拍）
su -c 'cd /data/local/tmp && LD_LIBRARY_PATH=/data/local/tmp \
  ./hand-pointer-probe backend-smoke \
  /data/local/tmp/hand_landmarker.task \
  /data/local/tmp/calibration.bin --replay /data/local/tmp/hand7.hvrds'
```

末两行是验收块：`both_rate` / `ray_gap_median_mm` / `presses` 三个数与 `verdict PASS|FAIL`。回放结果拷回本机后：

```bash
/tmp/hpvenv/bin/python -m tools.hand_tracking.compare_probe \
  /tmp/hand7.cmp.jsonl /tmp/hand7.probe.txt
```

完整步骤（含后端 `.so` 的 bazel 构建、推包、判据与失败树）见 `docs/android-capture-runbook.md` §9。
