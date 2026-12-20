"""界面双语（源串是中文，`tr()`/`fmt()` 负责翻成英文）。

设计取舍：
* 静态控件文本走 `localize_tree()` —— 建完界面后遍历一次控件树，用下面 `EN` 表替换；
  切语言时整棵界面重建，所以不需要 en→zh 反查表。
* 带变量的句子走 `fmt(key, **kw)`，模板按语言分开存，避免把句子拆成碎片拼接。
* 语言默认按系统 UI 语言猜，`.env` 里 `OSC2GAZE_LANG=zh|en` 或 `--lang` 可强制。
"""

from __future__ import annotations

import os
from typing import Dict

ZH = "zh"
EN = "en"
LANGS = (ZH, EN)

_current = ZH


# --------------------------------------------------------------- 静态控件文本
# 注意：EN_TEXT 是表，EN 是语言代码，两者别混用。
EN_TEXT: Dict[str, str] = {
    # 页签
    " 1. 输入与转发 ": " 1. Input & Forwarding ",
    " 2. 眼追输出 ": " 2. Eye Tracking Output ",
    " 3. 模拟器 ": " 3. Simulator ",
    " 4. 日志 ": " 4. Log ",
    # 第 1 页
    "OSC 输入（把外设的 OSC 目标改到本机这个端口）":
        "OSC input (point your tracker's OSC target at this port)",
    "EyeTrackVR / Cymple 等外设的 OSC 目标填这里；0.0.0.0 表示所有网卡。":
        "EyeTrackVR / Cymple and friends send here; 0.0.0.0 means every NIC.",
    "监听地址": "Listen address",
    "端口": "Port",
    "转发（原始字节原封不动再发一份）": "Forwarding (resend the raw bytes untouched)",
    "启用转发": "Enable forwarding",
    "目标地址": "Target address",
    "主机": "Host",
    "VRChat 默认监听 127.0.0.1:9000。转发是整包透传，不解析、不改写，所以 VRChat 仍能正常驱口头像。":
        "VRChat listens on 127.0.0.1:9000 by default. Forwarding is a verbatim "
        "pass-through: no parsing, no rewriting, so VRChat still drives your avatar.",
    "推荐接法": "Recommended setup",
    "安装 / 连接状态": "Install / connection status",
    "OpenXR 层目录": "OpenXR layer folder",
    "SteamVR 驱动目录": "SteamVR driver folder",
    "复制共享内存名": "Copy shared memory name",
    "共享内存名：Local\\\\OSC2GazeShm_v1（OpenXR 层与 SteamVR 驱动都读它）":
        "Shared memory: Local\\\\OSC2GazeShm_v1 (read by the OpenXR layer and the SteamVR driver)",
    # 第 2 页
    "共享内存输出": "Shared memory output",
    "启用": "Enabled",
    "输出频率": "Output rate",
    "断流超时": "Stale timeout",
    "输出眼睑开合": "Output eyelid openness",
    "平滑与校准": "Smoothing & calibration",
    "平滑": "Smoothing",
    "增益": "Gain",
    "最大角度": "Max angle",
    "度": "deg",
    "俯仰反向": "Invert pitch",
    "偏航反向": "Invert yaw",
    "交换左右眼": "Swap eyes",
    "俯仰零点": "Pitch zero",
    "偏航零点": "Yaw zero",
    "以当前姿态为零点": "Zero at current pose",
    # 第 3 页
    "模拟输出目标（默认指向本工具的监听端口）":
        "Simulator target (defaults to this tool's listen port)",
    "波形": "Waveform",
    "频率": "Frequency",
    "幅度": "Amplitude",
    "眨眼周期": "Blink period",
    "模拟眨眼": "Simulate blinks",
    "开始模拟": "Start simulator",
    "停止模拟": "Stop simulator",
    "手动控制（模式选 manual 时生效）": "Manual control (active in manual mode)",
    "俯仰（上负下正）": "Pitch (up negative, down positive)",
    "偏航（左负右正）": "Yaw (left negative, right positive)",
    "闭眼": "Closed",
    "发送频率": "Send rate",
    # 第 4 页 / 通用
    "清空": "Clear",
    "打开数据目录": "Open data folder",
    "已连接": "connected",
    "曾连接": "seen",
    "未连接": "not connected",
    "未运行": "not running",
    "OpenXR API 层：检测中…": "OpenXR API layer: checking…",
    "SteamVR 驱动：检测中…": "SteamVR driver: checking…",
    "读取端心跳：—": "Reader heartbeat: —",
    "桥接：未运行": "Bridge: stopped",
    "启动桥接": "Start bridge",
    "停止": "Stop",
    "保存配置": "Save config",
    "显示详情": "Details",
    "注册 API 层（置底）": "Register layer (end of chain)",
    "语言": "Language",
}


# 个别长句/边角文本用 update 追加，避免和上面的主表挤在一起
EN_TEXT.update({
    '外设 ──OSC:9003──▶ 本工具 ──原样转发:9000──▶ VRChat\n                        └─共享内存─▶ OpenXR API 层 / SteamVR 驱动 ──▶ 游戏\n如果外设已经直连 VRChat 的 9000，把本工具监听端口也改成 9000、转发目标改成 9001，VRChat 的 OSC 端口在游戏里可改（默认 9000 ↔ 9001 互换）。': "Tracker ──OSC:9003──▶ OSC2Gaze ──verbatim:9000──▶ VRChat\n                        └─shared memory─▶ OpenXR API layer / SteamVR driver ──▶ games\nIf your tracker already talks to VRChat on 9000, move this tool's listen port to 9000 and forward to 9001 (VRChat's OSC port can be changed in-game; 9000 ↔ 9001 is the usual swap).",
    '共享内存名：Local\\OSC2GazeShm_v1（OpenXR 层与 SteamVR 驱动都读它）': 'Shared memory: Local\\OSC2GazeShm_v1 (read by the OpenXR layer and the SteamVR driver)',
    "模式": "Mode",
    "秒": "s",
})


# --------------------------------------------------------------- 带变量的句子
TEMPLATES: Dict[str, Dict[str, str]] = {
    "title": {
        ZH: "{app} {ver} — OSC 眼追 → OpenXR / SteamVR",
        EN: "{app} {ver} — OSC eye tracking → OpenXR / SteamVR",
    },
    "ready": {
        ZH: "{app} {ver} 就绪。共享内存：{shm}",
        EN: "{app} {ver} ready. Shared memory: {shm}",
    },
    "status_stopped": {ZH: "桥接：未运行", EN: "Bridge: stopped"},
    "status_short": {
        ZH: "桥接：运行中   {rate} 包/秒",
        EN: "Bridge: running   {rate} pkt/s",
    },
    "status_full": {
        ZH: ("桥接：运行中   {mark}   {rate} 包/秒   转发 {fwd}   未知 {unk}   "
             "眼睑 {lo}/{ro}%   面部 {faces}   俯仰 {pitch:+.1f}°   偏航 {yaw:+.1f}°"),
        EN: ("Bridge: running   {mark}   {rate} pkt/s   fwd {fwd}   unknown {unk}   "
             "lids {lo}/{ro}%   face {faces}   pitch {pitch:+.1f}°   yaw {yaw:+.1f}°"),
    },
    "mark_ok": {ZH: "● 有效", EN: "● valid"},
    "mark_none": {ZH: "○ 无数据", EN: "○ no data"},
    "layer_checking": {ZH: "OpenXR API 层：检测中…", EN: "OpenXR API layer: checking…"},
    "layer_ok": {ZH: "OpenXR API 层：已注册 {extra}", EN: "OpenXR API layer: registered {extra}"},
    "layer_missing": {
        ZH: "OpenXR API 层：未注册（跑 openxr_layer\\register_layer.bat）",
        EN: "OpenXR API layer: not registered (run openxr_layer\\register_layer.bat)",
    },
    "driver_checking": {ZH: "SteamVR 驱动：检测中…", EN: "SteamVR driver: checking…"},
    "driver_ok": {ZH: "SteamVR 驱动：已注册 {extra}", EN: "SteamVR driver: registered {extra}"},
    "driver_missing": {
        ZH: "SteamVR 驱动：未注册（跑 steamvr_driver\\register_driver.bat）",
        EN: "SteamVR driver: not registered (run steamvr_driver\\register_driver.bat)",
    },
    "layer_ok_both": {
        ZH: "OpenXR API 层：已注册 HKLM 64+32 位 · 层链最后一位（64:{p64} 32:{p32}）",
        EN: "OpenXR API layer: HKLM 64+32-bit · last in the chain (64:{p64} 32:{p32})",
    },
    "layer_only64": {
        ZH: "OpenXR API 层：只有 64 位已注册（32 位应用拿不到眼追）— 点「注册 API 层（置底）」",
        EN: "OpenXR API layer: 64-bit only (32-bit apps get no eye data) — click "
            "\"Register layer (end of chain)\"",
    },
    "layer_not_last": {
        ZH: "OpenXR API 层：已注册但不在最后（64:{p64}/{t64} 32:{p32}/{t32}）— 点「注册 API 层（置底）」",
        EN: "OpenXR API layer: registered but not last (64:{p64}/{t64} 32:{p32}/{t32}) — click "
            "\"Register layer (end of chain)\"",
    },
    "layer_hkcu_only": {
        ZH: "OpenXR API 层：只在 HKCU（管理员运行的应用读不到；点「注册 API 层（置底）」）",
        EN: "OpenXR API layer: HKCU only (elevated apps cannot see it; click "
            "\"Register layer (end of chain)\"",
    },
    "layer_reg_hint": {
        ZH: "已启动注册脚本（可能弹 UAC）；完成后重开 OpenXR 应用生效。",
        EN: "Registration script started (a UAC prompt may appear); restart your OpenXR app afterwards.",
    },
    "heartbeat": {ZH: "读取端心跳：{xr}", EN: "Reader heartbeat: {xr}"},
    "heartbeat_none": {ZH: "读取端心跳：—", EN: "Reader heartbeat: —"},
    "reader_xr": {ZH: "OpenXR {frames} 帧）", EN: "OpenXR {frames} frames)"},
    "sim_running": {ZH: "运行中 → {host}:{port}", EN: "running → {host}:{port}"},
    "ready_line": {ZH: "就绪", EN: "ready"},
    "whats_this": {ZH: "这是什么", EN: "What is this"},
    # 日志 / 提示
    "zero_need_bridge": {
        ZH: "先启动桥接，再点「以当前姿态为零点」。",
        EN: "Start the bridge first, then click \"Zero at current pose\".",
    },
    "zero_no_data": {ZH: "还没有有效数据，无法设零点。", EN: "No valid data yet — cannot zero."},
    "zero_done": {
        ZH: "已把当前姿态设为零点：俯仰 {p:+.1f}°，偏航 {y:+.1f}°（记得保存配置）",
        EN: "Zeroed at the current pose: pitch {p:+.1f}°, yaw {y:+.1f}° (remember to save)",
    },
    "cfg_saved": {ZH: "配置已保存：{path}", EN: "Config saved: {path}"},
    "cfg_failed": {ZH: "保存配置失败：{exc}", EN: "Could not save config: {exc}"},
    "copy_ok": {ZH: "共享内存名已复制到剪贴板。", EN: "Shared memory name copied to the clipboard."},
    "open_dir_fail": {ZH: "打不开目录：{exc}", EN: "Cannot open the folder: {exc}"},
    "dir_missing": {ZH: "目录还不存在：{path}", EN: "Folder does not exist yet: {path}"},
    "ui_error": {
        ZH: "操作失败：\n{exc}\n\n详情见 gui_error.txt",
        EN: "Something went wrong:\n{exc}\n\nSee gui_error.txt for details",
    },
    "ui_error_log": {ZH: "界面回调异常：{line}", EN: "UI callback error: {line}"},
    "sim_started": {ZH: "模拟器已启动 → {host}:{port}", EN: "Simulator started → {host}:{port}"},
    "sim_stopped": {ZH: "模拟器已停止", EN: "Simulator stopped"},
    # 桥接日志
    "bridge_started": {
        ZH: "桥接已启动：监听 {addr}，{fwd}",
        EN: "Bridge started: listening on {addr}, {fwd}",
    },
    "bridge_stopped": {ZH: "桥接已停止", EN: "Bridge stopped"},
    "fwd_on": {ZH: "转发 -> {host}:{port}", EN: "forwarding → {host}:{port}"},
    "fwd_off": {ZH: "转发已关闭", EN: "forwarding off"},
    "bind_failed": {ZH: "绑定 {addr} 失败：{exc}", EN: "Cannot bind {addr}: {exc}"},
    "unknown_addr": {
        ZH: "未识别的 OSC 地址：{addr}  [{preview}]  （如果是眼追数据，可加到 config.json 的 mapping.custom）",
        EN: "Unrecognised OSC address: {addr}  [{preview}]  "
            "(if this is eye/facial tracking data, add it to mapping.custom in config.json)",
    },
    "bad_packet": {
        ZH: "收到无法解析为 OSC 的包（{size} 字节，开头 {head}）",
        EN: "Packet is not valid OSC ({size} bytes, starts with {head})",
    },
    "blob_len": {
        ZH: "面捕 blob 长度 {size}（规范是 {expect} 字节），按现有长度解码",
        EN: "Face blob is {size} bytes (spec says {expect}) — decoding what arrived",
    },
    "face_shm_fail": {
        ZH: "面部共享内存创建失败（面部表情不可用）：{exc}",
        EN: "Cannot create the facial shared memory (expressions unavailable): {exc}",
    },
    "forward_failed": {ZH: "转发失败：{exc}", EN: "Forwarding failed: {exc}"},
    "publish_failed": {ZH: "publish 失败: {exc}", EN: "publish failed: {exc}"},
    "face_write_failed": {ZH: "写面部表情失败：{exc}", EN: "Cannot write facial weights: {exc}"},
}


# ------------------------------------------------------------------ 语言状态
def detect() -> str:
    """默认语言：环境变量 > 系统 UI 语言 > 英文。"""
    env = os.environ.get("OSC2GAZE_LANG", "").strip().lower()
    if env[:2] in LANGS:
        return env[:2]
    try:
        import ctypes

        langid = ctypes.windll.kernel32.GetUserDefaultUILanguage() & 0x3FF
        if langid in (0x04, 0x07C04):  # 中文（简体 / 繁体）
            return ZH
        return EN
    except Exception:
        try:
            import locale

            name = (locale.getdefaultlocale()[0] or "").lower()
            return ZH if name.startswith("zh") else EN
        except Exception:
            return EN


def set_lang(code: str) -> str:
    global _current
    code = (code or "").strip().lower()[:2]
    _current = code if code in LANGS else ZH
    return _current


def get_lang() -> str:
    return _current


def tr(text: str) -> str:
    """静态文本翻译（只在英文模式下生效，未收录的原样返回）。"""
    if _current == ZH or not text:
        return text
    return EN_TEXT.get(text, text)


def fmt(key: str, **kwargs) -> str:
    """带变量的句子：按当前语言取模板再格式化。"""
    entry = TEMPLATES.get(key)
    if entry is None:
        return key
    template = entry.get(_current) or entry.get(ZH) or key
    try:
        return template.format(**kwargs)
    except (KeyError, IndexError, ValueError):
        return template


def localize_tree(widget) -> None:
    """建完界面后遍历控件树，把静态文本换成当前语言。"""
    import tkinter as tk
    from tkinter import ttk

    for child in widget.winfo_children():
        try:
            if isinstance(child, ttk.Notebook):
                for index in range(child.index("end")):
                    text = child.tab(index, "text")
                    if text:
                        child.tab(index, text=tr(text))
            elif isinstance(child, ttk.Combobox):
                values = list(child.cget("values") or ())
                if values:
                    child.configure(values=[tr(v) for v in values])
            elif isinstance(child, (ttk.Label, ttk.Button, ttk.Checkbutton,
                                   ttk.Radiobutton, ttk.Labelframe,
                                   tk.Label, tk.Button, tk.Checkbutton,
                                   tk.Radiobutton, tk.LabelFrame)):
                text = child.cget("text")
                if text:
                    child.configure(text=tr(text))
        except tk.TclError:
            pass
        localize_tree(child)
