# L1 WP1：Monado_CV10 构建门禁（2026-12-17 05:30）

> 对应 `docs/report-bare-hand-cf20-2026-12-16.md` §4 WP1：把 `RayforLoy/Monado_CV10` 在本机（macOS x86_64）从源码构建出可安装的预览包。
> **结论：构建门禁 ✅ 通过** —— `v0.1.4-rc.14` arm64-v8a Preview Debug APK 已产出（28,693,822 B，SHA-256 `1415b683…33d1`），包名 `org.cv10.monado.out_of_process.launcher_preview`（可与官方 Monado CV10 并存）、debug 签名、单 ABI、16 KiB 页对齐（LOAD align 0x4000）。**装机 + 启动 3D 启动器 / `hello_xr` 的实机门禁待设备重新连接后补做**（构建时 adb 无设备）。

---

## 1. 产物

| 项 | 值 |
|---|---|
| 仓库 / 版本 | `~/hvrg/Monado_CV10`（`RayforLoy/Monado_CV10` main，`git describe` = `v0.1.4-rc.14-0-g2a4d767`） |
| 构建命令 | `./gradlew --console=plain --max-workers=6 "-Pcv10Abi=arm64-v8a" "-Pcv10LauncherPreview=true" :src:xrt:targets:openxr_android:assembleOutOfProcessDebug` |
| 原始输出 | `src/xrt/targets/openxr_android/build/outputs/apk/outOfProcess/debug/openxr_android-outOfProcess-debug.apk` |
| 归档副本 | `~/hvrg/Monado_CV10/build/cv10-apks/Monado-CV10-0.1.4-rc.14-preview-arm64-debug.apk`（+ `SHA256SUMS.txt`） |
| 大小 / SHA-256 | 28,693,822 B / `1415b683888d5f175baa6f719d2ff36db780a3e5a6d1dfaec92731bcd64e33d1` |
| 包名 / 版本 | `org.cv10.monado.out_of_process.launcher_preview` / versionCode 117 / versionName `0.1.4-rc.14`（应用名 `Monado CV10`） |
| SDK | compileSdk 35 / minSdk 26 / targetSdk 31；native-code 仅 `arm64-v8a` |
| 签名 | debug 证书 `CN=Android Debug, O=Android, C=US`，SHA-256 `75532e2b2a9ff0d1af993d0c63bc89103d8b0f6b10c82dfbfacc8fc34e032c03`；APK Signature Scheme v2 校验通过（apksigner） |
| 对齐 | `zipalign -c 4` 通过；全部 6 个 `.so`（`libopenxr_monado.so`、`libmonado-service.so`、`libopenxr_loader.so`、`libcv10-spatial-launcher.so`、`libcv10-kit-slam.so`、`libzxingcpp_android.so`）`PT_LOAD` 对齐 `0x4000`（16 KiB 页兼容） |
| 构建耗时 | 首次（含依赖下载与 422 个 native 目标）约 10 分 33 秒；修正后增量 1 分 24 秒 |

## 2. 本机工具链（已补齐）

| 组件 | 版本 / 位置 | 说明 |
|---|---|---|
| JDK | 17.0.21（`~/hvrg/jdk17/Contents/Home`） | 已有 |
| Android SDK Platform 35 | `~/Library/Android/sdk/platforms/android-35` | 新增：从腾讯镜像 `platform-35_r02.zip`（dl.google.com 在本网络不可达，sdkmanager 拉不到 manifest） |
| Build-Tools 34.0.0 | `~/Library/Android/sdk/build-tools/34.0.0` | 新增：从腾讯镜像 `build-tools_r34-macosx.zip`（zip 内顶层 `android-14/` → 解到 `34.0.0/`） |
| CMake | 3.22.1（`~/Library/Android/sdk/cmake/3.22.1`） | 之前已装 |
| NDK | 26.3.11579264 = r26d（`~/Library/Android/sdk/ndk/android-ndk-r26d`） | 已有；**新建符号链接** `ndk/26.3.11579264 -> android-ndk-r26d`（AGP 按 `ndkVersion` 找同名目录） |
| Eigen | 5.0.0（源码 `~/hvrg/tools/eigen/eigen-5.0.0`，配置产物 `~/hvrg/tools/eigen-build/Eigen3Config.cmake`） | 新增：gitlab tarball + SDK CMake 3.22.1 配置；通过 `local.properties` 的 `eigenCMakeDir` 传入（跳过 Gradle 运行期下载） |
| glslang | 16.7.0 macOS universal（`~/hvrg/tools/glslang/bin/glslangValidator`） | 新增：GitHub release；构建时 `PATH` 前置 |
| Gradle | 8.12（wrapper 自动下载，`~/.gradle/wrapper/dists`） | 新增 |
| Python | 3.13.12（`/Users/dornamwu/.workbuddy-ai/binaries/python/versions/3.13.12/bin/python3`） | 必须 ≥ 3.10：`cmake/openxr_runtime/generate_openxr_runtime_manifest.py` 用了 `str \| None` 类型注解，系统 3.9 会 `TypeError` |

## 3. 仓库/环境改动（仅本机，不改上游逻辑）

1. `~/hvrg/Monado_CV10/local.properties`（新建）：
   ```
   sdk.dir=/Users/dornamwu/Library/Android/sdk
   eigenCMakeDir=/Users/dornamwu/hvrg/tools/eigen-build
   pythonBinary=/Users/dornamwu/.workbuddy-ai/binaries/python/versions/3.13.12/bin/python3
   ```
2. `~/hvrg/Monado_CV10/gradle.properties` 追加 `android.builder.sdkDownload=false`：避免 AGP 轮询 dl.google.com 的 SDK manifest 卡 10 分钟。
3. `~/hvrg/Monado_CV10/src/xrt/targets/openxr_android/build.gradle`：在 `pythonBinary` 分支追加 `cmake.arguments "-DPython3_EXECUTABLE=${project.pythonBinary}"`。原因：`CMakeLists.txt` 用 `find_package(Python3 REQUIRED Interpreter)` 并 `set(PYTHON_EXECUTABLE Python3::Interpreter)`，原脚本只传 `-DPYTHON_EXECUTABLE=`（大写、无 3），CMake 不认，仍选中系统 Python 3.9。
4. `~/.gradle/init.d/aliyun-google-mirror.gradle`（新建）：把 `https://dl.google.com` / `https://maven.google.com` 的 Maven 仓库重定向到 `https://maven.aliyun.com/repository/google`（本网络 dl.google.com 超时；Maven Central / Gradle Plugin Portal / jitpack / gitlab 均直连可用）。
5. `~/Library/Android/sdk/ndk/26.3.11579264 -> android-ndk-r26d` 符号链接（见上）。

> 注：`build-tools/36.0.0` 目录当前为空（此前 sdkmanager 只建了目录）。WP1 用 debug 构建不依赖它；若后续要打 release（`packageOutOfProcessRelease` + `zipalign -P 16` + `apksigner`），需从腾讯镜像补 `build-tools_r36-macosx.zip`。

## 4. 构建过程踩坑记录

| # | 现象 | 原因 | 处理 |
|---|---|---|---|
| 1 | sdkmanager `Failed to find package 'platforms;android-35'` / `IO exception while downloading manifest` | `dl.google.com` 经代理 502/000，不可达 | 改从 `mirrors.cloud.tencent.com/AndroidSDK/` 直接下载 zip 解压到 SDK 目录 |
| 2 | 首次构建 10 分钟后 `NDK not configured ... Preferred NDK version is '26.1.10909125'` | AGP 按 `ndkVersion=26.3.11579264` 查 `sdk/ndk/26.3.11579264`，而本机目录名是 `android-ndk-r26d` | 建版本名符号链接；同时加 `android.builder.sdkDownload=false` 省掉 10 分钟 manifest 轮询 |
| 3 | 422/423 失败：`generate_openxr_runtime_manifest.py` 第 47 行 `libmonado_path: str \| None` → `TypeError: unsupported operand type(s) for \|: 'type' and 'NoneType'` | CMake 选中系统 Python 3.9（不支持 PEP 604 联合类型）；`-DPYTHON_EXECUTABLE` 未生效 | `local.properties` 指向 Python 3.13.12，并在 gradle 追加 `-DPython3_EXECUTABLE` |
| 4 | 首次配置阶段卡在 `Still waiting for package manifests` 约 10 分钟 | AGP 自动 SDK 下载检查 | `android.builder.sdkDownload=false` |

## 5. 门禁状态

| 项 | 状态 |
|---|---|
| 源码构建成功、产出 APK | ✅ 2026-12-17 05:28（`BUILD SUCCESSFUL in 1m 24s`） |
| 包名/签名/单 ABI/16 KiB 对齐校验 | ✅ 见 §1 |
| 装机（`adb install` 或 `su -c pm install`） | ✅ 2026-12-17 11:14（签名不同：先备份并卸载设备上 2026-12-14 官方预览包，再装本机构建，`lastUpdateTime=2026-12-17 11:14:54`） |
| 启动 Monado CV10 Preview → 3D 启动器 + `hello_xr` 出画、头追正常 | ✅ 2026-12-17 11:17–11:21（详见 §5.1） |
| 官方 Monado CV10 对照 | 设备上原官方预览包（`monado-preview-20261214-official.apk`，19,934,456 B，SHA-256 `dd780c9d…30c0`）已备份至 `~/hvrg/backup/`，如需对照可回装 |

### 5.1 实机门禁记录（2026-12-17 11:14–11:21）

- **装机**：设备 `192.168.3.4:5555`（OPPO PGEM10 / Android 16）。`am stopservice` 停手追服务释放相机（`HandTrackingService` 已不在运行）。设备上原有 `org.cv10.monado.out_of_process.launcher_preview` 为 2026-12-14 安装的官方预览包（`versionName=0.1.4-rc.14`，19,934,456 B，与 debug 签名不符 → `INSTALL_FAILED_UPDATE_INCOMPATIBLE`）：先 `pm path` + `adb pull` 备份为 `~/hvrg/backup/monado-preview-20261214-official.apk`（SHA-256 `dd780c9d…30c0`），`su -c pm uninstall` 后 `su -c pm install /data/local/tmp/monado-preview.apk` 成功（28,693,822 B debug 构建，`primaryCpuAbi=arm64-v8a`）。
- **首次启动与授权**：`Cv10HomeActivity` 兼容性检查页显示 DisplayPort 视频输出（HUAWEIAV03）、外显时序 3200×1600@90 Hz、Android API 36 arm64-v8a、Vulkan 1.3 均通过；USB 主机与头显控制 → 点「允许访问眼镜」→ 系统 USB 权限弹窗「允许“Monado CV10”访问 HUAWEI GLASS HID 吗？」点确定 → 设备页显示 `USB · 已授权`；点「选择 Monado CV10」打开 OpenXR Runtime Broker（`org.khronos.openxr.runtime_broker`），勾选 `Monado CV10`（Last updated 2026-12-17）→ 返回设备页显示 `眼镜已就绪`、`当前运行时 · Monado CV10`。
- **`hello_xr`**：应用页点 `Hello XR (OpenGL ES)`（`org.khronos.openxr.hello_xr.opengles/android.app.NativeActivity`，pid 16404）→ 眼镜外显（3200×1800 截图）出现双目立体场景（灰蓝背景 + 蓝色立方体 + 角落彩色小方块），见 `assets/2026-12-17-l1-wp1/glasses-hello-xr.png`；Monado 运行时进程日志 `MonadoCV10: CV10 valid IMU samples=5000/10000/15000/20000… deviceNs=…`（1000 Hz 连续流）、`CV10 wear state=0`，偶发 `monado.renderer_wait_for_present: Compositor probably missed frame by 3.9–5.5ms`（无崩溃/黑屏）。
- **3D 启动器**：应用页点「打开 3D 启动器」（`Cv10SpatialLauncherActivity`，独立进程 `:spatialLauncher`，pid 20904；该 Activity 未导出，也可 `su -c am start -n …/Cv10SpatialLauncherActivity`）→ 眼镜外显出现双目立体应用网格（`CV10 应用` / `全部应用` / `XR 应用` / `发现` 标签，卡片 ALVR、PiliPlus、Thru3D Media Player、Wolvic (Dev)、Hello XR (OpenGL…)），见 `assets/2026-12-17-l1-wp1/glasses-spatial-launcher.png`；日志 `Cv10SpatialLauncher: OpenXR controller render model loaded: 400 triangles`，IMU 仍 1000 Hz 流（`valid IMU samples=5000/10000 deviceNs=…`），`renderer_wait_for_present` 偶发 1.7 ms 级。
- **已知边界**：`Cv10KitActivity`（Huawei 6DoF Kit）里 `Camera2: no unique external 1280×481 Y8 camera.` —— Monado_CV10 的 6DoF locator 走 Camera2 EXTERNAL，本机无 external provider（runbook §9 已记录），故本门禁的「头追正常」= **IMU 3DoF 头追（1000 Hz）**；6DoF SLAM 定位不在 WP1 范围（WP2 起手追管线同样走自研 UVC 直读，不依赖 Camera2）。
- **设备收尾**：门禁完成后停止 Monado preview 应用并重启手追服务（`org.hvrg.handpointer/.HandTrackingService`）以恢复日常手势光标；重新打开 Monado 只需 `am start -n org.cv10.monado.out_of_process.launcher_preview/org.freedesktop.monado.openxr_runtime.Cv10HomeActivity`。

## 6. 复现命令

```bash
export JAVA_HOME=~/hvrg/jdk17/Contents/Home
export ANDROID_HOME=~/Library/Android/sdk
export PATH=~/hvrg/tools/glslang/bin:$PATH
cd ~/hvrg/Monado_CV10
./gradlew --console=plain --max-workers=6 \
  "-Pcv10Abi=arm64-v8a" "-Pcv10LauncherPreview=true" \
  :src:xrt:targets:openxr_android:assembleOutOfProcessDebug
```

装机（设备在线时）：

```bash
adb push ~/hvrg/Monado_CV10/build/cv10-apks/Monado-CV10-0.1.4-rc.14-preview-arm64-debug.apk /data/local/tmp/
adb shell su -c 'pm install -r /data/local/tmp/Monado-CV10-0.1.4-rc.14-preview-arm64-debug.apk'
```

## 7. 下一步（WP2 入口）

- WP1 收尾：设备连接后装机，打开「Monado CV10」→ 授权（相机/USB/悬浮窗等按首页提示）→ 打开 3D 启动器与 `hello_xr`，确认出画 + 头追；随后进入 **WP2：把手势管线（UVC 读线程 + JNI + `hvr_mediapipe_hand_backend.so` + HID 标定 + 自检）接进 Monado 进程**，参考 `Cv10KitTrackingService` 的服务/JNI 框架，先输出连续 aim pose（门禁：手在画面内连续输出 aim pose，暂不接按钮）。
