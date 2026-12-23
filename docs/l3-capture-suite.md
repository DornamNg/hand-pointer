# L3 采集套件：CV10 裸手评测与回归片段（2026-12-19）

> 用途：**L3（Mercury 替换 MediaPipe）的回归/验收测试集**。
> 不含训练集——训练数据另采、另会话，不复用本套件（见 §7）。
> 关联：`docs/l3-mercury-eval.md`、`docs/roadmap.md` L3 节、`docs/android-capture-runbook.md`、
> `docs/hand-tracking-pipeline.md`。

---

## 0. 原则与现有素材定位

- **hand7**（600 帧 / 13.4 s / 200 亮帧）：当前唯一干净正面对照，做 Gate 0/1 功能/速度/映射调试；
  只有单段、正面单手、单一光照，**不能单独当 Gate 1 最终判据**。
- **hand8**（700 帧 / 15.9 s / 232 亮帧）：已标记为素材问题（`both_rate ≈ 64.9%`，右眼 72/222
  帧零候选、手贴边出框、背景过曝显示器、右目疑似雾化），**只作 hard-negative 压力样例**，
  不作验收线，也不再用它作为检测器缺陷的证据（`android-capture-runbook.md` §9.14）。
- **c3fix**（120 帧 / 2.7 s）：只够手势分类回归，不能评跟踪。
- 本套件第 01 段的角色就是 **hand8 的干净替代**；不再单独重拍 hand8，旧 hand8 留作压力样例。

拍摄硬规则：

1. **每段 600 帧（13.3 s，约 200 亮帧）**，开头 1 s 手不入画 + 2–3 s 张开手掌
   静置（AE 收敛约 0.4 s、前 10 个亮帧不用于测量但必须留在文件里）。
2. 一次只拍**一只手**（第 10–12 段除外）；**整只手落在双目共视区**内（约 ±45°，30 cm 处
   约 60 cm 宽），指尖、手腕都不要贴画面边（构图参照 hand8 的反面教材）。
3. 全程固定同一台眼镜、同一副环境光/背景；不戴手套、不碰眼镜、不挡镜头。
4. **测试集冻结**：本套件只用于评测与回归，不参与训练或阈值调参；训练数据另拍。
5. 每段拍完当场做 `validate` + MediaPipe 基线 QC（§5），不合格立即重拍，**不要靠放宽阈值补救**。

---

## 1. 拍摄前准备

```bash
cd ~/hvrg/hand-pointer
adb devices -l          # 设备在线（192.168.3.4:5555）
```

**停掉占用相机的服务**（手追服务通过 UsbManager 取流，会抢走相机接口）：

```bash
adb shell "su -c 'am force-stop org.hvrg.handpointer'"
adb shell "su -c 'am force-stop org.cv10.monado.out_of_process.launcher_preview'"
```

> 如果装的是别的 Monado 预览包，把包名换成当前前台的 `org.cv10.monado.*` 即可。
> 采集使用既有的 `hand-pointer-probe capture`（V4L2 `/dev/video2`，需要 `--su`）。
> 产品的免 root UVC 取流目前没有 hvrds 落盘功能，数据采集继续用这条已验证的路径。

若 `capture` 打开 `/dev/video2` 失败（停掉 UVC 应用后 uvcvideo 没绑回），先重枚举眼镜：

```bash
adb shell "su -c 'echo 0 > /sys/bus/usb/devices/1-1.3/authorized; sleep 1; echo 1 > /sys/bus/usb/devices/1-1.3/authorized'"
adb shell "su -c 'ls -l /sys/bus/usb/drivers/uvcvideo | grep 1-1.3'"   # :1.1 应绑回 uvcvideo
```

重枚举会丢 USB 授权：**拍完恢复日常服务时需要重新授权眼镜 USB**（见 §9）。

存储预估：每帧 615,720 B（40 B 头 + 615,680 B payload）；600 帧 ≈ 352 MiB，
12 段合计约 4.1 GiB（全部 600 帧时）。手机 `/data/local/tmp` 与 Mac 目标目录都要留够空间。

---

## 2. 片段清单（12 段；12 可选）

目录建议：`~/hvrg/captures/l3-20261219/`（`--out` 指定）。

| # | 文件名 | 组 | 目的 | 手/姿态 | 距离 | 光照 / 背景 | 帧数 | 时长 |
|---|---|---|---|---|---|---|---|---|
| 01 | `l3_01_front_clean_35` | A 正常 | **hand8 干净替代**、主对照 | 右手掌心朝相机 | 35–40 cm | 正常室内光、背景避开亮屏 | 600 | 13.3 s |
| 02 | `l3_02_front_far_50` | A 正常 | 远距离/小尺寸检出 | 右手掌心朝相机 | 50–55 cm | 同上 | 600 | 13.3 s |
| 03 | `l3_03_front_lowlight` | A 正常 | 低光（AE 可能切到 21175 µs 档） | 右手掌心朝相机 | 35–40 cm | 关主灯/暗角，背景无强光源 | 600 | 13.3 s |
| 04 | `l3_04_front_backlit` | A 正常 | 逆光剪影 | 右手掌心朝相机 | 35–40 cm | 背后亮窗或亮屏（故意逆光） | 600 | 13.3 s |
| 05 | `l3_05_back_of_hand_35` | B edge-on | **L3 主收益场景** | 右手**手背**朝镜头、五指张开 | 35 cm | 正常室内光 | 600 | 13.3 s |
| 06 | `l3_06_back_of_hand_50` | B edge-on | 手背 + 远距离 | 右手手背朝镜头 | 45–50 cm | 同上 | 600 | 13.3 s |
| 07 | `l3_07_side_45_left` | B edge-on | 侧向（从左侧进画） | 右手竖起、掌心朝右（侧 ~45–60°） | 35–40 cm | 同上 | 600 | 13.3 s |
| 08 | `l3_08_side_45_right` | B edge-on | 侧向（从右侧进画） | 右手竖起、掌心朝左（侧 ~45–60°） | 35–40 cm | 同上 | 600 | 13.3 s |
| 09 | `l3_09_fast_motion` | C 动态 | 运动模糊、重捕获、手势抖动 | 右手掌心朝相机 | 35–40 cm | 正常室内光 | 600 | 13.3 s |
| 10 | `l3_10_left_hand` | C 左手 | 左右手判定/侧门控 | **左手**：正面（含捏合）→ 手背 → 侧向 → 正面 | 35–40 cm | 正常室内光 | 600 | 13.3 s |
| 11 | `l3_11_partial_occlusion` | C 遮挡 | 半出画、手指并拢、局部遮挡 | 右手：半出画 → 并指 → 另一手/物体挡半边 | 35 cm | 正常室内光 | 600 | 13.3 s |
| 12 | `l3_12_two_hands` | D 双手（可选） | 给 L2（⏸ 暂缓）留数据，**不参与 L3 判定** | 双手同框：靠近/拉开/相对旋转 | 35 cm | 正常室内光 | 600 | 13.3 s |

> 组 A（正常）是 Gate 1 的硬验收组；组 B/C 用于检验 edge-on/左手/动态收益，记录基线并作相对对比，
> 不要求达到 MediaPipe 在组 A 的水平；12 段只在 Gate 1/2 有空时顺手拍。

---

## 3. 每段通用动作脚本

所有段都是 600 帧（13.3 s）。**通用节奏**（01–08 段严格照做；09–12 段在保持前 3 s 张开静置的前提下按各自脚本）：

| 时间 | 动作 | 目的 |
|---|---|---|
| −1 → 0 s（手不入画） | 手放在画面外，确认取流开始 | 避免从暗帧/半出画开始；给预滚让位 |
| 0 → 3 s | 手进入画面中央，**张开手掌保持静止** | AE 收敛（~0.4 s）与追踪器预滚（前 10 亮帧不用于测量） |
| 3 → 6 s | 小范围左右、上下平移 + 画小圈（幅度约半个画面，速度慢） | 目标跟随、aim 平滑、3D 稳定性 |
| 6 → 10 s | 捏合 3 次：每次约 1.3 s（张开 0.5 s → 捏住 0.4 s → 松开 0.4 s） | pinch 事件、gap、防误触 |
| 10 → 13.3 s | 张开手掌缓慢回到画面中央并保持静止 | 静止段 3D 重复性（p95 0.30 mm 口径） |

各段差异只改姿态/局部动作：

- **01–04 正面**：按通用节奏；整手保持在画面中央 60% 区域，手指不要出框；
  03 关灯后先等 1 s 再让手入画；04 逆光时手在亮窗/亮屏前，但不要挡住相机。
- **05–06 手背朝镜头**：按通用节奏（含捏合）；五指张开、手腕不要内扣；距离按表。
- **07–08 侧向**：按通用节奏（含捏合）；手竖向（指尖朝上），从对应侧缓慢进画后停在中央；
  侧偏 45–60°，不要侧到只剩一条线。
- **09 快速运动**（不捏合）：0–3 s 张开静置；3–4.5 s 左右快速挥动 3 次；4.5–6 s 上下快速移动 3 次；
  6–8 s 出画再进画 2 次；8–10 s 再快速挥动一轮；10–13.3 s 张开静置。
- **10 左手**：0–3 s 左手正面张开静置；3–5 s 正面缓慢平移；5–7 s 正面捏合 2 次；
  7–10 s 左手手背朝镜头；10–12.5 s 左手侧向；12.5–13.3 s 正面张开。全程**右手不入画**。
- **11 遮挡**（不捏合）：0–3 s 张开静置；3–5 s 移到画面边缘只露半只；5–7 s 四指并拢；
  7–10 s 用另一只手或纸板遮住手背一半；10–13.3 s 张开静置。
- **12 双手**（不捏合）：0–3 s 双手张开入画静置；3–5 s 相互靠近；5–7 s 张开拉开；
  7–9 s 双掌相对旋转；9–13.3 s 双手张开静置。

> 全程不要碰眼镜镜腿/相机；不要移动眼镜或换背景光（换光会让同段曝光档跳变）。

---

## 4. 录制命令

单段（示例：01 段，600 帧）：

```bash
cd ~/hvrg/hand-pointer
mkdir -p ~/hvrg/captures/l3-20261219
./scripts/android-capture.sh --frames 600 --name l3_01_front_clean_35 \
    --out ~/hvrg/captures/l3-20261219 --su
```

脚本会自动：推 probe 与 `libc++_shared.so` → 采集 → 设备上 `inspect` → 拉回
`~/hvrg/captures/l3-20261219/<name>.hvrds` → 本地 `validate`。首次可加 `--skip-build` 跳过重编 probe。

### 4.1 实时预览 + 录制（推荐：边看画面边拍）

上面的 `android-capture.sh` 是盲拍（看不到画面，只能靠 §3 的动作节奏猜构图）。
**本套件建议用 `tools/live_view.py` 的新模式**：录制全速写 hvrds 的同时，probe 把每个亮帧
降采样成 640×240（左 320 | 右 320）经 `adb forward` 回环 TCP 推给网页（~15 fps），
按「开始录制」后相机不再是黑箱，画面和录制同时进行；到设定帧数自动停并存盘。

**一次性准备**（把带 `--preview-port` 的新 probe 及其依赖库推到设备；`android-capture.sh`
跑过任意一段也会自动同步，推送后可跳过）：

```bash
cd ~/hvrg/hand-pointer
./scripts/android-capture.sh --push-only --su
# 已构建过 probe 时可加 --skip-build；它会推 hand-pointer-probe、libc++_shared.so，
# 以及 MediaPipe 后端 / libopencv_java4.so（若仓库里有当前构建产物）
```

**启动取景页**（先按 §1 停掉占用相机的服务）：

```bash
cd ~/hvrg/hand-pointer
python3 tools/live_view.py --out ~/hvrg/captures/l3-20261219
# 浏览器打开 http://127.0.0.1:8110
```

页面操作：

| 步骤 | 操作 | 看到什么 |
|---|---|---|
| 1 | 空闲时页面每 ~1.5 s 刷新一次快照预览 | 先用它把手放进双目中央方框、调距离/姿态 |
| 2 | 填「片段名」（如 `l3_01_front_clean_35`）；帧数默认 **600**（13.3 s 自动保存）；点「开始录制」 | 状态变为 `recording`，随后显示 `实时预览 #N, exp 10083us`（约 15 Hz 连续画面，带对比度拉伸与中央方框/十字） |
| 3 | 按 §3 脚本做动作（600 帧约 13.3 s，页面 #N 递增可跟节奏） | 边看边调整手的位置；画面就是正在写入文件的亮帧 |
| 4 | 到 600 帧 probe 自动结束，页面自动停、拉回、保存 | `saved 600 frames (~200 bright) ... -> .../l3-20261219/l3_01_front_clean_35.hvrds`，mode 回到 `preview` |
| 5 | 改片段名，录下一段 | 每段录完按 §5 跑 `validate` + MediaPipe QC |

补充：
- **倒计时开录（2026-12-21 新增）**：点「开始录制」后先按「倒计时」秒数（默认 3 s，可填 0–10，0 = 立即开始）倒数并逐秒响提示音，期间取景画面冻结在最后一帧、可点「取消」中止；倒数结束自动开录，随后页面大计时与阶段提示（① 张开静置 → ② 平移画圈 → ③ 捏合 ×3 → ④ 张开静止，切换时有提示音）从实时画面出现起算。
- 帧数填 **0** = 手动停止（`开始录制` 后随时点「停止并保存」，会杀掉采集并保留已写入的完整帧）。
- 预览流由 `probe capture N out dev --preview-port=<port>` 发出（默认 8115，可用
  `--stream-port` 改）；空闲快照仍是短 burst 采集，和录制互斥由脚本内的 `preview_busy` 串行化。
- 预览画面只做 2×2 降采样和对比度拉伸，不写进 hvrds；hvrds 仍是完整 45 fps 原始流。
- 预览是尽力而发（非阻塞、慢客户端丢帧），不会拖慢采集；万一网页显示不出实时画面，
  录制本身仍在正常进行，录完看 `saved ...` 消息即可，必要时再用 `--out` 指定别的目录重录。

逐段循环（每次回车开始下一段，看到提示再按 §3 做动作）：

```bash
cd ~/hvrg/hand-pointer
OUT="$HOME/hvrg/captures/l3-20261219"
for spec in \
  l3_01_front_clean_35:600 l3_02_front_far_50:600 \
  l3_03_front_lowlight:600 l3_04_front_backlit:600 \
  l3_05_back_of_hand_35:600 l3_06_back_of_hand_50:600 \
  l3_07_side_45_left:600 l3_08_side_45_right:600 \
  l3_09_fast_motion:600 l3_10_left_hand:600 \
  l3_11_partial_occlusion:600 l3_12_two_hands:600; do
  name="${spec%%:*}"; frames="${spec##*:}"
  read -r -p "准备 ${name}（${frames} 帧），回车开始采集..." _
  ./scripts/android-capture.sh --frames "$frames" --name "$name" --out "$OUT" --su --skip-build
done
```

失败时先看 `docs/android-capture-runbook.md` §4 失败判定表；`bright_ratio` 不对、丢亮帧或
`inspect` 报错的那段**直接重拍**。

---

## 5. 每段录制后的 QC（当场做）

### 5.1 数据完整性（`validate`，脚本已自动跑）

| 项 | 期望 | 不合格 |
|---|---|---|
| magic | `HVRY8DS2` | 重拍（不要混旧格式） |
| 文件大小 | 帧数 × 615,720 B | 重拉/重拍 |
| `bright_ratio` | 0.30–0.36（正常 0.333） | 重拍 |
| 亮帧曝光 `exposure_us` | 10083 或 21175 µs（室内光/低光档） | 记录档位；为 0 或异常则查环境/重拍 |
| 暗帧曝光 | 121 µs（A-frame） | 重拍 |
| `bright_gap_p50` | ≈ 66.7 ms（15 Hz） | 重拍 |
| `dropped_bright_frames` | < 3%（理想 0） | 重拍 |
| 帧序号/时间戳 | 无跳变、无重复时间戳 | 重拍 |

> `interval_max ≈ 43 ms` 是亮帧 21 ms 曝光造成的正常现象，不是卡顿；
> `dark_gap_max ≫ dark_gap_p50`（如 66.6 vs 22.25 ms）才表示丢暗帧。

### 5.2 MediaPipe 基线（用于确定该段“素材本身是否干净”）

用现有 `hand-pointer-probe backend-smoke --replay`（见 `docs/android-capture-runbook.md` §9）
或 `python3 -m tools.hand_tracking` 跑一遍，记录 `both_rate`、`ray_gap_median_mm`、
`accepted`、`presses`（口径与 `docs/hand-tracking-pipeline.md` 一致）：

| 组 | 判定 | 不合格处理 |
|---|---|---|
| **A 正常**（01–04） | `both_rate ≥ 95%` 且 `ray_gap median ≤ 5 mm` | **重拍**（先查构图/距离/光照，不放宽门限） |
| **B edge-on**（05–08） | 只记录基线，不设 MediaPipe 门槛（预期会低） | 只要求 §5.1 通过；若 MediaPipe 意外 0 检出，确认手确实入画且构图正常 |
| **C 左手/动态/遮挡**（09–11） | 只记录基线 | 同上 |
| **D 双手**（12） | 只记录 | 可选，不阻塞 |

> 判读规则沿用 `hand-tracking-pipeline.md`：`both < 90%` 或 `ray_gap median > 5 mm` 优先怀疑素材，
> 重采（开灯、手退到 ~30 cm、整只手入画），不要先怀疑标定。
> 组 B/C 的 MediaPipe 低分是**被测对象**（L3 要改善的东西），不是重拍理由。

---

## 6. 目录、清单与冻结

```
~/hvrg/captures/l3-20261219/
├── l3_01_front_clean_35.hvrds
├── ...
├── l3_12_two_hands.hvrds
└── MANIFEST.md
```

`MANIFEST.md` 记录每段（拍完即填；`sha256sum` 在 Mac 上算）：

| 文件 | 日期时间 | 手 | 距离 | 姿态 | 光照/背景 | 曝光档 | 帧/亮帧 | validate | MediaPipe both_rate / gap | 备注 |
|---|---|---|---|---|---|---|---|---|---|---|
| l3_01_front_clean_35.hvrds | | R | 35–40 cm | 正面 | 正常室内 | 10083 | 600 / 200 | OK | 0.?? / ?.? mm | |
| ... | | | | | | | | | | |

冻结规则：套件拍完 + MANIFEST + sha256 后不再改动；后续评测只读。

---

## 7. 与 Gate 0/1/2 的关系

- **Gate 0/1（Mercury 最小可用 + 微调）**：现在就用 `hand7`（功能/速度/映射正确性）+ `hand8`（相对改善压力测试）
  + `c3fix`（手势回归）开工，不用等新数据；本套件录完后即作为 **Gate 1 的最终验收集**。
- **Gate 1 通过线**：
  1. 组 A 检出 ≥ MediaPipe（本组 MediaPipe 应 ≥95%）；
  2. 组 B（edge-on）`both_rate`/检出相对 MediaPipe 提升明显（逐段记录）；
  3. 左右手判定全对（组 C 左手 + 组 A 右手 + hand7 右手）；
  4. 3D 重复性/aim 抖动不退化（掌心 p95 0.30 mm / aim 0.175° 量级，组 A 静止段）；
  5. pinch 事件与手势分类不新增误触（组 A 捏合 3 次/段）。
- **Gate 1 微调的训练数据（另采）**：训练数据**另采**——同一套动作协议可以复用，但要换日期/光照/手型/背景，
  并采集明显更多（数千亮帧以上）；**本套件永远只作测试集**，避免训练/评测同源。
- 旧 hand8 继续保留为 hard-negative，不参与 Gate 1 数值统计。

---

## 8. 注意事项与常见坑

- **预滚不是跳过**：开头 ~0.4 s AE 未收敛（前 10 个亮帧），不能用于测量，但必须留在文件中并喂给
  跟踪器；直接切掉会让追踪器丢锁（hand8 实测左眼 222/222 → 151/222）。
- **不要边开服务边拍**：手追服务/Monado 的 UVC 取流会抢占相机接口，`capture` 会报权限或格式错误。
- 拍摄用 `/dev/video2` 的既有 V4L2 采集（需 `--su`）；若 UVC 应用刚停，`/dev/video2` 可能暂时不存在，
  按 §1 重枚举后再拍。
- V4L2 采集偶发卡死/丢帧（`android-capture-runbook.md` §9.15）：同一段连续失败两次就先重枚举，
  不要连续重复跑；有丢帧的段不进入套件。
- 手太小/太远（>55 cm）或贴边会人为压低检出；手背/侧向要保持在共视区内。
- 逆光（04）和低光（03）要记下实际曝光档（10083 还是 21175 µs），并写进 MANIFEST。
- 拍完恢复日常设备：重新打开 hand-pointer（`org.hvrg.handpointer`）或在 Monado 的 Kit 页启动服务，
  并按提示重新授权眼镜 USB（重枚举/重启服务后授权会失效）。

---

## 9. 恢复设备（拍完后）

```bash
# 重新启动 hand-pointer 应用，按屏幕提示点「连接眼镜（USB 授权）」→ 确定，再启动手追服务
adb shell "su -c 'am start -n org.hvrg.handpointer/.MainActivity'"
# 授权后（或用 Monado 的 Kit 页 START BARE-HAND TRACKING）：
adb shell "su -c 'am start-foreground-service -n org.hvrg.handpointer/.HandTrackingService'"
```

若走 Monado 路线：打开 `Monado CV10 Preview` → `Huawei 6DoF Kit` → `START BARE-HAND TRACKING`，
按提示授权相机/USB；不用 root 也能操作。
