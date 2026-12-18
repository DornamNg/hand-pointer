# L1 WP4：gaze + pinch 交互增强（hover 高亮 / 手势快捷 / 捏合拖动）实施与实测记录

日期：2026-12-18
仓库：`~/hvrg/Monado_CV10`（Monado）+ `~/hvrg/hand-pointer`（JNI 手势/捏合管线，本轮未改）
前置：`wp4-gaze-pinch-research.md`（主流设备调研与分层方案）、`l1-wp3-monado-virtual-cf20.md`（gaze + pinch 基线）

## 1. 本轮落地内容

| 层 | 内容 | 文件 |
| --- | --- | --- |
| 启动器指针渲染 | 圆环改为贴合面板朝向的 quad、关闭深度测试作为 overlay、向观察者前移 1 cm；悬停目标时青绿 + 中心点 + 柔和填充，非悬停白色小环；**去掉射线**；视线离开面板时不绘制 | `cv10_spatial_launcher.cpp` (`draw_pointer`)、`cv10_launcher_pointer.hpp` (`pointer_geometry`) |
| 启动器命中反馈 | `pointerTargetIndex(x, y)` 命中检测（12 px 容差 + 最近中心）、`pointerHover(index)` 合并 60 ms 重绘面板；悬停按钮/卡片描边 + 卡片底色变亮 | `Cv10SpatialLauncherActivity.kt` |
| 手势快捷（Tier 2） | `gestureStable`/`gestureRaw` 经 `Sample`/`readAim` 透传到 `cv10_hand.c`；静止（≤0.12 m/s）+ 保持 0.45 s + 非捏合 + 0.6 s 冷却 + 原始分类器一致才触发；180 ms 脉冲 | `Cv10HandTrackingService.java`、`cv10_hand.c` |
| 映射表（定稿） | Victory → Back（`HUAWEI_BACK_CLICK` + `SIMPLE_MENU_CLICK`）；ILoveYou → Home（`HUAWEI_HOME_CLICK` + Android HOME intent）；ThumbUp/Down → 音量±（`HUAWEI_VOLUME_*` + `AudioManager.adjustStreamVolume`）；Closed_Fist / Open_Palm / PointingUp **不映射** | `cv10_hand.c`、`Cv10HandActions.java` |
| 捏合拖动（Tier 1） | 捏合期间按 HMD 局部手腕速度驱动虚拟 trackpad（`HUAWEI_TRACKPAD_*`）与 touch 拇指摇杆（`TOUCH_THUMBSTICK_*`）；死区 0.04 m/s、满偏 0.40 m/s、0.5 一阶平滑；松手归零 | `cv10_hand.c` |
| 渲染模型 | `HAND_MODEL` 输入置 inactive，Monado `EXT_interaction_render_model` 不再向支持该扩展的应用暴露 CF20 网格 | `cv10_hand.c` (`hand_update_inputs`) |

系统动作辅助类 `Cv10HandActions.java`：`adjustVolume(int)`（`STREAM_MUSIC`，带系统音量 UI）与 `goHome()`（`ACTION_MAIN` + `CATEGORY_HOME`）。由 `cv10_hand.c` 在工作线程缓存 `jclass`/`jmethodID` 后调用；即使 OpenXR 应用不绑定华为 `home`/`volume` 输入，快捷手势也有可见效果。

## 2. 实测迭代（设备 `192.168.3.4:5555`，日志 `~/hvrg/logs/wp4-test*.log`）

### 第 1 轮（`6ca78f1b…ad09` 前身）
- 现象：圆环在侧视角只显示一部分；捏合成功无颜色反馈；启动器里没有 hover 高亮。
- 原因：圆环是面板平面内世界轴对齐 quad，斜看时被面板深度裁切；hover 高亮当时尚未接通；日志中没有任何 `Pointer hover`。
- 修复：overlay 绘制（`glDisable(GL_DEPTH_TEST)`）+ 面板朝向 + 前移 1 cm；悬停青绿/中心点/填充；Kotlin 悬停描边。

### 第 2 轮（`6ca78f1b…ad09`）
- 现象：打开 3D 启动器几秒后自动退出。
- 日志：`gesture action=1 held=466ms`（Closed_Fist）→ `Pointer back hand=1` → `rendererEnded` → `finish()`；另有 `gesture action=7`（ILoveYou）误触发。
- 原因：放松/半握的手被 MediaPipe 稳定判为 Closed_Fist 并保持 >450 ms；Fist 映射为 Back，而启动器把 Back 当关闭。ILoveYou 触发时 `raw=0`，稳定器锁存滞后。
- 修复：Closed_Fist、Open_Palm、PointingUp 移出可触发集合；开火样本要求 `raw == stable`；Victory→Back，ILoveYou→Home；200 ms 丢帧容忍、300 ms 锁存释放。

### 第 3 轮（`e018183b…d0af`）
- 现象：圆环/射线落在 Wolvic 上，高亮的却是 ALVR，捏合打开 ALVR。
- 原因：本轮误把 `targetIndexAt` 的 Y 映射取反；`intersect_panel` 输出的 `y` 已是"向下为正"（`y = -hit.y*2/height`），与 canvas 方向一致，原映射正确。
- 修复：恢复 `canvasY = (y + 1) * PANEL_HEIGHT / 2`；去掉射线；圆环缩小（悬停 quad 0.34→0.22 m，可见外径约 5 cm；非悬停 0.12→0.10 m，约 2.3 cm）；非命中不绘制。
- 用户反馈：V 字可返回；捏合可选中/点击；拇指上下音量无反应（当时只发了 `HUAWEI_VOLUME_*`，无人消费）；Wolvic 里 CF20 手柄模型仍在。

### 第 4 轮（`6ead6114…9d69`）
- 日志验证：`Pointer select hand=1 hover=1 panel=(-0.284, 0.413)` → 启动 `com.igalia.wolvic/.VRBrowserActivity`（命中与点击一致）；`gesture action=7` → `gesture home requested ok=1` → `BAL_ALLOW_NON_APP_VISIBLE_WINDOW` 启动 `com.android.launcher/.Launcher`；`AudioManager.adjustStreamVolume streamType=3 direction=±1` 被调用（+1×2、-1×7）。
- 问题：拇指下保持时分类器抖动（stable 4 → 1/0 → 4）导致锁存被 300 ms 规则释放，约每 4 s 重复触发一次音量减。
- 修复：锁存只在 `gesture == NONE` 持续 300 ms，或**持续**出现另一非空手势 1 s 后释放（`CV10_HAND_GESTURE_SWITCH_NS`）；新增 `pinch drag pad=…` 500 ms 节流日志。

### 第 5 轮（`bef94700…9bb7`）
- 用户反馈：基本完成；捏住移动手腕可拖动，但范围偏小；Wolvic 里没有圆环（同 CF20 模型，Wolvic 自己绘制）。
- 日志：`pinch drag pad=(0.00, 0.00)` 始终为零，手腕局部速度约 0.07–0.14 m/s，大部分落在原 0.08 m/s 死区附近；Wolvic 的拖动实际上来自"按住 trigger + 注视指针移动"（Wolvic 自身行为），虚拟 trackpad 输出未被有效激发。
- 调整：死区 0.08→0.04 m/s，满偏 0.70→0.40 m/s；拖动日志增加 `target=(tx, ty)` 便于下次验证。最终包 `6a9fdc70…712a`（已安装，启动器运行中）。

## 3. 产物与校验

- APK 归档：`~/hvrg/Monado_CV10/build/cv10-apks/Monado-CV10-0.1.4-rc.14-preview-hand-wp4-arm64-debug.apk`
  - 当前：`6a9fdc70b4dfaca888105db12830bf99c58beb895f74e90d560f6991ef2e712a`（`SHA256SUMS.txt` 已更新）
  - 历史：`4eea04da…`（WP4 首包）、`6ca78f1b…`（圆环 overlay + 手势初版）、`e018183b…`（Y 映射回退 + 射线移除）、`6ead6114…`（音量/Home 接入）、`bef94700…`（锁存修复 + 拖动日志）
- 设备启动流程不变：`su -c am start …Cv10KitActivity` → 3 次上滑 → 点 `(720, 2739)` → `su -c am start …Cv10SpatialLauncherActivity`。
- 日志标签：`Cv10SpatialLauncher`（`Pointer hover/select/back`）、`CV10HandNative`（`hand samples`、`gesture action`、`gesture home requested`、`pinch drag`）、`CV10HandService`（`hand tracked`、`pinch down/up`）。

## 4. 已知限制

- **第三方 VR 应用内的手柄模型与射线由应用自己绘制**：Wolvic（`com.igalia.wolvic`）自带 `generic-trigger.obj` 等手柄模型，按交互配置选择渲染；Monado 的 `EXT_interaction_render_model` 只影响支持该扩展的应用（我们的 3D 启动器）。运行时无法在其他应用画面中叠加圆环/注视点，也无法隐藏应用自绘的控制器模型。Wolvic 内目前依赖其自身的"按住扳机 + 移动指针"拖动。
- `Closed_Fist` / `Open_Palm` / `PointingUp` 在本套 15 Hz 规则分类器下与放松/指向姿态高度混淆，暂不作为快捷手势；Tier 3 掌面小菜单或径向菜单可用来承载 Menu 等扩展动作。
- 捏合边界：`palm=0 mm` 时走 45 mm 回退阈值，偶见 `pinch down gap≈41 mm` 的边缘触发；后续可在 JNI `PinchStateMachine` 侧调阈值/中值窗。
- 启动器与 Wolvic 的流畅度差异：启动器是单 quad + 1280×720 纹理的轻量 OpenXR 应用；Wolvic 是完整浏览器（GeckoView + 网页渲染 + WebXR），负载和合成层数都高得多，指针 15 Hz 更新在两者相同，但应用自身帧率决定了观感。

## 5. 后续候选

1. 用新拖动日志验证虚拟 trackpad 在绑定 `trackpad`/`thumbstick` 的应用（Wolvic 华为配置）中的滚动效果，必要时继续调灵敏度或改为位移增量映射。
2. 统计误触率（每类手势真/假阳性），定稿开关与自定义映射。
3. Tier 3 掌面/手腕小菜单（Menu、音量、Home 扩展项）。
