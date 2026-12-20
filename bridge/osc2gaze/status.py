"""安装/连接状态探测（只读，用来在界面上告诉用户"到底装没装、连没连"）。"""

from __future__ import annotations

import json
import os
import winreg
from typing import Any, Dict, List, Optional

__all__ = ["openxr_layer_registered", "openxr_layer_status", "openxr_layers",
           "steamvr_driver_registered", "steamvr_paths"]


KEY_PATH_64 = r"Software\\Khronos\\OpenXR\\1\\ApiLayers\\Implicit"
KEY_PATH_32 = r"Software\\WOW6432Node\\Khronos\\OpenXR\\1\\ApiLayers\\Implicit"


def _enum_implicit(hive, hive_name: str, key_path: str = KEY_PATH_64,
                   arch: str = "64") -> List[Dict[str, Any]]:
    """按 loader 真实顺序列出某个配置单元/视图里的隐式层。

    Windows 上 Khronos loader 先枚举 HKLM、再枚举 HKCU，各自按注册表值的
    写入顺序（不是字母序）；先出现 = 离应用更近。32 位进程看到的是
    WOW6432Node 视图（KEY_PATH_32）。
    """
    out: List[Dict[str, Any]] = []
    try:
        with winreg.OpenKey(hive, key_path) as key:
            count = winreg.QueryInfoKey(key)[1]
            for i in range(count):
                name, value, _ = winreg.EnumValue(key, i)
                out.append({
                    "hive": hive_name,
                    "arch": arch,
                    "index": i,
                    "name": name,
                    "value": int(value),
                    "ours": "osc2gaze" in name.lower(),
                })
    except OSError:
        pass
    return out


def openxr_layers() -> List[Dict[str, Any]]:
    """所有隐式层，按 loader 的加载顺序（HKLM 64 位视图 → HKLM 32 位视图 → HKCU）。"""
    return (_enum_implicit(winreg.HKEY_LOCAL_MACHINE, "HKLM", KEY_PATH_64, "64")
            + _enum_implicit(winreg.HKEY_LOCAL_MACHINE, "HKLM", KEY_PATH_32, "32")
            + _enum_implicit(winreg.HKEY_CURRENT_USER, "HKCU", KEY_PATH_64, "64"))


def openxr_layer_status() -> Dict[str, Any]:
    """本层在 64/32 位视图与 HKCU 里的位置（GUI 状态用）。

    `last` = 在该视图里排最后（最靠近运行时）。本层提供 XR_EXT_eye_gaze_interaction，
    消费它的层（Quad-Views-Foveated 等）必须在我们上面，所以「最后」才是理想位置。
    """
    hklm64 = _enum_implicit(winreg.HKEY_LOCAL_MACHINE, "HKLM", KEY_PATH_64, "64")
    hklm32 = _enum_implicit(winreg.HKEY_LOCAL_MACHINE, "HKLM", KEY_PATH_32, "32")
    hkcu = _enum_implicit(winreg.HKEY_CURRENT_USER, "HKCU", KEY_PATH_64, "64")

    def ours(items):
        return next((e["index"] for e in items if e["ours"]), None)

    o64, o32, ocu = ours(hklm64), ours(hklm32), ours(hkcu)
    return {
        "hklm64": hklm64, "hklm32": hklm32, "hkcu": hkcu,
        "hklm64_count": len(hklm64), "hklm32_count": len(hklm32),
        "ours64": o64, "ours32": o32, "ours_hkcu": ocu,
        "last64": o64 is not None and o64 == len(hklm64) - 1,
        "last32": o32 is not None and o32 == len(hklm32) - 1,
        "both": o64 is not None and o32 is not None,
    }


def openxr_layer_registered() -> List[str]:
    """兼容旧接口：返回找到的本层条目（含所在配置单元与位置）。"""
    found: List[str] = []
    for entry in openxr_layers():
        if entry["ours"]:
            found.append(f"{entry['hive']} #{entry['index']} {entry['name']} ({entry['value']})")
    return found


def steamvr_paths() -> Optional[Dict[str, object]]:
    """读 openvrpaths.vrpath（SteamVR 的驱动/配置索引）。"""
    candidates = [
        os.path.join(os.environ.get("LOCALAPPDATA", ""), "openvr", "openvrpaths.vrpath"),
        os.path.join(os.environ.get("PROGRAMFILES(X86)", ""), "Steam", "config", "openvrpaths.vrpath"),
    ]
    for path in candidates:
        if path and os.path.isfile(path):
            try:
                with open(path, "r", encoding="utf-8") as fh:
                    return json.load(fh)
            except (OSError, json.JSONDecodeError):
                return None
    return None


def steamvr_driver_registered() -> List[str]:
    data = steamvr_paths() or {}
    drivers = data.get("external_drivers") or []
    return [d for d in drivers if isinstance(d, str) and "osc2gaze" in d.lower()]
