"""OpenXR 层端到端自测（不需要头显、不需要 SteamVR）。

链路：桥接 + 模拟器写共享内存 -> fake_loader 让我们的 layer 以为自己是 loader
-> layer 把注视数据以 XR_EXT_eye_gaze_interaction 的形式交出去。

    python tests/xrstub/integration.py

判定：isActive 必须是 1、locationFlags 必须带 position/orientation valid 位、
四元数必须随模拟器数据变化（不是单位四元数）。
"""

from __future__ import annotations

import os
import re
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(ROOT, "bridge"))

from osc2gaze.bridge import Bridge            # noqa: E402
from osc2gaze.config import Config            # noqa: E402
from osc2gaze.osc import encode_message       # noqa: E402
from osc2gaze.simulator import GazeSimulator  # noqa: E402

PORT = 19303
FAIL = 0


def send_face(sock, address: str, value: float) -> None:
    """往桥接灌一条面部参数（下颌张开 0.5，用于验证 HTC 权重真的流过去）。"""
    sock.sendto(encode_message(address, float(value)), ("127.0.0.1", PORT))


def check(name: str, cond: bool, detail: str = "") -> None:
    global FAIL
    if cond:
        print(f"  ok   {name}")
    else:
        FAIL += 1
        print(f"  FAIL {name} {detail}")


def main() -> int:
    cfg = Config({
        "input": {"host": "127.0.0.1", "port": PORT},
        "forward": {"enabled": False, "host": "127.0.0.1", "port": 19300},
        "output": {"hz": 90, "timeout_ms": 900, "enabled": True, "openness": True},
        "filter": {"mode": "none"},
    }, path=os.path.join(os.environ.get("TMPDIR", "."), "xrstub_it.json"))

    bridge = Bridge(cfg)
    bridge.start()
    sim = GazeSimulator("127.0.0.1", PORT)
    sim.mode = "manual"          # 固定注视正前方，方便断言坐标合成
    sim.manual_pitch = 0.0
    sim.manual_yaw = 0.0
    sim.manual_closed = 0.0
    sim.blink = False
    sim.start()
    time.sleep(0.8)

    exe = os.path.join(HERE, "fake_loader.exe")
    if not os.path.isfile(exe):
        print("先跑 tests/xrstub/build.bat")
        return 1

    for mode, extra_env in (("运行时接受 space", {}),
                            ("运行时拒绝 space（走合成句柄）", {"XRSTUB_CREATE_SPACE_FAIL": "1"})):
        print(f"\n===== {mode} =====")
        # 灌一条下颌张开，验证面部权重真的从共享内存流到 OpenXR
        import socket as _socket
        with _socket.socket(_socket.AF_INET, _socket.SOCK_DGRAM) as _s:
            send_face(_s, "/avatar/parameters/v2/JawOpen", 0.5)
        time.sleep(0.3)

        env = dict(os.environ)
        env["XRSTUB_LOG"] = os.path.join(HERE, "stub.log")
        env.update(extra_env)
        proc = subprocess.run([exe], cwd=HERE, capture_output=True, text=True,
                              errors="replace", timeout=60, env=env)
        out = (proc.stdout or "") + (proc.stderr or "")
        print("\n".join(out.strip().splitlines()[-6:]))

        frames = re.findall(r"frame \d+: isActive=(\d+) flags=0x([0-9a-f]+) \(res=(-?\d+)\) "
                            r"q=\(([-0-9.]+),([-0-9.]+),([-0-9.]+),([-0-9.]+)\)", out)
        check(f"[{mode}] layer 抓到 3 帧", len(frames) == 3, f"got {len(frames)}")
        check(f"[{mode}] 转发给下一层时推进了 nextInfo",
              "nextInfo=nullptr(ok)" in out and "UNEXPECTED" not in out,
              "见 fake-loader 输出")

        mface = re.search(r"systemProps=(-?\d+) eye=(\d+) lip=(\d+)", out)
        check(f"[{mode}] 系统属性报告面部追踪可用",
              mface is not None and mface.group(2) == "1" and mface.group(3) == "1",
              mface.group(0) if mface else "无输出")
        for kind in ("eye", "lip"):
            m = re.search(rf"{kind}: create=(-?\d+) get=(-?\d+) active=(\d+) small=(-?\d+) "
                          r"w0=([-0-9.]+) w1=([-0-9.]+) w3=([-0-9.]+) w13=([-0-9.]+)", out)
            check(f"[{mode}] {kind} tracker 创建/读取成功",
                  m is not None and m.group(1) == "0" and m.group(2) == "0",
                  m.group(0) if m else "无输出")
            check(f"[{mode}] {kind} isActive=1", m is not None and m.group(3) == "1")
            check(f"[{mode}] {kind} expressionCount 不足时 SIZE_INSUFFICIENT",
                  m is not None and m.group(4) == "-11")   # XR_ERROR_SIZE_INSUFFICIENT
            m2 = re.search(rf"{kind}: afterDestroy=(-?\d+)", out)
            check(f"[{mode}] {kind} 销毁后句柄失效",
                  m2 is not None and m2.group(1) == "-12",  # XR_ERROR_HANDLE_INVALID
                  m2.group(0) if m2 else "无输出")
            if kind == "lip" and m is not None:
                check(f"[{mode}] 下颌张开 0.5 传到 HTC JAW_OPEN",
                      abs(float(m.group(7)) - 0.5) < 0.06, f"w3={m.group(7)}")
        if frames:
            active = all(f[0] == "1" for f in frames)
            valid = all((int(f[1], 16) & 0x3) == 0x3 for f in frames)
            nonidentity = any(abs(float(f[6]) - 1.0) > 1e-3 for f in frames)
            check(f"[{mode}] isActive 全为 1", active, str([f[0] for f in frames]))
            check(f"[{mode}] locationFlags 含 valid 位", valid, str([f[1] for f in frames]))
            f0 = frames[0]
            x, y, z, w = (float(f0[3]), float(f0[4]), float(f0[5]), float(f0[6]))
            check(f"[{mode}] 注视已按头部姿态合成到 LOCAL（期望 yaw=-90°）",
                  abs(y + 0.7071) < 0.02 and abs(w - 0.7071) < 0.02,
                  f"q=({x:.3f},{y:.3f},{z:.3f},{w:.3f})")


    # ---------------- 32 位：x86 层 DLL + x86 stub 运行时 ----------------
    # 同一份 layer.cpp 编出来的 bin\win32\OSC2GazeLayer.dll；32 位游戏（四视图等）走这条路。
    exe32 = os.path.join(HERE, "fake_loader32.exe")
    stub32 = os.path.join(HERE, "xrstub32.dll")
    layer32 = os.path.normpath(os.path.join(HERE, "..", "..", "openxr_layer", "bin", "win32",
                                            "OSC2GazeLayer.dll"))
    if os.path.isfile(exe32) and os.path.isfile(stub32) and os.path.isfile(layer32):
        print("\n===== 32 位（x86 层 DLL）=====")
        import socket as _socket
        with _socket.socket(_socket.AF_INET, _socket.SOCK_DGRAM) as _s:
            send_face(_s, "/avatar/parameters/v2/JawOpen", 0.5)
        time.sleep(0.3)
        env32 = dict(os.environ)
        env32["XRSTUB_LOG"] = os.path.join(HERE, "stub32.log")
        env32.pop("XRSTUB_CREATE_SPACE_FAIL", None)
        proc32 = subprocess.run([exe32, layer32, "xrstub32.dll"], cwd=HERE, capture_output=True,
                                text=True, errors="replace", timeout=60, env=env32)
        out32 = (proc32.stdout or "") + (proc32.stderr or "")
        print("\n".join(out32.strip().splitlines()[-6:]))

        frames32 = re.findall(r"frame \d+: isActive=(\d+) flags=0x([0-9a-f]+) \(res=(-?\d+)\) "
                              r"q=\(([-0-9.]+),([-0-9.]+),([-0-9.]+),([-0-9.]+)\)", out32)
        check("[32位] layer 抓到 3 帧", len(frames32) == 3, f"got {len(frames32)}")
        check("[32位] 转发给下一层时推进了 nextInfo",
              "nextInfo=nullptr(ok)" in out32 and "UNEXPECTED" not in out32, "见 fake-loader 输出")
        mface32 = re.search(r"systemProps=(-?\d+) eye=(\d+) lip=(\d+)", out32)
        check("[32位] 系统属性报告面部追踪可用",
              mface32 is not None and mface32.group(2) == "1" and mface32.group(3) == "1",
              mface32.group(0) if mface32 else "无输出")
        for kind in ("eye", "lip"):
            m = re.search(rf"{kind}: create=(-?\d+) get=(-?\d+) active=(\d+) small=(-?\d+) "
                          r"w0=([-0-9.]+) w1=([-0-9.]+) w3=([-0-9.]+) w13=([-0-9.]+)", out32)
            check(f"[32位] {kind} tracker 创建/读取成功",
                  m is not None and m.group(1) == "0" and m.group(2) == "0",
                  m.group(0) if m else "无输出")
            check(f"[32位] {kind} isActive=1", m is not None and m.group(3) == "1")
            m2 = re.search(rf"{kind}: afterDestroy=(-?\d+)", out32)
            check(f"[32位] {kind} 销毁后句柄失效", m2 is not None and m2.group(1) == "-12")
        if frames32:
            check("[32位] isActive 全为 1", all(f[0] == "1" for f in frames32))
            f0 = frames32[0]
            x, y, z, w = (float(f0[3]), float(f0[4]), float(f0[5]), float(f0[6]))
            check("[32位] 注视已按头部姿态合成到 LOCAL（期望 yaw=-90°）",
                  abs(y + 0.7071) < 0.02 and abs(w - 0.7071) < 0.02,
                  f"q=({x:.3f},{y:.3f},{z:.3f},{w:.3f})")
    else:
        print("  skip 32 位检查（先跑 tests/xrstub/build.bat 生成 fake_loader32.exe / xrstub32.dll）")

    sim.stop()
    bridge.close()

    log_path = os.path.join(os.environ.get("LOCALAPPDATA", ""), "OSC2Gaze", "openxr_layer.log")
    try:
        with open(log_path, "r", encoding="utf-8", errors="replace") as fh:
            log = fh.read()
        check("日志里登记了 gaze space（真实或合成）",
              ("gaze action space" in log) or ("synthetic gaze space" in log))
        check("日志里出现 gaze state -> active", "gaze state -> active" in log)
    except OSError as exc:
        # 有 OpenXR 应用正开着（独占打开日志）时读不到，不算失败
        print(f"  skip 日志检查（{exc.__class__.__name__}：有 OpenXR 应用占着日志）")

    print(f"\n失败 {FAIL}")
    return 0 if FAIL == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
