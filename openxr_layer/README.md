# OSC2Gaze OpenXR API 层

把 `bridge/` 写入共享内存的眼追数据，以 **XR_EXT_eye_gaze_interaction** 扩展的形式提供给
任意 OpenXR 应用（VRChat 电脑版没有 OpenXR 模式，不经过本层）；同一份数据的面部部分以 **XR_HTC_facial_tracking** 提供
（14 个眼睛 + 37 个嘴部权重，索引与 `XrEyeExpressionHTC` / `XrLipExpressionHTC` 一致）。

- 层名：`XR_APILAYER_OSC2Gaze`
- 数据源：命名共享内存 `Local\OSC2GazeShm_v1`（眼追，`../shared/osc2gaze_shm.h`）
  与 `Local\OSC2GazeFace_v1`（表情，`../shared/osc2gaze_face.h`）
- 导出：`bin\OSC2GazeLayer.dll`（x64）与 `bin\win32\OSC2GazeLayer.dll`（x86，同一份源码），
  唯一导出符号 `xrNegotiateLoaderApiLayerInterface`
- 清单：`openxr_layer.json`（64 位）与 `openxr_layer_x86.json`（32 位，`library_path` 指向 x86 DLL）

## 构建

需要 MSVC 14.51 + Windows SDK 10.0.26100。在本目录执行：

```bat
cmd /c build.bat
```

产物：`bin\OSC2GazeLayer.dll`（x64）、`bin\win32\OSC2GazeLayer.dll`（x86，/MT 静态 CRT，无 VC 运行库依赖）
与自测程序 `bin\layertest.exe`。PE 文件不能同时装两个架构，所以 32 位应用走单独的 x86 DLL +
`openxr_layer_x86.json`，注册在 `HKLM\SOFTWARE\WOW6432Node\Khronos\OpenXR\1\ApiLayers\Implicit`。

自测程序做两件事：(a) 断言共享内存里的 `center_q` 旋转 (0,0,-1) 得到的方向与
pitch/yaw 解析式一致（误差 < 1e-4）；(b) 打开共享内存打印一帧解码结果，没有
写入者时打印 `shm not present` 并以 0 退出：

```bat
bin\layertest.exe
```

## 注册 / 注销

直接运行本目录下的脚本（写 HKLM 64/32 位两份并把自己的排到层链最后，会弹 UAC）：

```bat
register_layer.bat      rem 注册：复制到 C:\Program Files\OSC2Gaze\openxr_layer 并写 HKLM 64/32 位最后一位
unregister_layer.bat    rem 注销 HKLM + HKCU（幂等）
layer_registry.ps1      rem 实际逻辑；-Action list 可查看全部隐式层与顺序
```

等价的手工命令（`值名` 必须是 JSON 的**绝对路径**，且必须注册到 **Implicit**；
64 位写 `HKLM\Software\Khronos\...`，32 位写 `HKLM\Software\WOW6432Node\Khronos\...`，
值写入顺序决定层顺序，本层要放**最后**）：

```bat
reg add "HKLM\Software\Khronos\OpenXR\1\ApiLayers\Implicit" ^
  /v "C:\Program Files\OSC2Gaze\openxr_layer\openxr_layer.json" ^
  /t REG_DWORD /d 0 /f
reg add "HKLM\Software\WOW6432Node\Khronos\OpenXR\1\ApiLayers\Implicit" ^
  /v "C:\Program Files\OSC2Gaze\openxr_layer\openxr_layer_x86.json" ^
  /t REG_DWORD /d 0 /f
```

> 注意：**不要**注册到 `...\ApiLayers\Explicit`。Explicit 层只有应用按名字主动请求时
> 才会加载，而没有任何应用会请求 `XR_APILAYER_OSC2Gaze`，注册到那里等于没装。

临时禁用（不注销）：设置环境变量 `DISABLE_XR_API_LAYER_OSC2GAZE=1` 后再启动应用。

## 确认生效

1. **SteamVR 设置 → 开发者 → API 层列表**里出现 `XR_APILAYER_OSC2Gaze`。
2. 日志 `%LOCALAPPDATA%\OSC2Gaze\openxr_layer.log`：每次进程加载本层时截断重建，
   每行带时间戳与线程 id、逐行 flush。看到 `negotiate ok` 与
   `xrCreateApiLayerInstance: ... eye gaze requested=1` 即说明应用已带上本层。
3. bridge 的 GUI 会显示 "OpenXR 层已连接"（本层每帧回写 `reader_xr_*` 心跳）。

应用侧预期：请求 `XR_EXT_eye_gaze_interaction` → `XrSystemEyeGazeInteractionPropertiesEXT.supportsEyeGazeInteraction = XR_TRUE` → 把 pose action 绑到
`/interaction_profiles/ext/eye_gaze_interaction` → `xrGetActionStatePose` 的
`isActive` 与 `xrLocateSpace`（gaze action space）返回共享内存里的注视姿态。
共享内存不存在 / 数据超时 / cfg 未启用时自动退化：`isActive = XR_FALSE`、
`locationFlags = 0`、单位姿态，应用回退到无眼追行为。

## 面部追踪（XR_HTC_facial_tracking）

运行时没有 HTC 面捕，所以 `xrCreateFacialTrackerHTC` 交给应用的是本层自己的令牌句柄，
`xrGetFacialExpressionsHTC` 从 `Local\OSC2GazeFace_v1` 取权重：

* `XR_FACIAL_TRACKING_TYPE_EYE_DEFAULT_HTC` → 14 个权重
* `XR_FACIAL_TRACKING_TYPE_LIP_DEFAULT_HTC` → 37 个权重
* `expressionCount < 应有数量` → `XR_ERROR_SIZE_INSUFFICIENT`（不写数组）
* 共享内存缺失 / 过期 → `isActive = XR_FALSE`，权重写 0
* `xrGetSystemProperties` 里 `XrSystemFacialTrackingPropertiesHTC` 的两个 support 位都置 `XR_TRUE`

## 已知限制

- **注视姿态按请求的 base space 合成**：层自己创建 VIEW 空间做换算，LOCAL / STAGE 都能用；
  运行时暂时定位不了该空间时才退回头显本地姿态。
- `XrEyeGazeSampleTimeEXT` 用应用请求的 `time` 近似，不是真实采样时刻。
- `XrFacialExpressionsHTC::sampleTime` 恒为 0（层看不到运行时的 `XrTime` 时间域）。
- **不提供眼睑开合的 OpenXR 出口**：`XR_EXT_eye_gaze_interaction` 没有该字段；
  眼睑只通过 HTC 的 `LEFT/RIGHT_BLINK` / `WIDE` 权重体现，OpenVR 侧另有 `flEyeOpenness`。
- 同一时刻只支持一个写入者（共享内存契约本身如此）。
- 日志写失败不影响功能；层内所有异常都被吞掉并返回
  `XR_ERROR_RUNTIME_FAILURE`，不会让应用崩溃。
