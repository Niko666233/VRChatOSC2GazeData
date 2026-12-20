# 验证清单

外设还没到手时，下面这些都能先跑通；等硬件到了，只需要从第 4 步接着做。

## 阶段 A：不需要任何硬件（现在就能做完）

### A1. Python 端自测

```bat
cd C:\Users\niko6\Desktop\Work\VRChatOSC2GazeData
python tests\test_core.py
```

**期望**：最后一行 `通过 53，失败 0`。
覆盖 OSC 编解码、pitch/yaw↔四元数互转、VRChat 全部眼追地址、滤波、
256 字节共享内存布局、以及"模拟器→桥接→假 VRChat 收包 + 共享内存"的整条链路。

### A2. 界面

```bat
cd bridge
启动.bat
```

**期望**：四个页签都能点，页签 2 底部「安装 / 连接状态」显示两个红色"未注册"。

### A3. 桥接 + 模拟器闭环

1. 页签 1 保持默认（监听 9003 → 转发 9000）。
2. 点「启动桥接」；页签 3 点「开始模拟」。
3. 底部状态栏应变成绿色：`桥接：运行中 ● 有效 120 包/秒 转发 … 俯仰 … 偏航 …`。
4. 另开一个命令行：

```bat
python tools\shm_watch.py
```

**期望**：每秒滚 5 行，`valid` 列显示 `CLRO`，pitch/yaw 在 ±18° 之间来回摆，
`open` 约每 4 秒掉到 0 再回 1（模拟眨眼）。

```bat
python tools\osc_probe.py --port 9000
```

**期望**：能同时看到 `/tracking/eye/LeftRightPitchYaw` 和
`/tracking/eye/EyesClosedAmount` —— 说明转发链路通（真实 VRChat 也会收到同样的字节）。

### A4. C++ 读取端与 Python 写入端的契约

```bat
python tests\cpp_integration.py
```

**期望**：`shmdump.exe` 打印出与你刚才在 `shm_watch.py` 里看到的同一组数据
（age 很小、valid 非零），`layertest.exe` 的数学断言全部通过。

## 阶段 B：需要 SteamVR（不需要外设，用模拟器造数据）

### B1. 装驱动

1. **完全退出 SteamVR**（托盘图标也要退）。
2. 以管理员身份运行 `steamvr_driver\register_driver.bat`。
3. 启动 SteamVR，戴上头显。

**期望**：

* `%LOCALAPPDATA%\OSC2Gaze\steamvr_driver.log` 里出现
  `Hook installed` / `Shimming HMD` / `Eye tracking component created`。
* `%LOCALAPPDATA%\openvr\vrserver.txt` 里搜 `OSC2Gaze` 能找到驱动加载记录。
* SteamVR「设置 → 开发者」的驱动列表里有 `OSC2Gaze`。

### B2. 驱动真的在发数据

保持模拟器运行，然后看页签 2 的「读取端心跳」：

**期望**：`SteamVR 已连接（帧数持续增长）`。这条一旦出现，说明
`UpdateEyeTrackingComponent` 已经被 SteamVR 收下了 —— 剩下就是应用侧的事。

### B3. 装 OpenXR 层并确认被加载

1. 运行 `openxr_layer\register_layer.bat`（会弹 UAC：写 HKLM 64/32 位并把本层放最后一位）。
2. 启动一个 OpenXR 应用（SteamVR 环境下随便一个 OpenXR 游戏，或 SteamVR 自带的
   OpenXR 示例）。
3. 看 `%LOCALAPPDATA%\OSC2Gaze\openxr_layer.log`。

**期望**：出现 `instance created`、`XR_EXT_eye_gaze_interaction enabled`、
`gaze action bound`，并且每帧有 `locateSpace(gaze) -> tracked`。
页签 2 的「读取端心跳」里 `OpenXR` 变成已连接。

> 如果应用没启用眼追扩展，日志里就不会有 gaze 相关行 —— 那是应用的问题，
> 不是层没加载（层加载与否看 `instance created` 有没有）。

## 阶段 C：外设到手后

### C1. 先看它到底发什么

```bat
python tools\osc_probe.py --port 9003
```

把外设的 OSC 目标设成 `本机IP:9003`，观察：

* 地址是不是 `/tracking/eye/...`？→ 直接可用。
* 是别的地址（比如 `/avatar/parameters/EyeLeftX`）？→ 在 `bridge/config.json` 的
  `mapping.custom` 里加一条（字段见 README）。
* 值域是不是 -1..1 而不是角度？→ 用 `"scale": 30.0` 这类系数换算成角度。

### C2. 校准

1. 页签 2 先关掉平滑（`filter.mode = none`）看原始响应。
2. 如果上下颠倒 → 勾「俯仰反向」；左右颠倒 → 勾「偏航反向」。
3. 如果左右眼接反 → 勾「交换左右眼」。
4. 稳定后把平滑改回 `oneeuro`，按需要调 `min_cutoff`（越小越稳、延迟越大）
   与 `beta`（越大越跟手）。

### C3. 记下装机后的实测结论

建议记录（以后调参有用）：

| 项 | 值 |
| --- | --- |
| 外设名 / 固件 | |
| 原始 OSC 地址与值域 | |
| 端到端延迟（模拟器 vs 外设体感） | |
| 抖动是否可接受 / 用的滤波参数 | |
| 在哪个应用里验证成功（OpenXR / OpenVR / VRChat） | |
