# CV10 采集与取回流程（adb）

目标：把 `hand-pointer-probe` 推到 OPPO PGEM10，采一段原始双目流，取回本机并校验。
所有命令都在 `hand-pointer/` 下执行。

> **路线变更（2026-12-15）**：本项目相机采集**统一切到免 root UVC 用户态取流，不再使用 `/dev/video2`**
> （方案与实测见 §9.35 ⑥⑦，最小验证 APK 在 `android/usb-probe/`）。本文中基于 `/dev/video2` 的命令与排查
> 保留作历史对照/诊断（`v4l2-min`、`hand-pointer-probe capture` 仍可用于验证内核 V4L2 健康度），新开发一律走 UVC 路径。

---

## 0. 为什么不能只 `adb push` 就跑

三件事会让“推上去直接执行”失败，先知道原因能省掉一轮试错：

| 依赖 | 说明 | 处理 |
| --- | --- | --- |
| `libc++_shared.so` | 构建用 `ANDROID_STL=c++_shared`，probe 的动态依赖里有它，而二进制**没有 RUNPATH** | 每次运行都要带 `LD_LIBRARY_PATH=/data/local/tmp/hand-pointer` |
| NDK 位置 | 当前 NDK 在 `/private/tmp/android-ndk-r27d/...`，**重启会被清掉** | 见 §1；丢了要重新解包并重配 |
| `/dev/video*` 权限 | `adb shell` 属于 `shell` 用户，能否打开视频节点取决于厂商 SELinux 策略 | 见 §5，这是采集路线的硬门槛 |

数据集大小：每帧 `615720` 字节（40 字节头部 + 615680 payload）。

- 200 帧 ≈ 123 MB
- 900 帧 ≈ 554 MB

---

## 1. 前置检查（4 条，30 秒）

```bash
# 1) 设备在线
adb devices -l

# 2) probe 是否需要重建
ls -l build/hand-pointer-android/hand-pointer-probe

# 3) NDK 还在
ls -d /private/tmp/android-ndk-r27d/android-ndk-r27d

# 4) 16 KB 页对齐（Android 16 设备必须看）
adb shell getconf PAGE_SIZE
/private/tmp/android-ndk-r27d/android-ndk-r27d/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-readelf \
  -lW build/hand-pointer-android/hand-pointer-probe | grep LOAD
```

第 4 条判定：

- `PAGE_SIZE=4096` 或 `16384` 都可以直接跑。`CMakeLists.txt` 的 `ANDROID` 分支已经无条件加 `-Wl,-z,max-page-size=16384`，三个 LOAD 段的 `Align` 实测都是 `0x4000`，两种页大小的设备都能 `exec`。
- 只有绕过 CMake 手工链接时才会回到老问题：4 KB 对齐的产物在 16 KB 页设备上 `exec` 阶段直接失败。

（2026-12-08 实测：`PGEM10` / Android 16 / `PAGE_SIZE=4096`，`Align=0x4000` 的 probe 正常运行。）

NDK 丢了的话，先重新解包到固定位置（不要放 `/tmp`），再重配。

---

## 2. 一键流程

```bash
./scripts/android-capture.sh --frames 200
```

它依次做：构建 → 推 probe 和 `libc++_shared.so` → 打印权限与 `/dev/video*` 状态 →
采集 → **在设备上先 inspect** → 拉回 `captures/` → 本地 `validate`。

如果 `/dev/video*` 是 `0660`（很可能是这种情况，README 里原本的命令就是 `su -c`），加 `--su`：

```bash
./scripts/android-capture.sh --frames 200 --su
```

先看命令不改设备：

```bash
./scripts/android-capture.sh --dry-run --frames 60
```

常用参数：`--frames N`、`--name NAME`、`--device /dev/videoN`、`--out DIR`、`--su`、`--skip-build`。

---

## 3. 手工逐条（排错时用）

```bash
REMOTE=/data/local/tmp/hand-pointer
NDK=/private/tmp/android-ndk-r27d/android-ndk-r27d
STL=$NDK/toolchains/llvm/prebuilt/darwin-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so

adb shell mkdir -p $REMOTE
adb push build/hand-pointer-android/hand-pointer-probe $REMOTE/
adb push $STL $REMOTE/
adb shell chmod 755 $REMOTE/hand-pointer-probe

# 权限与节点现状，出问题第一时间看这四行
adb shell id
adb shell getenforce
adb shell ls -lZ /dev/video*
adb shell df -h /data/local/tmp | tail -1

# 采集
adb shell "LD_LIBRARY_PATH=$REMOTE $REMOTE/hand-pointer-probe capture 200 $REMOTE/s1.hvrds /dev/video2"

# 先在设备上校验，数值不对就不用拉回来了
adb shell "LD_LIBRARY_PATH=$REMOTE $REMOTE/hand-pointer-probe inspect $REMOTE/s1.hvrds"

# 取回
mkdir -p captures
adb pull $REMOTE/s1.hvrds captures/s1.hvrds

# 本机复核
python3 tools/cv10_dataset.py validate --dataset captures/s1.hvrds
```

### 找不到正确的 video 节点时

probe 默认 `/dev/video2`。把 0~4 号节点各试 3 帧，能返回 `exposure_us` 且不报格式错误的就是它：

```bash
for n in 0 1 2 3 4; do
  printf '== /dev/video%s\n' "$n"
  adb shell "LD_LIBRARY_PATH=$REMOTE $REMOTE/hand-pointer-probe capture 3 /data/local/tmp/scan$n.hvrds /dev/video$n" 2>&1 | tail -2
done
```

判定依据：probe 的 `open()` 会回读格式并要求 `1280x481 YUYV / size=615680`，选错节点会直接打出 `unexpected camera format <w>x<h> fourcc=0x... size=...`。

---

## 4. 失败判定表

| 现象 | 判定 | 下一步 |
| --- | --- | --- |
| `CANNOT LINK EXECUTABLE ... libc++_shared.so` | 没设 `LD_LIBRARY_PATH`，或 STL 没推上去 | §3 重新推 |
| `open failed: open video device: Permission denied` | `shell` 用户打不开节点 | 加 `--su`，见 §5 |
| `su: not found` | 这台机器没有 root | §5 的硬门槛 |
| `unexpected camera format 1920x1080 fourcc=0x...` | 选错节点，或该节点被别的进程占用 | 换节点 / 关掉占用相机的进程 |
| `unexpected camera format 640x480 ...` | 节点是另一颗相机（非 CV10 双目） | 换节点 |
| `frame timeout` | 相机没出流：被占用、或 6DoF 套件没进入数据模式 | 断开重连 USB-C，确认套件已枚举 |
| `capture failed: VIDIOC_STREAMON` | 驱动拒绝启动流，通常仍是权限或独占 | §5 |
| `inspect` 报 `magic mismatch` | 拉回的是旧 `HVRY8DS1` 文件 | 重采，不要混用旧数据集 |
| `bright_ratio` ≈ 1.0 | 全是亮帧：本机没有曝光交替，或阈值需要上调 | 记录曝光分布后再定，不要先改阈值 |
| `bright_ratio` ≈ 0.0 | 全是暗帧：可能一直停在 IR 闪光阶段 | 同上，先看 `exposure_us_min/max` |
| `interval_max` ≈ 43 ms | **正常**，是亮帧 21 ms 曝光造成的固有时延 | 不用管，不要当成卡顿 |
| `dark_gap_max` ≫ `dark_gap_p50`（如 66.6 vs 22.25） | 丢了暗帧 | 重采一次；连续三次都这样就查线材/供电 |
| `dropped_bright_frames` > 0 | 亮帧槽位丢失，`average_fps` 会掉到 43 左右 | 丢帧 < 3% 可接受；更高就重采 |

**正常情况下**：`bright_ratio ≈ 0.33`（15 Hz 亮帧 / 45 Hz 传输），`exposure_us` 亮帧约 `21175`、闪光帧约 `121`。

### 实测帧节奏（2026-12-08，`PGEM10`，200 帧 / 4.6 s）

```
idx 0: 亮 expo=21175  t=0.00
idx 1: 暗 expo=121    t=43.13   ← 亮帧后固定 43 ms
idx 2: 暗 expo=121    t=65.38
idx 3: 亮 expo=21175  t=66.75   ← 下一个槽位
```

- 周期是 **亮 : 暗 : 暗**，亮帧严格 15 Hz（66.7 ms 一个槽位），暗帧 30 Hz，合计 45 Hz 交付。
- **亮帧之后的第一帧暗帧必然晚 43 ms**：21.2 ms 曝光加上读出占掉两个帧槽。所以 `interval_max` 天然落在 43 ms 附近，**这不是 USB 卡顿**。
- 判卡顿只看 `dark_gap_max`：正常 `22.25`，实测出现 `66.6`（正好 3 倍）说明那一段丢了 2 个暗帧；亮帧丢没丢看 `dropped_bright_frames`（同一段数据是 2）。
- `average_fps` 会显示 43.3 而不是 45——45 Hz 是标称交付率，丢帧会把它拉低，不是链路故障。
- **121 µs 那一档不可用**（2026-12-09 更正）：这档曝光短到只够拍主动发光的点（手柄的 IR LED），被动反光的手在里面全黑。`board-center` 逐帧统计：亮帧均值 **83/255**，暗帧 **3.2/255**（max≈130 全是热噪点），肉眼在回放里补不出内容，但算法拿不到任何信息。
- 所以早先这里写的"带 IR 照明的短曝光帧约 30 Hz"是**错的**（与上一行自相矛盾）。**手追只有 15 Hz 这一组可用**，延迟预算按 **66.7 ms** 算——既不是 30 Hz 也不是 45 Hz。

---

## 5. 权限：三种处境，只有一种能直接采

`adb shell ls -lZ /dev/video*` 的输出决定走哪条路：

| 节点权限 | 能否直接采 | 说明 |
| --- | --- | --- |
| `crw-rw-rw-`（0666） | ✅ | 直接跑 §2 |
| `crw-rw---- system camera`（0660） | ⚠️ 需要 `su` | `adb shell su -c '...'`；零售 OPPO 通常没有 |
| 节点根本不存在 | ❌ | 套件未枚举 / 内核无此驱动，先解决硬件枚举 |

如果报 `Permission denied` 但节点是 0660：

```bash
adb shell su -c "ls -lZ /dev/video*"          # 有没有 root
adb shell dmesg | grep -i avc | tail -20      # SELinux 拒绝记录
```

`avc: denied { read write } ... scontext=u:r:shell:s0` 说明是 SELinux 而不是文件权限；`setenforce 0` 需要 root，零售机不可行。

项目 README 里最早写的就是 `su -c 'cp /data/local/tmp ...'`，说明这条路作者已经走过一遍，所以先试 `--su` 而不是先怀疑权限模型。

**这是当前采集路线的硬门槛**：如果 `shell` 打不开节点，只能把采集搬进持有 camera 权限的进程（薄 APK + JNI 调同一份 `V4L2Source`），或者换工程机/root 机。**先花 5 分钟确认这一条，再谈标定板怎么拍。**

---

## 6. 采集参数建议

| 目的 | 帧数 | 说明 |
| --- | --- | --- |
| 曝光分布摸底 | 200（≈4.4 s） | 先跑这个，确认 `bright_ratio` 与曝光区间 |
| 标定板重投影 | 60–100（静态） | 亮帧约 20–33 张足够；板子必须**覆盖到画面边缘** |
| 手部数据 | 900 起 | ≈554 MB，先确认 `/data/local/tmp` 有空间 |

手部数据要能过 §8 的验收，现场三条：**距镜头 20–40 cm**（太近会出画、太远毫米判据开始抖）、**整只手进画面**（单眼 ±70°、但双目共视只 ±45°，30 cm 处约 60 cm 宽）、**别逆光**（手是剪影时 CLAHE 也救不回右目）。

标定板那次采集要额外记录（写进 session 旁边的 `.txt`）：

- 板子到眼镜的距离、板子格数/格长
- 板子相对镜头的姿态（正视 / 左倾 / 右倾 / 上仰 / 下俯，各拍一张）
- 环境光：室内灯是否关掉、是否有其他 IR 源

原因：`kSkipThirdRaw` 与 `kFirstFourRaw` 两种系数映射在画面中央只差 0.37 px、在 70° 处差 27.5 px。**只拍中间的话，两种映射都会“看起来对”，等于白采一次。**

标定板不需要手工重复这套流程：`scripts/board-session.sh` 会按位置逐个调本脚本采集，再把每个位置的校验结果汇总成一个结论，见 `docs/checkerboard-check-runbook.md`。

---

## 7. 门禁：相机与显示能不能同时工作

手追要在**戴着看画面的时候**用，而所有采集至今都是"只开相机、面板不亮"。一根线里其实是三条逻辑链路：**视频和媒体声音走 DP alt（SuperSpeed 差分对）**，UVC（640×480 YUY2 @45，221 Mbps）和 HID 走 USB 2.0 的 D+/D−，通话与麦克风另走 USB 音频（详见 §7.4）。两个投屏/OpenXR 项目又都在驱动面板。**如果面板一亮相机就掉帧或不出流，整条手追路线作废，与算法无关。**

因此这一步排在写任何检测器之前。任选一个显示路径（CV10 投屏 / Monado 会话），保持镜片有画面、音频在放，然后：

```bash
adb shell "ls -l /dev/video*"          # 节点还在不在
adb shell "LD_LIBRARY_PATH=/data/local/tmp $PWD/hand-pointer-probe capture 200 /data/local/tmp/cc.hvrds --su"
```

判定（和 §4 的基线逐项对比）：

| 指标 | 无显示时基线 | 有显示时合格线 |
| --- | --- | --- |
| `/dev/video2` | 存在 | 仍存在（不是消失或 EBUSY） |
| `bright_fps` | 15.0 | ≥ 14.5 |
| `dropped_bright_frames` | 0–2 / 200 帧 | ≤ 4 |
| `dark_gap_max` | 22.25 ms | ≤ 23 ms（出现 66.6 即丢帧） |
| `average_fps` | 43.3–45 | ≥ 42 |

### 7.1 实测结果（2026-12-09，OPPO PGEM10，面板 3200×1600@90 Hz 正在扫描）

| 条件 | 帧数 | `average_fps` | `bright_fps` | `dropped_bright` | `dark_gap_max` | 结论 |
| --- | --- | --- | --- | --- | --- | --- |
| 基线（历史，面板未驱动） | 200 | 45.00 | 15.01 | 0 | 22.25 | — |
| 显示开，无媒体播放 | 200 | **45.21** | 15.01 | **0** | 22.25 | **通过，与基线无差别** |
| 显示开 + 媒体播放（USB 音频接口在位） | 400 | 44.67 | 15.01 | 1 | 66.63 | 通过 |
| 显示开 + 媒体播放，暂停/恢复 | 600 | 43.10 | 15.01 | 11 | 133.25 | 可接受（≈3.7% 亮帧槽） |
| 显示开，USB 音频接口禁用 | 600 | 43.62 | 15.01 | 7 | 66.75 | 通过 |

> 表中"媒体播放"均由 `am start` 打开本地 wav。**事后核对：这些播放全部走 DP（`AudioOut_D/1D` → `AUDIO_DEVICE_OUT_HDMI`），USB 音频设备只是被枚举、并没有输出音频。**因此这几行的差异不能归因于"USB 音频数据"。

**结论一：DP alt 不吃 UVC 带宽。** 面板全速扫描时 `average_fps` 45.21、亮帧 0 丢失，和面板未驱动时完全一样。原因是物理隔离——DP 走 SuperSpeed 差分对，UVC/HID 走 USB 2.0 的 D+/D−，根本不在同一条链路上。原先"221 Mbps 挤爆 480 Mbps"的担心不成立。

**结论二（2026-12-09 更正）：媒体声音根本不走 USB。** 眼镜的 EDID（`/sys/class/drm/card0-DP-1/edid`）CEA 块里有 Audio Data Block `09 06 07` = LPCM 2ch、44.1/48 kHz、16/20/24-bit，另有 Speaker Allocation（FL/FR）；内核也注册了 `00-29: DISPLAY_PORT-RX msm_dp_audio_codec_rx_dai`。实测 `STREAM_MUSIC` 的设备就是 `hdmi(400)`，整机没有任何 USB 输出线程。**所以"USB 音频 1.5 Mbps 占 0.3% 带宽"这句话对媒体播放不成立——那段带宽根本没被占用。** 详见 §7.4。

**结论三：最早那 5 次卡死的归因已修正（与"音频数据占带宽"无关，与 USB 侧的枚举/端点动作有关）。** 5 次流卡死全部落在 **`1-1.1` 被 unbind/re-authorize，或媒体应用启动/退出**的邻近时刻；其中"相机先跑、随后启动播放器"两次必死。但既然播放走 DP、不碰 USB 音频端点，"端点 open/close 重置 hub 链路"这个解释站不住——更可能是我在两次失败之间对 `1-1.1` 做了授权切换（`echo 0/1 > .../1-1.1/authorized`），重枚举了内部 hub。反过来：

- 媒体已在播、等 2 s、再开相机 → 400 帧、600 帧各一次，都干净；
- 播放中途暂停/恢复 → 600 帧干净；
- 完全不开媒体 → 6/6 次开流全通过。

给应用的约束（按修正后的理解重写）：

1. **运行期不要动 `1-1.1`**：不 unbind、不重授权、不靠它切路由。那是重枚举整个内部 hub，UVC 必被连带打断。
2. **媒体音频用 DP**，不需要也不应该为了出声去碰 USB 音频端点。
3. 通话/麦克风只能走 USB UAC（DP 无回传通道）。通话场景（UAC capture + playback 同时）本轮没测，按下面的结论四保守处理。
4. 已补测：**相机先跑、第 2 s 起 DP 音频灌流 → 3/3 干净。** 所以"相机先跑再出声"在 DP 上没有风险；风险只出现在 USB 音频端点被打开时（约 20%）。

**追加实测（2026-12-09 11:30–11:35，VR 会话真正跑起来：Monado CV10 + `hello_xr`，面板 3200×1600@90 Hz）**

| 条件 | 次数 | 结果 |
| --- | --- | --- |
| 会话内，无 USB 音频 | 5 | **5/5 通过**（600 帧，43.6–44.1 fps，丢 0 亮帧槽） |
| 会话内，USB 音频端点灌流（`tinyplay -D 1 -d 0`，播放中 `cat /proc/asound/card1/stream0` = `Status: Running`） | 14 | **11 通过 / 3 卡死**（2 次在端点 open 后约 2 s，1 次在 8.3 s） |
| 会话内，DP 音频灌流（`tinyplay -D 0 -d 29`，相机跑到第 2 s 起播） | 3 | **3/3 通过** |

`dmesg` 里没有任何 host 侧 xhci/USB 错误（只有充电器日志），卡死依旧是**设备侧时钟停走**，与 §7.2 的识别一致。

**结论四：USB 音频端点一开，卡死概率约 20%，不是"必死"，也不是"安全"。** 三次卡死有两次紧贴端点 open（`SET_INTERFACE` 切换 altset）的时刻，说明风险在**打开/关闭**这个动作上，而不是数据流本身（11 次稳定跑完 13.6 s 的灌流）。所以：

- 投屏/串流的媒体声音**用 DP**，不要为了出声去动 USB 音频；
- 只有通话/麦克风必须用 USB，那就接受"偶发卡死 + 恢复命令"，并且**在会话开始前把音频张罗好**，不要在追踪中途开/关。

### 7.2 卡死的识别与恢复

`/dev/video2` **存在不等于流健康**：卡死时节点仍在、`capture` 仍能返回 buffer，但设备端时间戳不再前进。probe 已经把它变成显式失败（连续 48 帧时间戳不前进 → 退出并报 `the stream is wedged`），一次坏帧也可能直接带崩整次采集（实测第 255 帧帧号变成 `1903194222`、曝光 29554、时间戳跳 7e12 ms）。

恢复只需重新枚举相机那一支：

```bash
adb shell "su -c 'echo 0 > /sys/bus/usb/devices/1-1.3/authorized; sleep 1; \
                   echo 1 > /sys/bus/usb/devices/1-1.3/authorized; sleep 2; \
                   ls -l /dev/video2'"
```

USB 拓扑（同一台机器实测）：`1-1` 是眼镜内部 hub，下面 `1-1.1` USB 音频（`12d1:1092`）、`1-1.2` HID（`12d1:107e`）、`1-1.3` 相机（`12d1:3a09`，枚举名 "6DoF Gaming Kit"）。**只动 1-1.3，别整 hub 复位**，否则音频和 HID 一起掉。

### 7.3 自动曝光：会话内不漂，但每次起流要收敛 0.4 s

2026-12-09 实测（90 帧静场 + 400 帧推近），原判断"AE 在飘"要改：

- **档位是离散的**：观察到 21175 µs 与 10083 µs 两档（另有 121 µs 的欠曝帧）。同一会话内**不会来回跳**，起流时选定一档后就不再变——静场 24 个连续亮帧全在 49±1（±2%）。
- **起流后有约 6 个亮帧（0.4 s）的收敛过程**：亮帧均值走 `38 42 44 46 48 49 49 49…`，即头 0.4 s 亮度偏低最多 **29%**，之后稳定。
- 所以"角点精度 0.27→0.79 px 波动"更可能来自**每次采集开始时那 0.4 s 的重收敛**，而不是拍摄过程中的漂移。

两个修法，都不用碰固件：

1. **丢掉每次起流后的前 10 个亮帧**（或在 `VIDIOC_STREAMON` 后先空转 1 s 再开始记录）。建议无条件做。
2. 只有需要绝对可复现的光度时才考虑钉死曝光（`CT_AE_MODE` 设 manual + `CT_EXPOSURE_TIME_ABSOLUTE`）。**前提未验证**：这颗 UVC 是否暴露这两个控制项、固件是否允许改，都还没测；强改可能破坏设备自己的 A-frame 流程。另外固件本身就在 21175/10083 之间选档，钉死可能与它冲突。

另有一条顺带测出的结论：把眼镜从 1 m 推到 10 cm，工作帧的归一化亮度从 0.0081 只走到 0.0069，**没有 1/r² 的上升**——所以没有与镜头同轴的强补光在工作，工作帧主要是环境光。

**待验证**（2026-12-09 决定暂不深究）：工作帧的环境光里可见光/近红外各占多少；以及是否存在弱补光（把眼镜和一张纸一起蒙住即可判定，白天也能做）。这会影响"钉死曝光风险多大"，但不影响上面的第 1 条。

### 7.4 音频通路：媒体走 DP，通话/麦克风走 USB

一根线上三条逻辑链路，互不挤占：

| 用途 | 通道 | 证据 |
| --- | --- | --- |
| 视频 | DP alt（SuperSpeed 差分对） | 面板 3200×1600@90 Hz，`card0-DP-1` connected |
| 媒体声音 | **同一条 DP 链路的音频通道** | EDID CEA 块 Audio Data Block `09 06 07` = LPCM 2ch / 44.1、48 kHz / 16–24 bit + Speaker Allocation FL/FR；`/proc/asound/pcm` 有 `00-29 DISPLAY_PORT-RX`；`STREAM_MUSIC` 设备 = `hdmi(400)` |
| 通话、麦克风 | **USB UAC**（`12d1:1092`，card1 "HUAWEI GLASS CV10"，full speed 12 Mbps，48k/2ch/16bit，playback + capture） | `STREAM_VOICE_CALL` 设备 = `usb_headset`；DP 没有回传通道 |
| 相机、HID | USB 2.0（UVC `/dev/video2`、`12d1:107e`） | 见 §7.2 拓扑 |

**2026-12-09 主观听感测试**（3 段信号全部走 DP，`AudioOut_D` → HDMI，48 kHz / 24-bit packed）：

- 1 kHz 稳态 4 s：无咔哒、无噗声，底噪干净；
- 50 Hz → 10 kHz 对数扫频 8 s：高频段不发毛、不发劈；
- 100 Hz + 3 kHz 双音 4 s：无边带互调"嗡嗡"。

同时 `dmesg` 无 DP 音频 underflow / xrun 记录。**结论：这台机器（OPPO PGEM10）的 DP 音频可用，投屏/串流不需要为出声去动 USB。**

参考：`HUAWEI_CV10_EVO` rc.12 与 `CV10-projector` 都提供"优先 CV10 USB 扬声器"选项，起因是 **Fold7 上同一段媒体走 HDMI 会破音**，切 USB 才正常；实现是用 Shizuku（shell uid）反射调 `AudioManager.setPreferredDevicesForStrategy()` 把 `USAGE_MEDIA`/`USAGE_GAME` 钉到 USB 设备，退出时回滚。这是**针对 Fold7 的绕行**，不是"眼镜只能走 USB"；而且这两个项目都不跑相机，不能拿来证明"USB 音频 + UVC 共存"。

**这台机器上的补充（2026-12-09）**：Monado 首页的「VR 音频输出」显示为「CV10 USB 扬声器」，但真正进入 `hello_xr` 会话后，`STRATEGY_MEDIA` 的 `Selected Device` 仍是 `AUDIO_DEVICE_OUT_HDMI`、`STREAM_MUSIC` 仍是 `hdmi(400)`，`logcat` 全域也没有 `Cv10AudioRoute` 的写入记录 → **该偏好在这台机器上没有真正生效**（可能未授予 Shizuku，或只在特定入口触发）。所以 §7.4 的听感测试与上表的 DP 灌流都是真实 DP 路径；USB 那一组则是用 `tinyplay -D 1 -d 0` 直接向 UAC 灌流模拟的。

---

## 8. 采完之后：手追参考管线（已固化）

采集只是拿到数据。判一段手部采集**能不能用**、以及把「光标 + 捏合点击」跑出来，走固定入口：

```bash
cd hand-pointer
PY=/tmp/hpvenv/bin/python          # 需要 numpy + opencv + mediapipe

$PY -m tools.hand_tracking ../captures/hand7.hvrds \
    --trace /tmp/hand7.jsonl --video /tmp/hand7.mp4
```

输出末尾是验收块，**先看前两行**：

```
detection          left 100.0%   right 100.0%   both 100.0%
ray gap            median 1.0 mm   p90 14.1 mm   > 15 mm on 10.0% of both-eye frames
```

| 判定 | 阈值 | 处置 |
| --- | --- | --- |
| `both` ≥ 90% | 硬线 | 低于就重采：开灯、手退到 30 cm、让整只手进画面 |
| `ray gap` 中位 ≤ 5 mm | 硬线 | 超过说明双目对应点讲不通，三维指距全部不可信 |
| `> 15 mm` 占比 ≤ 15% | 软线 | 再高就会大段丢帧，点击出不来 |
| `pinch presses` = 实际捏合次数 ±1 | 结果线 | 差得多先查上面两行，别先调阈值 |

2026-12-09 的两段实测正好一好一坏，可以直接当对照：

| 指标 | hand7（可用） | hand8（不可用） |
| --- | --- | --- |
| 双目都检出 | 100% | **22.5%** |
| 射线失配中位 | 1.0 mm | **36.3 mm** |
| 深度中位 | 0.309 m | 0.239 m |
| 点击 | 4 次（134/159/174/197） | 0 次 |

hand8 是「手离镜头 23.9 cm + 严重逆光 + 左眼里手被切掉一半」，右目检出 22.5% 是根因，不是标定坏了（同一个 rig 在 hand7 上是 1.0 mm）。

hand8 之前会给出 1 次误触（帧 142）；把「按下前窗口必须满 5 帧」和「配对丢失即清空窗口」两条规则加进判据后变成 0 次——一串断断续续的双目帧凑不出可信中位数，本来就不该点出任何东西。**0 次点击不等于这段采集能用**，仍然按上面两条硬线判。

**不要去动 `--max-ray-gap` 来救一段坏采集**：门控是拒绝，不是修复，放宽只会把坏匹配放进来当点击。

完整参数、每一级的理由、以及和 C++ 模块的对应关系见 `docs/hand-tracking-pipeline.md`。纯数学部分有单测，不需要 mediapipe：

```bash
$PY -m unittest tests.test_hand_tracking -v
```

### 8.1 与采集流程的四条交叉约束

1. **预滚不是跳过。** 起流后前 10 个亮帧 AE 还没收敛（亮度最多偏低 29%），不能测——但**必须喂给检测器**。直接切掉会让 MediaPipe 丢锁：hand8 左眼从 222/222 掉到 151/222。管线里 `--warmup 10` 就是这个意思。
2. **C++ 的 `PinchStateMachine` 已与参考实现同构**（毫米 + 锁存 + 满窗口 + 丢失释放），改参数请两处一起改：`PinchConfig` 与 `gesture.PinchConfig`。
3. **三角化必须用 `StereoCameraModel::kFisheyeKb4`。** 默认值是针孔 + radtan，在这台 kit 上不是「差几个像素」：右目在工作体积里是 10–15°、左目 50–65°，针孔会把 25 cm 的手放到 55 cm，指距翻倍、指针方向偏 13°，而且最近点投不回 2 px 门限、直接判 `valid = false`。probe 里已经显式传了这个参数，改代码时别把它删了。
4. **采手部数据前把音频张罗好。** USB 音频端点在会话中开/关有约 20% 概率打死 UVC（§7.1 结论四），正在捏合时掉流就整段作废。

本机跑通之后要上机的那一套（构建后端 `.so` → 推包 → 回放对拍 → 实时一次）在 §9，含逐步命令与失败树。

---

## 9. 上机验收：让 C++ 那套跑起来并与参考对拍

目的只有一个：确认设备上跑的 `StereoTriangulator(kFisheyeKb4)` + `PinchStateMachine`（毫米 + 锁存）与 `tools/hand_tracking` 的 Python 参考**在同一批帧上给出同一批点击**。

### 9.0 现在缺什么（2026-12-09 实查）

| 项 | 状态 | 影响 |
| --- | --- | --- |
| 设备 | PGEM10 在线（`192.168.3.4:5555`） | 就绪 |
| NDK r27d | `/private/tmp/android-ndk-r27d/android-ndk-r27d` | 重启会被清掉 |
| JDK | **已装**：`~/hvrg/jdk17`（解包，未进 `/Library`） | 就绪 |
| bazel | **已装**：`~/hvrg/bin/bazelisk` → 6.5.0 | 就绪 |
| `hvr_mediapipe_hand_backend.so` | **已产出** 27.4 MB，aarch64，`hand_pointer` 符号 48 个 | 就绪 |
| `hand-pointer-probe`（带后端） | **已链接**，`DT_NEEDED` 含 `hvr_mediapipe_hand_backend.so` | 就绪 |
| `libopencv_java4.so` | 后端 `.so` 的硬依赖，**不在 §9.3 旧清单里** | 上机前要一起推 |

`capture` / `inspect` / `calibration` 三个子命令今天就能跑，手部那条链要先补 §9.1。另外 probe 的 MediaPipe 分支此前**从未编译成功**（`const auto observation` 拿到的 `optional` 只读，后面却要写关节位置），本轮已修——所以不要在 §9.2 里被其他编译错误误导成自己带进来的。

2026-12-09 下午这一趟实际走完了 §9.1 → §9.2：构建 40 min（含三次失败重试），后端 `.so` 与 probe 都已产出。过程中修掉两个**产物级**缺陷（不是环境问题，见 §9.1.2），它们才是「上一轮 `.so` 编不出来」的真正原因。

### 9.1 构建后端 `.so`（一次性，估算 40–90 min）

```bash
# JDK 17：解包 pkg 的 payload，不装进 /Library（sudo 在这台机器上不可用）
pkgutil --expand-full ~/hvrg/OpenJDK17U-jdk_x64_mac_hotspot_17.0.21_9.pkg /tmp/jdkpkg
mv /tmp/jdkpkg/expanded/net.temurin.17.jdk.pkg/Payload/Library/Java/JavaVirtualMachines/temurin-17.jdk \
   ~/hvrg/jdk17
~/hvrg/jdk17/Contents/Home/bin/java -version    # 17.0.21

# bazelisk：单文件 Go 二进制，省掉 brew 的源码编译
mkdir -p ~/hvrg/bin
curl -fsSL -o ~/hvrg/bin/bazelisk \
  https://github.com/bazelbuild/bazelisk/releases/latest/download/bazelisk-darwin-amd64
chmod +x ~/hvrg/bin/bazelisk

cd ~/hvrg/hand-pointer/third_party/mediapipe-src
export JAVA_HOME=$HOME/hvrg/jdk17/Contents/Home
export ANDROID_NDK_HOME=/private/tmp/android-ndk-r27d/android-ndk-r27d
export PATH=$HOME/hvrg/bin:$JAVA_HOME/bin:$PATH

env -u NODE_OPTIONS -u ELECTRON_RUN_AS_NODE \
  bazelisk build -c opt --config=android_arm64 \
  --repo_env=HERMETIC_PYTHON_VERSION=3.11 \
  --xcode_version_config=//hvr_backend/local_toolchain:host_xcodes \
  --jobs=4 --local_ram_resources=12288 \
  --linkopt=-Wl,-z,max-page-size=16384 \
  --linkopt=-Wl,--no-gc-sections \
  //hvr_backend:hvr_mediapipe_hand_backend.so
```

产物：`bazel-bin/hvr_backend/hvr_mediapipe_hand_backend.so`。三个必须照抄的细节：

- `.bazelrc` 里写着 `build --jobs 128`，这台是 4 核 16 GB。不覆盖会在链接阶段被 OOM 杀掉——上一轮就停在这里：参数文件生成了、`.so` 没有。`--jobs=4 --local_ram_resources=12288` 是必需项，不是调优。
- `api_level` 在 `WORKSPACE` 里写死 26，`rules_android_ndk` 只读 `ANDROID_NDK_HOME`，别指望 `ANDROID_NDK_ROOT`。
- **`.so` 自己也要 16 KB 对齐**：probe 侧 `CMakeLists.txt` 已无条件加 `-Wl,-z,max-page-size=16384`，`.so` 不会继承。校验：

```bash
$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-readelf \
  -lW bazel-bin/hvr_backend/hvr_mediapipe_hand_backend.so | grep LOAD   # Align 应为 0x4000
```

#### 9.1.1 三个失败点（2026-12-09 实跑记录，都不是项目问题）

第一次真跑时连续被三处环境问题挡住，逐条记下来省得重踩：

| 阶段 | 报错 | 原因 | 处置 |
| --- | --- | --- | --- |
| WORKSPACE 求值，7.5 min | `Could not find requirements_lock.txt file matching specified Python version. Specified: 3.13` | `WORKSPACE` 里 `default_python_version = "system"`，把宿主 3.13 当默认，而 MediaPipe 只带 3.9–3.12 的 lock | `--repo_env=HERMETIC_PYTHON_VERSION=3.11`（`python_repo.bzl` 顶部注释给的正规开关，不必改 `WORKSPACE`） |
| 拉 `@npm`，22 min | `yarn install` → `No such file or directory (os error 2)`，trace 落在 `node-brokered-fs-shim.cjs` | 宿主把 `NODE_OPTIONS=--require=.../node-language-shim.cjs` 注进了所有 node 子进程，bazel 的 yarn 也被注入，fs 调用被代理后失败 | 用 `env -u NODE_OPTIONS -u ELECTRON_RUN_AS_NODE` 起 bazel，并先 `bazelisk shutdown` 让 server 丢掉旧环境 |
| 解析宿主工具链，3 min | `Xcode version must be specified to use an Apple CROSSTOOL` | 本机只有 CommandLineTools、无 Xcode.app，`xcode-locator` 在 LaunchServices 层直接失败（`kLSApplicationNotFoundErr`），`local_config_xcode` 生成空配置 | `--xcode_version_config=//hvr_backend/local_toolchain:host_xcodes`，见下 |

第三处需要一个静态版本配置。`hvr_backend/` 是本仓库自己的 overlay（不属上游 v0.10.21），放在这里不污染上游：

```python
# hvr_backend/local_toolchain/BUILD
xcode_version(
    name = "clt_14_3_1",
    version = "14.3.1",                  # pkgutil --pkg-info=com.apple.pkg.CLTools_Executables
    default_ios_sdk_version = "16.4",
    default_macos_sdk_version = "13.3",
)

xcode_config(
    name = "host_xcodes",
    default = ":clt_14_3_1",
    versions = [":clt_14_3_1"],
)
```

交叉编译到 `android_arm64` 时宿主工具链只用来编 `protoc` 这类 host 工具，版本号不进产物，给静态值无副作用。**注意 `xcode_config` 的 `versions` / `default` 要的是 `xcode_version` 目标的 label，不是一个版本字符串**——直接写 `"14.3.1"` 会报 `target '//...:14.3.1' does not exist`。

排这三处时别用完整编译去试错：加 `--nobuild` 只做分析，几十秒就能判定（`INFO: Build completed successfully, 0 total actions` 即分析通过）。

#### 9.1.2 两个产物级缺陷（真正让 `.so` 不可用的原因）

环境关过了之后还有两道，性质和上面不同：上面是环境不对，这两条是**规则本身产不出可用产物**，所以前几轮无论重试多少次都不会成功。

**一、`linkshared` + 依赖库 → 对象被惰性提取，一个都进不来。**

原写法是 `cc_binary(linkshared=True, deps=[":hand_pointer_mediapipe"])`。bazel 链接时把依赖目标的 `.o` 包进 `--start-lib/--end-lib`（实测参数文件里有 566 组），那是**惰性提取**：只有能解析某个未定义符号的成员才会被拉进产物。这个 `.so` 没有 `main`、内部也没有任何引用指向 `MediaPipeSingleViewDetector`，于是整批对象一个都不被提取——产物 25 MB，看起来正常，但 `llvm-nm` 里 `hand_pointer` 命名空间符号数为 **0**，probe 侧必然 undefined。

注意 `--no-gc-sections` 治不了这个：GC 是「已进来的对象再删段」，这里是「根本没进来」。

修法是把源文件挂到 `cc_binary` 自己的 `srcs`——直接输入不参与惰性提取：

```python
cc_binary(
    name = "hvr_mediapipe_hand_backend.so",
    linkshared = True,
    srcs = ["hand_backend.cpp", "image_conversion.cpp",
            "mediapipe_hand_backend.cpp"] + glob(["include/hand_pointer/*.h"]),
    linkopts = ["-Wl,--no-gc-sections"],
    copts = ["-std=c++17"],
    includes = ["include"],
    deps = [...],
)
```

`--no-gc-sections` 仍然要留：对象进来之后，`.bazelrc` 的 `-Wl,--gc-sections`（android config 第 48 行）还会把「入口无人引用」的段当死代码删掉。而且**目标的 `linkopts` 排在 `.bazelrc` 之后并不保险**——实测参数顺序是 `--gc-sections --no-gc-sections --gc-sections`，最后一个生效，所以命令行必须再补一条 `--linkopt=-Wl,--no-gc-sections` 压住它（见 §9.1 的命令）。

验证产物有没有真内容，别只看大小：

```bash
llvm-nm --defined-only bazel-bin/hvr_backend/hvr_mediapipe_hand_backend.so | grep -c hand_pointer   # 应为 48
llvm-nm -D --defined-only ... | grep -c SingleViewDetector                                          # 应为 10
```

**二、CMake 把全路径改写成 `-l`，而产物没有 `lib` 前缀。**

`target_link_libraries(probe PRIVATE ${MEDIAPIPE_BACKEND_LIBRARY})` 传全路径会被 CMake 改写成 `-L<dir> -lhvr_mediapipe_hand_backend`；lld 按 `-l` 只找 `libhvr_mediapipe_hand_backend.so`，而 bazel 产出的是 `hvr_mediapipe_hand_backend.so`，于是 `unable to find library`。改用精确文件名：

```cmake
get_filename_component(_hvr_backend_dir "${MEDIAPIPE_BACKEND_LIBRARY}" DIRECTORY)
get_filename_component(_hvr_backend_name "${MEDIAPIPE_BACKEND_LIBRARY}" NAME)
target_link_directories(hand-pointer-probe PRIVATE "${_hvr_backend_dir}")
target_link_libraries(hand-pointer-probe PRIVATE "-l:${_hvr_backend_name}")
```

`-l:` 还有个副作用是正需要的：该 `.so` 没有 SONAME，这样 `DT_NEEDED` 正好是文件名本身（而不是宿主机绝对路径），设备上靠 `LD_LIBRARY_PATH=$REMOTE` 就能解析。

另外两处 API 漂移也一并修了（`RunningMode` 在 `tasks::vision::core` 而非 `tasks::core`；`ImageFormat::SRGB` 无 `k` 前缀）。

### 9.2 构建 probe（带后端）

```bash
cd ~/hvrg
NDK=/private/tmp/android-ndk-r27d/android-ndk-r27d
SO=$PWD/hand-pointer/third_party/mediapipe-src/bazel-bin/hvr_backend/hvr_mediapipe_hand_backend.so

cmake -S hand-pointer -B build/hand-pointer-android \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 \
  -DANDROID_STL=c++_shared -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF \
  -DHAND_POINTER_WITH_MEDIAPIPE=ON -DMEDIAPIPE_BACKEND_LIBRARY="$SO"
cmake --build build/hand-pointer-android -j 8
```

构建目录是**仓库根**下的 `build/hand-pointer-android`（`scripts/android-capture.sh` 的默认值），不是 `hand-pointer/build`。

这是 android arm64 产物，**在 mac 上跑不起来**（`Exec format error`），别指望本地执行看用法。用法检查放到设备上（§9.4 第一步），本地只做静态确认：

```bash
BIN=build/hand-pointer-android/hand-pointer-probe
RE=$NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin/llvm-readelf

$RE -dW $BIN | grep NEEDED      # 必须出现 hvr_mediapipe_hand_backend.so，没有就是后端没进去
$RE -dW $BIN | grep -c RUNPATH  # 应为 0
$RE -lW $BIN | grep LOAD | awk '{print $NF}' | sort -u   # 应为 0x4000
strings $BIN | grep -c backend-smoke                    # 应为 3（含 --replay 那条用法）
```

### 9.3 推包

```bash
cd ~/hvrg
REMOTE=/data/local/tmp/hand-pointer
NDK=/private/tmp/android-ndk-r27d/android-ndk-r27d
STL=$NDK/toolchains/llvm/prebuilt/darwin-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so
# 后端 .so 的 DT_NEEDED 里硬依赖 opencv，缺了它 probe 一启动就 dlopen 失败
CV=$PWD/hand-pointer/third_party/mediapipe-src/bazel-out/arm64-v8a-opt/bin/_solib_arm64-v8a/_U@android_Uopencv_S_S_Clibopencv_Uarm64-v8a___Usdk_Snative_Slibs_Sarm64-v8a/libopencv_java4.so

adb shell mkdir -p $REMOTE
adb push build/hand-pointer-android/hand-pointer-probe $REMOTE/
adb push hand-pointer/third_party/mediapipe-src/bazel-bin/hvr_backend/hvr_mediapipe_hand_backend.so $REMOTE/
adb push hand-pointer/models/hand_landmarker.task $REMOTE/
adb push hand-pointer/dataset/calibration/calibration.bin $REMOTE/
adb push captures/hand7.hvrds $REMOTE/   # 验收 A 的正面对照
adb push captures/hand8.hvrds $REMOTE/   # 反向对照：必须 FAIL
adb push $STL $REMOTE/
adb push "$CV" $REMOTE/
adb shell chmod 755 $REMOTE/hand-pointer-probe
```

`libc++_shared.so` 和后端 `.so` 都靠 `LD_LIBRARY_PATH=$REMOTE` 找，两个二进制都没有 RUNPATH。

`libopencv_java4.so` 容易被漏掉：它不在 probe 的 `DT_NEEDED` 里，而在**后端 `.so` 的** `DT_NEEDED` 里，所以 `readelf` 查 probe 看不出来。查法：

```bash
llvm-readelf -dW $REMOTE/hvr_mediapipe_hand_backend.so | grep NEEDED
# 应含 libopencv_java4.so / libEGL.so / libGLESv2.so / libandroid.so / liblog.so
```

**必须是 `$CV` 那一份，不能随手拿手机上的。** 手机上 `/product/app/AIUnit/lib/arm64/` 也有一份同名库（17.8 MB，2025-11 的 OpenCV），版本和后端编译时用的不是同一个：换上去 `dlopen` 照样成功、MediaPipe 也照样建好两个 landmarker，**崩在第一帧的 `detect()` 里**：

```
#00 libopencv_java4.so  #01 hvr_mediapipe_hand_backend.so  #02 hand-pointer-probe
signal 11, fault addr 0x000000080000000008
```

症状很像 ABI 不匹配（时间戳一对不上就会怀疑 exe 与 `.so` 不同步、甚至去重建 40 min 的后端），实际只是推错了一份 OpenCV。判据：`bazel-out/.../libopencv_java4.so` 是 **20.9 MB**、`AIUnit` 那份是 **17.8 MB**。

### 9.4 设备内预检（还不涉及手）

```bash
# 1) 标定解析：baseline 必须是 0.12160 m
adb shell "LD_LIBRARY_PATH=$REMOTE $REMOTE/hand-pointer-probe calibration $REMOTE/calibration.bin"

# 2) 相机与曝光：20 帧够用
adb shell "su -c 'LD_LIBRARY_PATH=$REMOTE $REMOTE/hand-pointer-probe capture 20 $REMOTE/pre.hvrds /dev/video2'"
adb shell "LD_LIBRARY_PATH=$REMOTE $REMOTE/hand-pointer-probe inspect $REMOTE/pre.hvrds"
```

判据：baseline 对得上；`inspect` 的 `bright_ratio` 占多数、`exposure_us` 落在 21175 或 10083（121 µs 那档全是噪点，见 §7.3）。`open camera failed` 基本就是 `/dev/video*` 0660，加 `su -c`。

### 9.5 验收 A：回放对拍（决定性的一条）

同一段 hand7：设备跑 C++，本机跑 Python，逐帧比。

```bash
# 设备（输出重定向到本机文件）
adb shell "LD_LIBRARY_PATH=$REMOTE $REMOTE/hand-pointer-probe backend-smoke \
  $REMOTE/hand_landmarker.task $REMOTE/calibration.bin --replay $REMOTE/hand7.hvrds" \
  > /tmp/hand7.probe.txt 2> /tmp/hand7.probe.err

# 尾部加 --no-clahe 关掉 CLAHE 变体，用来 A/B 归因（见 §9.5.2）
# 尾部加 --side-gate=<geometry|strict|lenient|off> 换手性判据（见 §9.9.1）
# 尾部加 --max-missing-ms=<ms> --min-missing-frames=<n> 设丢检容忍（见 §9.9.2）

# 本机参考
cd ~/hvrg/hand-pointer
PY=/tmp/hpvenv/bin/python
$PY -m tools.hand_tracking ../captures/hand7.hvrds --trace /tmp/hand7.cmp.jsonl

# 对拍
$PY -m tools.hand_tracking.compare_probe /tmp/hand7.cmp.jsonl /tmp/hand7.probe.txt
```

正常输出（本机用合成轨迹验过通/败两条路径）：

```
frames         python 190   probe 190   common 190
paired         python 190   probe 190   (only python 0 / only probe 0)
ray gap        median |delta| 0.00 mm   p90 0.00 mm   on 190 paired frames
presses        python [134, 159, 174, 197]
               probe  [134, 159, 174, 197]   matched
verdict        PASS
```

| 判据 | 阈值 | 不达标说明什么 |
| --- | --- | --- |
| 公共帧 | = Python 帧数（190） | probe 提前退出：看 `/tmp/hand7.probe.err` |
| `ray gap` 中位 \|Δ\| | ≤ 0.5 mm（见下方注意） | KB4 或 `R.T` 方向接错，几何没对齐 |
| 点击帧 | 完全一致（允许少 1 次，不允许多） | 多出来的点击是假阳性，比漏点严重 |
| `verdict` | `PASS` | — |

**0.5 mm 这条只在两边喂同一批像素时成立**。上面那段「正常输出」是合成轨迹跑的（两边同一像素，所以是 0.00）。真实设备上 C++ 的 landmark 来自 tasks `HandLandmarker`、Python 来自 `mp.solutions.hands`，两个实现同一帧就差约 1 px：2026-12-09 实测 `ray gap` 中位 \|Δ\| **2.24 mm**（参考 0.99 mm / C++ 3.01 mm），`depth` 中位 \|Δ\| 0.41 cm。这不是几何问题——同一批像素下 C++ 三角化与 Python 的差是 0.5 mm（`tests/test_stereo_triangulator.cpp` 的四组真实像素就是这么验的）。
所以要么把这条改成「同像素回灌」的比较（另配一个 pairer-replay），要么按跨实现容差重定（2.5 mm 量级）。现在这条对真实设备是**必不过**，别拿它当几何失败的证据。

**`paired` 两边不相等是预期的**：C++ 检测器置信度 0.5（Python 0.4）、`num_hands` 2（Python 1）。检出率留给 §9.6。

#### 9.5.1 拒绝帧的诊断行

回放里每一帧被拒都自解释，不需要改代码重新猜：

```
frame=154 i=49 left_candidates=1 right_candidates=1 no_right_pair
  pinch=pinched reason=coasting missing=2
  rejects=triangulation_invalid:1 worst=triangulation_invalid
  lscale_px=161.404 rscale_px=159.09 scale_ratio=1.01455 epi_px=6.40923
  lconf=0.940415 rconf=0.950856 lside=R rside=R
  bad_landmark=wrist tri_reject=reprojection_error
  tri_pos=0.190923 0.183166 0.128078 reproj_px=3.21133 tri_gap_mm=5.85758
```

读法：

| 字段 | 含义 |
| --- | --- |
| `pinch=/reason=/missing=` | 状态机在这一帧的处置。被拒帧是状态唯一会变陈旧的地方，所以它必须写在这条线上：`reason=coasting missing=2` 是「丢了 2 帧，还按捏住算」，`reason=no hand` + `pinch=open` 才是真的放手了（见 §9.5.3） |
| `rejects=` | 本帧参与配对的每个组合各自卡在哪一道；`no_candidates` 是一个候选都没有 |
| `worst=` | 走得最深的那一个组合的原因（浅的组合在被拒时还没量到数，所以它们的数字没有意义） |
| `lscale_px/rscale_px` | 两眼 ROI 的 `hand_scale_px`，比值门 0.67–1.50 |
| `epi_px` | 极线距离，门 40 px。**针孔路径量的是 Sampson 距离，对称基线下比真实垂距小 √2 倍**；鱼眼路径是射线扫描的真实像素距离，没有这个因子 |
| `bad_landmark` | 三角化先查 `wrist`、再 `index_tip`、`thumb_tip`，这里是第一个失败的 |
| `tri_reject` | `unproject_failed`（像素越出标定视野）/ `parallel_rays` / `behind_camera` / `too_far` / `outside_model`（重投影落到 theta 钳外）/ `reprojection_error`（两眼对不上同一个三维点） |
| `tri_pos` | 拒绝时仍把已算出的三维点带出来，可以直接看它放在哪 |
| `reproj_px` | 两眼中较大的重投影误差，门 2.0 px |

`tri_reject` 分得开很重要：`outside_model` 是标定/位姿问题，`reprojection_error` 是 landmark 或配对问题，两者的修法完全相反。

**反向对照也要跑一次**：`--replay hand8.hvrds` 必须给 `FAIL`。一个把坏采集也判 `PASS` 的验收等于没有验收。

2026-12-09 实测 hand8（补上 CLAHE、门 12px 之后）：`both_rate=64.4%`（右眼 72/222 帧零候选）、`ray_gap` 中位 2.73 mm、`presses=2` → `FAIL`。

注意**不要再用「点击必须是 0」当反向判据**。补 CLAHE 之前 hand8 双目都只检出 22.5%，0 点击；现在它能看到 68% 的帧，而看到的那些帧几何是正常的（`ray_gap` 最大 5.6 mm），所以给出 2 次点击并不算误触。hand8 之所以仍判失败，是因为手有三分之一的帧根本没被看见——这个量由 `both_rate` 表达，所以**先看 `both_rate` 再看点击数**。

#### 9.5.2 CLAHE 变体的 A/B（同一二进制、同一采集）

后端每眼跑两套 landmarker（raw + CLAHE），每帧都跑，按与上一帧指尖位移择优选一。开关在尾部：`--no-clahe`。

| 配置 | 双眼都检出 | 接受 | `both_rate` | gap 中位 | `presses` | `rate_hz` |
| --- | --- | --- | --- | --- | --- | --- |
| `--no-clahe` | 152/190（左眼 38 帧零候选） | 26 | 13.7% | 3.03 mm | 0 | 3.54 |
| CLAHE + 门 2.0px（旧默认） | **190/190** | 28 | 14.7% | 3.34 mm | 0 | 1.60 |
| CLAHE + 门 4px | 190/190 | 179 | 94.2% | 2.95 mm | 1 | 1.79 |
| CLAHE + 门 5px | 190/190 | 183 | 96.3% | 2.97 mm | 1 | 1.71 |
| CLAHE + 门 12px（现默认） | 190/190 | **190** | **100%** | 3.01 mm | **3** | 1.67 |

两条结论：

1. **CLAHE 把「左眼漏检」彻底解决了**（38 帧连续零候选 → 0 帧），代价是 2.2× 推理时间。
2. **重投影门是 `presses=0` 的真正原因，比检出更致命**。4px/5px 门下 `both_rate` 已经 94–96%，`presses` 却还是 1：因为被这道门拒掉的帧**恰好分布在捏合发生的时刻**（指尖重叠时 landmark 最不稳），而拒一帧会 `force_release` 并清掉锁存 `armed_`，重装又要求 gap > 55 mm——手停在 30 mm 时就再也装不上，后续所有点击全丢。门开到 12px 后 `presses` 才回到 3。

所以这个默认值不是「调到能过」：它是**退化保护**，量级对着捏合状态机已有的 15 mm 射线门（0.3 m 处约 12 px）。把门当验收阈值用是设计错误——项目自己的诚实指标是 `ray_gap_mm`。

参考管线在 hand7 上左眼**恒选 CLAHE**（190 帧里 raw 一次都没有），这就是为什么后端只喂 raw 会成段丢锁。

#### 9.5.3 锁存容忍度的 A/B（当时是 `--max-missing-frames`，现已换成毫秒）

`PinchStateMachine` 收到 `found=false` 时会 `force_release`，而 `force_release` 顺手把 `armed_` 也清了；重装要求 gap > 55 mm。手停在 30 mm 捏着、或者正从张开向下闭合的过程中，一次丢检就把锁存打断，**这一下点击不是延迟，是直接没了**。当时的规则是「连续 `max_missing_frames` 帧（默认 3）拿不到可用观测才放手」，中间的帧 `reason=coasting`，状态、锁存、中位窗口都不动。**这条后来被推翻了**：帧数跟着帧率漂（1.67 Hz 下 3 帧 = 1.8 秒，20 fps 下 = 150 ms），已换成 `max_missing_ms=450` + 一帧地板，见 §9.9.2；下表是当时那个版本的数据，保留作对照。

证据（2026-12-09，同一二进制、同一段 hand8，只改这一个开关）：

| `--max-missing-frames` | `both_rate` | gap 中位 | `presses` | `releases` | `i=174..178` 的行为 |
| --- | --- | --- | --- | --- | --- |
| 0（旧行为） | 64.4% | 2.73 mm | 2 | 1 | i=174 一丢就 `pinch=open`，那次按压被打断 |
| 3（现默认） | 64.4% | 2.73 mm | 2 | 1 | i=174/175 滑行、`pinch=pinched`，i=176 恢复，i=181 才是真的张开释放 |

两档的 `presses` 和 `releases` **数量一样**，差别在「释放是谁引起的」：`0` 那次是丢帧造成的假释放，`3` 那次是手真的张开了。这类差别在计数上看不见，只能看 `reason=`。

hand7 上两档**逐帧完全一致**（`diff` 为空）：它补完 CLAHE 后 190 帧里一个拒绝帧都没有，根本走不到这条分支。所以这条改动的收益不会体现在 hand7 的数字上，而是出现在**会零星丢检的采集**（45 cm、侧光、挥动）里。

阈值怎么定的，不要拍脑袋：先统计同一段回放的连续拒绝长度（hand8 是 1,1,1,2,2,72 帧）。3 帧吃掉前五个短的、保留那个 72 帧的——说明「该松的时候还是会松」。下面这段可以直接复用：

```bash
grep -o "i=[0-9]* .*no_right_pair" /tmp/hand8.probe.txt | ...
# 或直接看 missing= 的峰值：连续拒绝里最后一行 missing 就是该次的长度
```

**`kBadRayGap`（射线失配）不计入这个计数。** 手是被看见的，只是深度不可信，`update()` 里那段注释写着「the gate rejects, it does not repair」；连续几十帧深度坏要不要放手是另一个决策，等 45 cm 采集看到实际连续长度再定。`found=true` 但坐标非有限（NaN）算丢检，因为下游用不了这一帧。

### 9.6 验收 B：实时一次，5 次捏合

```bash
adb shell "su -c 'LD_LIBRARY_PATH=$REMOTE $REMOTE/hand-pointer-probe backend-smoke \
  $REMOTE/hand_landmarker.task $REMOTE/calibration.bin 150 /dev/video2'" | tee /tmp/live.probe.txt
```

手放在 30 cm、整只手进画面，按 5 次捏合。末两行：

```
backend-smoke complete source=camera processed=150 accepted=... both_rate=... ray_gap_median_mm=... presses=5 releases=5 rate_hz=...
verdict PASS (both_rate>=0.90 and ray_gap_median_mm<=5.0)
```

| 判据 | 阈值 |
| --- | --- |
| `both_rate` | ≥ 0.90 |
| `ray_gap_median_mm` | ≤ 5.0 |
| `presses` | 5 ± 1 |
| `rate_hz` | ≥ 10（更低就把 `model_complexity` 降一档再看） |

`both_rate` 可能比 Python 低 5–15 个百分点，因为 C++ 侧**没有 CLAHE 兜底**（Python 是每眼两套 tracker 每帧都跑）。判定方法：如果 §9.5 是 `PASS` 而这里 `both_rate` 偏低，问题在检测器不在几何；逆光严重时低于 0.80，先补 CLAHE，别去调毫米阈值。

### 9.7 失败树

| 现象 | 先查 |
| --- | --- |
| `Exec format error` | 页对齐：`llvm-readelf -lW` 看 `Align`，probe 与 `.so` 都要 `0x4000` |
| `library "libc++_shared.so" not found` | 漏了 `LD_LIBRARY_PATH=$REMOTE`，或 `libc++_shared.so` 没推 |
| `dlopen failed: library "...backend.so" not found` | `.so` 没推到 `$REMOTE`，或 ABI 不是 arm64-v8a |
| `open camera failed: Permission denied` | `/dev/video*` 是 0660，用 `su -c` |
| `the stream is wedged` | UVC 掉流（§7.1 结论四），`echo 1 > authorize` 重枚举后重试 |
| `MediaPipe failed: ...` 第一帧就报 | 模型路径错、`hand_landmarker.task` 没推；先单独跑 `calibration` 排除标定 |
| 回放 `common` 远小于 Python 帧数 | 设备上的 `.hvrds` 与本机 `--trace` 不是同一段 |
| 回放满屏 `no_right_pair`，但 `left_candidates=1 right_candidates=1` | 见 §9.5.1 的诊断行。hand7 的实测结论：125 帧卡在 `triangulation_invalid`→`reprojection_error`（`reproj_px` 2.4–3.9，门 2.0），而它们的 `epi_px` 只有 1.5–6.4、`scale_ratio` 0.94–1.30、左右 side 全对——**配对的三道门都没事，是重投影门在拒**。另 38 帧是左眼根本没检出（`left_candidates=0`，且全部集中在 `i=10..47` 这一段），1 帧 `wrong_side` |
| 重投影门（`max_reprojection_error_px=2.0`）卡掉绝大多数帧 | 补了 CLAHE 之后 hand7 是 `190/190` 双眼都检出，其余 162 帧**全部**是 `triangulation_invalid`→`reprojection_error`，`reproj_px` 分位 p10 2.11 / p50 2.47 / p90 3.34——**门就压在噪声底上**。门放到多少：3.0px→84.2%、3.5px→94.2%、4.0px→95.8%、5.0px→97.4%（190 帧）。注意 97.4% 这批帧的腕部 `tri_gap_mm` 中位 4.38 mm，与 5 mm 硬线只差 0.6 mm，余量来自 C++ 与 Python 的 landmark 差（约 1 px，见 §9.8），不是采集问题 |
| 这道门本身合不合理 | 参考管线 `tools/hand_tracking/stereo.py` **没有重投影门**，只在射线越界时返回 None；项目自己的诚实指标是 `ray_gap_mm`（≤5 mm 硬线）。2 px 在 0.3 m/fx=235 下约等于 2.6 mm 的射线失配，**比验收线还紧**。而且鱼眼 RAW 像素的角分辨率在 θ≈54° 处与画面中心并不相同，全画面一个像素常数在物理上就不均匀 |
| 为什么最终定在 12px | 它是**退化保护**，不是验收阈值：量级对着捏合状态机自己的 15 mm 射线门（0.3 m 处约 12 px），只拦「两条射线说的不是同一个点」。12px 下 hand7 `190/190`、`presses=3`，hand8 仍 `FAIL`。**别把它当质量线用**——质量线是 `ray_gap_mm` 与 `both_rate` |
| 拒一帧为什么比放一帧更糟 | `PinchStateMachine::update` 收到 `found=false` 会 `force_release` 并清 `armed_`，而重装要求 gap > 55 mm；手停在 30 mm 时一次丢帧就让它再也装不上。**已改**：连续丢检才放手（现在按时间：`max_missing_ms=450` + 一帧地板），中间是 `reason=coasting`，见 §9.9.2。hand7 在 4px 门下 `both_rate=94%` 却只有 1 次点击，就是这条造成的 |

### 9.8 这一轮仍未验的

**2026-12-09 傍晚：CLAHE 变体 + 重投影门，hand7 从 13.7% 走到 100%**

| | 修复前 | 修复后 |
| --- | --- | --- |
| hand7 `both_rate` | 13.7% | **100%**（190/190） |
| hand7 双眼都检出 | 152/190 | **190/190** |
| hand7 `ray_gap` 中位 | 3.03 mm | 3.01 mm |
| hand7 `presses` | 0 | 3（参考 4，允许少 1） |
| hand8（反向对照） | FAIL | FAIL（64.4%） |
| `rate_hz` | 3.54 | 1.67 |

- ~~`.so` 从未成功链接过，第一次 `bazel build` 可能直接暴露缺依赖~~ → 2026-12-09 已解决：§9.1 的构建跑通、§9.2 链接通过、设备上 `probe` 空参打印出五条用法（含 `--replay`），说明 probe → 后端 → opencv → `libc++_shared` 整链在设备上真的解析成功。`calibration` 也验了：`baseline_m=0.121599`、`left fx=235.072`。
- ~~`--replay` 只是按 Python 的语义实现，真实推理没跑过~~ → 已跑：hand7 设备端 190 帧 / 54 s / `rate_hz=3.55`，结果是 **FAIL**（`both_rate=13.7%`、`presses=0`）。
- ~~卡在配对的四个判据之一，尚未定位~~ → **2026-12-09 已定位，根因是后端没有 CLAHE 路径**。190 帧的拒绝原因：125 帧 `triangulation_invalid`→`reprojection_error`、38 帧左眼零候选、1 帧 `wrong_side`、26 帧接受。三条独立证据指向同一个原因：
  1. 参考管线在 hand7 的 **190 帧里左眼一次都没选过 raw**（`variant` 统计：`('clahe','raw')` 102 帧 + `('clahe','clahe')` 88 帧，左眼恒为 `clahe`）。后端喂的是 raw。
  2. 左眼漏检的 38 帧全部连续落在 `i=10..47`，是锁定前的连续失败，而这些帧在参考里 `ray_gap` 中位 0.94 mm、手清清楚楚。
  3. 同一帧对比：参考 `ray_gap` 中位 1.2 mm，C++ 2.9 mm；但指尖量程两边一致（参考 `depth_m` 0.309 / C++ 0.308），说明标定没错，是像素差约 1 px——raw 与 CLAHE 的 landmark 差异就是这个量级。
  这条与早先说过的「CLAHE 不能只做兜底」是同一件事：不是加个 fallback 就够，而是每帧两套都要跑。
- **重投影门 2.0 px 也要一起处理**：即使 CLAHE 修好，这道门在参考管线里也不存在，且 hand7 的噪声底就在 2.4 px 附近。修完检出后应重新测一次它的分布再定值，不要直接放宽到能过为止。
- 反向对照 hand8 还没跑（正面对照都没过，先不跑）。
- §9.6 实时、§9.3 里 `hand-pointer-probe capture` 那步（要 `su`+相机）都还没验。
- **§9.5 对拍本身仍未 PASS**，卡在两处，且都已知原因：
  1. `ray gap` 中位 \|Δ\| **2.24 mm**（阈值 0.5 mm）——两个 MediaPipe 实现同一帧的 landmark 差约 1 px，不是几何问题（同像素下 C++ 与 Python 差 0.5 mm）。要给这条一个成立的判据，得加一个「把 Python 的 21 点回灌进 C++ 配对器」的对拍工具，或按跨实现容差重定阈值。
  2. `presses` 4 vs 3（`[134,159,174,197]` vs `[138,175,194]`）——差的是 i≈159 那一次，参考自己在那几帧也是抖的（raw gap 24/65/65/37/32 mm），C++ 量到 61/57/56/57/71。属于边缘事件，但 `compare_probe` 目前按帧邻域匹配，`175` vs `159` 差 16 帧判 MISMATCH。
- ~~**`presses` 的上限受锁存策略限制**：一次丢帧就清 `armed_`~~ → **2026-12-09 已改**：`PinchStateMachine` 新增 `max_missing_frames`（默认 3），连续丢检才 `force_release`，中间的帧走 `reason=coasting` 且不清锁存、不清中位窗口；`--max-missing-frames=0` 保留旧行为用于 A/B。单测 14/14 通过（新增 4 条：单帧滑行、armed 期丢帧不吞点击、连续 4 帧仍放手、0 容忍等价旧行为）。设备回放：hand7 两档逐帧一致（它 0 个拒绝帧，走不到这条分支），hand8 两档 `both_rate=64.4%` 不变、`presses=2` 不变，但 i=174 那次由「丢帧触发的假释放」变成「滑行通过、i=181 真张开才释放」。**所以这条不改善 hand7 的 presses（仍 3，参考 4），它的收益要等 45 cm / 侧光 / 挥动那几段才体现**——那些采集会有零星丢检，旧逻辑会把一颗掉帧放大成一整段装不上。

### 9.9 手势判定层的三处改动（2026-12-10 夜间，待上机验）

三条都不是调门，是换判据。改动全部在 `core/`，`hand-pointer-probe` 已有对应开关，Android 产物已重编好（`build/hand-pointer-android/hand-pointer-probe`，7.0 MB）。

#### 9.9.1 手性：3D 几何取代 MediaPipe 的左右手标签（默认生效）

**证据**：2026-12-09 实时 150 帧里有 **39/150 帧 `rejects=wrong_side`，全部是 `lside=L rside=R`**，而这些帧的 `scale_ratio` 落在 0.949–1.025（中位 0.999）。两眼相距 12 cm，只有看到同一只手才可能把尺寸测到千分之一一致 —— 标签在捏合时翻转，几何没问题。这道门恰好只在产品唯一那个手势上失效。

**改法**：`SidePolicy` 新增 `kGeometry` 并**设为默认**。左右手不再看标签，而是算三角化后掌面三角形的有符号体积：

```
u = index_mcp − wrist
v = pinky_mcp − wrist
w = thumb_tip − wrist
chirality = u·(v×w) / (|u||v||w|)          # = sin(掌面法线与拇指方向的夹角)
```

这个量绕任意轴旋转不变、只有镜像才翻号，所以「手转过去」不会改侧别，「左手」一定会。除以三个模长是为了让它在 25 cm 和 60 cm 上同义。

**离线实测**（用参考管线 landmark + 同一份标定三角化，`/tmp/chirality_probe.py`）：

| 段 | 可测帧 | chirality 范围 | 符号 | 与标签一致 |
| --- | --- | --- | --- | --- |
| hand7（200 帧） | 200/200 | +0.117 … +0.511（p50 +0.171） | **200 全正** | 200/200 |
| hand8（232 帧） | 213/232 | +0.142 … +0.452（p50 +0.300） | **213 全正** | 213/213 |

所以 `HandPairerConfig::right_hand_sign = +1` 是**测出来的**，不是猜的。`min_chirality_magnitude = 0.08` 只挡真正退化的掌面（实测最小值 0.117），掌面测不出来时这道门**跳过而不猜**（与「指根常在画面外」的既有约定一致）。

**注意**：离线这两段里 MediaPipe 其实一次都没翻过标签（0/200、0/213），所以 39 帧那种翻转**没能离线复现**。这条改动的正当性来自「标签是外观判据、手性是几何判据」，而它对那 39 帧的**直接证据只能在明早的实时 150 帧里拿**。首次回放先看两个数：

- `side3d_left=`（汇总行）必须是 **0**。非 0 且 `chir3d_median` 为负 → 符号常量反了，改 `right_hand_sign = -1`；
- `chir3d=`（逐帧）应落在 +0.1 以上，贴 0 的帧说明掌面退化。

| 开关 | 行为 |
| --- | --- |
| `--side-gate=any`（2026-12-15 起默认） | 左右手都接受并输出真实侧别；几何可测用 3D 手性，掌面退化看两目标签是否一致（不一致按右手）；两目标签与三角形相反时以标签为准并置 `chirality_conflict` |
| `--side-gate=geometry`（旧默认） | 右手专属：3D 手性判侧别，左手在两目标签都判 L 时以 `wrong_side` 拒绝 |
| `--side-gate=strict` | 旧行为：两眼都必须判右手 |
| `--side-gate=lenient` | 允许混合标签，但要求 `scale_ratio` 在 0.85–1.18 |
| `--side-gate=off` | 两边都不判（仅诊断） |

#### 9.9.2 丢检容忍：帧数改成毫秒（450 ms）

`max_missing_frames = 3` 是个**跟着帧率漂的常量**：1.67 Hz 下等于 1.8 秒，20 fps 下等于 150 ms，差 12 倍。三个独立项目都落在同一个量级（Pocket XR `lostAfterMs=450` / `lockLostMs=250`；HyperXR「只有超过 450 ms 才算丢失」），所以改成 `max_missing_ms = 450`，并保留一个 `min_missing_frames = 1` 的地板：

- 地板是必须的：实时 1.67 Hz 时一帧就是 600 ms，只按毫秒判的话**第一颗掉帧就超时**，等于退回旧 bug；
- 两档同时满足才放手（`frames > 地板 && ms > 450`）；
- `--max-missing-ms=0 --min-missing-frames=0` 精确复现旧行为，用于 A/B。

回放的帧间隔是 66.6 ms（hand7 实测 p50），450 ms ≈ 7 帧 —— 所以 hand8 那个 72 帧的长空洞现在在第 8 帧放手（原来第 4 帧），本来就该这样。

#### 9.9.3 释放：要连续 2 帧张开

原来一帧越过 `release_mm` 就释放（hand8 的 `i=181` 就是单帧决定的）。Pocket XR 0.5.0 用 1 帧、0.5.4 改成 2 帧，注释原文是「MediaPipe 的手指会在 33 ms 里突然分开，一帧就结束了一次按压或拖拽」；HyperXR 也要求捏合「连续两帧张开后才释放」。新增 `release_confirm_frames = 2`，中间那一帧报新理由 `reason=release pending`，日志里能看见「正在确认释放」。

代价是一帧延迟；收益是「手还捏着、两指 landmark 短暂弹开」不再打断拖拽。

#### 9.9.4 明早的跑法（严格按顺序，前两步是回归）

```bash
cd ~/hvrg && adb push build/hand-pointer-android/hand-pointer-probe /data/local/tmp/hand-pointer/
REMOTE=/data/local/tmp/hand-pointer
BASE="$REMOTE/hand-pointer-probe backend-smoke $REMOTE/hand_landmarker.task $REMOTE/calibration.bin"

# 1) hand7 回归：必须仍是 190/190、presses=3、gap≈3.0
adb shell "su -c 'LD_LIBRARY_PATH=$REMOTE $BASE --replay $REMOTE/hand7.hvrds --side-gate=strict --max-missing-ms=0 --min-missing-frames=0 --release-confirm=1'" > /tmp/h7.old.txt
adb shell "su -c 'LD_LIBRARY_PATH=$REMOTE $BASE --replay $REMOTE/hand7.hvrds'" > /tmp/h7.new.txt
diff <(grep -v complete /tmp/h7.old.txt) <(grep -v complete /tmp/h7.new.txt) | head   # 允许差异只在 reason/chir3d 字段

# 2) hand8 三档侧别：strict 不变、geometry 不该放过 64.4%
for g in strict geometry off; do
  adb shell "su -c 'LD_LIBRARY_PATH=$REMOTE $BASE --replay $REMOTE/hand8.hvrds --side-gate=$g'" | tail -2
done

# 3) 实时：先跑 10 帧定位构图，再跑正式段
adb shell "su -c 'LD_LIBRARY_PATH=$REMOTE $BASE 10 /dev/video2'" | tail -2   # both_rate 应为 1.0，否则先调摆位
adb shell "su -c 'LD_LIBRARY_PATH=$REMOTE $BASE 150 /dev/video2'" | tee /tmp/live150b.txt
```

**跑之前先 `pkill -f cv10_live.py`**。预览每 0.7 s 调一次 `probe capture` 抢 `/dev/video2`，与正式段互相打断取流（实测两次短跑直接返回空输出）。预览的作用只是摆位，摆好就停。

第 3 步是本轮唯一的验收点，三个数：`both_rate ≥ 0.90`、`presses` = **实际捏合次数**（1:1，不多不少）、`side3d_left=0`。

`presses` 不要写死成「5±1」。它真正的语义是**一次物理捏合恰好一次 press**——旧 bug 的形态是「一次捏合拆成两次」，新 bug 的形态会是「两次之间装不上锁存」。所以真值必须由人数出来，再看 `presses` 是否等量。固定 5 次还会被窗口长度骗：8.3 Hz 下 150 帧只有 18 秒，按 6 秒一次的节奏捏 5 次要 24 秒，后两次天然落在窗口外。**要捏 5 次就开 280 帧（约 34 秒）**，另加 probe 启动加载 4 个 landmarker 的 2–3 秒——那段时间还没开始录制，别在这时候捏。

**2026-12-10 首次真正通过**（OPPO PGEM10，右手，30–35 cm）：

```
processed=150 accepted=150 both_rate=1.0
ray_gap_median_mm=1.36  side3d_left=0  chir3d_median=0.403
presses=3 releases=2  rate_hz=8.28
verdict PASS
```

三次捏合（用户确认真值 3 次）在 `gap_mm` 时序上是三个干净深谷：谷底 7.7 / 10.7 / 7.1 mm，各保持 8–11 帧，之间回到 100–117 mm。press 落在 i=37 / 84 / 130，**一谷一次，没有拆分也没有漏检**；`releases=2` 是因为第三个捏合到 i=149 结束时仍在保持（gap 已从 7.1 回升到 53.6），不是丢了释放。

延迟：raw 穿 `enter_mm=45` 在 i=34、press 在 i=37；raw 穿 `release_mm=55` 在 i=60、release 在 i=63。两侧都是 3 帧 ≈ 0.36 s，等于 `median_window=5` 的量化下限；想更跟手只能缩窗口，代价是噪声。

#### 9.9.5 中位窗 5 → 3（延迟减半，事件数一个不变）

`--median-window=<n>` 是这轮新加的回放开关（默认 5，与历史基线一致）。同一批录制跑 5 / 3 / 1 三档：

| 录制 | 窗口 | `presses` | `releases` | 按压缩到窗 | 释放压到窗 |
| --- | --- | --- | --- | --- | --- |
| hand7 | 5 | 3 | 2 | i+2 | i+3 |
| hand7 | 3 | 3 | 2 | i+1 | i+2 |
| hand7 | 1 | 3 | 2 | i+0 | i+1 |
| hand8 | 5 | 2 | 1 | i+2 | i+3 |
| hand8 | 3 | 2 | 1 | i+1 | i+2 |
| hand8 | 1 | 2 | 1 | i+0 | i+1 |

**事件数在 412 帧上完全不变**（hand7 3/2、hand8 2/1），只是整段前移一帧。所以「缩窗口会带来假按压」在这两段上不成立 —— 包括 hand8 那串 i=176…186 的抖动（11 帧里 4 次下潜），三档窗口都没多报一次。

延迟按帧算是常数，按毫秒算随帧率变：8.28 Hz 下一帧 121 ms，所以 w=5 的按压 2 帧 = 240 ms、w=3 = 120 ms，释放 360 ms vs 240 ms。**w=1 不建议**：按压没有确认机制，单帧噪声就会触发；释放那边还有 `release_confirm_frames=2` 兜着，两边的保护不对称。

结论：**w=3 是性价比那一档**，省一半延迟且不改事件数。但它只是「在这两段干净录制上」被证伪了会造假事件；真正决定的是噪声样本（45 cm / 侧光 / 挥动），那几段现在还没有。

**实时验证（2026-12-10，w=3 已设为默认，含 §9.11 取流线程）：** 180 帧、右手 30–35 cm、整手在框内，`accepted=180 both_rate=1.0 ray_gap_median_mm=0.88 side3d_left=0 chir3d_median=+0.210 rate_hz=6.59 pump_overwritten=779`。四次物理下潜（i=3–12 / 43–52 / 79–86 / 120–124，谷底 11.5 / 14.6 / 26.1 / 22.2 mm）对应 `presses=4 releases=4`，**1:1 成立，没有一次捏合被拆成两次**。延迟按帧是常数：按压 i+1、释放 i+2，与回放的窗口算术一致；按毫秒随帧率走，6.59 Hz 下 152 ms / 303 ms，8.98 Hz 下 111 ms / 222 ms。

一个操作教训：实时验收里「等 8 秒再开录」这种口述计时会和 probe 的 2–3 s 模型加载叠加，用户按自己的理解捏合时很容易把第一次捏在录制窗口之外。一轮 150 帧里 `gap_mm` 最低 92.2 mm（全程张开、`presses=0`）就是这个原因，不是判据失效。**开跑前应当只给一个信号：「现在开始捏」，并把窗口留到 180 帧以上。** 另一轮 300 帧的 `both_rate=0.603` 同理是假 FAIL：前 181 帧 181/181，后 119 帧两眼同时零候选，是用户捏完就收手，手离场而非丢检。**判 `both_rate` 之前先看无手段是否连续落在尾部。**

### 9.10 推理路径：同步 `DetectForVideo` → `DetectAsync`（2026-12-10）

帧率的账先算清楚：实时 1.67 Hz 时一帧要 600 ms，而一帧里有 **4 次推理**（raw + CLAHE × 左右眼）。旧代码是四次**串行**阻塞调用，所以一帧的成本是四次之和。`DetectAsync`（`RunningMode::LIVE_STREAM`）把每次推理变成「提交后各自在 MediaPipe 线程上跑」，于是四次可以重叠，一帧的成本从「四次之和」降到「最慢的那次」。

两处并发，合起来才是四次重叠：

| 位置 | 旧 | 新 |
| --- | --- | --- |
| 同一个眼睛的两个变体（raw / CLAHE） | 先 raw 再 CLAHE | 两个都提交、再分别取结果 |
| 左右眼 | `StereoHandBackend::process` 顺序调用 | 左眼一个线程、右眼在当前线程 |

**`detect()` 的契约没变**：仍然是「给一帧、返回候选」，等待点从「图内」挪到了「回调邮箱」。实现要点：

- 每个 landmarker 一个邮箱（`StreamWorker`：mutex + condvar + 结果 + 时间戳）。两个变体共用一个会把 raw 的答案当成 CLAHE 的。
- 提交前清空邮箱，取结果时要求 **时间戳相等**，所以迟到的回调不会被当成本帧答案。超时报错里会打出「实际收到的时间戳」，用来区分「图太慢」和「图改了时间戳编号」——后者只要改成按到达顺序匹配。
- 默认 `result_timeout_ms = 5000`。**超时是错误而不是「没检测到」**：`DetectAsync` 只有在 flow limiter 丢包（`ImageOut` 为空）时才不回调，那是 bug，不该混进 `both_rate`。
- `Impl` 析构时先 `Close()` 再销毁 landmarker：回调在 MediaPipe 线程上跑，邮箱必须活得更久。
- landmarker 在 `Create` 里就已经 `Start()` 过图了，不需要额外的启动调用。

**A/B 开关**：`--no-live-stream` 走回原路径（同一段录制、同一个模型、只换调用方式）。判定「像素没变」的方法是回放 hand7 两档逐行 diff，不是看汇总行。

```bash
# 同一段 hand7，两种后端，除 mode= 外应逐字节一致
adb shell "su -c 'LD_LIBRARY_PATH=$REMOTE $BASE --replay $REMOTE/hand7.hvrds'" > /tmp/h7.live.txt
adb shell "su -c 'LD_LIBRARY_PATH=$REMOTE $BASE --replay $REMOTE/hand7.hvrds --no-live-stream'" > /tmp/h7.video.txt
diff /tmp/h7.live.txt /tmp/h7.video.txt | head            # 只允许 mode= 那一处
grep complete /tmp/h7.live.txt                             # 190/190、presses=3、gap≈3.0、rate_hz 应明显更高

# 实时：先看 rate_hz 有没有真提上来，再看 both_rate 有没有掉
adb shell "su -c 'LD_LIBRARY_PATH=$REMOTE $BASE 150 /dev/video2 --no-live-stream'" | grep complete
adb shell "su -c 'LD_LIBRARY_PATH=$REMOTE $BASE 150 /dev/video2'" | grep complete
```

判据：`rate_hz` 从 1.6x 抬到 3 Hz 以上（理想 5–6 Hz）= 并发真的生效；`both_rate` 与 `--no-live-stream` 那一档的差在 ±2 个百分点内 = 换了调度方式没换判据。


### 9.11 取流与推理解耦：`LatestFramePump`（2026-12-10）

**症状**：实时跑到中途，设备时钟跳 1e17 ns、帧元数据变垃圾、进程退出。一小时内四次，分别在 48 / 395 / 96 / 137 帧处。重枚举能恢复，但「开跑前多等几秒」压不住。

**根因**：旧循环是 `capture()` 一次 → 4 次 `DetectAsync` 阻塞等待（约 100 ms）。这 100 ms 里没有人调 `DQBUF`，mmap 环形队列被填满，UVC 等时传输欠载，流就死了。所以「抓得更快」不可能修好它 —— 排空必须发生在**推理进行中**。

**改法**（`probe/native/main.cpp`，probe 本地类，不进 core）：
- 一个 reader 线程独占 `DQBUF`，以传感器节拍（约 36–42 fps）连续取帧，只保留**最新一帧**并发布；
- 处理线程 `take()` 等新一代帧，拿到就复制出来用；中间被覆盖的帧计入 `pump_overwritten`；
- 暗帧（121 µs）与 60 ms 节流门仍在处理线程里判，判据没变；
- `stop()` **无条件 join**（曾经在 reader 先置 `running_=false` 提前返回 ⇒ 析构里留下 joinable thread ⇒ `std::terminate` ⇒ SIGABRT）。

**踩到的一个坑**：发布用 `pending_.swap(frame)`，第一次 swap 后 reader 手里是空指针，第二次 `capture()` 就带着 `frame=nullptr` 进去，报「video source is not open」，非常有误导性。swap 后必须补 `if (!frame) frame = make_unique<...>()`，之后才进入零分配循环。

**验证**：`hand7` 回放逐位不变（190/190、gap 3.00763、presses 3/2、`pump_overwritten=0`）；实时 180 帧跑满、`both_rate=1.0`、`pump_overwritten=779`（779+180 = 959 帧 / 27.3 s ≈ 35 fps，等于把整个流排空了）。**同一段时长上，改之前 137 帧就卡死，改之后 180 帧完整跑完，一次 corrupt 都没有。** 真值 4 次（用户确认），四个下潜 i=3/43/79/120 各对应 1 次 press、1 次 release，**1:1 = 4:4 成立**，`median_window=3` 在 6.59 Hz 下没有造出多余事件、也没有拆开任何一次捏合。

代价：每消费一帧多两次 615 KB 的拷贝（mmap→reader、reader→处理线程），`rate_hz` 从 8.98 掉到 6.59。按帧算的延迟没变（按压 i+1、释放 i+2），按毫秒从 111/222 变成 152/303。若要把帧率拿回来，下一步是把 `take()` 改成「返回已发布帧的指针 + 引用计数」，省掉第二份拷贝。

**汇总行新增 `pump_overwritten=`**：回放恒为 0；实时非 0 是正常的，它等于「循环落后于传感器的帧数」，可以把它和「流卡死」区分开。

#### 9.11.1 借出缓冲而不是拷贝（2026-12-10）

pump 第一版是把最新帧**复制**给处理线程（`*out = *pending_`），每帧多一次 615 KB memcpy。改成借出：

- `take()` 返回 `shared_ptr<CapturedFrame>` 本身（`pending_` 被 `std::move` 出去，不留别名）；
- 处理循环用完调 `recycle()` 还回池子，reader 下一轮 `acquire_locked()` 从池里取；
- 三个缓冲轮转（一个在采、一个已发布、一个在处理线程手里），启动时分配 2–3 次，之后稳态零分配。

**必须 move 出 `pending_` 而不是共享它**：若 `pending_` 仍指向同一个缓冲，处理线程还回来的对象可能立刻被 reader 当采集目标，而 `pending_` 还别名着它 —— 那是一个「刚发布就被改写」的窗口。

**验证（同一 60 帧窗口、手不在画面，可与上一版逐项对照）**：

| | 拷贝版 | 借出版 |
| --- | --- | --- |
| `rate_hz` | 7.24 | **9.62** |
| `pump_overwritten` | 232 | 134（消费更快，落后更少） |
| hand7 回放 | 190/190 gap 3.00763 presses 3/2 | **逐位相同**，`pump_overwritten=0` |

+2.4 Hz，比预估的 1.5 Hz 更多：省掉的不只是 memcpy，还有每帧一次 615 KB 的临时缓冲构造。

**有手时的真实收益小得多**：两轮 180 帧、手在画面里、`accepted=180`，`rate_hz` 6.59 → **7.03 / 6.69**，改善落在跑次散射里（6.59 是拷贝版的单次测量）。所以拷贝不是瓶颈，4 次 `DetectAsync` 才是；无手那个 A/B 的 +2.4 Hz 里有一部分是那次相机会话本身的状态差异，不能全记在这笔改动上。所有权模型的真正价值是「处理线程不再持有 615 KB 的副本」，这属于延迟与内存，不是吞吐。


**借用版的最终确认轮（2026-12-10 14:18）**：180 帧跑满，`both_rate=1.0`、`ray_gap_median_mm=0.86`、`side3d_left=0`、`chir3d_median=+0.209`、`rate_hz=6.69`、`pump_overwritten=755`，无卡死。

三次物理捏合、两个下潜 → `presses=2 releases=2`，1:1 成立。少的那一次不是漏检：**录制第 0 帧时 `gap_mm` 已经是 4.6 mm**，手指在我发令时就已经捏住了，而状态机要 `armed_`（先见过一次张开）才允许出 press。这是设计使然，不是判据缺陷 —— 所以实时验收的起手提示要么是「先张开、等 3 秒再捏」，要么接受第一次不计。

**补跑的严格 3:3（14:35，200 帧）**：按「先张开 3 秒再捏」发令后，三个下潜 i=45–54（谷底 15.8 mm）、i=86–96（21.0 mm）、i=122–131（25.3 mm）各对应 1 次 press 和 1 次 release，`presses=3 releases=3`；`both_rate=1.0`、`ray_gap=1.32`、`side3d_left=0`、`rate_hz=7.83`、`pump_overwritten=687`。延迟：按压 i+1 帧（128 ms）、释放 i+2 帧（256 ms），与 6.59 / 6.69 / 8.98 / 10.4 Hz 各轮完全一致 —— **延迟是按帧固定的，只有毫秒值随帧率变**。

顺带记一条仍未解决的：`LatestFramePump` 只降低了卡死频率（之后再出现一次，169 帧处时间戳跳 2.1e17 ns），没有根治。重枚举后立刻跑还会在 48 帧内死；**UVC 那一支断电 6 秒 + 等 10 秒再开**才稳定（之后 `capture 200` = 40.3 fps、`bright_ratio=0.335`、零重复帧）。

### 9.12 双目亮度/锐度不对称：已观测，**暂不处理**（2026-12-10 16:15）

用户判断：亮度问题先跳过，不当作 hand8 漏检的解释，遇到问题再回来。以下只留记录与复现方法，**没有任何代码依赖它**。

**测到的事实**（同一台设备、同一段素材，只换场景）：

| 场景 | 右/左 亮度比 | 备注 |
| --- | --- | --- |
| hand7（桌面 + 显示器） | 0.754 | 逐帧 std 0.003 |
| hand8（桌面 + 显示器，过曝） | 0.774 | 逐帧 std 0.002 |
| sceneA（通电前，当前桌面） | 0.896 | 仅 13 条记录 |
| wall50（白墙 50 cm） | 0.59 ~ 0.67 | 逐帧 std 0.001 |

比值从 0.59 到 0.90 不固定 → **不存在"右目固定少 25% 光"这回事**，此前基于增益的推论全部撤回。

**锐度差是独立的、且比亮度差更大**（wall50，中央墙面窗口，均值帧）：

- 高频能量（σ=1.5/3/6 三档一致）：左 5.66 / 右 1.79 → **比 0.32**
- 放大 3× 目视：左目裂缝是一条实线、镜面反光是小亮点；右目裂缝虚化、中央有一大团弥散光晕
- 锐度掉得比亮度多（0.32 < 0.45）→ 指向成像质量而非纯增益

**曝光不是固定的**：hand7/hand8 亮帧 10.08 ms；通电后变 **21.18 ms**（翻倍）。说明模组跑 AEC，而帧头 `exposure_us` 只报一个值——若两目是独立传感器各自测光，另一路的值软件里看不见。**这一点只记录，未验证。**

**无法做的比较**：受基线 121.6 mm 限制，5 cm 处视差 571 px > 半幅，两目看不重叠；wall50 帧上 L/R 用平移对齐的相关只有 **0.18**（镜像也只有 0.34），所以**逐像素比较不成立**，上表全部是统计量。

**若将来要重开**，按这个顺序：

1. 擦右目镜头（超细纤维布），重拍白墙 50 cm。高频能量回到 ≥0.9 → 是污渍，物理解决。
2. 仍 ≤0.3 → 散焦或装配问题；软件只能补去雾/锐化，代价是噪声放大。
3. 要用真整流做逐像素比较，别用平移：`calibration.bin` 里已有双目内外参，走参考管线的 rectification，而不是 `np.roll`。

**旧的 `R×1.29` 实验要重新解释**：`captures/gain_ab.py` 把右目提亮 1.29 后 hand8 的 72 帧缺口消失（both_rate 0.644→0.932）。现在病因不是亮度，那这个结果更可能是 **CLAHE 在增益改变后做了不同的自适应均衡**，即"这条路有办法"但"没证明病因"。**不要再把它当作增益补偿的依据。**

### 9.13 ROI 放大重试：机制成立，但不解决 hand8（2026-12-10 16:5x）

目标：把 hand8 的 `both_rate` 从 0.644 抬到 PASS。**结果：没做到，抬不起来。** 内容如下，避免以后重走。

**做了什么**：`SingleViewHandDetector` 新增 `detect_in_region(centre, size)`；`StereoHandBackend` 在一只眼为空、另一只眼有手时，把另一只眼的掌心位置（腕 + 食指根 + 小指根三点均值）+ 两眼实测偏移送去重试。重试用独立的 **IMAGE 模式** landmarker（首次用到才创建）：live-stream 的两个 worker 已经消费了该帧时间戳，同一时间戳再提交会被图拒绝。

**两眼偏移是实测的，不是推的**：hand7 前 8 帧两目食指指尖比较，右目 = 左目 **dx=-296, dy=-43**；手的像素尺寸从 141 变到 166，这个偏移几乎不动 → 主因是两个镜头的夹角，不是基线视差（若按 `f*B/Z` 推，方向都会反，第一次中心算到 773 超出 640 就是这原因）。它只在手附近有效：整幅用同一平移对齐的相关系数只有 0.35（不移 0.18）。

**扫过的裁剪尺寸**（hand8，`roi_R=尝试/命中`）：

| 裁剪 | 命中 | accepted | both_rate |
| --- | --- | --- | --- |
| 320 | **0**（0.5 / 0.35 / +CLAHE / +unsharp 全 0） | 143 | 0.6441 |
| 400 | 0 | 143 | 0.6441 |
| **480** | 4 | 144 | **0.6486** |
| 640（受 480 高限制） | 4 | 144 | 0.6486 |

**关键否证**：320 的裁剪图导出看过——**整只平掌清清楚楚占画面约 45%**，模型返回 `hand_landmarks=0, handedness=0`。降到 0.35 门槛、加 CLAHE、加 unsharp 都还是 0。所以不是「太小」「看不清」「阈值太高」，是**掌心检测器的 anchor 尺度容不下这么大的手**：手在 192 输入里已经占五分之一，再放大就超出它能框的范围。放大对这个检测器是有害的。

**回归**（同一台设备、同一份 exe/.so）：

| | 默认 | `--roi-retry` |
| --- | --- | --- |
| hand7 accepted | 190 | 190 |
| hand7 both_rate / presses | 1.0 / 3,2 | **逐项相同** |
| hand7 `roi_R` | 0/0 | **0/0**（零触发，可证） |
| hand8 accepted | 143 | 144 |
| hand8 both_rate | 0.6441 | 0.6486 |

零触发的证明是干净的：hand7 每帧两只眼都有手，重试分支进不去，`roi_attempts=0`。

**因此默认关闭**（`MediaPipeHandDetectorConfig::use_roi_retry=false`，probe 里 `--roi-retry` 才打开）。留着是因为：干净样本上零成本、零影响，换一个 anchor 覆盖更大手的检测器就能立刻复用。

**顺带修的一处**：`fill_view` 原来用 `min(hand_landmarks, handedness)` 决定遍历长度，IMAGE 模式若不带 handedness 会把整批候选丢掉；改为以 landmarks 为准、label 缺失时 confidence 取 1.0。hand7 逐项不变，属于潜在 bug 修复而非行为变更。

**hand8 的 64.4% 现在没有任何检测器侧的修法**：亮度已排除（§9.12），尺度已排除（本节）。剩下能动的只有构图/距离规范和换检测器。

### 9.14 标记：hand8 视为「素材问题」，待重录（2026-12-10 17:1x）

用户判断：hand8 那段本身录得不好，之后重录。**在重录之前，hand8 的 64.4% 不作为检测器缺陷的证据**，也不再为它改检测器。

依据（这不是猜测，是可核的）：

- 该段右目从第一帧就没有命中（日志首行即 `i=10 right_candidates=0`），而整段只有 15 秒有效数据（232 亮帧），72 帧的洞就占了 4.8 秒 —— 相当于素材三分之一的长度落在失败区间。
- 构图越界：手贴画面边缘进入，基线 121.6 mm 使同一只手在两目中位置差 ≈300 px（实测 dx=-296），一侧指尖必然出框。
- 背景是一块过曝的显示器（亮帧 p99=254），右目又是雾化的（§9.12），逆光把局部对比度压到检测器以下。
- 亮度（§9.12）与尺度（§9.13）都已排除，剩下能改的只有素材本身。

**重录规格**（下一段按这个拍，判据直接用 `both_rate`）：

1. 距离 **35–45 cm**，掌心朝向相机但**侧偏 15–20°**（hand8 是正对平掌，正是最难的姿态）
2. 手放在画面**中央偏下 60% 区域内**，指尖和腕部**都不要触边**
3. 背景**避开亮显示器**，或者把显示器调暗/关掉
4. 先**张开手 3 秒**（让状态机 `armed_` 置位），再捏 3 次，每次隔 2 秒
5. 时长 ≥ 10 秒（≥150 亮帧），录完先看 `both_rate` 再谈其他

判据：重录段 `both_rate ≥ 0.95` 且 `ray_gap_median_mm ≤ 5` → 说明 hand8 是素材问题，闭环；若仍然 ≤0.7 且失败只在右目 → 回到检测器/硬件问题，重新开案。

### 9.15 卡死：已确认是 uvcvideo 侧，不是带宽、不是缓冲深度（2026-12-10 17:5x）

**现象**：流跑一段后 `uvcvideo 1-1.3:1.1: Failed to resubmit video URB (-1)`，然后驱动一直返回同一帧，我们的守卫数到连续 48 帧（`kStaleFrameLimit`，是阈值不是帧位置）判死。

**频率**（同一设备、同一二进制，只改段长）：

| 段长 | 时长 | 结果 |
| --- | --- | --- |
| 100 帧 × 8 | 2.5 s | 0 次卡死 |
| 200 帧 × 6 | 5 s | 0 次 |
| 500 帧 × 5 | 12.5 s | 3 次 |
| 1000 帧 × 7 | 25 s | 5 次 |
| 1000 帧 × 12（重插后，4/12 缓冲交替） | 25 s | 11 次（4 缓冲 1/6 过，12 缓冲 0/6） |

**排除项**：

1. **不是缓冲深度**：`kBufferCount` 4 vs 12 交替 6 轮，4 缓冲过 1 次、12 缓冲过 0 次。加深队列没帮助，已改回 4（见 `camera/v4l2_source.cpp` 注释）。
2. **不是带宽争抢**（推翻此前的判断）：同款模组在 PC 上用 DirectShow 跑「640×481 YUY2 ≥40fps」= 每帧 615,680 字节 = 27.7 MB/s，和我们**完全一样**，长时间透视不卡（见 HwVRGlassLite `desktop-mode/src/dm_cam.cpp`）。同样的负载在 `usbvideo.sys` 上稳、在 `uvcvideo` 上死 → 问题在 Linux/Android 驱动栈，不在总线容量。
3. **不是过热**：卡死时 USB 温度 34 °C、SoC 44.9 °C，dmesg 无断开/reset 事件，设备始终在总线上。

**加重恶化的事实**：失败率在整个 session 里单调变差（0/8 → 3/5 → 5/7 → 7/7 → 8/8），而且到后期**连"卡死后重开"都失效**（早期 3/3 能救，后期 3/3 不行），最后退化成确定性失败（40 帧过、50 帧必死）。只有物理断电（UVC 支路 6 s）能清。

**待验的一条**：`/sys/module/uvcvideo/parameters/quirks = 4294967295`（0xFFFFFFFF = 强制打开全部 quirk）。正常系统不会是这值，更像厂商配置写坏，可能正是驱动行为异常的根因。root 可写、可回退，但影响整机所有 UVC 设备，**须经确认后再动**。

**可直接借鉴的做法**（HwVRGlassLite）：4 秒无新帧才判死（8 × 500 ms），然后**重建整条链路**（重新枚举 → 重建图 → 启动），而不是只 reopen。我们的 48 帧（≈1.2 s）判得太急，可能把能自愈的抖动误判成卡死。

**quirks 试验（2026-12-10 18:00，已排除）**：`/sys/module/uvcvideo/parameters/quirks` 原值 `4294967295`（全 1，强制所有 quirk），怀疑是厂商配置写坏。交替对照 4 轮 1000 帧：**全开 1/4 通过、关掉 1/4 通过，完全相同**。已还原为原值。所以驱动行为异常不是 quirk 造成的。

**机制**：`usb_submit_urb` 返回 `-EPERM`（端点已被禁用），而 uvcvideo 在 resubmit 失败后**不再重投**，整条 URB 链就此断掉——所以流不会自愈。这也解释了为什么 `USBDEVFS_CLEAR_HALT` 类的补救没有意义：不是端点 halt，是 URB 链没了。只有重开设备（重建队列、重投全部 URB）能恢复；会话后期连重开都不行，必须整条链路重新枚举。

### 9.16 自动重连（2026-12-10 18:3x）

实时路径（`backend-smoke` 开相机那一支）现在会自己把卡死的流救回来。回放路径不动。

**判定**：连续 `kStaleTolerance = 4 s` 没有新的设备时间戳 → 认为卡死（照 HwVRGlassLite 的 4 秒，原来是 48 帧 ≈ 1.2 s，分不清抖动和卡死）。期间每帧 `sleep 2 ms`，因为卡死时 `DQBUF` 立刻返回同一个缓冲，忙等只会烧 CPU。

**修复**：`pump.stop()` → `source.close()` → `source.open()` 最多 3 次（间隔 200 ms）→ `pump.start()`。这是用户空间唯一能做的修复：`uvcvideo` 在 `usb_submit_urb` 返回 `-EPERM`（端点被禁用）之后不再重投 URB，整条链断在那里，只有 STREAMOFF + 重新 REQBUFS + STREAMON 能把环重建。

**时间线缝合**（关键，别删）：重开设备后设备时钟从无关的值重新开始。若直接比较，状态机会看到 ~600 ms 的空洞 > `max_missing_ms = 450`，于是 `armed_` 清零 —— **吞掉下一次捏合**，在真机上与"真的漏了一次"无法区分。所以引入 `timestamp_offset_ns`：

```
virtual = raw + offset
offset = last_virtual + 66 ms - first_raw_after_reopen
```

即把整段停机压缩成**一个亮帧间隔**（15 Hz），状态机照常 coast。offset 在无卡死的运行里恒为 0，所以 replay 与正常实时行为逐位不变。

**其它**：
- 时钟倒退 ≤ 0 与跳变 > 5 s 两个症状走同一修复（后者是设备掉线后自己回来）。
- `pump.start()` 现在会清 `error_`，否则重启后的 pump 会立刻报上一次的错。
- 重连次数上限 10；超过就报"只有断电才能清"，不再无限重试。
- 摘要行新增 `reconnects=`。`rate_hz` 会把停机时间算进分母，所以有重连的一轮 rate_hz 偏低是正常的。
- `--no-reconnect` 恢复改动前的行为（第一个卡死即退出），用于 A/B。

**尚未在设备上验证**：改完时手机离线（ping 不通），只做了编译。上机后先跑 `backend-smoke ... 200` 看 `reconnects=`，再跑两分钟看它能不能跑完。

### 9.17 上游项目复查（2026-12-10 18:4x）：三条可直接用，一条更正此前的判断

复查对象：`RayforLoy/HUAWEI_CV10_EVO`（含 `controller/kit-6dof-protocol.md` 反汇编结论）、`RayforLoy/Monado_CV10`、`fkun1754/HwVRGlassLite`、`docs/vrglass-open-source-survey.md`，以及本地 `huawei-vr-compat-main` / `huawei-vr-glass-globalka-main`。

**① Camera2 不是"厂商没实现"的路（更正 §9.16 时期的口头判断）。** 原厂 SDK 的 `HWCamera.java` 是**按尺寸和像素格式挑 Camera2 流**的；诊断工具挑"唯一标记为外接、且公开 1280×481 + Y8"的 Camera2 设备，并抓到 `camera0.y8` / `camera1.y8` 各 307,200 字节（=640×480 灰度）。所以至少在原厂套件能工作的机器上，**Camera2 通路是通的**。
但它不绕过 uvcvideo：AOSP 的外接相机 provider 要求内核 `CONFIG_USB_VIDEO_CLASS`，`ExternalCameraDevice` 本身就是 `/dev/video*` 的 V4L2 客户端。价值在两点：**不需要 root**（CAMERA 权限即可），以及提供一个**与原厂一致的客户端实现**做 A/B（见 ④）。

**② A 帧语义对上了（这条给现在的选帧规则补了依据）。** `kit-6dof-protocol.md`：trailer `0x1c` 是 `IsAFrame`，**默认把该字段为 0 的帧判为 A 帧**；若 `hvr.abframe=enable` 则改用**曝光 > 5000 µs**。实测 hand7 的 600 条记录：10083 µs 的 200 帧 flag **全 0**，121 µs 的 400 帧 flag **全 1**。两套判据指向同一批帧，而我们用的 `exposure > 500` 也指向它们。**结论：不必改，但"亮帧 = 原厂 A 帧"现在有出处。**

**③ 原厂 SLAM 跑全分辨率，套件里可能带手部追踪（最大杠杆）。** Monado 的构建参数要求 `cv10-kit-sdk/` 下有 `SDmmm1_fp16_480_640.om`（**单眼 480×640**，不是 192）、`libarvr_slam.so`、`libVR6Dof.so`、`libhiai*.so`，以及**按套件文档生成的 `hand-config.bin`**。这说明原厂套件自带手部追踪配置。若能用，§9.13 那个"掌心只有 13 px"的根因直接消失。前提是拿到这些 so——本工作区没有，需从装了套件 SDK 的机器或原厂 APK 里取。

**④ Monado 处理断流的方式是"降级"，不是"重连"。** 文档原文：断流或停止服务时回到眼镜原有 USB IMU 的 3DoF 旋转并清除位置有效标记。上游没有重连逻辑，靠上层容错。这支持 §9.16 的做法（自动重连 + 状态机 coast），并提示真机实测应按"断了就降级、恢复后自动接上"设计。
另有一条时间容错可借：在 HID 到达时间上估定位器时钟到 Android 单调时钟的偏移，用样本间隔限制偏移增长，**丢弃超前或超过 250 ms 的位姿**。

**⑤ 其余项目与相机无关**：Globalka 是外显渲染，huawei-vr-compat 是华为服务依赖与 HID，HuaweiVRGlass-ALVR 是逐眼旋转与 HID 探针，LHT02 是性能对照，Wolvic 是浏览器。相机侧只有 HwVRGlassLite（4 秒判据已采纳）。

**⑥ 设备回来后值得先跑的两条**：`dumpsys media.camera | grep -iE "Number of camera|Camera ID|EXTERNAL"` 判断 Camera2 是否看得到这颗相机；若看得到，跑一次 10 分钟 Camera2 采集作为"客户端 A/B"——它能不能长跑不卡，直接区分"驱动/硬件"与"我们的 V4L2 用法"。

### 9.18 标定现状复核（2026-12-10 21:5x，本地重算，不用设备）

用 `hand-pointer-calib-check` 把 `captures/board-20261208-1515` 的六个位置全部重算了一遍。结论：**外参约定已定，畸变映射未定，外参数值只过 2/6，绝对精度从未测过。**

| 位置 | 最外角点视场 | 左目 p95 | 映射余量 | 右目外参 p95 | 判定 |
| --- | --- | --- | --- | --- | --- |
| center | 44.7° | 0.435 | 1.04× | 1.794 | 外参 PASS / 映射 INCONCLUSIVE |
| left-edge | 39.2° | 0.465 | 1.00× | 1.855 | PASS / INCONCLUSIVE |
| yaw-left | 39.4° | 0.357 | 1.01× | 2.251 | **FAIL** / INCONCLUSIVE |
| yaw-right | 53.7° | 0.267 | 1.42× | 2.166 | **FAIL** / INCONCLUSIVE |
| near | 57.3° | 0.546 | 1.44× | 4.938 | **FAIL**（右目还少一角）/ INCONCLUSIVE |
| pitch-up | 49.3° | 0.788 | 1.05× | 3.205 | **FAIL**（右目少一角）/ INCONCLUSIVE |

**已经确定的**：

- 外参约定 = `as-recorded`（不翻转）× **左→右**。次优组合是 141–500 px，差 80–280 倍，这是决定性证据。`checkerboard-check-runbook.md` §4 里那个「`as-recorded` 一直 no match、只能 flip yz」的示例是旧的（当时按 179° 旋转算），现行 loader 下相对旋转 49.82°，与实测 50.19° 一致。
- 基线 121.6 mm，与规格 0.12160 m 差 1 µm；左目 fx=235.072。

**没确定的**：

- **系数映射（shader k0k1k3k4 vs ablation k0k1k2k3）**：六个位置全在 1.00–1.44 倍，一次也没分开（判据 ≥3 倍）。原因是板子最远只推到 57°，而两套模型只差 θ⁷、θ⁹ 两项。这颗相机水平半视场约 53°，也就是说**分歧区正好落在我们最关心的画面边缘**（指尖、手掌边界都在那儿）。按 §1 的实测，65° 时错误模型差 16 px——现在等于在赌。
- **外参数值**：2.2–4.9 px 的位置不少，判据是 <2 px。

**一个新发现：右目残差不随视场半径增长。**

| 位置 | 右目残差中位 | 与半径相关 | 内 25% | 外 25% |
| --- | --- | --- | --- | --- |
| center | 1.60 px | −0.21 | 1.60 | 1.47 |
| near | 4.25 px | −0.70 | 4.45 | 3.27 |

如果是**畸变模型**不准，残差会随半径单调涨；这里是平的甚至反的，说明是**常数级系统差**——外参的小偏差，或**右目角点定位本身的偏差**。同一批数据里左目中位只有 0.15–0.19 px（内参+畸变拟合自洽），右目 1.6–4.3 px，差一个量级。结合 §9.12（右目高频能量只有左目的 0.32），**当前卡住标定验收的很可能是右目成像质量，而不是 `calibration.bin` 本身。**

**结论**：参数齐全、可解析、三角化自洽（ray_gap 1.2–3 mm），但**不能声称"标定好了"**。要闭环至少要：① 棋盘推到 ≥60°，让两套映射分开；② 两只眼都完整覆盖板（现在 near / pitch-up 右目各缺一角）；③ 若要绝对精度，还需真值或多视角 bundle adjustment。

### 9.19 设备回来后的三条实测（2026-12-11 10:2x）

**① Camera2 看不到这颗相机——这条线关掉了。**

```
dumpsys media.camera:  Number of camera devices: 6   (4 台 normal，全部 Back/Front)
grep -c EXTERNAL → 0
```

六个设备全是内置前后摄，**没有 EXTERNAL 硬件级别**。两个后果：

- §9.17 提的「Camera2 客户端 A/B」在这台机器上做不了，「驱动/硬件 vs 我们的 V4L2 用法」无法再靠换客户端来区分。
- 原厂 SDK 的 `HWCamera.java` 走的就是 Camera2 外接相机 → **原厂 SDK / 原厂 SLAM / 原厂手部追踪在这台手机上都跑不了**（除非它另有 V4L2 回退，未见证据）。这也解释了上游只在 Fold7（三星，HAL 带 external provider）上做出 Y8 双目。

**② `video3` 是 metadata 节点，不是第二路图像。**

```
/dev/video2  6DoF Gaming Kit Par-CG012: 6DoF
/dev/video3  6DoF Gaming Kit Par-CG012: 6DoF      ← S_FMT 返回 EINVAL
```

USB 那边也只有三个接口：`:1.0` VideoControl、`:1.1` VideoStreaming（**1 个 bulk 端点**）、`:1.2` HID。**没有第二路流**，原始图像只有 video2 这一条。`tools/uvc-ctrls.c` 就是为查这件事写的，现在留着可复用。

**③ 曝光锁不住——「补光」那套分析无法确定性验证。**

`tools/uvc-ctrls.c` 枚举出全部 6 个控件（**没有厂商扩展单元 XU**）：

| 控件 | 范围 | 当前 | 可写? |
| --- | --- | --- | --- |
| `Gain` | 16..255, step 1 | 64 | **可写**（试过 80，生效） |
| `Auto Exposure` | menu 0..3 | 0 (AUTO) | 只接受 **0 和 2**；**1(MANUAL) 与 3 都被拒（EINVAL）** |
| `Exposure Time, Absolute` | 1..330, step 3 | 50，`flag=0x10`(INACTIVE) | AUTO 下写它 → **EPERM** |
| `Exposure, Dynamic Framerate` | bool | 0 | 可写 |

- 设备不支持手动曝光模式，所以**没有「锁曝光」这个能力**。
- `Exposure Absolute = 50` 而实测长帧是 **10083 µs** → 该控件的单位约 **200 µs**（50 × 200 = 10 ms），短帧 121 µs 不受它管。
- 结论：亮度类实验只能**同帧归一化**（用同帧背景块做参考），不能跨会话比绝对 DN。这也解释了上一轮「右目 0.754 / 0.774 / 0.896 / 0.59」四个值为什么都对不上——那是 AE 在工作，不是硬件差异。
- `Gain` 可写这一点仍有用：拉 gain 看 R/L 比值变不变，可以一次判定「右目偏暗」是**增益分配**（可修）还是**光学**（不可修）。一分钟的活。

改完控件已恢复原值（gain=64、auto=0），复采 60 帧确认链路正常：`bright=20/60`、`exposure 121/10083`、`duplicate=0`。

### 9.20 原厂 SDK 包（`com.huawei.hvrsdkserverapp.apk`）清点：**没有手部追踪**（2026-12-11 11:0x）

来源：本地 `hvrg/huawei-vr-compat-main/原包/`（该仓库 `niceqwer55555/huawei-vr-compat` 的 2026-10-19 快照）。解出到 `hand-pointer/third_party/cv10-kit-sdk/`。

**资产清单**（APK 内 `assets/arm64-v8a/`，与 armeabi-v7a 双份）：

| 文件 | 大小 | 作用 |
| --- | --- | --- |
| `libarvr_slam.so` | 12.0 MB | SLAM/VIO 算法，纯 GLES，**不依赖 HiAI** |
| `libVR6Dof.so` | 6.5 MB | 6DoF 手柄追踪（BlobDetection + PnP + Smooth + VIO 四模块） |
| `SDmmm1_fp16_480_640.om` | 356 KB | HiAI 模型，路径硬编码 `/sdcard/Android/data/com.huawei.hvrsdkserverapp/` |
| `libhcl.so` | 1.2 MB | 华为 Da Vinci NPU DDK（编译路径 `vendor/hisi/npu/framework/domi/aicp_ddk`） |
| `libhiai*.so` ×3 | 1.8 MB | HiAI 推理运行时 + IR |
| `libmindspore-lite.so` | 5.7 MB | MindSpore Lite（**只依赖标准库，有 CPU 后端**） |
| `libWalleAlg/libWalleDev/libvrpose` | — | 位姿/算法 |

**三条结论**

**① 没有手部追踪。** 证据是三处独立的名字：

- C 工厂入口 `GetVR6DofInterface(name, out**)` 接受的模块名只有 `HANDLER_FRAMEWORK` / `HANDLER_BLOBDETECTION` / `HANDLER_PNP` / `HANDLER_SMOOTH` / `HANDLER_VIO` —— **HANDLER 是 Handler 框架**，不是 Hand。
- `BlobDetection` 的方法里是 `PredictHandlePose` / `DetectBlobBBox(CameraData, Controller)` / `ProcessImuPredict(...ControllerState&)` —— 追踪对象是 **Handle（手柄）**，`mHandPosValid` 是 Handle 的缩写。
- `libarvr_slam.so` 搜 `hand|gesture|palm` 只命中 `HandleFrameMatch` / `HW_SLAM_Init` 这类句柄。

顺带更正 §9.17 的说法：`hand-config.bin` **不在本 APK 里**（本包是扁平 `assets/`，没有 `cv10-kit-sdk/` 子目录）。它是 Monado CV10 项目为了编译 6DoF 而需要的资产，来自更新的 rc.9 full 版，性质是配置而非模型。

**② 依赖可移植，但没有图像源 —— 在这台手机上仍然不可用。**

把 9 个库推到 OPPO（骁龙）上跑 `dlopen`：**全部 OK，无一缺依赖**。这说明"原厂 SDK 绑麒麟系统库"的假设在**依赖层不成立**（`libhcl` 自带，不依赖 `/vendor` 里的华为库）。但两件事让它仍然用不了：

- `libVR6Dof.so` 依赖 `libmediandk.so`（AImageReader），`libarvr_slam.so` 一行采集代码都没有 —— **图像都要从 Java 层 Camera2 喂进来**，而本机 `dumpsys media.camera` 里 `EXTERNAL` 设备数为 **0**（§9.19）。没有输入源。
- 工厂调用实测拿不到对象：`GetVR6DofInterface` 用反汇编推断的 `(const char*, void**)` 签名调用，5 个模块名全部返回同一个非零值（`1805189200`）且 `out=null`；`GetSlamInterface` 同理（`951881808`）。说明真实签名或前置条件（日志/句柄初始化）不同，**没有头文件的情况下不能直接调**。

**③ 它反证了我们自己的一个选型问题。** `SDmmm1_fp16_480_640.om` 的输入是 **480×640 全分辨率**，`HANDLER_BLOBDETECTION` 也在全分辨率帧上做 blob。原厂在同样的硬件、同样的 15 Hz A 帧上，用全分辨率做检测；而我们把 640 压到 MediaPipe 的 **192×192**，掌心只剩 13–14 px（§9.13 的根因）。这不是相机限制，是输入尺度选择。

**新增工具**：`tools/soload.c`（按依赖序 dlopen 并打印 dlerror）、`tools/kitfactory.cpp`（调 C 工厂探接口）。NDK clang 直接编。

**结论**：这份包对手势捏合**没有直接帮助**；对"虚拟控制器"路线的价值在于确认了原厂手柄追踪存在、且其 native 层不绑麒麟——但要真正用起来，缺的是 Camera2 可见性（本机没有）和 API 头文件（要逆向）。

### 9.21 卡死判死门槛 1 s，与 Camera2+root 的结论（2026-12-11 11:1x）

**判死门槛 4 s → 1 s。** 4 s 抄自 HwVRGlassLite，但那是 Windows：`usbvideo.sys` 会自己重投 URB，等一等常常自愈；`uvcvideo` 在 `usb_submit_urb` 返回 `-EPERM` 之后**不重投**（§9.15 的机制），那 4 秒是纯等。实测 900 帧撞 6 次、每次 reopen 约 4.6 s 无输出，约 20% 的墙钟时间浪费在等一个不会发生的自愈上。

实现：`SmokeOptions::stale_tolerance_ms = 1000`，`--stale-ms=<ms>` 可切回 4000 做同设备 A/B。

**Camera2 + root：不解决，也不必解决。**

- 设备只有一个 provider：`vendor.qti.camera.provider-service_64`，instance `android.hardware.camera.provider.ICameraProvider/vendor_qti/0`。相机库只有 `camera.qcom.so`（legacy HAL）与 `camx.provider-impl.so`。**没有 external provider 的二进制、没有 `external_camera_config.xml`、没有第二个 provider 的 rc。**
- Android 的外接相机是独立 HAL（AOSP 编译成 `...provider@2.4-external-service`，注册为 `ICameraProvider/external/0`，CameraService 按 instance 名标 `EXTERNAL`）。**缺的是二进制 + VINTF 声明，不是权限。** root 只让"手工塞文件/起进程"成为可能，活仍要自己干：按本机 Android 版本编译 provider（`camera_metadata` 版本差一点就 CHECK 崩）、写 xml、加 manifest 与 sepolicy、重启 cameraserver。1–2 周，成功率中等。
- **即使做成，也不解决卡死**：external provider 内部就是对 `/dev/video*` 做 `VIDIOC_*`，同一层、同一个 uvcvideo、同一套 URB。错误只是被包进 HAL 看不见。
- 它唯一的价值是"原厂同款客户端"的 A/B，而这有更便宜的替代 —— 见下。

**替代诊断工具：`tools/v4l2-min.c`。** 完全独立的 V4L2 客户端，不共享我们任何代码（无 reader 线程、无三缓冲、无 pump），单线程 DQBUF/QBUF，**用内核维护的 `v4l2_buffer.sequence` 判死活**（不是我们的时钟）。判据：

- 它也卡 → 与我们代码无关，驱动/硬件问题，Camera2 白折腾
- 它不卡 → 问题在我们的采集路径，那才值得挖

用法：`./v4l2-min /dev/video2 900`，卡死时打印 `WEDGED: sequence stuck at N for 60 buffers`。

**顺带记一个坑**：Android toybox 的 `date` **不支持 `%N`**，`date +%s%N` 会返回非法值，导致 `$(( (e-s)/1000000 ))` 算出负数。统计墙钟只能用 `%s`（秒级）。

### 9.22 「UVC 卡死」是误判：一个垃圾时间戳毒化了守卫（2026-12-11 11:4x）

**§9.15 / §9.16 的结论推翻。** 那不是驱动卡死，是我们自己的判据被一帧坏 metadata 毒化后连续误报。内核从头到尾没有真的停过。

**证据链（同窗口、同设备状态）**

| 客户端 | 段长 | 结果 |
| --- | --- | --- |
| `tools/v4l2-min`（独立，不解析 metadata） | 900 × 3、1000 × 4 | **全过**，43 fps，`sequence` 单调 |
| 同上，加 `hold=100ms`（模拟 10 Hz 处理） | 200 | 过 |
| 同上，加 `poll()` 等待模式 | 900 × 3 | 过 |
| 同上，加**帧内容哈希**（防"驱动计数但重复内容"） | 1000 × 4 | 过，零重复 |
| `probe capture`（我们的代码，解析 metadata） | 1000 × 5 | **1 次卡死** |

所以差异只在"解析 metadata"。加诊断后抓到：

```
stale frame #1: prev_device_ts=1158006819202994706 device_ts=1296899755000 kernel_seq=203 frame_number=201 exposure_us=121
stale frame #2: prev_device_ts=1158006819202994706 device_ts=1296921880000 kernel_seq=204 frame_number=202 exposure_us=121
stale frame #3: prev_device_ts=1158006819202994706 device_ts=1296934250000 kernel_seq=205 frame_number=203 exposure_us=10083
```

`device_ts` 在**正常前进**（+22.1 ms / +12.4 ms），`kernel_seq` 与 `frame_number` 也在前进，曝光正常交替。但锚点 `prev_device_ts` 是 **1.158×10¹⁸ ns = 36.7 年**。

**机制**：某一帧的 trailer 里时间戳字段是垃圾值（这颗模组的时间戳是自身计数，量级 1e12–1e14，不是 epoch）。它成了锚点 → 之后每一帧正常值都比它小 → `<=` 判据认为"时钟没前进" → 连续 `kStaleFrameLimit = 48` 帧后报 `the device stopped advancing its clock` → 触发 reopen。

这解释了此前所有"规律"：为什么总是报 **48 帧**（那是阈值不是位置）、为什么 reopen 能救（`previous=0`）、为什么"越跑越差"（每次 open 后出现坏帧是概率事件，多跑多中）、为什么换线"改善"（纯噪声，p≈0.16 本来就不可靠）、为什么 `dmesg` 里那条 URB 错误看着像真凶（历史遗留，修复后一轮 900 帧内核 **0 条**）。

**修复（两道，互相独立）**

1. **源头**：`parse_cv10_metadata` 拒绝 `> kCv10MaxPlausibleTimestampNs (1e17 ns ≈ 3 年)` 的时间戳，与已有的 `<= 0` 检查并列。坏帧在这里就被丢，`capture()` 走 `continue`，不进任何判据。
2. **判据**：`capture` 与实时路径都把"**回退超过 1 秒**"识别为时钟重置并重新锚定，而不是计入 stale。真卡死是时间戳**精确重复**（回退 0），两者可以干净区分。这一条是保险：即使将来出现别的坏帧形态，也不会再毒化锚点。

**效果**

| | 改前 | 改后 |
| --- | --- | --- |
| `capture` 1000 帧 × N | 5 次里 1 次失败 | **8 / 8 通过** |
| `backend-smoke` 900 帧 `reconnects` | 3 / 5 / 3 / 7 | **0 / 0 / 0** |
| 一轮 900 帧内核 URB 错误 | 有 | **0** |

**副作用（都是好的）**：不再 reopen，所以每次 4.6 s 的空窗、约 20% 的墙钟损失、"重连后 `armed_` 要不要放宽"的顾虑、`--stale-ms` 的调参，全部消失。自动重连（§9.16）保留为保险丝——真卡死时仍需要它，但它不再是常态路径。

**仍在的未知**：坏帧为什么会出现没有查明（可能是固件偶发、或 buffer 被读到中间态）。它现在被丢弃，代价是一帧；如果将来频率上升，再回头查。

### 9.23 3D 精度首次测量：精度好、准确度差、尺度正确（2026-12-11 13:5x）

此前**从未测过**真实 3D 精度，唯一对标是外部数字（RoboZATA MPJPE(z)=12.5 mm）。这次用了一条不需要真值、不需要新采集的路。

**方法**：同一只手的**掌心长度是解剖学常数**（腕 → 食指根），它的跨帧散布就是 3D 尺度噪声。用 `palm_len_mm` 而不是棋盘，因为（a）走的正是产品实际用的三角化路径，（b）棋盘工具 `calib-check` 只做投影、不做三角化。噪声用**一阶差分 / √2** 估计，避开手真实变形造成的低频漂移。

脚本：`captures/precision3d.py`、`captures/scale_error.py`。

**结果**

| 指标 | h7 | h8 |
| --- | --- | --- |
| 帧数 | 190 | 143 |
| 掌心长度 均值 | **94.32 mm** | **86.11 mm** |
| 掌长 单帧噪声（一阶差分） | **1.55 mm** | **1.16 mm** |
| 掌宽 单帧噪声 | 1.12 mm | 0.69 mm |
| 腕→食指尖（154 mm 基线）单帧噪声 | 1.49 mm | 1.25 mm |
| 段内尺度散布 | 2.3% | 4.5% |
| `ray_gap` 中位 / p90 | 3.01 / 5.64 mm | 2.73 / 3.61 mm |

**三条结论**

**① 精度足够：45 mm 门有 32 倍单帧余量。** 合并 333 帧，单帧尺度噪声 1.40 mm；45 mm / 1.40 mm = **32×**。按 30/35/40 cm 分档，噪声都是 1.5 mm，**不随距离增长**。

**② 标定尺度是对的。** 掌长对距离的回归斜率是 **+7.7 mm/10 cm（h7，r=0.15）** 和 **+2.9 mm/10 cm（h8，r=0.05）**——基本为零。如果 `f` 或基线 `B` 有系统误差，掌长会随距离单调变，这里没有。所以 §9.18 那些重投影残差不构成尺度问题。

**③ 但段间有 8.8% 的系统偏差，来源是 landmark 的姿态敏感性，不是标定。** 同一只手，h7 测 94.32 mm、h8 测 86.11 mm，差 **8.2 mm**。而段内尺度刻度只有 2.3–4.5%。差 8.8% 意味着：

- `gap_mm` 按同比例错：h7 张开中位 72.7 mm 对 h8 80.7 mm（差 11%）
- **同一个物理间隙，两段测出来差约 4 mm，占 45 mm 门的 9%**

姿态敏感性是 MediaPipe 的固有特性（腕 landmark 随旋腕位移），换标定救不了。

**因此建议把 45 mm 绝对门改成比值门**（此前已提过，现在有数据支撑）：

| | 45 mm 门对应的比值 | 说明 |
| --- | --- | --- |
| h7 尺度 | 45 / 94.32 = **0.477** | 固定比值 0.48 在两段里对应**同一个物理间隙** |
| h8 尺度 | 45 / 86.11 = **0.522** | 绝对门则相差 4 mm |

**④ 一个附带发现：45 mm 比想象中松。** 指尖 landmark 是**表面点**，捏到底时测到的最小 gap 是 h7 **26.7 mm**，不是 0。也就是说 45 mm 对应「指尖相距约 2 cm」——门不是太紧，是偏松。真要收紧，阈值应落在 25–30 mm。

**边界**：这里测的是**精度**（重复性），不是**准确度**（绝对 Z 误差）。要绝对准确度需要棋盘真值三角化（`calib-check` 需加 3D 输出，约半小时）或外部跟踪器。目前 `ray_gap` 2.7–3.0 mm 与「掌长不随距离变」是准确度正常的间接证据。

### 9.24 捏合门改成比值：gap / palm_length（2026-12-11 14:1x）

**动机**：§9.23 测出同一只手的掌长在不同采集里差 **8.8%**（94.32 vs 86.11 mm），而段内刻度只有 2.3–4.5%。绝对 45 mm 门因此在两段里指向**不同的物理间隙**（差约 4 mm，占门的 9%）。比值门用同一帧的掌长做分母，把这一项消掉。

**改动**

- `PinchConfig` 新增 `use_ratio_gate`（默认 `true`）、`enter_ratio = 0.48`、`release_ratio = 0.58`；`enter_mm = 45` / `release_mm = 55` **保留**，作为回退与 A/B 臂。0.48 × 94 mm ≈ 45 mm（h7 尺度），迟滞 21% 与 45/55 相同。
- `PinchStateMachine::gate_for()` 每帧按 `palm_length_m` 算出该帧的毫米阈值。**中位窗仍然是毫米**，只移动阈值位置——所以窗口语义、`median_gap_mm()` 的诊断含义都不变。
- 保护：掌长 `< 30 mm`（退化 landmark 集）时**回退绝对门**，不对噪声做除法。
- probe：`--no-ratio-gate`、`--enter-ratio=`、`--release-ratio=`；摘要行新增 `gate=ratio|mm`。

**回归（同一份 exe/.so）**

| 素材 | 门 | accepted | presses / releases | press 帧 |
| --- | --- | --- | --- | --- |
| hand7 | ratio | 190 | **3 / 2** | — |
| hand7 | mm | 190 | **3 / 2** | — |
| hand8 | ratio | 143 | **2 / 1** | **i=123, 216** |
| hand8 | mm | 143 | **2 / 1** | **i=122, 215** |

事件数逐项相同；**hand8 的 press 晚 1 帧**——它的掌长是 86 mm，阈值由 45 降到 41.3 mm，要等 gap 更低才越线。这一帧之差正是比值门在补偿「这段把手量小了 8.8%」。

**单元测试**：`test_ratio_gate_scales_with_palm_length`——94 mm 掌在 45 mm 触发、86 mm 掌在 40 mm 触发、绝对门对两者给出同一答案、掌长缺失时回退。`ctest` **14/14 通过**（`hand()` 辅助函数新增的 `palm_length_m` 默认 0，所以改动前的所有测试继续走绝对门，行为零变化）。

**一个记下的隐患（未改）**：hand8 的逐帧日志里有 **3 帧 `gap_mm=0`**，即两个指尖 landmark 完全重合，属退化帧。当前数据下没有造成误触（presses 仍是 2），但如果它落在 refractory 之外会凭空触发一次。若要处理，应在 `update()` 入口加「`gap < 5 mm` 视为不可用」的下限，而不是让比值门去兜。

### 9.25 无画面盲测通过：8 压 8 松、窗口 both_rate 1.000（2026-12-11 15:04）

**协议**：操作者戴着眼镜、不开预览，只听声音。脚本先等「双目配准连续 20 帧不断」才起拍，随后 `准备 → 三 → 二 → 一`，再 8 声 1.6 s 的咔哒，每声捏一下。

```
run            pinch-g
presses        8        releases 8
press i        212 222 232 243 255 268 280 291
press 间隔     1.33 1.33 1.47 1.60 1.73 1.60 1.47 s   (稳定值 1.60 s = 拍长)
窗口 both_rate 1.000    (i=192..302，111 帧，零掉帧)
gap_mm         min 21.0 / p10 31.7 / 中位 86.3
掌长中位       85.4 mm
```

**这是「能不能上真机」这一问的正面回答**：真人手、真节拍、真相机，8 次捏合 8 次全中，噪声段一帧没掉。之前三轮不是手势问题，是**通信问题**——操作者听不到节拍。

**为了让盲测可测量，修掉的六件事**（每条都单独造成过一轮 FAIL）：

| # | 现象 | 根因 | 处置 |
| --- | --- | --- | --- |
| 1 | 三轮"没跟上拍子" | `output muted: true` + 音量 0 | `osascript set volume output volume 70` 且 `without output muted`；音量**按设备存**，插耳机后要重设 |
| 2 | 8 声"捏"实际间隔 1.9 s | `say` 走系统语音队列，串行排队 | 节拍改用 `afplay -v 1.5 scripts/assets/click.wav`（独立队列，点下即响） |
| 3 | 900 帧跑了 116 s | `--frames` 数的是**处理帧**（约 8 Hz），不是原始帧（45 Hz） | 按 8 Hz 折算，170 帧 ≈ 22 s |
| 4 | 日志 30 行一批，"手举起来了"晚 5 s | adb 管道上的 stdout 是块缓冲 | `probe/native/main.cpp` 在 `++processed;` 后加 `std::cout.flush()` |
| 5 | 只 11 帧连续配准就起拍 | 锁定按"距首次检出 ≥2 s"计时，与中间掉帧无关 | 改成**内容判定**：最近 20 帧的 frame 行必须全部是 accepted |
| 6 | 8 声只捏了后 4 下 | 锁定后 1.5 s 就响，操作者不知道钟已起 | 加 `准备 / 三 / 二 / 一`，人声倒数与咔哒音色区分 |

**新增工具**

- `scripts/blind-test.sh`——`--mode auto`（等锁定后起拍，默认）/ `pinch`（固定 lead）/ `hold`（只摆位）
- `scripts/blind-align.sh`——把「配准成功」变成两个词：`看到`（首帧 accepted）、`没了`（连续 3 s 无 accepted），用于无画面找位置
- `tools/blind_report.py`——判据落在**节拍窗口**内，不是整轮：操作者听完就放手，尾部空帧会把 `both_rate` 稀释到 0.18（`pinch-a` 就是这样误报的）

**找位置的实测数据**：`align-c` 里前 1232 帧无检出，放下手前出现 **连续 259 帧 100%** 的锁定段——说明甜点区存在且很稳，30–35 cm、掌心朝眼镜、画面中心略下。

### 9.26 UDP 出口：`--udp=<host:port>`（2026-12-11 15:2x）

盲测证明了判据，但 probe 的输出还只有人能读。这一节把「手在哪、捏没捏」变成一根线。

**开关**：`backend-smoke ... --udp=192.168.3.1:47811`。不加就和以前完全一样（纯 transcript）。开启时先打一行 `udp sink -> host:port`，开不出来直接退出而不是假装在发。

**报文**（每个 processed frame 一条，位置固定，追加字段安全、插入字段不安全）：

```
HVPP1 <seq> <t_ns> <flags> <ax> <ay> <az> <ox> <oy> <oz> <gap_mm> <palm_mm>
```

| 字段 | 含义 |
| --- | --- |
| `seq` | 自增序号，用来算丢包 |
| `t_ns` | 模组时钟（ns），不是墙钟 |
| `flags` | bit0 tracked / bit1 pressed / bit2 released / bit3 pinched |
| `a*` | 指向单位向量，rig 坐标系 |
| `o*` | 指向原点（食指根），米，rig 坐标系 |
| `gap_mm` / `palm_mm` | 诊断用：捏合间距与掌长 |

**丢跟踪时只发三个字段**（`HVPP1 seq t_ns flags`），不重复旧 aim：接收端要自己决定滑行多久，而不是被喂一个看起来有效的旧值。

**验证**（`--replay hand7.hvrds`，190 帧）：

```
TOTAL 190 包 / 190 accepted 帧        → 零丢包
flags 分布: {1:156, 9:29, 11:3, 5:2}
  bit1(pressed) 3 次 = 摘要里 presses=3
  bit2(released) 2 次 = 摘要里 releases=2
  bit3(pinched) 32 帧 = 捏住期间保持
```

**为什么是文本不是 packed struct**：8 Hz、约 120 B/包，带宽无意义；而一次端序或对齐假设错的排查要一个下午。浮点用 `%.4f`，C locale，无千分位。

**参考实现**：`tools/udp_listen.py`（Python，30 行解析）。Unity 侧同样短：

```csharp
using System; using System.Net; using System.Net.Sockets;

var sock = new UdpClient(47811);
var from = new IPEndPoint(IPAddress.Any, 0);
while (true) {
    var f = System.Text.Encoding.ASCII
              .GetString(sock.Receive(ref from)).Split(' ');
    if (f[0] != "HVPP1") continue;
    int flags = int.Parse(f[3]);
    bool tracked = (flags & 1) != 0, pressed = (flags & 2) != 0,
         released = (flags & 4) != 0, pinched = (flags & 8) != 0;
    if (f.Length < 11) continue;                 // 丢跟踪
    var aim = new UnityEngine.Vector3(
        float.Parse(f[4], System.Globalization.CultureInfo.InvariantCulture),
        float.Parse(f[5], ...), float.Parse(f[6], ...));
}
```

注意 `float.Parse` 必须带 `InvariantCulture`——中文区域设置会把 `.` 当成小数点以外的符号。

### 9.27 指针坐标系钉死：左目帧、x 右 / y 下 / z 前（2026-12-11 15:4x）

三轴全部用**位移实验**定下来，不靠猜。数据和完整契约见 `docs/pointer-frame-contract.md`。

| 实验 | 观测 | 结论 |
| --- | --- | --- |
| 手在眼前约 40 cm | `origin.z = +0.39…+0.42` | **+z 向前** |
| 手向左平移 24 cm | `origin.x` +0.239 → −0.002 | **+x 向右** |
| 手向上抬（实测 5 cm） | `origin.y` +0.181 → +0.140 | **+y 向下** |

坐标系是**左目光学帧**，不是头部帧：两目各向外偏航 22.6°，「沿 z 看」是左目正前方。
旁证：正前方那段 `x/z = 0.562`（29.4°），理论 `tan(22.6°)=0.416`，差 6.8° 属瞄准误差；
**符号是正的**这一点与「x 向右」互相印证。

`aim` 的语义是 `normalize(index_tip − wrist)`、原点在手腕——不是"从眼睛穿过指尖"的射线，
起点靠后约 9 cm。要做 raycast 的消费方需自己换起点，这是**语义变更**，不藏在代码里改。

**一个失败的实验，记下来免得重做**：让操作者"食指指向正前方"，结果 `aim` 收敛到
`(0.0, −0.83, −0.5)`——手指竖起且朝相机一侧倒，不是水平向前。人对"正前方"的理解是
"远离我、水平"，手形一变就变成"朝上"。要量偏航必须明确要求**四指并拢、手竖起、
指向墙**，而不是"伸出食指"。

### 9.28 契约判据入 ctest：`pointer_contract`（2026-12-11 15:5x）

坐标系那几条不能只写在文档里——今天它们**每一条都错过一次**（轴符号、偏航方向、
「眼→指尖」的含义）。写在文档里的断言会漂，被执行才会钉住。

**注册**：`tests/CMakeLists.txt` 末尾，跑
`tools/pointer_contract_check.py tests/data/pointer-golden.txt`，夹具是 90 包真实报文
（2026-12-11 15:38「正前方」段，含开头几包丢跟踪短报文）。`ctest` 现 **15/15**。

**三个门槛，各自有理**（都在工具顶部具名常量）：

| 常量 | 值 | 为什么是这个数 |
| --- | --- | --- |
| `TOL_ROTATION` | 1e-12 | 旋转矩阵正交到浮点误差；**det 必须 +1**，−1 是镜像，正是要抓的错 |
| `TOL_SAME_LINE_M` | 1e-9 | 一米的一亿分之一。两点沿射线平移是同一条线，超了就是构造错了 |
| `TOL_MECHANISM_DEG` | 2.0 | 「眼→指尖」−「眼→手腕」必须等于 `atan(手长/手距眼)`；残差≈0 才证明 70° 是视线不是误差 |

**一个必须记下来的教训：自指判据等于没判据。**

第一版 `[1]` 写成 `abs(yaw_of_camera_z + LEFT_EYE_YAW_DEG) < 1e-9`——旋转是用这个
常量造的，又拿同一个常量去验收。把 `LEFT_EYE_YAW_DEG` 改成 −22.6（错号），
**测试照样 PASS**。修法是把它拆成两个独立的值：`LEFT_EYE_YAW_DEG` 造旋转，
`EXPECTED_CAMERA_Z_YAW_DEG = -22.6` 做期望，后者硬编码并说明物理来源。

**三条判据都做过反向验证**（改坏之后必须 FAIL，否则等于没测）：

| 改动 | 结果 |
| --- | --- |
| 偏航符号改成 −22.6 | 方位角 +22.60° → **FAIL** |
| 落点比较改用 `b_dir` | 偏差 **3.151 m** → **FAIL** |
| 残差预测项置零 | 残差 **+12.24°** → **FAIL** |

以后换了一台设备/一段新录制，只要 `python3 tools/pointer_contract_check.py <报文日志>`
就能复验，不需要相机。

### 9.29 GPU delegate：1.6–1.95× 帧率，landmark 差异小于自身噪声（2026-12-11 16:0x）

`MediaPipeHandDetectorConfig::use_gpu`（默认 `true`），probe 加 `--cpu` 回到旧基线做 A/B。
两处 delegate 都改（主管线 + ROI 重试的 IMAGE 模式检测器）。

**同机同回放，四组**

| 素材 | delegate | `rate_hz` | accepted | `both_rate` |
| --- | --- | --- | --- | --- |
| hand7 | GPU | **11.29** | 190 | 1.000 |
| hand7 | CPU | 5.80 | 190 | 1.000 |
| hand8 | GPU | **9.35** | 144 | 0.649 |
| hand8 | CPU | 5.79 | 143 | 0.644 |

1.6–1.95×，`both_rate` 持平或略好（hand8 144 vs 143）。**帧之内的含义**：一条帧在
11.3 Hz 下是 89 ms，释放事件仍是"按压后第 2 帧"，即从 286 ms 降到 177 ms。

**精度守卫**（hand7 190 帧逐帧对拍 index_tip 世界坐标）

```
index_tip 位置差  中位 0.74 mm   p90 2.23   max 8.38
gap_mm 差         中位 0.38 mm   p90 1.43   max 7.04
```

对比管线自身的单帧尺度噪声 **1.40 mm**（§9.23）：GPU 与 CPU 的差异**小于管线噪声**，
所以这不是"用精度换速度"，而是换了一条同样精度的更快路径。单帧 max 8.38 mm 是离群值，
落在 hand7 那次左目短暂丢失的同一批帧上。

**代价**：`.so` 从 27.4 MB 涨到 35.3 MB（GPU 版 kernel 编进去了）。设备上
`/data/local/tmp/hand-pointer` 是 tmpfs，够用。

**注意**：GPU 版必须和 probe 同批构建——`use_gpu` 是新加的配置字段，
旧 probe 配新 `.so`（或反之）会因为结构体布局不同读出垃圾值。

### 9.30 `--dump-rejects`：把"检测不到"变成能看的图（2026-12-11 16:40）

**动机**：操作者反馈"只有掌心朝天地才有指针"。这句话是关于**像素**的断言，而录制回答不了它
——录制不能按需复现。所以让探针在**它自己判失败的那一帧**把左目、右目两个平面各写一份。

**开关**：`--dump-rejects=<dir>`（默认关闭）、`--dump-limit=<n>`（默认 40 帧）。
写 `L_<frame>.gray` / `R_<frame>.gray`，裸 640×480 字节，主机侧两行 numpy 就能出图——
探针里不装编码器。

**第一次实测**（两段各 130 帧，人声倒数后给提示）：

| 提示 | accepted | both_rate |
| --- | --- | --- |
| 「掌心朝向眼镜」 | **122 / 130** | **0.938** |
| 「掌心朝上」 | 0 / 130 | 0 |

第二段的 80 张转储图**里没有手**——画面是一张静止的办公桌面（40 帧均值全部 46.0，
完全一致），说明手根本没进视野，不是检测器拒绝。**所以"掌心朝上"那一段是无效实验**，
不是反例。

第一段的 8 张转储里也没有手：那是起点/换姿势时手还没抬起来的几帧。

**结论**：掌心正对眼镜、33 cm 处，**93.8% 的帧能配准**（`ray_gap_median 0.68 mm`）。
之前"只有掌心朝天地才行"的体感，至少在当前距离上不能复现。要判它是否存在，必须在
**同一位置只转手腕**，并且用转储图确认两段里都真有手——这正是这个开关存在的意义。

### 9.31 掌心朝镜头只有 65%：`wrong_side` 是误杀，不是朝向问题（2026-12-11 16:5x）

**干净对照**（同一位置 33 cm，只转手腕，手不移动，一次连续录制）：

| 段 | 帧数 | accepted | 通过率 | 拒绝构成 |
| --- | --- | --- | --- | --- |
| 掌心朝眼镜 | 46 | 30 | **65.2%** | 9 帧左目漏检（手刚进区）+ 6 帧 `wrong_side` + 1 双空 |
| 掌心朝上 | 76 | 75 | **98.7%** | 1 帧 |

**`wrong_side` 那 6 帧的诊断自相矛盾**：

```
frame=60  lside=R rside=R  epi_px=2.04  scale_ratio=0.973  lconf=0.95 rconf=0.88  chir3d=-0.304
frame=66  lside=R rside=R  epi_px=0.67  scale_ratio=0.998  lconf=0.91 rconf=0.91  chir3d=-0.187
```

两目各自都判右手、置信度 0.9、极线残差 **0.67 px**、尺度比 **0.998**——配对几乎完美，
只有 3D 三重积说"左手"。三重积 = `(index_mcp−wrist) × (pinky_mcp−wrist) · (thumb_tip−wrist)`，
最脆的一项就是**拇指尖**：掌心正对镜头时拇指贴在掌面上，**它几乎没有视差**，深度成了噪声，
符号随之翻。**这是误杀。**

**改法**：`side_policy = kGeometry` 不再单独否决。只有当**两目的标签也都说"不是右手"**时才拒
（那才是真左手）；两目说右手而三重积说左手时，**保留这一对**，并在 `StereoQuality::chirality_conflict`
里记下来、在摘要里计 `side_conflicts`。两处判定点（`diagnose_pair` 与 `pair`）都改了，
否则 accept 路径仍会拒。

**另一条被排除的路**：先怀疑是"掌面逆光成暗块"，试了三种预处理变体（在同 16 个最差帧上离线回放）：

| 变体 | accepted |
| --- | --- |
| 原图 | 16 / 38 |
| gamma 0.50 | 11 / 38 |
| gamma 0.35 | 11 / 38 |
| 局部对比度归一化 | 0 / 38 |

**全都更差**，说明预处理不是瓶颈，`wrong_side` 才是。

**效果**（同一批 16 个最差帧重复 3 轮，扣掉 10 帧预热）：

```
改前 16/38 (42.1%)   →   改后 37/38 (97.4%)
hand7 190/190 1.000  presses=3 releases=2  side_conflicts=0   不变
hand8 144/222 0.649  presses=2 releases=1  side_conflicts=0   不变
```

`ctest` 15/15。新增 `--dump-rejects=<dir>` / `--dump-limit=<n>`：把判失败那帧的左、右目
各写一份裸 640×480（`L_<frame>.gray` / `R_<frame>.gray`），主机侧 numpy 两行转图。
上面每次"看一眼"都是靠它，没有它只能在黑箱里猜。

### 9.32 决定通过率的是背景光，不是朝向（2026-12-11 17:1x）

同一个姿势（33 cm、掌心朝眼镜）、同一套代码，换位置后：

| 场景 | 帧数 | accepted | 通过率 |
| --- | --- | --- | --- |
| 办公桌前，手背后是玻璃隔断和发亮地面 | 130 | 0 | **0%** |
| 换到暗处 | 140 | 108 | **77.1%**（持握窗口内 **108/108 = 100%**） |

后者的 32 个拒绝**全部在「好」之后**（手已放下），持握期间一帧没丢。`gap_mm` 中位 101.7
（五指张开），`side_conflicts=1`（第 9.31 节那条规则命中一次并被保留）。

**诊断链条**（每一步都有图或数）：

1. 17:04–17:14 四次实测全 0%，但 dump 出来的画面里手清清楚楚 → 不是位置问题
2. `--cpu` 也是 0，日志无 GPU 报错 → 不是 delegate
3. 把那些帧拼成 `hvrds` 回放，同样 0 → **图像本身检测不出**，不是实时路径
4. 图上手的背后是**玻璃隔断／发亮的地面**，掌面朝镜头 = 掌面背光 = 低对比剪影
5. 换个暗背景，同一个姿势 100%

**结论**：`wrong_side` 那条修的是真的误杀（离线 16→37 验证过），但它不是通过率的主因；
主因是**掌面逆光**。这条属于使用条件，写进使用须知比改代码有用：
**手背后不要有强光源（窗户、玻璃隔断、显示器），掌心朝镜头时尤其重要。**

一个被排除的候选：在 16 个最差帧上试过 gamma 0.5 / 0.35 与局部对比度归一化，
分别 11/38、11/38、0/38，全部差于原图 16/38 —— 预处理不是出路。

### 9.33 掌心朝镜头姿势下的 8 拍捏合：8 压 8 松（2026-12-11 17:2x）

暗背景、33 cm、掌心朝眼镜，`blind-test.sh --mode auto`（锁定后起拍）。

```
run             pinch-j
presses         8        releases 8
press i         302 313 326 338 351 363 376 389
press 间隔      1.47 1.73 1.60 1.73 1.60 1.73 1.73 s   (拍长 1.60 s)
both_rate 窗口  1.000    (i=282..401, 120 帧)
gap_mm          min 18.7 / p10 27.0 / 中位 104.5
掌长中位        90.0 mm
```

**中途有两次 6/8，原因都不是手势。** 第一次 `presses=0`：捏合最浅只到 **40.7 mm**，
门限是 `0.48 × 87.8 = 42.1 mm`，176 帧里只有 2 帧压过门限——**捏得太浅**，
提示"捏到底、让指尖真的碰到"后 `gap` 立刻降到 11.7 mm。第二次 6/8：**头两拍没接上**，
因为脚本在重写时丢了 3-2-1 倒数，第一声咔哒对操作者来说是突然的。补回倒数后 8/8。

**一个数字要记下来**：这一轮 `presses` 间隔对回帧号是 11–13 帧，按 7.5 Hz 才是 1.6 s。
用 11 Hz 折算会得到"1.0–1.18 s"，看起来像操作者越拍越快——**帧率必须从日志取，
不能沿用上一轮的值**。这一轮的收尾摘要没打印（脚本提前停了探针），所以
`blind_report.py` 的 `--rate` 是手填的 7.5，来源就是拍长本身。

### 9.1.3 NDK r26d 下的复现验证（2026-12-14 15:45–16:45）

§9.1 里那条命令指向的 `/private/tmp/android-ndk-r27d` 已被系统清理，
bazel 输出基目录的旧符号链接也变成了空指针。2026-12-14 用 **NDK r26d** 重走了一遍，
结论：**r26d 完全可以复现出功能等价的 `.so`**，不需要 r27d。

环境（唯一有效的一组）：

```bash
export JAVA_HOME=$HOME/hvrg/jdk17/Contents/Home
export ANDROID_NDK_HOME=$HOME/Library/Android/sdk/ndk/android-ndk-r26d   # 注意是 SDK 下的 ndk/
export USE_BAZEL_VERSION=6.5.0        # 必须在 mediapipe-src 里跑；在 ~ 下跑 bazelisk 会去下 9.3.3
export PATH=$HOME/hvrg/bin:$JAVA_HOME/bin:$PATH
```

`USE_BAZEL_VERSION` 其实由源码树根目录的 `.bazelversion`（内容 `6.5.0`）决定，
bazelisk 从 **cwd 向上**查找；所以只要 `cd third_party/mediapipe-src` 就不会取错版本。

构建命令与 §9.1 相同（`--jobs=4 --local_ram_resources=12288` 仍是必需项）。

**真实耗时**：**54 min 40 s**，1799 个动作。不是冷启动 —— 输出基目录
`/private/var/tmp/_bazel_dornamwu/<hash>/` 保留了 4.2 GB 缓存（`external/` 占 3.8 GB，
所有外部依赖都在），所以只重编了因换 NDK 路径而失效的 C++ 动作。

**产物校验（三项全过，符号数是「下限」不是等值）**：

| 检查 | 期望 | 实测 |
|---|---|---|
| `llvm-readelf -lW` LOAD 对齐 | `0x4000` | `0x4000` ✅ |
| `llvm-nm --defined-only` 含 `hand_pointer` | ≥48 | **91** ✅ |
| `llvm-nm -D --defined-only` 含 `SingleViewDetector` | ≥10 | **13** ✅ |

§9.1.2 说「应为 48/10」，那是当时那版 `--gc-sections` 下的计数；新版符号更多
（`--no-gc-sections` 生效、未 gc 掉），只要**不为 0** 就说明对象文件真的进产物了。
真正的判死标准仍是 §9.1.2 那条：符号数为 0 才是「惰性提取」故障。

**功能等价性验证（关键，别只看能不能跑）**：

同一份 `captures/c3fix.hvrds` 回放，新旧两条链路逐字段对比：

| 字段 | r27d（旧 .so） | r26d（新 .so） |
|---|---|---|
| processed / accepted | 30 / 30 | 30 / 30 |
| both_rate | 1 | 1 |
| `ray_gap_median_mm` | **4.30284** | **4.30284** |
| `chir3d_median` | 0.28448 | 0.28448 |
| verdict | PASS | PASS |

六个有效数字完全相同，说明 r26d 编出的产物与原产物**功能等价**，不是「碰巧能跑」。

实时路径也验了：`source=camera processed=60`，相机采帧 → 推理 → 管线全链正常
（`accepted=0` 是因为手上不在画面里，属预期）。

**部署注意**：新 `.so` 的 `DT_NEEDED` 是精确文件名 `hvr_mediapipe_hand_backend.so`，
所以放新版本时要单独建目录、且**文件名不能改**：

```bash
D=/data/local/tmp/hp-r26
adb shell "su -c 'mkdir -p $D && chmod 777 $D'"
adb push bazel-bin/hvr_backend/hvr_mediapipe_hand_backend.so $D/
adb push build/hp-android-r26/hand-pointer-probe $D/
adb shell "su -c 'cp /data/local/tmp/hand-pointer/{libc++_shared.so,libopencv_java4.so} $D/ && chmod 755 $D/*'"
# 运行必须带 LD_LIBRARY_PATH，否则 .so 解析不到
adb shell "su -c 'cd $D && LD_LIBRARY_PATH=$D ./hand-pointer-probe ...'"
```

旧 `.so` 备份在 `~/hvrg/so-backup-r27d.so`（26 MB），回退时直接推回去即可。

**一个坑**：`VIDIOC_S_FMT: Device or resource busy` 不一定是设备端占着。
本机跑着的 `tools/live_view.py`（8110 预览）会周期性开关相机，
它开着的时候设备端任何一个进程都拿不到 `/dev/video2`。先用 `lsof -nP -iTCP:8110 -sTCP:LISTEN`
确认，`pkill -f tools/live_view.py` 之后再跑 probe。

#### 9.1.4 bazel 缓存的持久化（2026-12-14 16:45）

**先纠正一个误解**：bazel 的输出基目录在 `/private/var/tmp/` 下，**不在** `/private/tmp/`。
这两个目录的清理策略完全不同，NDK 那次被清是因为后者。

查证结果：

```
/etc/defaults/periodic.conf:
  daily_clean_tmps_enable = "YES"
  daily_clean_tmps_dirs   = "/tmp"      # 只有 /tmp，没有 /var/tmp
  daily_clean_tmps_days   = "3"
```

外加反证：`/private/var/tmp/kernel_panics` 的 mtime 是 **2026-03-31**，八个月没被动过。
所以 macOS 的每日清理**根本不覆盖** `/var/tmp`，`§9.1` 里 NDK r27d 消失是 `/private/tmp`
（= `/tmp`，启动时清空 + 3 天未访问清理）造成的，与 bazel 缓存无关。

即便如此，仍把缓存**搬到了 home 目录**，原因是这里有个真实威胁：
用错 bazel 版本（比如在 `~` 下跑 bazelisk，它会取到 `.bazelversion` 之外的版本）
会新建 install base，而 bazel 会回收「旧 install base 对应的 output base」。

**做法（不重编译，缓存零损失）**：

```bash
cd third_party/mediapipe-src && bazelisk shutdown        # 先放锁
mv /private/var/tmp/_bazel_dornamwu ~/hvrg/.bazel-dornamwu
ln -s ~/hvrg/.bazel-dornamwu /private/var/tmp/_bazel_dornamwu
```

**为什么用符号链接而不是改 `--output_user_root`**：output base 内部
`execroot/*/external/*` 全是**绝对路径软链**（指向 `/private/var/tmp/...`）。原地留一个
软链，所有绝对路径继续解析，缓存不用重建；改成 `--output_user_root` 会换 output base 路径，
action cache 跟着作废，等于 55 分钟白跑。

**验证结果**：

| 项 | 结果 |
|---|---|
| `bazel info output_base` | 解析为 `/Users/dornamwu/hvrg/.bazel-dornamwu/<hash>`（规范化了，目录同一个） |
| 重跑同一构建 | **`2876 / 2876 checking cached actions`，1 个动作**，无重新编译 |
| 耗时 | 288 s，但 Critical Path 仅 6.64 s（全是分析与包加载，非编译） |
| `.so` 产物 | 27 M，时间戳未变，校验和未变 |
| `/var/tmp` 占用 | 只剩一个 **36 字节**软链；实际 5.0 GB 在 `~/hvrg/.bazel-dornamwu` |

**结论：进程无关地持久，且缓存完好。** 以后只要 `cd third_party/mediapipe-src` 再跑
bazelisk 就能命中缓存（`.bazelversion` 会保证取到 6.5.0）。

**注意**：`~/hvrg/.bazel-dornamwu` 有 5.0 GB，做备份/迁移时别忘了它；
如果它被删，重建代价是 §9.1.4 之前实测的 **54 min 40 s**。

### 9.34 P1-9 变体启动自检：默认不再写死 `左=raw / 右=CLAHE`（2026-12-15）

探针默认走启动自检：前 ~2 秒（≤ 30 帧且 ≤ 2000 ms）两眼都跑 `kBoth`，按眼统计 raw / CLAHE
各自产出候选的帧覆盖率，覆盖率 ≥ 80% 的变体被锁定（两种都 ≥ 80% 时保留手测默认：左 raw、右 CLAHE），
否则保持 `kBoth`；手不在画面（有效帧 0）或有效帧 < 8 时标 `undetermined`、保持 `kBoth`。
锁定是**原地 `lock_variant()`**（关掉落选 landmarker），不重建 detector。

尾部开关：

| 开关 | 含义 |
|---|---|
| （默认）/ `--self-check` | 启动自检，锁到单变体后每帧 2 次推理（~15 Hz） |
| `--fixed-per-eye` / `--per-eye-variant` | 旧写死分配 `左=raw / 右=CLAHE`，回放 A/B 与复现旧数据用 |
| `--with-raw` | 两眼都跑 raw+CLAHE（4 次推理，旧基线） |
| `--no-clahe` / `--clahe-only` | 两眼只用 raw / 只用 CLAHE |
| `--swap-eyes` | 验收 #2 测试用：交换两幅图像平面，自检应锁出相反分配（配对几何会失配，预期） |

自检日志行（stdout，紧跟在判定完成那一帧之前）：

```
[variant-self-check] frames=16 window_ms=2066 L(frames=16 raw_hits=16 clahe_hits=16 both=16 raw_wins=0 clahe_wins=0 cov_raw=1.000 cov_clahe=1.000 -> lock_raw) R(...) mode_L=raw mode_R=clahe lock_ms=124 total_ms=2190 status=locked legacy_match=1
```

汇总行追加 `variant_L=raw variant_R=clahe self_check=locked post_lock_hz=15.0963`。
`status`：`locked`（双眼锁定）/ `partial` / `keep_both` / `undetermined` / `incomplete`（运行在窗口结束前停止）/ `disabled`。

验证命令（设备，`/data/local/tmp/hp-r26`）：

```bash
# 回放默认自检：应 lock_raw / lock_clahe、legacy_match=1、both_rate=1
./hand-pointer-probe backend-smoke /data/local/tmp/hand-pointer/hand_landmarker.task \
  /data/local/tmp/hand-pointer/calibration.bin --replay /data/local/tmp/hand-pointer/c3fix.hvrds
# 验收 #2：相反分配自动纠正（mode_L=clahe mode_R=raw legacy_match=0）
... --replay /data/local/tmp/hand-pointer/c3fix.hvrds --swap-eyes
# 验收 #3：无手启动（status=undetermined，mode_L=both mode_R=both，lock_ms=0）
./hand-pointer-probe backend-smoke ... 30 /dev/video2
# 验收 #1/#4：实机带手 250 帧（2026-12-15 实测 accepted=250/250、post_lock_hz=15.10、total_ms=2190）
./hand-pointer-probe backend-smoke ... 250 /dev/video2
```

**踩过的坑：不要用 `create()` 重建 detector 来做锁定**。CV10 上每个 landmarker 初始化约 3 s
（logcat 每次 `Successfully initialized EGL` 间隔 ~3 s），双眼重建 `rebuild_ms≈6.2 s`，直接超 3 s 预算；
且新 landmarker 没有跟踪历史，重建后右目 CLAHE 掌检测器在 `c3fix.hvrds` 上再也无法重新捕获
（右目候选全 0，both_rate 掉到 0.33–0.63；`c3tail.hvrds` 切片单跑 `--fixed-per-eye` 也复现：
新右目 20 帧全 0，而中段起跑能锁住并跟踪到尾部）。原地锁定时胜者 landmarker 从第 0 帧起一直在喂，
跟踪锁不丢，`lock_ms≈0.1 s`。

**判定规则的坑**：实机手离得近时两眼 raw/CLAHE 几乎每帧都检出（16/16），最初按「独占胜场」统计会得到
`keep_both`/`undetermined`、停留在 4 次推理；改为「覆盖率 = 命中帧 / 有效帧」后，两变体都 ≥80% 时保留
该眼手测默认，既锁到单变体（15.1 Hz）又不会因 1 帧覆盖率差异把默认翻成在远距离会失效的变体。

### 9.35 免 root 方案调研（2026-12-15 下午，网上 + GitHub）

**结论先行**：没有现成的「CV10 免 root 相机」项目可抄；但硬件/协议层面对我们有利——相机是 **bulk 端点 UVC**，
Android 公开的 USB Host API 可以免 root 解绑内核 uvcvideo 并自己收流。最可行的免 root 路线是
**APK 用 UsbManager + libuvccamera/AUSBC 风格 UVC 用户态取流**，而不是 Camera2 或 Shizuku。是否在 OPPO/Android 16
上真的走通，只差一个最小 APK 实测（`claimInterface(force=true)` 的 SELinux 放行 + bulk 收流）。

**① 设备事实（本次实测，/sys 与描述符解码）**

| 设备 | VID:PID | 接口 | 驱动 |
| --- | --- | --- | --- |
| 眼镜 CV10 音频+HID | 12d1:1092 | 1.0/1.1/1.2 音频（snd-usb-audio），1.3 HID | 不是相机 |
| 眼镜 HID | 12d1:107e | 1.0/1.1/1.2 厂商自定义（ff，3 对 bulk），1.3/1.4 HID | 无驱动 |
| **相机 6DoF 套件 Par-CG012（OV0001 / Omnivision）** | **12d1:3a09** | **1.0 UVC VideoControl**（EP 0x86 interrupt IN 64B）、**1.1 UVC VideoStreaming**（**仅 alt 0，1 个 Bulk IN 端点 0x81，512B**，无 isochronous）、1.2 HID（EP 0x89 interrupt IN 128B） | **uvcvideo（built-in，非模块）**，创建 `/dev/video2`（video3 无 S_FMT） |

- 描述符：UVC 1.10；唯一格式 **YUY2 640×481**（1 个 frame 描述符）；`dwMaxVideoFrameBufferSize = 615680`
  = `640*480*2 + 1280`，正是 `kRawStereoFrameBytes`（左 640×480 Y8 + 右 640×480 Y8 + 1280 元数据行）。
  也就是说 UVC 线上负载**就是**我们现有的 Y8 双目裸帧，用户态拿到后不需要 YUYV 解码。
- `lsmod` 无 uvcvideo（内建），`/sys/bus/usb/drivers/uvcvideo/` 绑定 `1-1.3:1.0` 与 `1-1.3:1.1`。
- `/dev/bus/usb/001/005` = `system:system 0660 u:object_r:usb_device:s0`；SELinux Enforcing；`getconf PAGE_SIZE=4096`。

**② 为什么免 root 在原理上成立（源码级证据）**

- AOSP `frameworks/base/core/jni/android_hardware_UsbDeviceConnection.cpp`：
  `claimInterface(intf, force=true)` 先 `USBDEVFS_CLAIMINTERFACE`，返回 EBUSY 且 force 时调用
  `usb_device_connect_kernel_driver(iface, false)`（即 `USBDEVFS_DISCONNECT` 旧 ioctl）再 claim。
- 内核 `drivers/usb/core/devio.c`：`USBDEVFS_DISCONNECT`（proc_ioctl 的 case）**没有 CAP_SYS_ADMIN 检查**，
  直接 `usb_driver_release_interface(driver, intf)` 解绑 uvcvideo；只有 `USBDEVFS_DISCONNECT_CLAIM`
  和显式 `USBDEVFS_DROP_PRIVILEGES` 才有约束。`releaseInterface` 会 `CONNECT` 让 uvcvideo 重新绑回。
- 应用拿到的 fd 由 system_server（system uid）通过 UsbManager 授权后下发，不依赖 app 直接 open 节点；
  USB Host 是 Android 公开 API（ioctl/bulk 在 usb_device 上对 untrusted_app 放行，libuvccamera 在大量非 root 机型上已验证）。
- 关键点：**相机是 Bulk 端点**。Android Java 的 `UsbDeviceConnection.bulkTransfer` 只支持 bulk/interrupt，
  对 isochronous 无能为力；这颗相机恰好没有 iso 端点，所以 Java 层或 libusb 都能收流。

**③ GitHub / 网上找到的可复用件**

| 项目 | 要点 | 适用性 |
| --- | --- | --- |
| `RayforLoy/Monado_CV10`（唯一活跃的 CV10 OpenXR 项目，rc.14） | `Cv10KitCamera.java` 用 **Camera2 EXTERNAL（1280×481 Y8）** 取流 + HID 接口收 6DoF/手柄；`Cv10KitHands.java` 调原厂 `libVR6Dof.so` 做手部追踪；要求「唯一外接 1280×481 Y8 相机」 | **这台 OPPO 用不了**：EXTERNAL 数为 0（§9.19）；它也没做 UVC 用户态取流 |
| `saki4510t/UVCCamera`（libuvccamera） | 非 root 访问 UVC；2014-12-17 加入 **bulk 传输模式**；Java `UsbManager` 授权 + native libusb/libuvc，libuvc `stream.c` 有 bulk 分支（`bulk transfer mode`） | 引擎可直接用/可抄；仓库 2018 后停更 |
| `jiangdongguo/AndroidUSBCamera`（AUSBC，2767★，2026-12-14 仍更新）+ `UVCCameraLib` | libuvccamera 现代 fork，README 明确「without any system permissions」；`USBMonitor` 走 `requestPermission`，`UVCCamera` 走 `UsbControlBlock.openDevice` | 首选参考实现；NDK 需用 r26d 重编（`-Wl,-z,max-page-size=16384` 我们已有） |
| `violet000/AndroidUVCCamera`、`quantum6/Android-UVC-Camera-Bulk-Transfer` | 其他 bulk/简化封装 | 备选参考 |
| 原厂 SDK（`com.huawei.hvrsdkserverapp`） | `HWCamera.java` 走 Camera2 | 同 Monado，本机不通 |

没有找到任何「CV10/12d1:3a09 免 root UVC 用户态取流」的现成项目；GitHub 仓库搜索 `CV10 vision glass`、
`Par-CG012`、`huawei vision glass camera` 均为 0 条。

**④ 已排除的免 root 路线**

- Camera2 EXTERNAL：本机无 external provider（§9.19），死路。
- Shizuku：跑在 shell uid 2000，不在 camera 组、无 `video_device`/`usb_device` 权限，打不开 `/dev/video2`，也拿不到 UsbManager 的 fd。
- sysfs unbind uvcvideo / 改 sepolicy / 换 external provider：全部要 root 或改系统。
- 原厂 SDK / Monado CV10：依赖 Camera2 外接相机，本机不通。

**⑤ 推荐路线（P1-6 APK / P1-8 合并考虑）**

APK 内做「UVC bulk 取流 → 复用现有管线」：
1. `UsbManager.requestPermission(12d1:3a09)` → `openDevice` → `claimInterface(VideoStreaming, force=true)`（顺带解绑 uvcvideo）。
2. UVC 控制：interface 1 上 `SET_CUR VS_PROBE_CONTROL` / `VS_COMMIT_CONTROL`，选 format 1（YUY2 640×481）、frame 1、当前帧间隔。
3. 端点 0x81 bulk IN 收流，按 UVC payload header（FID/EOF）拼出 615,680 字节帧；负载直接就是 `RawStereoFrame`
   （左 Y8 + 右 Y8 + 元数据行），不需要 YUYV 转换。
4. 帧送进现有 MediaPipe 后端（`.so` 经 JNI），加指针输出/触摸注入。
5. 退出时 `releaseInterface` 让 uvcvideo 自动绑回（不用重插）。

**待实测的唯一风险点**：非 root 应用在这台 OPPO（ColorOS / Android 16 / SELinux Enforcing）上
`claimInterface(force=true)` 是否被 SELinux/厂商策略拦；以及 libuvc 对 640×481 奇数高度 YUY2 + 单 frame 的兼容性
（必要时手写最小 UVC bulk 控制，不依赖 libuvc）。最小验证 APK：授权 + claim + 收 10 帧打日志，成功即可全面转向免 root。

**⑥ 实测验证（2026-12-15 16:56，✅ 走通）**

最小验证 APK 在 `android/usb-probe/`（`MainActivity.java` + 无 Gradle 构建脚本 `scripts/build_usb_probe.sh`，APK ≈ 20 KB），
应用进程以普通 uid（`u0_a447`）运行，**全程不用 root**（仅安装时 `su -c pm install -r`，因 `adb install` 在本机卡死）。
实机结果：**免 root UVC bulk 取流端到端成立，拼出的帧与 V4L2 `/dev/video2` 逐字节同构**。

**跑通踩到的 4 个坑（实现 P1-6 APK 时直接照抄）**

1. **UVC 权限门禁**：Android P+ `UsbUserPermissionManager: Camera permission required for USB video class devices`。
   Manifest 必须声明并持有运行时 `CAMERA` 权限，否则 `requestPermission` 立即回调 `granted=false`。
   另外 Android 14+ BAL：在 `onCreate` 里请求会被拒，改到 `onResume` 延迟 ~1.5 s 再请求；
   `PendingIntent` 用 `FLAG_MUTABLE`（0x02000000），否则系统无法填 extra。
2. **控制传输**：34 字节 block（bcdUVC 1.10）。`GET_CUR probe = controlTransfer(0xA1, 0x81, 0x0100, iface=1, buf, 34)`；
   `SET_CUR probe = (0x21, 0x01, 0x0100, ...)`；`SET_CUR commit = (0x21, 0x01, 0x0200, ...)`。
   协商结果：`hint=1 fmt=1 frame=1 interval=222222 maxFrame=615680 maxPayload=32768 clk=150000000`。
3. **必须异步多请求排队（最关键）**：单线程同步 `bulkTransfer(32768, 200)` 实测只有 ~19.5 MB/s，而相机 640×480×2+1280 字节
   / 22.22 ms 帧周期 ≈ **27.7 MB/s**；跟不上时相机会丢帧并插入**成串的 ERR-bit 填充 payload**
   （hinfo 0x40/0x4c/0x4d，hlen=12 头 + 12 字节数据 = 24 字节一个，每 1024 字节块第 43 个截成 16 字节，常从一帧中间开始、持续 ~160 KB，
   之后 SOF/PTS 跳变）。**改用 `UsbRequest` 队列：8 个 direct ByteBuffer（各 32768 B）常驻在飞，`requestWait()` 取回后立刻重新 `queue()`**
   （对应内核 5 个 URB 在飞的思路）。改完：26 MB/s、42.7 fps，稳态 0 个 ERR/坏头/溢出；只有启动瞬间会撞上上一轮残留的 ERR 尾巴，
   前 2 帧不完整（解析器靠 ERR 位 + 保留位校验直接跳过即可，无需重同步）。
4. **帧重组规则**（照抄 Linux `uvc_video_decode_bulk`）：payload 从 transfer 首字节起头（`hlen=xfer[0]`, `hinfo=xfer[1]`），
   跨 transfer 直到短 transfer（`n < 32768`）或 `payloadSize >= 32768` 结束；**FID 翻转（payload 开头）或 EOF 位（payload 结尾）判一帧结束**；
   `hinfo & 0x40`（ERR）或 `hinfo & 0x30`（保留位非 0，说明读到了数据中段）→ 丢弃该 payload。
   一帧恰好 = **18 个满 payload（32768 = 12 头 + 32756 数据）+ 1 个短 EOF payload（26084 = 12 头 + 26072 数据）= 615,680 字节**。

**帧布局（与 V4L2 一致）**：615,680 = 480 行 × 1280（每行左 640 + 右 640 **行内交织**）+ 末尾 1 行 1280 字节元数据。
元数据行偏移 614,400：`u64 ts0`、`u64 ts1`、…、**偏移 +32 魔数 `44 33 22 11 88 77 66 55`**、+40 `11 11 11 11 22 22 22 22`。
注意：`captures/*.hvrds` 每帧前 40 字节是采集工具自己的记录头，不是相机数据，比对原始帧时要去掉。
验收判据：`size == 615680` 且 `frame[614400+32..+40]` 等于上述魔数。

**实测数据（16:56:15 一轮）**：468 ms 收 377 个 transfer / 12.2 MB（≈26 MB/s，42.7 fps），20 帧中 18 帧 SIZE_OK + 魔数正确，
第 3 帧起连续 17 帧全对；元数据时间戳单调、帧间隔 ≈20.12 ms；曝光按 1/3 比例在亮帧（meanL≈52/meanR≈85，exposure=21175 µs）
与暗帧（mean≈2.4，exposure=121 µs）间交替，与 V4L2 抓到的 IR 闪光节奏一致；保存帧渲染后是正常灰度桌面场景（显示器/椅子/线缆）。

**释放与恢复**：`releaseInterface(vs)` 返回 true + `close()` 后，内核 uvcvideo 恢复取流：
`v4l2-min /dev/video2 90` → 90 帧 2.04 s、44.2 fps、27.2 MB/s；`hand-pointer-probe capture 20` → 20 帧、bright_ratio=0.3，无重复帧号。
（注：`/sys/bus/usb/devices/1-1.3:1.1/driver` 符号链接未重建，但 `/dev/video2` 取流正常——uvcvideo 在开流时重新占用 VS 接口，不影响使用。）

**结论**：P1-8「免 root」可行性已验证，后续 P1-6 APK 直接采用此路径：UVC 异步 bulk 取流 → 615,680 B 原始帧 → 现有 `RawStereoFrame` / MediaPipe JNI → 指针覆盖层/触摸注入。

**⑦ 路线决策（2026-12-15 17:20，用户确认）**

- **从今天起本项目不再用 `/dev/video2` 取流，统一切到免 root UVC 用户态取流**（`android/usb-probe/` 已验证的路径）。
- `/dev/video2` + V4L2 只保留作**历史对照 / 诊断**：`v4l2-min /dev/video2 N` 检查内核驱动健康度，`hand-pointer-probe capture` 抓对照帧；旧脚本里的 `su -c ... /dev/video2` 命令全部视为 legacy，不再作为新功能入口。
- P1-6 APK、后续实时流都以 UVC 读线程为唯一帧来源；`/dev/video2` 与 UVC 路径**互斥**（UVC 占用期间 uvcvideo 被解绑，释放后恢复）。
- **P1-7 已降级（2026-12-15 17:41）**：目标用户均使用同款**华为 VR Glass（CV10）**（注意：不是华为 Vision Glass，两者是不同产品）；每副眼镜自带出厂标定（`calibration.bin` + `device.hash`，经 HID locator 读取），因此**不做面向用户的棋盘格标定流程自动化**——改为 P1-6 APK 首次连接时自动从当前眼镜 HID 读出出厂标定并做合理性校验（解析成功、基线 ≈0.1216 m）。棋盘格 `calib-check` / `board-session.sh` 仅保留作开发者诊断/兜底（读不出出厂标定、出厂标定异常、或需测绝对精度/重新拟合时）。
- 与 `/dev/video2` 的等价性已核实：帧内容/格式/元数据行/帧率（~45 fps）/亮暗帧 1:3 节奏一致，现有手势追踪推理链路（`RawStereoFrame` → 变体自检 → MediaPipe JNI）**零改动**；工程注意点见 ⑥（专用读线程 + 有界环形缓冲、启动丢前 2~3 帧、ERR payload 跳过、用帧内 frame_number/时间戳替代 `v4l2_buffer.sequence`）。

**⑧ Monado_CV10 接入手势追踪需要改什么（2026-12-15 分析，源码 `RayforLoy/Monado_CV10` rc.14）**

结论：**要改 Monado_CV10，但不是重写**——相机源必须换，手势追踪部分用我们的管线替换掉它的华为 6DoF 手柄 SDK，OpenXR 原生侧接口可保持不变。具体 4 处：

| 模块 | 现状 | 需要的修改 |
| --- | --- | --- |
| `Cv10KitCamera.java` | Camera2 EXTERNAL（1280×481 Y8 `ImageReader`），本机 EXTERNAL=0 直接抛 "no unique external camera" | **整体换成我们的 UVC 读线程**（UsbManager 授权 + `CAMERA` 权限 + `claimInterface(force=true)` + UVC PROBE/COMMIT + 8 路异步 `UsbRequest` + 内核同款帧重组）。`Frames` 回调从 `onImage(Image)` 改为传 `ByteBuffer`/`byte[]`（615,680 B）+ 时间戳；`find()` 改为查找 `12d1:3a09` |
| `Cv10KitReport.java` | `frame()/stereo()` 按 rowStride=1280、pixelStride=1、481 行解析，元数据行在 614400：`deviceNs=+0`、`frameNumber=+0x12`、`exposureUs=+0x16`、`frameMarker=+0x1c` | **不用改**：与我们 UVC 帧逐字段一致，直接 `Cv10KitReport.stereo(ByteBuffer.wrap(frame), 1280, 1)` 即可，下游头追 SLAM 与 `StereoFrame.camera0/camera1`（640×480）不变 |
| `Cv10KitActivity.java` / `Cv10KitTrackingService.java` | `readCameraFrame(Image)` 用 `image.getPlanes()[0]` / `getTimestamp()`；`Cv10KitTrackingService` 用 `Cv10KitCamera` + `startCamera(job)` 喂 SLAM 和 hands | 把 `Image` 用法改为 ByteBuffer/byte[]；新增 USB 权限申请（广播/PendingIntent）与 `AndroidManifest` 的 `usb.host` feature / `device_filter`（12d1:3a09）；`Cv10KitCamera` 换实现后 `Cv10KitTrackingService.track()` 的相机回调签名同步调整 |
| `Cv10KitHands.java` + `track()` 中 hands 分支 | 华为**手柄**光学追踪 SDK：`libVR6Dof.so` + `SDmmm1_fp16_480_640.om` + `hand-config.bin` + 手柄 IMU/标定，`nativeStereo` 吃 `camera0/camera1`，输出 `HAND_POSE_BYTES` 手柄位姿（含按键/扳机/摇杆） | 换成我们的双目手势管线：打包 `hvr_mediapipe_hand_backend.so` + `hand_landmarker.task` + `calibration.bin` + 薄 JNI shim；把 `StereoFrame.camera0/camera1` 喂进去，输出掌心位置/朝向/捏合/手势，映射到 `Cv10KitTrackingService.readHand()` 的 10-float 接口（`out[0..3]` 四元数、`out[4]` tracked、`out[5]` confirm、`out[6]` back、`out[7..9]` 位置，`poseTimestamp[0]`），并维护 `leftInput/rightInput/leftPose/rightPose`。**保持 `readPose()/readHand()` 静态签名不变，Monado 原生 OpenXR 侧无需改动**；需做一次坐标/手性变换（我们的 HMD 空间 → OpenXR HMD 空间，基线 121.6 mm） |

补充：
- Monado 现有 `Cv10KitHands` 是**手柄 6DoF 追踪**（不是裸手），且本机没有 `hand-config.bin`/原厂 so 资产（§9.13/§9.35 已记），所以“用我们手势追踪”实际是**替换**它，不是并存。
- 若只想让 OpenXR 应用拿到指针/点击语义，映射到现有 `readHand` 的 aim/grip 位姿 + confirm/back 即可；若要 `XR_EXT_hand_tracking` 关节，需要再在 OpenXR 层做关节映射（工作量更大，非必需）。
- 构建上：Monado_CV10 是 Gradle + NDK 工程，我们的 Java UVC reader 无原生依赖可直接拷入，我们的 `.so`/模型/标定按 `assets` 或 `jniLibs` 打包即可；不需要改 Monado 的 C++ OpenXR runtime 核心。
