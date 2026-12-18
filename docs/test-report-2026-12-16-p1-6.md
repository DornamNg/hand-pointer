# P1-6 手势光标 APK 实机测试报告

| 项目 | 内容 |
|---|---|
| 报告编号 | TR-2026-12-16-P1-6 |
| 被测对象 | `android/handpointer-app/hand-pointer-app.apk`（包名 `org.hvrg.handpointer`，versionName 0.1，debug 包；P1-6/P1-7 验证版为 12:44 版；**最新构建 2026-12-17 09:50**：23,331,965 B，SHA-256 `82b3419a3f466adae7a7f070770c1c2a10eb44fed8f8f5e36b6786f82b1ec824`，含 TimingStats 延迟打点、方案 A/自定义手势映射 18 动作与手势说明 UI、P1-9 自检 undetermined 自动重试、BUG-06 UVC `GET_DEF` 帧间隔协商修复；详见 session-2026-12-16 §9–§17 与本报告 §11–§12） |
| 测试日期 | 2026-12-16 10:10–10:33（主验证）；10:31–10:37+（修复版复验与长跑观察） |
| 测试类型 | 真机功能验证 + 性能/稳定性观察 + 缺陷回归 |
| 测试结论 | **通过（核心链路闭环；遗留项见 §7，未测项见 §6.2）** |
| 报告依据 | 实机日志（`adb logcat` / `dumpsys`）、截图、`docs/session-2026-12-16.md`、`docs/roadmap.md` |

---

## 1. 测试目标

验证 P1-6 APK 在**免 root**条件下完成端到端闭环，并回答 4 个实机问题：

1. 眼镜相机 UVC 取流 + 推理在投影场景下能否稳定运行；
2. `TYPE_APPLICATION_OVERLAY` 悬浮光标在手机屏与华为 VR Glass 投影屏上是否可见；
3. `AccessibilityService.dispatchGesture()` 的点击、拖动注入在 Android 16 上是否生效、手感是否可用；
4. 整机可用性（主观手感、连续操作）及遗留风险。

链路：UVC 免 root 读线程（8 路 → 16 路异步 `UsbRequest`）→ 现有 C++ 管线（标定校验、P1-9 变体自检、`StereoHandBackend`、`HandPairer`、OneEuro、`PinchStateMachine`、`GestureStabilizer`）→ JNI → `CursorMapper`（Unity `HandCursor2D` 移植）→ 全屏透明 `CursorOverlay` → `HandAccessibilityService` 注入点击/拖动。

---

## 2. 测试环境

### 2.1 硬件与系统

| 项目 | 配置 |
|---|---|
| 手机 | OPPO PGEM10，Android 16（SDK 36），KernelSU root（仅用于 `pm install` / 写 settings / 相机重枚举） |
| 手机屏幕 | 物理 1440×3168，density 480（override 640） |
| VR 眼镜 | 华为 VR Glass（CV10），USB `12d1:3a09` 位于 `1-1.3` 端口；`uvcvideo` 绑定 `1-1.3:1.0`（VideoControl）与 `1-1.3:1.1`（VideoStreaming），通过 `usbfs` 被 App 接管 |
| 投影输出 | HDMI 屏 `HUAWEIAV03`（display 24），3200×1600，EXTERNAL/镜像手机整屏，当前模式 90 Hz |
| 主机连接 | macOS → `adb -s 192.168.3.4:5555`（网络 adb） |

### 2.2 构建与运行件

| 项目 | 版本/说明 |
|---|---|
| 构建链 | JDK 17；Android SDK `platforms/android-30`、`build-tools/30.0.2`；NDK r26d；CMake（`android/handpointer-app/scripts/build_app.sh`，无 Gradle） |
| APK | 23,323,773 字节（约 22.2 MiB），SHA-256 `92714ddb46ee7396a2394e4d27ce4e26fb76fe4bbac123ace3e17507253f5a44`，构建时间 12:44（最终版：含 BUG-01~05 修复 + 默认 FOV 18° + P1-7 HID 自动读标定 + HID→UVC 顺序门闩；12:45 安装上机） |
| 原生库 | `libhandpointer_jni.so`、`libopencv_java4.so`、`libc++_shared.so`，运行时链接 `hvr_mediapipe_hand_backend.so` |
| 模型 | MediaPipe `hand_landmarker.task`（7.8 MB，首启从 assets 复制） |
| 标定 | 运行期优先从当前眼镜 HID locator 读取本机出厂 `calibration.bin`（990 B，SHA-256 `dcbd6c…1258b4`，基线 0.12159867 m）；失败/校验不过回退 APK 内置测试眼镜 `calibration.bin`（解析校验，允许基线区间 0.10–0.15 m）；详见 §10 |

---

## 3. 测试用例与结果

> 结论标记：**通过**；**通过（修复后）**；**通过（环境恢复后）**；**观察项**。

### 3.1 安装、权限与启动

| 编号 | 测试项 | 方法 | 预期 | 实测 | 结论 |
|---|---|---|---|---|---|
| TC-01 | 安装与启动 | `adb push` → `su -c pm install -r` → 启动 `MainActivity` | 安装成功、界面显示四步引导 | 安装成功；四步引导与状态区显示正常 | 通过 |
| TC-02 | 权限与无障碍绑定 | `pm grant CAMERA`、`appops set SYSTEM_ALERT_WINDOW allow`、`settings put secure enabled_accessibility_services ...` | 相机/悬浮窗/无障碍均生效 | `dumpsys accessibility` 绑定成功，`capabilities=32`（canPerformGestures） | 通过 |

### 3.2 相机枚举与 UVC 取流

| 编号 | 测试项 | 方法 | 预期 | 实测 | 结论 |
|---|---|---|---|---|---|
| TC-03 | 相机枚举异常恢复 | 检查 `/sys/bus/usb/devices` 与 `/dev/video2`，异常时对 `1-1.3` 重枚举 | 恢复 `12d1:3a09` 且两接口都绑定 `uvcvideo` | 起初 USB 仅 `12d1:1092`（音频）/`12d1:107e`（HID）/`2109:8888`（Hub），无相机；后相机出现但 `uvcvideo` 仅绑 `1-1.3:1.0`，`1.1` 未绑定，`v4l2-min` 取流挂死。对 `1-1.3` 执行 `authorized 0→1` 重枚举后 `1.0/1.1` 均绑定，`v4l2-min 30` 测得 35.3 fps；App UVC 随即正常 | 通过（环境恢复后） |
| TC-04 | UVC 取流帧率与亮暗节奏 | 运行时观察 `HPUvc` 统计 | 总帧率约 43–48 fps；亮:暗 ≈ 1:3；ERR payload 为 0 | 总帧率 43–48 fps；亮:暗 ≈ 1:3（bright 33.3% / dark 66.7%）；初始运行 `err=0` | 通过 |
| TC-05 | UVC 长跑稳定性 | ① 队列深度 8 长跑；② 改 `QUEUE_DEPTH=16` + 读线程 `THREAD_PRIORITY_URGENT_AUDIO` 后长跑 | mismatch/badHdr 占比低，无持续丢帧 | 修复前：约 1.5 帧/s mismatch，约 3%（**不通过**）；修复后：80 s / 4034 帧仅 +2 mismatch（0.05%），`err=0`；最终版自 ~10:31:38 连续运行至 10:37:07（约 5.5 分钟），累计 `frames=14377`、`bright=4794`、`dark=9583`、`mismatch=13`（0.09%）、`badHdr=7`、`err=4`、`overflow=5`，均值约 43.7 fps | 通过（修复后） |

### 3.3 原生管线与推理

| 编号 | 测试项 | 方法 | 预期 | 实测 | 结论 |
|---|---|---|---|---|---|
| TC-06 | 管线初始化与标定校验 | 启动跟踪服务，查看 `HPPipeline` 日志 | `create()` 成功；`calibration.bin` 解析通过、基线合理 | `create()` 耗时约 9–10 s（首启含复制 7.8 MB 模型）；标定校验通过，基线 **0.12160 m**（预期 ~0.1216 m） | 通过 |
| TC-07 | P1-9 变体启动自检 | 手在画面内启动，查看自检窗口与锁定日志 | 窗口 ≤30 帧 / ≤2000 ms 内原地锁定 | 窗口 29–30 帧 / 约 2.0 s；`lock_ms=99–125 ms`；结果 `mode_L=raw mode_R=clahe legacy_match=1`，与历史 P1-9 结论一致 | 通过 |
| TC-08 | 稳态手追推理 | 锁定后观察 `HPHandService` 统计 | 稳定 ~15 Hz 输出，accepted/processed 比例高 | `hz=15.0`；手在画面窗口内 `accepted/processed ≈ 87%`（1014/1167）；跟踪连续 | 通过 |
| TC-09 | 无手启动自检策略 | 启动自检窗口内手不在画面 | 保持 `undetermined`，不猜测锁定，继续以双变体运行 | `status=5`（undetermined），保持 `kBoth`，推理 12–15 Hz 继续运行 | 通过（符合设计） |

### 3.4 悬浮光标与注入

| 编号 | 测试项 | 方法 | 预期 | 实测 | 结论 |
|---|---|---|---|---|---|
| TC-10 | 悬浮光标（手机屏） | 启动后截图检查 | 光标可见并随手掌移动 | 光标可见，坐标随追踪更新（如 `光标 668,1651`） | 通过 |
| TC-11 | 悬浮光标（眼镜投影屏） | `screencap -d 24` 抓取投影内容核对 | 投影屏上可见光标且位置与手机屏镜像一致 | 可见；投影为手机整屏镜像，坐标一致；见附录 C 截图 | 通过 |
| TC-12 | 捏合点击注入 | 捏合后释放，观察 `tap` 日志与 UI 响应 | 触发 `tap completed` 且实际点中控件 | 多次 `tap completed`；实际点中 App 控件（灵敏度滑条被点动、按钮响应） | 通过 |
| TC-13 | 捏合拖动注入 | 捏住并移动，观察 `drag` 日志与系统 UI | `drag start → continueStroke accepted → drag end`，拖动生效 | 真实手势触发完整拖动流程；一次从顶部拖出控制中心，一次拖动屏幕；调试动作 `DEBUG_DRAG` 在设置列表滚动成功 | 通过 |
| TC-14 | 捏合冻结与拖动跟随 | 捏合后移动光标并观察拖动 | 非拖动时保持锁存防抖；拖动时跟手移动并超阈值启动 | 初版拖动始终无法开始（见 BUG-01）；修复后拖动正常启动、结束恢复锁存/释放动画 | 通过（修复后） |
| TC-15 | 系统 UI 层级 | 展开通知栏/控制中心，观察光标 | 记录遮挡行为 | 光标被系统 UI 盖住（`TYPE_APPLICATION_OVERLAY` 位于系统窗之下，属 Android 层级预期） | 观察项（可接受） |
| TC-16 | 测试副作用复位与持续运行 | 测试后检查 `shared_prefs` 与服务状态 | 灵敏度恢复默认；服务持续运行无崩溃 | 测试中滑条被点到 ×2.07；验证后已清 `shared_prefs` 复位默认 ×1.00（FOV 50°）；最终版服务为 camera 类型前台服务，持续运行，无崩溃重启 | 通过 |

---

## 4. 缺陷与环境问题记录

| 编号 | 级别 | 现象 | 根因 | 修复 | 复验结果 |
|---|---|---|---|---|---|
| BUG-01 | 高 | 捏合拖动始终无法启动（tap 正常） | `CursorMapper` 捏合时锁存（冻结）光标，拖动检测用锁存坐标，位移永远不超阈值 | `CursorMapper` 增加实时映射 `liveX/liveY` 与 `followLive`（拖动时显示改跟实时位置）；`HandTrackingService.handleGesture()` 用 live 坐标判阈值与拖动；拖动结束恢复锁存/释放 blend | 真实手势拖动与 `DEBUG_DRAG` 均通过（TC-13/14） |
| BUG-02 | 中 | UVC 长跑约 1.5 帧/s mismatch，约 3% 丢帧 | 队列深度 8 时余量不足，读线程调度不及时导致丢帧/错位 | `QUEUE_DEPTH` 8→16；读线程提升为 `THREAD_PRIORITY_URGENT_AUDIO` | 80 s / 4034 帧 mismatch 0.05%；5.5 分钟累计 0.09%（TC-05） |
| BUG-03 | 低 | 无障碍注入噪声与可诊断性不足：每次 `continueStroke` 触发上一 gesture 的 `onCancelled` 被误报为警告；注入坐标未 clamp；拖动缺少日志与调试入口 | 把系统正常回调当异常；未做屏内边界保护 | 去掉误导性警告日志；注入坐标 clamp 到屏幕范围；增加 drag start/end/continueStroke accepted 日志；增加仅 debuggable 可用的 `DEBUG_DRAG` 动作（service 未导出，需 `su -c am startservice` 触发） | 日志清晰，调试拖动成功（TC-13） |
| ENV-01 | 环境 | 相机 `12d1:3a09` 一度缺席；或出现后 `uvcvideo` 未绑定 Streaming 接口 `1-1.3:1.1`，导致取流挂死 | USB 枚举/驱动绑定异常（设备侧偶发） | 对 `1-1.3` 单独重枚举（`echo 0` → `echo 1` 写入 `authorized`），不重置 `1-1` 整 Hub；已写入 runbook 排查流程 | 恢复后 `v4l2-min 30` 35.3 fps，App 正常（TC-03） |

---

## 5. 测试结论

P1-6 手势光标 APK 的四大模块——**免 root UVC 取流、原生手势追踪推理、悬浮光标显示、无障碍点击/拖动注入**——已在华为 VR Glass（CV10）+ OPPO PGEM10 上完成端到端实机验证：

- 核心用例全部通过；3 个缺陷（BUG-01/02/03）均已在最终版 APK 中修复并复验；BUG-01 修复后拖动链路完整可用。
- 性能满足实时使用：UVC 总帧率 43–48 fps、亮帧约 15 Hz、稳态推理 15.0 Hz、accepted/processed ≈87%；修复后长跑 mismatch ≤0.09%。
- 投影场景确认：悬浮光标在手机屏与投影屏（display 24，整屏镜像）均可见，且位置一致；点击与拖动可实际操作 UI（含拉出控制中心、滚动列表）。
- P1-7 HID locator 自动读标定已接入并验证（§10）；普通用户 UI 路径、量化延迟、长时稳定性、多设备/多眼镜兼容性等尚未覆盖，见 §7。

---

## 6. 指标汇总与未测项

### 6.1 实测指标

| 指标 | 实测值 | 说明 |
|---|---|---|
| UVC 总帧率 | 43–48 fps | 最终版 5.5 分钟累计 14377 帧，均值约 43.7 fps |
| 亮/暗帧比例 | 约 1:3（亮 33.3% / 暗 66.7%） | 只对亮帧（`exposure_us > 500`）推理 |
| 有效亮帧 / 推理频率 | 约 15 Hz | 稳态日志 `hz=15.0` |
| UVC mismatch | 0.05%（80 s）/ 0.09%（5.5 min 累计） | 修复后；累计 badHdr=7、err=4、overflow=5 |
| 管线创建耗时 | 约 9–10 s | 首启含复制 7.8 MB 模型；后续可优化 |
| 标定基线校验 | 0.12160 m | 允许区间 0.10–0.15 m |
| P1-9 自检 | 29–30 帧 / 约 2.0 s；lock 99–125 ms | `mode_L=raw mode_R=clahe legacy_match=1` |
| 稳态推理 accepted/processed | ≈87%（1014/1167） | 手在画面窗口内 |
| 投影输出 | 3200×1600，display 24（`HUAWEIAV03`） | 手机整屏镜像，90 Hz 模式 |
| APK | 22.2 MiB，SHA-256 `92714ddb…5a44` | debug 包，versionName 0.1（12:44 最终版，含 P1-7 HID 读标定与 HID→UVC 顺序修复） |
| HID locator 读标定 | 990 B / 22 块 / Android dialect；device.hash 34 B 与 dataset 一致；基线 0.12159867 m | 读取约 250 ms；HID 接口 2（IN 0x89，OUT=control SET_REPORT）与 UVC 并存无冲突；重启可重复 |

### 6.2 未测项

- 端到端延迟（手动手势 → 光标位移/点击生效）与注入延迟的量化测量（仅定性确认可用）。
- 长时间（>10 分钟）连续运行、温升、电量消耗与并发负载影响。
- 多台手机 / 多副华为 VR Glass 兼容性矩阵。
- 在 CV10 Projector / Monado_CV10 应用内（而非整屏镜像设置页）的叠加与手势冲突验证。
- 普通用户从零开始的手工权限引导路径（本次均用 adb/root 授权完成）。

---

## 7. 已知限制与遗留项

1. **系统 UI 遮挡**：`TYPE_APPLICATION_OVERLAY` 位于系统通知栏/控制中心之下，展开时看不到光标（预期行为，暂不处理）。
2. **标定读取**：P1-7 已于 2026-12-16 11:57 接入并经实机验证（§10）：每次服务启动从当前眼镜 HID 接口 2 读取本机 `calibration.bin`（990 B）+ `device.hash`（34 B），native 解析并校验基线；读取/校验失败才回退 APK 内置测试眼镜标定并在状态栏提示。`device.hash` 已读出记录但尚未与白名单期望值比对；多副眼镜互换精度未实测。
3. **自检重试入口**：启动自检时手不在画面会保持 `undetermined`（继续 kBoth，12–15 Hz），目前需重启服务重跑自检；无独立「重试自检」按钮。
4. **相机枚举偶发失败**：`12d1:3a09` 缺席或 `uvcvideo` 仅绑 `1-1.3:1.0` 时需人工重枚举 `1-1.3`；建议 App 内增加检测与提示（免 root 下无法自动修复）。
5. **仅 debug 验证**：尚未走通 release 签名包与 Android 13+ 侧载应用的无障碍「受限设置」手工开启路径。
6. **Monado_CV10 接入**：尚未把该 APK 的手追能力接入 `Monado_CV10`（修改点见 runbook §9.36）。

---

## 8. 复验命令与日志判据

### 8.1 复验命令

```bash
# 构建 / 安装
cd android/handpointer-app && ./scripts/build_app.sh
adb push hand-pointer-app.apk /data/local/tmp/hand-pointer-app.apk
adb shell "su -c 'pm install -r /data/local/tmp/hand-pointer-app.apk'"

# 调试授权（普通用户应走 App 内四步引导）
adb shell "su -c 'pm grant org.hvrg.handpointer android.permission.CAMERA; \
  appops set org.hvrg.handpointer SYSTEM_ALERT_WINDOW allow; \
  settings put secure enabled_accessibility_services org.hvrg.handpointer/org.hvrg.handpointer.HandAccessibilityService; \
  settings put secure accessibility_enabled 1'"

# 启动与日志
adb shell "am start -n org.hvrg.handpointer/.MainActivity"
adb logcat -d -v time | grep -E "HPPipeline|HPHandService|HPUvc|HPAccessibility"

# 相机不出流时重枚举 1-1.3（不要动 1-1 整 Hub）
adb shell "su -c 'echo 0 > /sys/bus/usb/devices/1-1.3/authorized; sleep 1; \
  echo 1 > /sys/bus/usb/devices/1-1.3/authorized; sleep 2; \
  ls -l /sys/bus/usb/drivers/uvcvideo | grep 1-1.3'"

# 调试拖动（仅 debuggable 包）
adb shell "su -c 'am startservice -a org.hvrg.handpointer.DEBUG_DRAG -n org.hvrg.handpointer/.HandTrackingService'"
```

### 8.2 日志判据

- `HPUvc`：`stats frames=… bright=… dark=… mismatch=… badHdr=… err=… overflow=…`
- `HPHandService`：`tracked=… pinched=… hz=… accepted=… processed=… dropped=…`
- `HPPipeline`：`mode_L=… mode_R=… lock_ms=… status=… legacy_match=…`
- `HPAccessibility`：`tap completed`、`drag start`、`drag continueStroke accepted`、`drag end`

---

## 9. 补充复验与缺陷（2026-12-16 11:05）

### 9.1 BUG-04（高）：横屏全屏场景光标消失、无法操控

| 项目 | 内容 |
|---|---|
| 发现场景 | 手机打开 CV10 Projector 选择投屏整屏 → B 站全屏播放视频（屏幕旋转为横屏，display 0 为 3168×1440 逻辑坐标） |
| 现象 | 眼镜显示视频但无光标、手势无法操控画面；退出全屏回到竖屏 App 后恢复 |
| 根因 | ① `CursorOverlay` 的窗口 frame 受 cutout 限制为 3008×1440（未覆盖 160 px cutout）；② `CursorMapper` 仍用启动时竖屏尺寸 1440×3168 计算光标坐标（横屏下 y 可达 3168，超出 1440 屏外；x 上限 1440 仅横屏宽的 45%）；③ `HandAccessibilityService` clamp 边界同样固定在竖屏 1440×3168，注入坐标大量落在屏外/错误位置 |
| 修复 | ① `CursorOverlay` 设置 `LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS`（API 28+），实测横屏窗口 frame 变为 `[0,0][3168,1440]`；② `HandTrackingService.syncScreenSize()` 每帧读取 `Display.getRealMetrics()` 更新 mapper 的 `screenW/screenH`；③ `HandAccessibilityService.refreshBounds()` 在每次注入前主线程刷新 clamp 边界；④ 增加仅 debug 包可用的 `DEBUG_MARK` 动作（屏幕中心画光标，用于无手验证；重启服务清除） |
| 验证 | 在 B 站全屏横屏保持播放状态下执行 `DEBUG_MARK`：手机屏 (1584,720) 中心出现蓝色光标，眼镜投影屏镜像画面中心同样可见（见 §9.3 截图）；真实手势全屏操控尚待用户实手复测 |
| 结论 | 修复通过（可见性/坐标验证）；2026-12-16 11:16 用户确认当前版本验证通过 |

### 9.2 默认灵敏度变更（需求变更）

| 项目 | 内容 |
|---|---|
| 原值 | 默认 `DEFAULT_FOV_DEG=50°`（×1.00），滑条 0.47–3.0× |
| 新值 | 默认 **`DEFAULT_FOV_DEG=18°`（相对旧 50° 基准 ×2.94 ≈ ×3）**；滑条上限提至 **4.5×**（FOV≈11.8°），下限 0.47× 不变；倍率显示基准拆为 `BASELINE_FOV_DEG=50°` |
| 旧数据迁移 | 若 SharedPreferences 中存量 FOV 恰为 50°（旧默认），读取时迁移为 18°（`migrateStoredFov`）；本机旧值 17.67° 已被清除，现按 18° 默认运行 |
| 验证 | 新 APK 构建安装，`shared_prefs` 清空后服务启动以 18° 运行（MainActivity 滑条标签显示 `灵敏度 ×2.94（水平 FOV 18.0°…）`） |

**除提高灵敏度外的“增大光标移动距离”候选方案（待选型）**

| 方案 | 思路 | 优点 | 代价/风险 |
|---|---|---|---|
| A. 速度自适应加速 | 慢移 1×（精细定位），快移自动放大 1.5–2.5×（快速跨屏） | 不改变绝对映射，可用性提升明显 | 需调速度阈值与平滑，参数不合适会“飘” |
| B. 相对位移 + 离合（触控板式） | 光标按手腕相对位移移动，固定增益；手到舒适范围边缘时松开/握拳/移出画面重捕获重新定位 | 手部只需小幅移动即可走全屏，距离上限与手部活动范围解耦 | 需新增一个“重置/离合”动作；与点击捏合、拖动组合要调优 |
| C. 手位中心偏移/临时归中 | 记录用户自然手位并减偏移，或提供“重新居中”触发 | 解决单手/坐姿偏一侧够不到边的问题 | 只改中心不平移范围，不能减少总行程 |
| D. 独立垂直增益（纵向额外放大） | 竖屏高宽比 2.2：横跨全宽约 18°、纵跨全高约 40°；单独提高纵向增益（如 1.3–1.5×） | 直击“手上下移动幅度大”的痛点 | 斜向路径会略微变形，破坏等比例手感 |
| E. 物理/视角层面 | 手离镜头更远时同一角度对应跨度更大；或降低对镜头的仰角 | 无算法改动 | 受使用姿势限制，不作为产品方案 |

### 9.3 验收决定（2026-12-16 11:16）

- P1-6 当前版本（含横屏全屏修复、默认灵敏度 FOV 18°）**验证通过**。
- 「除提高灵敏度外的增距改进」（速度自适应加速 / 相对位移+离合 / 手位偏移 / 独立纵向增益）**记入 roadmap P2-14 留待后续**，不阻塞本次验收；当前以 FOV 18° 为默认灵敏度。
- 已知遗留（§9 时点）：自检重试入口、量化延迟、长时稳定性 >10 min、CV10 Projector 内原生层叠加等见 §7；HID locator 自动读标定随后已于 11:57 完成，见 §10。

### 9.4 补充证据截图（横屏全屏 + 光标标记）

| 说明 | 截图 |
|---|---|
| 手机屏：B 站全屏横屏 3168×1440，`DEBUG_MARK` 在中心 (1584,720) 绘制蓝色光标 | ![横屏手机屏光标标记](assets/2026-12-16-p1-6/landscape-fullscreen-marker-phone.png) |
| 眼镜投影屏（display 24 左眼半边放大）：镜像画面中心可见同一蓝色光标点 | ![横屏眼镜屏光标标记](assets/2026-12-16-p1-6/landscape-fullscreen-marker-glasses.png) |

---

## 10. P1-7 自动读取眼镜出厂标定（2026-12-16 11:57，✅ 验证通过）

### 10.1 实现

| 项目 | 内容 |
|---|---|
| 协议来源 | 移植 Monado_CV10 `Cv10KitCalibration.java` / `Cv10KitHid.java`（本地 fetched 副本 `/Users/dornamwu/WorkBuddy/2026-12-10-18-40-16/repo-research/fetched/r1_docs__reference__monado-cv10__kit6dof__Cv10KitCalibration.java`） |
| 传输 | USB `12d1:3a09` 接口 2（HID，interrupt IN `0x89`，无 interrupt OUT → `SET_REPORT` 走 `controlTransfer(0x21, 9, 0x0202, ifaceId)`）；`claimInterface(false→true)`；与 UVC camera（接口 1.1）各用独立 `UsbDeviceConnection` 并存 |
| 协议 | 64B 请求 `{0x02, 0x81, 0x80, 0, dialect, command, sequence}`；`HASH=0x2a` 取 34B device.hash；`CHUNK=0x29` 读 22 块拼 990B `calibration.bin`；Android dialect `0x02` 优先，失败回退 Windows `0x05`；每条回复 600 ms 超时 |
| 代码 | 新增 `LocatorCalibration.java`（`read(UsbManager, UsbDevice)` → `Result{data, deviceHash, dialect, chunkCount}`，自动释放接口）；`HandTrackingService.resolveCalibration()` 在 `inferLoop` 创建管线前执行：HID 读取 → 写 `files/calibration_hid.bin` → `NativeBridge.nativeValidateCalibration()` 校验（解析成功 + 基线 0.10–0.15 m）→ 成功则加载 HID 标定；失败则回退 `copyAsset("calibration.bin")` 并在日志/状态标出 |
| JNI | 新增 `NativeBridge.nativeValidateCalibration(String path)` / `handpointer_jni.cpp`：调 `parse_cv10_locator_calibration`，返回基线（m）或负错误码 `-1/-2/-3` |
| 界面/诊断 | `MainActivity` 状态区新增「标定: …」（显示 HID 来源、字节/块数/dialect/基线，或回退原因）；`DEBUG_CALIB` 仅 debuggable（`su -c am startservice -a org.hvrg.handpointer.DEBUG_CALIB -n org.hvrg.handpointer/.HandTrackingService`）可单独复读并打日志 |
| 回退策略 | HID 无响应/解析失败/基线不合理 → 使用 APK 内置测试眼镜标定并在 `HPHandService` 日志打 `calibration source=asset` 与界面提示；不影响启动 |

### 10.2 实机验证（2026-12-16 11:57，最终版 APK 11:57 构建）

| 项 | 结果 |
|---|---|
| HID 读取 | `HPLocator: HID interface 2 opened: in=0x89 out=control` → 约 250 ms 后 `calibration validate ok: bytes=990 baseline=0.12160 m (…/files/calibration_hid.bin)` |
| 来源日志 | `HPHandService: calibration source=HID bytes=990 chunks=22 dialect=android deviceHash=01733d0e46cbd927b7ae97a2e3be64e0ede69a318e85d7997a4ee7caf41bec08bb00 baseline=0.12159867` |
| 字节一致性 | 从设备 `run-as` 拉回 `files/calibration_hid.bin`：990 B，SHA-256 `dcbd6cb920d6a886fb05a2a480b0c5c8a4d7037913d5a2c0f22f7fa73d1258b4`，与 `dataset/calibration/calibration.bin` 完全一致 |
| device.hash 一致性 | 读出的 34B hash `01733d0e46cbd927b7ae97a2e3be64e0ede69a318e85d7997a4ee7caf41bec08bb00` 与 `dataset/calibration/device.hash` 完全一致 |
| 与 UVC 并存 | 11:57:51.853 HID 打开；11:57:51.855（2 ms 后）`HPUvc claimInterface(id=1, force=true)=true`；11:57:51.872 16 路 bulk 排队；`HPUvc` 周期 stats 正常（无冲突/无额外错误） |
| 管线加载 | `calibration ok: bytes=990 baseline=0.12160 m model=…/hand_landmarker.task` → `pipeline created` → 进入 P1-9 自检（无手时 `undetermined` 属预期） |
| 可重复性 | 11:58:59 停止后重启服务再次读出相同 HID 标定（`HID interface 2 opened`、`calibration source=HID …`）；`DEBUG_CALIB` 动作路径也已编入（未单独调用） |
| 耗时 | HID 读取+校验约 250 ms；不改变 UVC/推理主路径；`pipeline created` 时间受模型初始化波动（本次约 16 s，历史 9–10 s，非 HID 引入） |

### 10.3 复验发现与修复：HID 必须先于 UVC 打开（BUG-05，2026-12-16 12:45）

| 项目 | 内容 |
|---|---|
| 现象 | 12:40 重连手机后首次启动：`HPUvc claimInterface(id=1)` 先于 `HPLocator HID interface 2 opened`，结果 HID 无响应、UVC 也 0 帧（`HPUvc stats` 5 秒无输出，`processed=0`）；停服务后 `v4l2-min` 取流正常（42.7 fps），排除相机硬件问题 |
| 根因 | `readerThread` 与 `inferThread` 并发启动存在竞态：UVC 先 `claim(force=true)` 接口 1 后，HID 读标定超时，且 UVC 不再收到 bulk 完成 |
| 修复 | `HandTrackingService` 增加 `uvcGate` 门闩：`inferLoop` 完成 `resolveCalibration()`（HID 读取→释放接口 2）后才 `notifyAll()`；`readerLoop` 打开 UVC 前等待该门闩（最长 8 s）；`stopTracking()` 也会唤醒门闩 |
| 复验（12:44 构建 / 12:45 安装，`hand-pointer-app.apk` 23,323,773 B，SHA-256 `92714ddb46ee7396a2394e4d27ce4e26fb76fe4bbac123ace3e17507253f5a44`） | 日志顺序变为 `HPLocator HID interface 2 opened` → `calibration validate ok bytes=990 baseline=0.12160 m` → `calibration source=HID … deviceHash=01733d0e…bb00 baseline=0.12159867` → `HPUvc claimInterface(id=1,force=true)=true` → 16 路异步 bulk；`HPUvc stats frames=216/441/891/1116/1341 mismatch=0 badHdr=0 err=0 overflow=0`（约 43–45 fps，亮:暗≈1:3）；推理稳定 15.1–16.1 Hz；UI 显示「无障碍 ✓ 已开启 / 服务 运行中 / 标定: 眼镜 HID 出厂标定（990 B / 22 块 / android / 基线 0.12160 m）」；因手不在画面，自检为 `undetermined`（预期） |

### 10.4 结论与剩余

- **P1-7 完成**：目标用户（同款华为 VR Glass）装 APK 后，首次连接/每次启动都会从自己眼镜的 HID locator 读取出厂标定，而不是固定使用测试眼镜的打包标定；读取失败才回退打包标定并明确提示。
- 仍待：`device.hash` 与白名单/期望值的强制比对（当前仅读出并日志记录）；多副眼镜/多手机互换精度实测；HID 读取耗时与失败重试（当前每次启动读一次，600 ms×2 方言超时上限）；普通用户无 su 下的 HID 接口权限已随 USB 设备授权获得（与相机同设备 `12d1:3a09`），仍属实测路径。
- 复验日志判据：`adb logcat -d -v time | grep -E "HPLocator|calibration source|calibration validate ok|calibration ok|pipeline created"`。

---

## 附录 C：证据截图

| 说明 | 截图 |
|---|---|
| 手机端运行界面（测试过程中：已授权、服务启动中，灵敏度被点至 ×2.07，验证后已复位 ×1.00；自检此时待判定） | ![手机端运行界面](assets/2026-12-16-p1-6/phone-ui-during-test.png) |
| 眼镜投影屏（display 24）上的设置页，可见蓝色悬浮光标点（约屏幕中部） | ![眼镜投影屏光标](assets/2026-12-16-p1-6/glasses-display-cursor.png) |
| 手机控制中心展开：系统 UI 盖住光标（层级预期行为） | ![手机控制中心](assets/2026-12-16-p1-6/phone-control-center.png) |
| 眼镜投影屏上的控制中心：同样遮挡光标 | ![投影屏控制中心](assets/2026-12-16-p1-6/glasses-display-systemui-covers-cursor.png) |

---

*报告生成时间：2026-12-16 10:40（GMT+8）。*


## 11. P1-9 自检 undetermined 自动重试 + 实手手势映射复验（2026-12-16 17:00–17:06，✅ 通过）

**APK**：17:01 构建，23,331,965 B，SHA-256 `34e4e4ad5447290bcd6acb7cbeec3b9f56f038d9a002587355d447e619f771a9`（已安装）。

| 用例 | 步骤 | 预期 | 实测（日志 `/tmp/hp_gesture_verify.log`） | 结果 |
|---|---|---|---|---|
| SC-RETRY-01 | 无手状态启动服务并等待 | 每 ~2 s 重开 30 帧/2 s 窗口，`status=5`，不冻结 `kBoth` | 17:02:36–17:03:08 连续 round 1–17（间隔 1.99–2.06 s），每轮 `undetermined status=5 mode_L=both mode_R=both` + `retry round=N`；round 17 右目 `raw=7 clahe=7`、左目 0 帧仍 undetermined 并继续 | ✅ |
| SC-RETRY-02 | 手进入画面保持约 2 s | 自动锁定单变体，停止重试 | 17:03:10.367 `round=18 frames=25 window_ms=2052 L(raw=23 clahe=23 -> lock_raw) R(raw=25 clahe=25 -> lock_clahe) mode_L=raw mode_R=clahe lock_ms=95 status=2 legacy_match=1`；此后无 retry 行 | ✅ |
| GEST-01 | 握拳（Closed_Fist）保持约 0.45 s | Home 回桌面 | 2 次（17:03:14.075 锁定后 3.7 s 即触发；17:04:46.818）→ `action home ok=true` | ✅ |
| GEST-02 | 剪刀手（Victory）保持约 0.45 s | 返回 Back | 3 次（17:04:01.886 / 17:04:31.284 / 17:04:41.739）→ `action back ok=true` | ✅ |
| GEST-03 | 自定义映射 Thumb_Up→上滑（prefs `gesture_action_5=13`） | 上滑手势 | 5 次（17:04:05 / 17:04:17 / 17:04:44 / 17:04:46 / 17:05:11）→ `swipe_up dispatched ok=true` + `completed` | ✅ |
| GEST-04 | 自定义映射 Thumb_Down→下滑（prefs `gesture_action_4=14`） | 下滑手势 | 4 次（17:04:11 / 17:05:13 / 17:05:17 / 17:05:18）→ `swipe_down dispatched ok=true` + `completed` | ✅ |
| GEST-05 | 自定义 Pointing_Up→无（prefs `gesture_action_3=0`） | 不触发动作 | 无对应动作日志 | ✅ |
| REG-01 | 捏合点击 / 拖动（回归） | tap / drag 正常 | `tap completed latency_ms=66.5–132.4`；多次 `drag start → continueStroke accepted → drag end`；0 条 `ok=false` | ✅ |

- 结论：**自检自动重试与实手手势映射复验均通过**；手入画到锁定 ≤1 个窗口（~2 s）；锁后推理 14.1–15.3 Hz；UVC `mismatch=5/8535`（0.06%）。
- 备注：验证前系统清掉了无障碍服务（已重设 `enabled_accessibility_services`），相机 `1-1.3:1.1` 未绑 `uvcvideo`（ENV-01，已对 `1-1.3` 重枚举恢复）。


## 12. BUG-06：重插眼镜后启动必现 0 帧（UVC probe 帧间隔协商）— 2026-12-17 09:20–10:00，✅ 用户复验通过

**APK**：2026-12-17 09:50 构建，23,331,965 B，SHA-256 `82b3419a3f466adae7a7f070770c1c2a10eb44fed8f8f5e36b6786f82b1ec824`（09:51 安装）。

### 12.1 现象与定位

| 项 | 内容 |
|---|---|
| 触发 | 物理拔掉眼镜线 → 重插 → 打开 App 点「启动手势光标」→ USB 授权点确定 |
| 现象 | 服务运行中、HID 标定正常，但 `推理 0.0 Hz`、`accepted 0 processed 0`、无光标；`hp-uvc` 卡 `requestWait`，无任何帧统计 |
| 临时恢复 | `su -c 'echo 0 > /sys/bus/usb/devices/1-1.3/authorized; sleep 1; echo 1 > .../authorized'` 重枚举后恢复正常（09:22 / 09:38 / 09:47 复现） |
| 关键证据 1 | 受控重插后 `1-1.3:1.0` 与 `:1.1` 均绑 `uvcvideo`、`/dev/video2,3` 重建 → 不是「:1.1 未绑定」 |
| 关键证据 2 | `usbmon/1u`：失败时 App `claimInterface(force=true)=true`、`PROBE/COMMIT` 成功、16 个 bulk IN 入队后 3 秒内 0 个完成事件（设备持续 NAK）；成功时立即有大量完成事件 |
| 关键证据 3 | 控制传输逐条对比：失败时 `GET_CUR probe` 返回 `dwFrameInterval=0x00051615`(333333, 30 fps) 并被原样 `SET_CUR probe`/`commit`；成功时返回 `0x0003640e`(222222, 45 fps)。内核 `uvcvideo` 探测时发 `GET_DEF`(0x87) 得到 222222 并 `SET_CUR probe` 写回，故重枚举后 App 读到的就是 222222 |
| 根因 | 相机刚上电默认 `GET_CUR probe` 为 333333（30 fps），固件接受 commit 但**不出流**；App 旧代码沿用 `GET_CUR` 的 `dwFrameInterval`，因此「重插后直接启动」必现 0 帧。重枚举之所以有效，只是内核替它把 probe 改成了 222222 |

### 12.2 修复

`android/handpointer-app/src/org/hvrg/handpointer/UvcCamera.java` `open()`：

1. 先发 `GET_DEF probe`：`controlTransfer(0xA1, 0x87, 0x0100, vs.getId(), ctrl, 34, 1000)`；失败或 `maxFrame/maxPayload==0` 回退 `GET_CUR`（0x81）；
2. 置 `bmHint=1`、`bFormatIndex=1`、`bFrameIndex=1`，`dwFrameInterval` 为 0 时兜底 222222；
3. `SET_CUR probe`(0x21/0x01) → `GET_CUR` 校验 `maxFrame/maxPayload` → `SET_CUR commit`(0x0200)；
4. 日志新增 `interval_us=`。

### 12.3 验证

| 用例 | 步骤 | 结果 |
|---|---|---|
| BUG06-01 | 重插眼镜 → App 点启动 → USB 授权确定（不手动重枚举） | ✅ 用户 10:00 复验「可以了」；出帧 `stats frames=7635 bright=2545 dark=5090 mismatch=6 badHdr=3`、`hz=15.2`、`accepted=90`，无需再手动重枚举 |
| BUG06-02 | 不重插直接启动（09:51 新 APK） | ✅ 正常出帧 15.2 Hz、`infer p50 38.9 / recv2draw p50 45.6 ms` |
| BUG06-03 | 停止/重启服务 | ✅ 正常（沿用原路径） |

- 备注：安装 APK 时 `force-stop` 会清掉无障碍服务，已重设 `enabled_accessibility_services`（`org.hvrg.handpointer/...HandAccessibilityService:com.coloros.codebook/...`）。

## 13. 光标平滑（2026-12-17 10:04）

- **被测 APK**：2026-12-17 10:04，23,331,965 B，SHA-256 `98ea6afd4b7d7746bc370f6b413028d9ecad937124d76eca7120654982c900bc`。
- **改动**：`CursorOverlay.java` `CursorView` 将光标渲染从「每手部帧一次（~15 Hz）」改为 VSync 驱动（目标外推 ≤75 ms + τ=28 ms 指数平滑 + 速度估计；捏合锁存/静止速度归零；重捕获/大跳变直接对齐）。
- **验证**：安装后服务正常启动 15.0–15.1 Hz、UVC `mismatch=0`；用户 10:17 实手体验反馈「光标平滑了很多」（主观项通过）。
- **实测环境数据（同会话）**：当前曝光亮帧 10083 µs / 暗帧 121 µs，亮帧 10/30=33.3%；live `infer` 无手 p50 30.5–32.9 ms / p95 37.8–42.1 ms，有手 p50 42–52 ms / p95 53–73 ms。
