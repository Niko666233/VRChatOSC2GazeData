# VRChatOSC2GazeData

把**第三方眼动追踪外设**的 OSC 数据，转换成 **OpenXR / SteamVR(OpenVR) 眼追数据**的桥接工具。
（工具名、OpenXR 层名 `XR_APILAYER_OSC2Gaze`、共享内存名沿用 OSC2Gaze；仓库名为 VRChatOSC2GazeData。）

市面上大多数眼追外设（EyeTrackVR、Cymple、Project Babble 一类）只会把注视角度用
**VRChat 格式的 OSC** 发出去，于是只有 VRChat 能用；其它走 OpenXR
`XR_EXT_eye_gaze_interaction` / `XR_HTC_facial_tracking` 或 SteamVR(OpenVR) 眼追通道的应用
（OpenXR 游戏与工具、注视点渲染工具、评测软件……）都读不到。

本工具补上这一段：**OSC 进，OpenXR / OpenVR 出**，同时把原始 OSC 原封不动转发给
VRChat，两边互不影响。眼追之外，设备发来的**面部表情参数**（下颌/嘴/舌/眼睑）也会被
换算成 `XR_HTC_facial_tracking` 的 51 个 blend shape 权重交给 OpenXR 应用。

> **VRChat 的电脑版没有 OpenXR 模式**：桌面端走 SteamVR(OpenVR) 或 Oculus PC 运行时。
> 所以 VRChat 吃的是「原样转发」过去的那份 VRChat 格式 OSC（以及 SteamVR 眼追那条路），
> OpenXR 层是给**其它** OpenXR 应用（OpenXR 游戏、OpenXR-Eye-Tester、Quad-Views 这类注视点渲染层……）用的。

> **English** — OSC2Gaze reads the VRChat-flavoured OSC that third-party eye/face trackers
> (Cymple, EyeTrackVR, Project Babble, …) emit, and republishes it as OpenXR eye gaze
> (`XR_EXT_eye_gaze_interaction`), HTC facial tracking (`XR_HTC_facial_tracking`) and a
> SteamVR/OpenVR eye-tracking channel — while forwarding the original OSC bytes verbatim to
> VRChat. Python bridge + tkinter GUI (中文 / English), a built-in tracker simulator, and
> hardware-free self-tests. Note: VRChat on PC has **no OpenXR mode** (it runs on
> SteamVR/OpenVR or the Oculus PC runtime), so VRChat itself uses the forwarded OSC /
> SteamVR path — the OpenXR layer is for other OpenXR applications.
>
> 界面中英双语：右下角下拉框随时切换，或 `python bridge/run.py --lang en`。

```
        ┌──────────────┐   OSC 9003    ┌───────────────────┐   原样转发 9000   ┌─────────┐
        │ EyeTrackVR   │──────────────▶│                   │──────────────────▶│ VRChat  │
        │ Cymple       │               │     OSC2Gaze      │                   └─────────┘
        │ 其他外设     │               │   （本工具 GUI）  │   共享内存 256B    ┌──────────────────┐
        └──────────────┘               │                   │──────────────────▶│ OpenXR API 层   │──▶ 任意 OpenXR 应用
                                       │                   │                   ├──────────────────┤
                                       └───────────────────┘                   │ SteamVR 驱动 shim│──▶ 任意 OpenVR 应用
                                                                               └──────────────────┘
```

## 目录结构

```
VRChatOSC2GazeData/
├─ bridge/                  Python 桥接 + 图形界面（主程序）
│  ├─ 启动.bat              双击启动
│  ├─ run.py               界面 / --headless / --selftest
│  ├─ config.json          生成的配置
│  └─ osc2gaze/            osc 编解码 / 地址映射 / 滤波 / 共享内存 / 模拟器 / GUI
├─ openxr_layer/           C++ OpenXR API 层：补 XR_EXT_eye_gaze_interaction + XR_HTC_facial_tracking
├─ steamvr_driver/         C++ SteamVR 驱动 shim：把眼追塞进 OpenVR 输入系统
├─ shared/osc2gaze_shm.h   眼追共享内存契约（Python 写入端 + 两个 C++ 读取端共用）
├─ shared/osc2gaze_face.h  面部表情共享内存契约（51 个 HTC 权重）
├─ tools/                  osc_probe.py（OSC 探针）、shm_watch.py（共享内存监视）
├─ tests/                  自测（无需硬件）
└─ third_party/            OpenVR / OpenXR 头文件（构建 C++ 组件用）
```

## 快速开始

### 0. 环境

* Windows 10/11 x64
* Python 3.10+（`py` 或 `python` 在 PATH 里）
* 想用 OpenXR 输出：任意 OpenXR 运行时（SteamVR / Oculus / WMR 都行）
* 想用 SteamVR 输出：SteamVR **2.12.14 或更新**

### 1. 启动桥接

双击 `bridge/启动.bat`（或 `python bridge/run.py`）。默认：

| 项 | 默认值 |
| --- | --- |
| 监听 | `0.0.0.0:9003` |
| 转发 | 开 → `127.0.0.1:9000`（VRChat 默认端口） |
| 共享内存 | 眼追 `Local\OSC2GazeShm_v1`，面部 `Local\OSC2GazeFace_v1` |
| 输出频率 | 90 Hz |

点「启动桥接」后状态栏会显示 `桥接：运行中`。

### 2. 把外设的 OSC 目标指过来

在你的外设软件里把 OSC 目标从 `127.0.0.1:9000` 改成 **本机 IP:9003**。
（VRChat 那头不用动，由本工具原样转发。若你的 VRChat 已改成 9001，就把页签 1 的转发端口也改成 9001。）

### 3. 让应用看到眼追

两条输出互相独立，按你的应用选一条或都装：

* **OpenXR 应用**：运行 `openxr_layer/register_layer.bat`（写 HKLM 64+32 位两份并排到层链最后，弹 UAC），
  之后启动 OpenXR 应用即可。SteamVR 里「设置 → 开发者 → API 层」能看到
  `OSC2Gaze Eye Tracking`。
* **SteamVR / OpenVR 应用**：先完全关掉 SteamVR，再运行
  `steamvr_driver/register_driver.bat`，然后启动 SteamVR。驱动会在
  `%LOCALAPPDATA%\OSC2Gaze\steamvr_driver.log` 里打日志。

> 只想用其中一条时，另一条不注册就行；两者同时启用也不会打架（OpenXR 层的数据优先）。
>
> VRChat 电脑版没有 OpenXR 模式，不会经过 OpenXR 层：给 VRChat 的眼追走 SteamVR 驱动（或直接让它吃转发过去的 OSC / 原生面捕）。OpenXR 层只对其它 OpenXR 应用生效。

## 没有硬件时怎么验证

**这就是本项目自带模拟器的原因。**页签 3「模拟器」→ 点「开始模拟」，它就以 VRChat
官方格式向桥接端口发数据（正弦扫视 + 周期性眨眼，另有 `circle` / `saccade` / `manual`
三种模式，`manual` 模式用滑块手动控制俯仰、偏航、闭眼）。

验证数据真的到位：

```bash
python tools/shm_watch.py             # 直接读共享内存，看 seq/角度/四元数/valid 位
python tools/osc_probe.py --port 9000 # 假装成 VRChat，看转发有没有到达
python tests/test_core.py             # 75 项自测（编解码/数学/映射/面部权重/共享内存/端到端）
```

`shm_watch.py` 里 `valid` 位含义：`C` 中心、`L` 左眼、`R` 右眼、`O` 眼睑、`S` 模拟数据。

## 支持的 OSC 地址

VRChat 官方文档里的全部眼追地址，开箱即用（外设发的通常就是其中一两个）：

| 地址 | 参数 |
| --- | --- |
| `/tracking/eye/LeftRightPitchYaw` | 左pitch, 左yaw, 右pitch, 右yaw（度） |
| `/tracking/eye/CenterPitchYaw` | pitch, yaw |
| `/tracking/eye/CenterPitchYawDist` | pitch, yaw, 距离 |
| `/tracking/eye/CenterVec` | x, y, z（Unity 轴向，归一化） |
| `/tracking/eye/CenterVecFull` | x, y, z（长度 = 距离） |
| `/tracking/eye/LeftRightVec` | 6 个 float |
| `/tracking/eye/EyesClosedAmount` | 0..1 |

角度约定与 VRChat 一致：**pitch 正 = 向下，yaw 正 = 向右**（内部会转成 OpenXR 的
`+X 右 / +Y 上 / -Z 前` 右手系）。

**VRChat 头像参数（Cymple 等设备用这套，-1..1）已内置，开箱即用**：

| 地址（v1 与 `/v2/` 两种前缀都认） | 含义 |
| --- | --- |
| `/avatar/parameters/EyesX`、`/avatar/parameters/v2/EyeX` | 中心偏航（+1 = 右） |
| `/avatar/parameters/EyesY`、`/avatar/parameters/v2/EyeY` | 中心俯仰（+1 = 上） |
| `LeftEyeX` / `LeftEyeY`（v2 为 `EyeLeftX` / `EyeLeftY`） | 左眼 |
| `RightEyeX` / `RightEyeY`（v2 为 `EyeRightX` / `EyeRightY`） | 右眼 |

±1 默认按 **30°** 换算；只有单眼数据时会自动取平均当中心。想改幅度就在
`mapping.custom` 里给对应地址加 `{"kind": "center_yaw", "max_deg": 40}` 覆盖。

**眼睑开合也已内置**（进 OpenVR 的 `flEyeOpenness`，同时参与 HTC 的 blink/wide 权重）：

| 地址 | 说明 |
| --- | --- |
| `v2/EyeLid`、`v2/EyeLidLeft`、`v2/EyeLidRight` | 0.75 = 中立睁眼，0 = 闭，1 = 瞪大 |
| `v2/EyeOpen*`、`v2/EyeClosed*` | 0..1 的睁/闭量 |
| `LeftEyeLid`、`RightEyeLid`、`CombinedEyeLid` | v1 直白版，1 = 睁 |
| `LeftEyeLidExpanded*`、`RightEyeLidExpanded*`、`EyeLidExpanded*` | v1 展开值，0.75 = 中立 |

**面部表情**（`/avatar/parameters/v2/...` 与 v1 同名地址）会被换算成 `XR_HTC_facial_tracking`
的 51 个权重：下颌（`JawOpen/JawLeft/JawRight/JawX/JawForward`）、嘴型（`MouthSmile*`、
`MouthFrown*`、`LipPucker`、`LipFunnel`、`CheekPuff*`、`CheekSuck*`、`MouthUpperUp*`、
`MouthLowerDown*` ……）、舌头（`TongueOut/X/Y/Left/Right/Up/Down/Roll`）、眼周
（`EyeSquint*`、`EyeWide*`）。眼球的四项上下左右则由注视角度直接算，不需要单独参数。

同一个 `/avatar/parameters/` 命名空间里其它量（VRCFT 的派生态、`*Toggle`、`*Active` 标志）
本工具不消费，但会**原样转发**给 VRChat，日志里不再当成「未识别地址」刷屏。

**VRChat 原生面捕（`/tracking/face/v1`）也认了**：模型勾了 Face Tracking 且开「Use All
Tracking Keys」时，Cymple 这类设备会改成只发这一条地址，里面是一个 **102 字节 blob**
（每字节对一个 Unified Expressions 跟踪键，`byte/255 = 0..1`，键序见
[VRChat 文档](https://creators.vrchat.com/avatars/face-tracking/osc/)）。本工具按该表解码：

* 眼球四项（`EyeLookIn/Out/Up/Down*`）→ 逐眼注视角度（×`max_deg`，默认 30°）
* `EyeClosedLeft/Right` → 逐眼眼睑开合 → OpenVR 的 `flEyeOpenness` 与 HTC blink/wide
* 其余 90 多个键 → 面部表情，再合成 `MouthSmile*`、`LipPucker`、`LipFunnel` 这类
  「派生键」（原生格式只给原子键），最后映射成 51 个 HTC 权重

这条地址同样**原样转发**给 VRChat，所以 VRChat 那头一点不受影响。

地址或参数顺序不标准的设备，在 `config.json` 里加自定义映射：

```json
"mapping": {
  "custom": [
    { "address": "/my/device/gaze", "kind": "center_pitch_yaw",
      "indices": [1, 0], "scale": 1.0, "invert_pitch": false, "invert_yaw": true }
  ]
}
```

`kind` 可取 `left_right_pitch_yaw` / `center_pitch_yaw` / `center_pitch_yaw_dist` /
`center_vec` / `center_vec_full` / `left_right_vec` / `center_normalized_xy` /
`eyes_closed` / `eyes_open`；
`indices` 是该种类按顺序取的参数下标，`scale` 缩放，`invert_*` 单独取反，
`center_normalized_xy` 还可以给 `max_deg`（默认 30，表示 ±1 对应多少度）。

设备地址不标准时，桥接会在「日志」页打印
`未识别的 OSC 地址：/xxx [参数...]`，照抄进 `mapping.custom` 即可。
例：某设备发 `/eye/gaze` 两个归一化 float（右正/上正）：

```json
{ "address": "/eye/gaze", "kind": "center_normalized_xy", "max_deg": 30 }
```

## 配置项（`bridge/config.json`）

| 分组 | 键 | 说明 |
| --- | --- | --- |
| `input` | `host` / `port` | 监听地址与端口 |
| `forward` | `enabled` / `host` / `port` | 原始字节透传目标 |
| `output` | `hz` | 写共享内存的频率 |
| | `timeout_ms` | 多久没收到 OSC 就判定失效（应用会回退到无眼追） |
| | `enabled` / `openness` | 总开关 / 是否输出眼睑开合 |
| `filter` | `mode` | `oneeuro`（默认）/ `ema` / `none` |
| | `alpha` / `min_cutoff` / `beta` | 对应参数 |
| `transform` | `gain` | 角度增益 |
| | `max_deg` | 输出角度上限（防外设抽风把视线甩飞） |
| | `pitch_offset` / `yaw_offset` | 零点（度）：把设备的中立位偏移吃掉，可点界面「以当前姿态为零点」自动填 |
| | `invert_pitch` / `invert_yaw` / `swap_eyes` | 校准用 |
| `mapping` | `custom` | 自定义 OSC 映射表 |
| `simulator` | 各项 | 模拟器参数 |
| `ui` | `autostart` | 启动即自动开桥接 |

## 排错

| 现象 | 检查 |
| --- | --- |
| 状态栏 `○ 无数据` | 外设 OSC 目标是不是指向本机 9003？用 `tools/osc_probe.py --port 9003` 旁听 |
| VRChat 头像不动 | 转发是否开启？目标端口是否等于 VRChat 的 in_port |
| OpenXR 应用没反应 | `openxr_layer/register_layer.bat` 跑过没有（界面状态应显示「已注册 HKLM · 第 1 位」）？SteamVR 设置里 API 层是否启用？看 `%LOCALAPPDATA%\OSC2Gaze\openxr_layer.log` |
| OpenXR 层已加载但应用拿不到数据 | 日志里只有 `GIPA: handed out xrCreateActionSpace` 却没有后续的 `xrCreateActionSpace:` 调用 = 被**更上层**的 API 层截走了，见下一节 |
| SteamVR 里没数据 | 看 `%LOCALAPPDATA%\OSC2Gaze\steamvr_driver.log` 与 `%LOCALAPPDATA%\openvr\vrserver.txt` 里搜 `OSC2Gaze` |
| 两个眼追来源打架 | 只保留一个提供眼追的层/驱动（SteamVR 同一时间只该有一个） |

## 层顺序：为什么必须写 HKLM 且排在最后（重要）

Windows 上 Khronos loader 的规则（实测 + loader 源码）：

1. 先枚举 `HKLM\Software\Khronos\OpenXR\1\ApiLayers\Implicit`，再枚举 `HKCU\...`；
   但**进程以管理员身份运行时（高完整性）只读 HKLM**，HKCU 里的层对它等于不存在。
   32 位进程看到的是 `HKLM\Software\WOW6432Node\Khronos\OpenXR\1\ApiLayers\Implicit`
   （WOW6432Node 视图），所以 64 位和 32 位各注册一份清单：`openxr_layer.json` 指向
   `bin\OSC2GazeLayer.dll`，`openxr_layer_x86.json` 指向 `bin\win32\OSC2GazeLayer.dll`
   （同一份源码编译出的 x86 DLL，PE 架构不可能塞进同一个文件）。
2. 同一个键里的枚举顺序 = **注册表值的写入顺序**，不是字母序。先枚举到的层在层链最上面，
   离应用最近（loader 倒序串起层链，第一个变成 topmost）。
3. 本层提供 `XR_EXT_eye_gaze_interaction` 与 `XR_HTC_facial_tracking`。**消费眼追数据的层
   （Quad-Views-Foveated、OpenXR-Toolkit、StreamMirror 等）必须排在我们上面**：
   它们在上层调用 `xrGetSystemProperties` / `xrCreateActionSpace` / `xrLocateSpace`，
   loader 顺着层链往下转发到本层，它们才看得到我们注入的 `supportsEyeGazeInteraction`、
   扩展和注视姿态。管理器把本层排到第一位时会直接报：
   `XR_APILAYER_MBUCCHIA_quad_views_foveated ... must be above XR_APILAYER_OSC2Gaze ...
   because it provides XR_EXT_eye_gaze_interaction`。所以本层应当排**最后一位**
   （最靠近运行时），而不是最前面。

因此本层要**写进 HKLM 的 64 位与 32 位两个视图**并且**排在最后**。`register_layer.bat`
（或界面上的「注册 API 层（置底）」按钮）做这些事：

1. 把两份清单和两个架构的 DLL 复制到 `C:\Program Files\OSC2Gaze\openxr_layer\` 再注册那个路径——
   DLL 放在用户目录时，沙盒化的 MS Store 应用（如 OpenXR Tools for Windows Mixed Reality）
   可能加载不到，API 层管理器也会警告 “outside of Program Files”。**重新编译 DLL 后要再点一次
   注册**才会更新 Program Files 里的副本。
2. 保留其它层原顺序，把自己的值删掉重加为**最后一个**（64 位键与 WOW6432Node 键各做一次），
   并清掉两个配置单元里旧的 OSC2Gaze 条目（旧路径、HKCU 残留），免得同一层被加载两次。脚本会弹 UAC。

```powershell
powershell -ExecutionPolicy Bypass -File openxr_layer\layer_registry.ps1 -Action list
powershell -ExecutionPolicy Bypass -File openxr_layer\layer_registry.ps1 -Action register
powershell -ExecutionPolicy Bypass -File openxr_layer\layer_registry.ps1 -Action unregister
```

界面「安装 / 连接状态」会显示层的位置：`已注册 HKLM 64+32 位 · 层链最后一位（64:7 32:2）`
是理想状态；显示 `只有 64 位已注册` 说明 32 位应用拿不到眼追；显示 `已注册但不在最后`
说明有别的层排在了我们下面（点「注册 API 层（置底）」即可）；显示 `只在 HKCU` 说明
管理员运行的应用读不到本层。

诊断（`openxr_layer.log`）：出现 `GIPA: handed out xrCreateActionSpace` 却没有后续
`xrCreateActionSpace:` 行 = 指针给出去但调用没回来，被更上层的层截走了；连
`GIPA: handed out ...` 都没有 = 上层没把我们的 GIPA 传给应用。

> 维护者注（踩过的坑）：层转发 `xrCreateApiLayerInstance` 给下一层时，必须把
> `apiLayerInfo->nextInfo` 前进一格（`nextLayerInfo.nextInfo = apiLayerInfo->nextInfo->next`）。
> 原样转发的话，只有本层排在**最后**（下一跳是 loader 终结器、忽略该参数）时才碰巧正常；
> 一旦排到中间或最上面，下一层拿到的是指向它自己的条目，会返回
> `XR_ERROR_INITIALIZATION_FAILED (-6)`，表现为 **64 位 OpenXR 应用起不来运行时**。

临时规避（不推荐长期用）：

```bat
openxr_layer\tools\列出其它API层.bat                  rem 备份后看都有谁、是否启用
openxr_layer\tools\停用其它API层(管理员).bat          rem 把 HKLM 层全设成禁用
openxr_layer\tools\恢复其它API层(管理员).bat          rem 从 tools\other_layers_backup.reg 还原
```

## 已知限制（诚实说明）

* **OpenXR 层的注视姿态会与头部姿态合成**：层自己创建一个 VIEW 参考空间，把共享内存里的
  头显本地注视换算到应用请求的 base space，所以转头时注视点会跟着头走（LOCAL / STAGE 都可）。
  只有运行时暂时无法定位该 base space（例如会话还没跑起来）时，才退回头显本地姿态。
* **OpenXR 侧的表情走 `XR_HTC_facial_tracking`**：层把共享内存里的 51 个权重（14 眼 + 37 嘴）
  当成 HTC 面部追踪交出去，并声明 `supportEyeFacialTracking` / `supportLipFacialTracking`
  都支持。因此能读这个扩展的应用（支持 VIVE 面捕的 Unity/UE 应用、支持 `XR_HTC_facial_tracking` 的
  OpenXR 应用）在 OpenXR 下也能拿到表情（VRChat 电脑版没有 OpenXR 模式，不在此列）。**但如果你的机器上装了真正的 HTC 面捕层，两者会抢同一个扩展**，
  只能留一个。
* **权重是按 VRCFT 参数近似换算的**，不是 HTC 原厂标定：睁闭眼用 0.75 中立点线性映射
  （`blink = (0.75 − lid)/0.75`、`wide = (lid − 0.75)/0.25`），舌头斜向用矢量长度近似，
  其余一对一。看到某个表情幅度偏小/偏大，改 `bridge/osc2gaze/facial.py` 的系数即可。
* **`XrFacialExpressionsHTC::sampleTime` 填 0**：运行时的时间域（`XrTime`）对 API 层不可见，
  应用侧的帧时间戳比瞎猜一个值安全。
* **SteamVR/OpenVR 没有面部通道**：OpenVR 侧只有眼睑开合（`VREyeTrackingData_t::flEyeOpenness`），
  表情只走 OpenXR 层。
* **SteamVR 侧是驱动 shim**：它必须包裹一个真实存在的 HMD 驱动才能拿到 property
  container，因此没有头显时它不工作（这不是 bug，是 OpenVR 的接口设计）。
* 一个 HMD 只能有一个眼追数据源；与厂商自带眼追同时启用会互相覆盖
  （本机已装有 PSVR2 官方插件与 Virtual Desktop 驱动 —— 用哪边就只开哪边）。
* 只支持 Windows；`Local\` 命名共享内存要求两端处于同一登录会话。
* 原生面捕 blob 若长度不是 102 字节（个别固件会短几个尾键），按实际长度解码并在日志里
  提醒一次——VRChat 本身会直接丢弃这种包。
* 滤波会引入延迟（One Euro 默认约 20–40 ms）；追求最低延迟就把 `filter.mode` 设成 `none`。

## 构建 C++ 组件

需要 MSVC（Visual Studio 2019/2022/2026 的 Build Tools 即可）+ Windows SDK：

```bat
cd openxr_layer    && build.bat      && 产出 bin\OSC2GazeLayer.dll
cd steamvr_driver  && build.bat      && 产出 bin\win64\driver_osc2gaze.dll
```

头文件来自 `third_party/`（OpenVR SDK、Khronos OpenXR-SDK，均为各自许可证）。

## 许可证与致谢

本项目以 **MIT** 许可发布。

设计参考了以下开源实现，接口与流程上的关键结论来自它们（均为 MIT）：

* mbucchia 的 [Pimax-EyeTracker-SteamVR](https://github.com/mbucchia/Pimax-EyeTracker-SteamVR)
  —— SteamVR 驱动 shim 与 `IVRServerDriverInput` 眼追组件的用法。
* mbucchia 的 [_ARCHIVE_OpenXR-Eye-Trackers](https://github.com/mbucchia/_ARCHIVE_OpenXR-Eye-Trackers)
  —— 用 API 层给运行时补 `XR_EXT_eye_gaze_interaction` 的整体思路。
* DragonDreams 的 [openxr_oscclient](https://github.com/LordOfDragons/openxr_oscclient)
  —— API 层协商、扩展列表过滤、动作空间覆写的具体做法；`XR_HTC_facial_tracking`
  的本地实现与 VRCFT 参数到 HTC 权重的映射表也以它的 `olotFacialTracker.cpp` 为起点。
* Aqamoe 的 [FaceGaze-Bridge](https://github.com/Aqamoe/FaceGaze-Bridge)
  —— 多路输出与 OSC 兼容层的产品化参考。

Valve 的 OpenVR SDK、Khronos 的 OpenXR-SDK 依各自许可证随附头文件。
