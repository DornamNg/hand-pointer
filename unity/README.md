# Unity 接入（10 分钟）

三个脚本，不需要包、不需要插件、不需要任何场景资源：

| 文件 | 作用 |
| --- | --- |
| `PointerReceiver.cs` | 收 UDP、转 Unity 轴、出射线与按压事件 |
| `PointerDebugDraw.cs` | 把射线和命中点画出来，出问题一眼能看见（VR 射线用） |
| `PointerTargetTest.cs` | 画一面点阵靶，每次捏合报出**落点误差多少厘米** |
| `HandCursor2D.cs` | **正式 2D 光标**：B 映射（手在画面里的位置 → 屏幕坐标），捏合锁存、灵敏度滑条、点击反馈 |
| `HandSkeletonDraw.cs` | 把 21 个手部关键点画成白色骨架（与 2D 光标同一套投影） |

前两个是产品件，第三个是验收工具——**先跑它拿到一个数，再谈手感**。

## 1. 线路怎么走

```
手机（probe，UDP 发送） --Wi-Fi-->  PC（Unity，UDP 接收 47811）
```

probe 侧要指到 **PC 的地址**，不是 Mac 的：

```bash
./hand-pointer-probe backend-smoke hand_landmarker.task calibration.bin 300 /dev/video2 \
  --udp=<PC_IP>:47811
```

如果 Unity 跑在手机上（Android 版），地址写 `127.0.0.1`，因为同一个设备。

## 2. 场景里放什么

```
XR Rig / Camera
 └─ LeftEye            ← 代表左目相机的 Transform（位置 + 朝向）
     └─ Pointer       ← Empty，挂 PointerReceiver + PointerDebugDraw (+ PointerTargetTest)
```

**这个 GameObject 必须是左目相机**，因为接收端给的还是相机局部坐标。
`PointerReceiver.TryGetWorldRay()` 会用这个 Transform 把射线放进场景；
`TryGetRay()` 给的是局部坐标，只在你自己要做别的手算时才用。

`convertToHeadFrame` 的开关要和层级对上，否则整体偏 22.6°：

| 场景里有什么 | `convertToHeadFrame` |
| --- | --- |
| 有左目 Transform（推荐） | **关**（默认） |
| 只有"头"，没有左目 | **开** |

## 3. 先验收，再手感（三层，从便宜到贵）

### 3a. 契约自检——不需要 Unity，不需要眼镜

`tools/pointer_consumer_check.py` 是 `PointerReceiver` + `PointerTargetTest` 的**逐行 Python 复刻**，
用"答案已知"的合成报文检验它自己：

```bash
python3 tools/pointer_consumer_check.py --self-test --cross-check
```

```
packets parsed   200   bad lines 0   dropped 0
presses          25
error cm         min 0.0000   mean 0.0027   max 0.0071
PASS
cross-check vs .cs: 全部一致
```

同时它会读 `PointerReceiver.cs` / `PointerTargetTest.cs` 里的默认值（端口、22.6°、平面距离、
网格尺寸）和本文件对比，**字段被改名或数值漂移会报出来**。

反向验证过——故意把数学改坏，它必须 FAIL：

| 注入的错误 | 结果 |
| --- | --- |
| `--inject-fault mirror-x` | max **48.0 cm** → FAIL |
| `--inject-fault no-y-flip` | max **48.0 cm** → FAIL |
| `--inject-fault double-yaw` | max **158.5 cm** → FAIL |

**这一步能证明的**：报文格式、轴映射、22.6° 该转还是不该转、平面求交、捏合边沿，以上都是对的。
**它证明不了的**：那三个 `.cs` 能不能编译。那个错误在 Unity 里一眼可见，五分钟能改。

### 3b. Unity 内自检——已跑通，一条命令

```bash
python3 tools/unity_3b.py                 # 建场景（若缺）+ 发靶点 + 跑播放模式 + 判
python3 tools/unity_3b.py --shots 60      # 想多攒几发
```

它做四件事：把 `unity/*.cs` 同步进 `unity-project/Assets/Scripts/`（不一致就覆盖，
不然测的是旧代码）→ `-executeMethod ThreeB.Setup` 建最小场景 → 起 `udp_synth.py` →
`-executeMethod ThreeB.Play` 进播放模式，攒够 shot 数后收尾并解析。

**实测输出（2022.3.62f3c1 / Unity Personal / x86_64 Mac，本机回环）：**

```
shots    60
error    mean 0.0000  max 0.0000 cm
nodes    25/25 covered
sequence contiguous (no packets lost)

PASS every press within 0.0000 cm of the node that was sent
```

**这一步证到了**：三个 `.cs` 在 2022.3 下真的能编译；UDP 收包、`HVPP1` 解析、
`InvariantCulture`、轴映射（y 翻转一次）、`convertToHeadFrame` 默认关、平面求交、
捏合边沿 —— 60 发全部落在发送的那颗节点上，误差是**打印精度下的 0**，不是「小」。
25 颗节点全覆盖，序号连续说明一个包都没丢。

**它证不到的**：屏幕上好不好看（`-nographics` 不渲染 `OnGUI`）、真手的语义误差（那是 3c）、
以及 `PointerDebugDraw` 的 `LineRenderer` —— 它只是参与了编译，没有被实例化。

> **坑：`-batchmode` 下进了播放模式，`EditorApplication.update` 就不再被调用。**
> 第一版 `ThreeB.Play` 自己带 45 秒计时器，实测播放模式里积了 134 秒、168 发，
> 计时器和它那句「entered play mode」一次都没出现。所以收尾交给外面的
> `unity_3b.py`：数日志里的 shot 行，够了就 `SIGTERM`。
>
> 另外两条：`-batchmode` 里每条 `Debug.Log` 都附带完整调用栈（日志会显得像异常，
> 其实不是）；Unity 每次冷启动到能跑播放模式要 **1.5–2 分钟**，一轮 `unity_3b.py`
> 约 4 分钟，别以为卡死了。

要在**图形界面**里看准星和 3c 的手感，用这个工程就行（它已经建好、脚本已同步、
场景已存）：

```
Hub → 项目 → 添加 → /Users/dornamwu/hvrg/hand-pointer/unity-project
打开 Assets/Scenes/ThreeB.unity → Play
```

场景里只有一个 `LeftEye` 空物体，挂着 `PointerReceiver` + `PointerTargetTest`
（`planeDistance=1.2`）。要画射线就再挂 `PointerDebugDraw`。

### 3c. 真机误差

> **怎么"指"**：`aim` 的语义是 `手腕 → 食指尖` 的方向，不是"眼睛看哪"。所以要指某个点，
> 就要**让手指朝那个点**（像手里握着一支激光笔），不是把手举在眼前。手举起来、五指张开时
> 指尖朝上，射线就朝上——这是对的，不是 bug。

1. 场景里只放一个 GameObject，挂上三个脚本
2. `planeDistance` 设成 1.2 m（或你之后真正要指的距离）
3. probe 跑起来，戴眼镜，**手指指向某颗点，然后捏一下**
4. 看 `mean` / `max` 和**落点所在的节点编号**：

| 读数（1.2 m） | 含义 |
| --- | --- |
| **< 3 cm** | 管线和你的手一致，可以往下做 |
| 3–8 cm | 能用，但瞄准向量或偏航有偏差 |
| > 8 cm | 偏航加错/漏加，或 x 镜像 |

> **⚠️ 误差数字对"镜像"是瞎的。** 5×5 网格是**对称的**，镜像后射线正好落在另一个节点上，
> 距离仍是 0.0 cm。所以界面上会显示 `last X cm at node (ix,iy)` 并用白圈把**计分用的节点**
> 标出来：**如果你指左上、白圈却在右上，就是 x 镜像**——数字看不出来，位置能看出来。

误差随距离增大是**尺度**问题（标定）；与距离无关是**偏移**问题（坐标系）；
误差是个恒定角度，那就是**偏航**。

## 4. 产品用法

### 2D 光标（CV10 Projector / 投屏场景）

挂 `PointerReceiver` + `HandCursor2D`。光标是 **B 映射**：手的 3D 点（默认食指尖）
投到归一化图像坐标 `(x/z, y/z)`，再按水平视场角映射到屏幕；与射线方向无关。

- **灵敏度**：右上角滑条（或 `[` / `]` 每次 ±0.05×，`R` 复位），范围约 0.47×–**3.0×**
  （对应 `slowestFovDeg=90` 到 `fastestFovDeg=17.5`）。显示为相对 50° 的
  倍率，**越大越快**；底层仍是 `horizontalFovDeg`（越小越快），值存进 `PlayerPrefs`
  的 `hand_pointer.horizontalFovDeg`。
- **头帧转换**（`convertToHeadFrame`，默认开）：左目相机朝用户左偏 22.6°，2D 屏幕在
  **头前方**而不是左目前方；不转的话手放在两目中间会落在左目画面右边缘（`x/z≈0.55`
  超过 50° 的 `tan25°=0.47`，被贴边），要移到左目才回中。打开后按 `leftEyeYawDeg`
  旋转并减去 `halfBaselineM=0.032`（左目 → 两眼中点）。
- **捏合锁存**（`freezeWhilePinched`）：按下瞬间锁住光标位置，松手才恢复，避免捏合
  改变手指几何导致光标漂移。
- **松手缓动**（`releaseBlendSeconds=0.15`）：松手后从锁存位置平滑过渡到实时位置
  （smoothstep），避免「手在捏住时挪了一点，松手光标瞬移」。
- **点击反馈**：点击处扩散方框 + 计数；跟踪丢失时的按压单独计入 `ignored(lost)`，
  不会当作一次有效点击。
- 手移出画面时默认**贴边**（`clampToScreen`，像鼠标一样不消失）；`tracked=false`
  时光标变暗并保留最后位置。

### 射线用法（VR 场景）

```csharp
Vector3 origin, dir;
if (receiver.TryGetWorldRay(out origin, out dir))
{
    if (Physics.Raycast(origin, dir, out RaycastHit hit, 5f))
        MoveCursorTo(hit.point);
}

receiver.Pressed  += () => BeginDrag();   // 注意：在接收线程触发
receiver.Released += () => EndDrag();
```

事件在后台线程触发。要碰场景对象就自己转到主线程：

```csharp
receiver.Pressed += () => mainThreadQueue.Enqueue(BeginDrag);
```

## 5. 先看这三个数，再看手感

1. **`DroppedPackets` 是否一直是 0** —— 涨了就说明 Wi-Fi 丢包，手感会抖
2. **`tracked` 在区里是否稳定为 true** —— 和盲测的 `both_rate` 是同一件事
3. **射线指向是否符合直觉** —— 不对先看第 2 节的 Transform，不要先怀疑管线

## 6. 已知的坑

| 现象 | 原因 |
| --- | --- |
| 射线从场景原点射出、朝向像摄像机自身的轴 | 用了 `TryGetRay`（局部）喂给世界空间 API。用 `TryGetWorldRay` |
| 指针整体偏 22.6° | `convertToHeadFrame` 和层级对不上（见第 2 节表） |
| 上下颠倒 | 在旋转前后各翻了一次 y（`unity = (x,-y,z)` 只翻一次） |
| 数字解析出 NaN / 偏移 | `float.Parse` 没带 `InvariantCulture`，中文区域会把 `.` 当错 |
| 手放下后指针"粘"在原地 | 这是设计：丢跟踪时 probe 只发 seq/flags，不发旧 aim。滑行时长由你决定 |
| 按压没反应 | `Pressed` 是边沿事件，只在前一帧不发、当前帧发的那个包上触发一次 |
| 捏合要很用力才触发 | 门限是 `0.48 × 掌长`，约 43 mm。捏到指尖相碰（实测 11–19 mm）就稳稳触发；只"靠近"不够 |
| `-nographics` 跑完界面一片空白 | 批处理不渲染 `OnGUI`，`PointerTargetTest` 的报告只在编辑器图形界面/打包后可见；数字请从日志的 `[pointer] shot` 行取 |
| `unity-project/` 里的 `.cs` 和 `unity/` 不一样 | `unity/` 是源，工程里是副本。手动改副本会在下一次 `unity_3b.py` 被覆盖——改源 |
| 加载了旧场景，改了默认值却不生效 | 场景是序列化的：`planeDistance` 等字段存的是**当时**的值。改完跑 `unity_3b.py --setup` 重建 |

## 7. 没有 Unity 也能先看

`tools/aim_view.py` 是终端准星，`tools/udp_listen.py` 是原始报文打印。
判断"是管线的问题还是 Unity 场景的问题"，用它们比开 Unity 快得多。
