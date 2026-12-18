# CV10 / 6DoF 套件硬件信息汇总（2026-12-17）

> 来源：USB 描述符与 UVC 控件实测（Android 端 sysfs + `uvc-ctrls` + `hand-pointer-probe`）、
> 眼镜 HID locator 标定（`dataset/calibration/calibration.bin`）、Monado_CV10 源码与实测日志、
> `华为VR+Glass拆机报告.ppt`（37 页）、`flash.bin`（2 MB，SHA-256 `7f675a5b…faed`）、
> `HuaweiVRUpdater_10.0.0.312`（眼镜官方固件升级工具，2021-11 构建）。
> 未实证的推断均单独标注。

## 1. 6DoF 视觉模组（相机 + 定位器）

| 项目 | 实测/资料 | 证据 |
|---|---|---|
| USB 设备 | VID `12d1` / PID `3a09` / bcdDevice `0x0102` | `/sys/bus/usb/devices/1-1.3/*`（眼镜内部 hub `1-1` 下 `1-1.3`） |
| 字符串 | iManufacturer=`Omnivision Technologies, Inc.`；iProduct=`6DoF Gaming Kit Par-CG012`；iSerial=`OV0001` | USB 描述符 |
| 接口 | `:1.0` UVC VideoControl（EP 0x86 interrupt IN 64 B）；`:1.1` UVC VideoStreaming（仅 alt 0，1 个 bulk IN 0x81，512 B）；`:1.2` HID（EP 0x89 interrupt IN 128 B，OUT 走 control `SET_REPORT`） | USB 描述符、runbook §9.35 |
| 图像规格 | 每目 640×480，UVC 帧 640×481 YUY2（615,680 B；第 481 行是 1280 B 元数据行：deviceNs +0、frameNumber +0x12、exposureUs +0x16、frameMarker +0x1c）；黑白、全局快门 | UVC 描述符 + 帧解析 |
| 帧率 | 总交付 45 fps（`dwFrameInterval=222222 µs`，`GET_DEF`）；刚上电 `GET_CUR=333333`（30 fps）不出流（BUG-06） | UVC probe + usbmon |
| 亮/暗帧 | 1 亮 : 2 暗（亮 15 Hz / 暗 30 Hz），亮帧周期 66.7 ms；亮帧后首个暗帧晚约 43 ms（曝光+读出占两槽） | capture 统计 |
| 曝光 | 固件自动曝光（AE）。`Auto Exposure current=0 (AUTO)`，menu 只接受 0/2，手动(1) 被拒 EINVAL；`Exposure Time, Absolute current=50`（≈10 ms，单位约 200 µs）`flags=0x10` INACTIVE，AUTO 下写 EPERM；仅 6 个标准控件，无 XU | `uvc-ctrls`（2026-12-11、2026-12-17） |
| 当前曝光实测 | 2026-12-17 10:20 停服务 `capture 30`：亮帧 **10083 µs**、暗帧 **121 µs**、bright 10/30=33.3%；历史亮场景见 21175 µs（AE 离散选档，会话内不跳档，起流 ~0.4 s 收敛） | 实测 |
| 暗帧含义 | 121 µs A-frame（frameMarker 位），用于手柄 IR LED 追踪，被动反光的手全黑（均值 3.2/255） | 回放统计、runbook §3 |
| 传感器料号 | **未在 USB/固件中暴露**。从 640×480 黑白全局快门 45 fps 规格推断最可能为 **OV7251**（1/7.5"、OmniPixel3-GS、VGA 全局快门）——推断，未拆机/未读寄存器实证 | 规格对比 |
| 标定 | 眼镜 HID locator 读 990 B / 22 块 / Android dialect，基线 0.12159867 m；locator 相机标定：640×480，`fps=15.00`，`rolling=1`，`exposureShift=10 ms`，`cameraToImuDelay=-29.71 ms`；IMU 标定在偏移 `0x2a0`（locator）/`0x240`（手柄） | `calibration.bin`、`Cv10KitCalibration.java` |
| 固件可获取性 | 无 DFU/OTA/大容量存储/厂商 bulk 端点；直连 PC 的 `lsusb -v`、`v4l2-ctl --list-formats-ext` 只能读描述符、格式（YUYV 640×481，45 fps）与 6 个标准控件，读不到固件和传感器料号 | USB 描述符分析 |
| 提亮帧率（1亮1暗=22.5 Hz / 2亮1暗=30 Hz） | 主机侧 UVC 改不了；需相机模组自身固件，目前未获取。约束：10 ms 曝光可放进 22.2 ms 帧槽，但 AE 选到 21.2 ms 时不行；总帧率 45 fps 时 USB 2.0 带宽仍 27.7 MB/s；当前推理 p50 33 ms（无手）/42–52 ms（有手），只够 19–30 Hz；减少暗帧会降级原厂手柄 IR 追踪 | 分析 |

## 2. 眼镜本体（拆机报告 + flash.bin）

- **显示**：双 2.1" Fast LCD，单眼 1600×1600（双眼 3200×1600），PPI 1058；**70 Hz（手机模式）/ 90 Hz（电脑模式）**；DP alt 视频（SuperSpeed），音频走 DP 音频通道。
- **光学**：超短焦三段式折叠光路，**FOV 90°**，**IPD 55–71 mm 自适应**，0–700° 单眼独立近视调节。
- **内置传感器**：加速度计、陀螺仪、指南针、接近光（佩戴检测）；**无相机**（双目相机属于外接 6DoF 套件）。
- **IMU（6DoF 定位器/头追）**：**1000 Hz**（陀螺仪 1000 Hz、加速度计 1000 Hz）——标定字段 + Monado_CV10 实测 999.67 / 999.99 Hz（各 3000 样本、0 丢字节）；日志约 1002 Hz、HID 读端约 147 次/s（每次约 7 个样本批量上报）。Monado 手机 IMU fallback 请求 200 Hz，不属于 6DoF 套件。
- **音频**：镜腿 1506 受话器（2.50 mm，双声道，SmartPA），内置麦克风；USB UAC `12d1:1092`（card1 "HUAWEI GLASS CV10"）。
- **结构/工艺（无算法价值）**：铝片散热（0.40 mm）、FPC 屏蔽接地、11 颗螺钉、点胶、粉磨冶金转轴、PC+TPU 双色注塑、磁吸面罩（磁铁 Ø5×0.8 mm）、USB-C 座与盖子、无尘镜片装配等。
- **`flash.bin` 分析（2 MB，2026-12-17）**：
  - 眼镜**主板固件**，不是相机固件：ARM Cortex-M 向量表（SP `0x20004128`，reset `0x0800c959`）+ STM32 DFU bootloader（`STMicroelectronics`、`CV10 DFU MODE`、`HWDFU001`、`Internal Flash /0x08000000/...` 2 MB 布局）+ 应用 `E:\slaves\workspace\CV10_Upgrade\VR_WALLEX\...`。
  - 应用包含：DP2MIPI 显示（BOE/JDI 70/90 Hz）、背光 `hw_backlight0/1_i2c_hdr`、HiFi3 SmartPA 音频（`iMedia Audio 7.0 HiFi3 SmartPA Version 1.5.4`）、IR learn/transmit、IMU `ICM42688`/`LSM6DSR`、温度 `STTS751`、IO 扩展 `pca953x`、VOS RTOS、DFU/MMI 产测。
  - **无任何 camera/UVC/CSI/ISP/exposure/AE/OV7xxx 代码或字符串** → 改它不能改变相机 1亮2暗 调度；且误刷有变砖风险。

### 2.1 `HuaweiVRUpdater_10.0.0.312`（眼镜官方固件升级/恢复工具）分析（2026-12-17）

- **是什么**：.NET WinForms 程序 `WalleXPCUpgrader`（PDB `D:\ParsifalDownload\20211125\arvr_pccastscreen\WalleXPCUpgrader`，仅 Win10 x64），2021-11 构建；自带 ST 官方 `STtube.inf`/`STTub30.sys`（绑定 DFU 设备 `VID_12D1&PID_1093`）、`DfuSeCommandNew.exe` + `STDFU*.dll`、`checkfile.dat`（RSA/SHA256 文件完整性校验）。
- **两个 DFU（均为 ST DfuSe v1，target `app`，写入地址 `0x08020000` = 眼镜主板 STM32 应用区；负载 = 0x400 B 头 + 固件镜像，头含 `VR_WalleX`、版本/板号、长度、64 B 签名）**：
  - `halliday.dfu`（810,371 B，SHA-256 `85579969…e7e8`）：头版本 `10.0.1.357`，镜像 809,038 B（SP `0x2000cbc8`，reset `0x080e268d`）。**与 `flash.bin` 偏移 `0x20000..0xe584e` 逐字节 100% 相同（809,038/809,038）** → 用户手上的 `flash.bin` 就是本机官方固件 10.0.1.357 的整片读出（`0x08000000` 处 128 KB DFU bootloader + 应用）；`flash.bin` 余下 ~1.13 MB 基本为 `0xFF`。
  - `wallex.dfu`（425,836 B，SHA-256 `c9eb16d9…363a`）：头板号 `C00B268`，镜像 424,503 B（SP `0x2000f050`，reset `0x080804ed`）；是另一板型/产品（WalleX）的固件（无 `ICM42688`，有 USB 开关 `FSA9685`），与 CV10AC/Halliday 不同，**不可混刷**。
- **升级/恢复流程**：`HidConnectState.dll` 按 HUAWEI HID VID/PID 找设备并 `HidD_SetFeature` 发命令进 DFU；或走串口 AT（`AT^SWVER` 读版本 → 本机回 `CV10AC10.0.1.357`，匹配 halliday 正则 `^CV10AC\d+\.\d+\.\d+\.\d+$`；wallex 用 `C00B\d+`）→ 设备重枚举为 ST DFU `12d1:1093` → `DfuSeCommandNew.exe -c --de 0 --al 0 -d --fn "<dfu>"` 刷写 → `-c --de 0 -r` 退出 DFU。工具提示升级中断可能导致头盔无法使用。
- **眼镜主板 AT 诊断命令面（halliday 固件 78 条，经 HID/串口）**：`AT^SWVER`、`AT^ENDFU`、`AT^GETDEVINFO`、`AT^GETFLASH`/`AT^FLASH`/`AT^GETRAM`、`AT^LOADHIFIFW`（HiFi3 音频固件）、`AT^GYROSELFTEST`/`AT^GSENSORSELFTEST`、`AT^SET6DOFSTATUS`、`AT^LCDINFO`/`AT^LCDMODE`、`AT^TYPECSTATE`/`AT^USBTEST`/`AT^CABLESWITCHUSB` 等；固件含 `HUAWEI GLASS HID`、`USBD_SERIAL_Init`、`USBD_AUDIO_HID_Init`、`hw_usbhub_init`（内部 USB hub，相机模组挂在其后）、USB PHY `MSC-USB334X`/`ST-STULP101X`。
- **对项目的价值**：
  1. 官方恢复/升级通道：眼镜主板固件损坏时可重刷救砖（需 Win10 x64 + 对应产品 dfu）；本机已是 10.0.1.357（最新），**无需刷**。
  2. 证实 `flash.bin` = 官方 halliday 10.0.1.357 整片读出的应用部分，此前对其来源的推断闭环。
  3. 暴露眼镜主板 AT 诊断命令面（IMU 自检、读 flash、6DoF 状态等），可作为日后排查眼镜侧问题的潜在手段（尚未实机验证这些 AT 命令在 Android/PC 上的可达性）。
  4. **对相机模组无价值**：DFU 只写眼镜主板 STM32 `0x08020000`，镜像中 `camera/UVC/OV7251/exposure` 字符串均为 0；相机 `12d1:3a09` 无 DFU/OTA 端点 → 仍不能改 AE、不能改 1亮2暗 调度、不能读传感器料号。

## 3. 推理与技术栈（同会话实测）

- MediaPipe **v0.10.21** Tasks Vision `HandLandmarker`，`LIVE_STREAM` + `DetectAsync`，GPU delegate（OpenCL，Adreno 740）；模型 `models/hand_landmarker.task`（7,819,105 B，内含 `palmdetector_full_192x192_2021_09_30_v0` + `handskeleton_handflag_handedness_full_2021_10_07_v0`）。
- 左右目各一套 landmarker、两线程并行；左目 CLAHE(2.0, 8×8)、右目 raw（P1-9 自检锁定）；后接 KB4 鱼眼三角化、HandPairer、OneEuro、PinchStateMachine、GestureStabilizer、CursorMapper。
- 单帧推理 live 实测：无手 p50 30.5–32.9 ms / p95 37.8–42.1 ms；有手 p50 42–52 ms / p95 53–73 ms；回放有手 compute p50 52.6 / p95 68.6 ms。15 Hz 帧预算 66.7 ms 中占 50–80%。
