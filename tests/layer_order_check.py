"""OpenXR 隐式层顺序自测（不需要管理员：在 HKCU 的临时键上验证 layer_registry.ps1）。

    python tests/layer_order_check.py

规则（实测 + loader 源码）：同键内枚举顺序 = 写入顺序；靠前的层更靠近应用。
本层提供 XR_EXT_eye_gaze_interaction，消费它的层（Quad-Views-Foveated）必须在我们上面，
所以 register 把本层**追加到最后一位**并保留其它层的相对顺序。

验证：register 后本层在最后、其它层顺序不变、重复 register 幂等、unregister 还原；
      带 -InstallDir 时清单与两个架构的 DLL 都复制过去。
"""

from __future__ import annotations

import os
import pathlib
import subprocess
import sys
import tempfile
import winreg

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PS1 = os.path.join(ROOT, "openxr_layer", "layer_registry.ps1")
TEST_KEY = r"Software\OSC2Gaze_OrderTest"

FAIL = 0


def check(name: str, cond: bool, detail: str = "") -> None:
    global FAIL
    if cond:
        print(f"  ok   {name}")
    else:
        FAIL += 1
        print(f"  FAIL {name} {detail}")


def read_order() -> list:
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, TEST_KEY) as k:
        n = winreg.QueryInfoKey(k)[1]
        return [winreg.EnumValue(k, i)[0] for i in range(n)]


def run(action: str, manifest: str, *extra: str) -> int:
    r = subprocess.run(
        ["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", PS1,
         "-Action", action, "-Manifest", manifest, "-Key", TEST_KEY,
         "-Hive", "CurrentUser", "-NoElevate", *extra],
        capture_output=True, text=True, encoding="gbk", errors="replace")
    if r.returncode != 0:
        print((r.stdout + r.stderr).strip()[:400])
    return r.returncode


def main() -> int:
    others = [r"C:\Program Files\A\a.json", r"C:\Program Files\B\b.json", r"C:\Program Files\C\c.json"]
    with winreg.CreateKey(winreg.HKEY_CURRENT_USER, TEST_KEY) as k:
        for name in others:
            winreg.SetValueEx(k, name, 0, winreg.REG_DWORD, 0)

    tmp_dir = pathlib.Path(tempfile.mkdtemp(prefix="osc2gaze_layer_"))
    manifest = tmp_dir / "openxr_layer.json"
    manifest.write_text('{"file_format_version":"1.0.0"}', encoding="utf-8")
    (tmp_dir / "openxr_layer_x86.json").write_text('{"file_format_version":"1.0.0"}', encoding="utf-8")
    (tmp_dir / "bin").mkdir()
    (tmp_dir / "bin" / "OSC2GazeLayer.dll").write_bytes(b"MZ" + b"\0" * 62)
    (tmp_dir / "bin" / "win32").mkdir()
    (tmp_dir / "bin" / "win32" / "OSC2GazeLayer.dll").write_bytes(b"MZ" + b"\0" * 62)

    try:
        check("初始顺序 = 写入顺序", read_order() == others, str(read_order()))

        rc = run("register", str(manifest), "-NoCopy")
        order = read_order()
        check("register 成功", rc == 0, f"rc={rc}")
        check("本层被追加到最后一位",
              len(order) == 4 and os.path.normcase(order[-1]) == os.path.normcase(str(manifest)),
              str(order))
        check("其它层保持原相对顺序", order[:-1] == others, str(order))

        rc = run("register", str(manifest), "-NoCopy")
        check("重复 register 幂等", rc == 0 and read_order() == order, str(read_order()))

        rc = run("unregister", str(manifest), "-NoCopy")
        check("unregister 还原", rc == 0 and read_order() == others, str(read_order()))
        check("重复 unregister 不报错", run("unregister", str(manifest), "-NoCopy") == 0)

        # 复制安装：清单（64+32）与两个架构的 DLL 复制到 InstallDir，注册 InstallDir 里的 64 位清单
        install_dir = tmp_dir / "installed"
        rc = run("register", str(manifest), "-InstallDir", str(install_dir))
        order = read_order()
        installed_json = str(install_dir / "openxr_layer.json")
        check("复制安装后注册的是 InstallDir 里的清单",
              rc == 0 and bool(order) and os.path.normcase(order[-1]) == os.path.normcase(installed_json),
              str(order))
        check("清单 64/32 与 DLL 64/32 都被复制过去",
              (install_dir / "openxr_layer.json").is_file()
              and (install_dir / "openxr_layer_x86.json").is_file()
              and (install_dir / "bin" / "OSC2GazeLayer.dll").is_file()
              and (install_dir / "bin" / "win32" / "OSC2GazeLayer.dll").is_file())
        rc = run("unregister", str(manifest), "-InstallDir", str(install_dir))
        # 测试模式(-Key)不会动 InstallDir 目录本身（防止误删真实安装），只验证注册已清掉
        check("unregister 清掉注册", rc == 0 and read_order() == others, str(read_order()))
    finally:
        try:
            winreg.DeleteKey(winreg.HKEY_CURRENT_USER, TEST_KEY)
        except OSError:
            pass

    print(f"\n失败 {FAIL}")
    return 0 if FAIL == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
