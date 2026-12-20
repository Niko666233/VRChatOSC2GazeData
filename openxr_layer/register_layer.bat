@echo off
setlocal EnableExtensions
chcp 936 >nul
rem ============================================================
rem  OSC2Gaze OpenXR API 层注册（写入 HKLM，需要管理员）
rem
rem  为什么是 HKLM：以管理员身份运行的 OpenXR 应用只读 HKLM 的
rem  Implicit 层，HKCU 里的层对它等于不存在。
rem  为什么排最后：隐式层顺序 = 注册表值写入顺序，靠前的层离应用更近；
rem  我们提供 XR_EXT_eye_gaze_interaction，消费它的层（Quad-Views-Foveated、
rem  OpenXR-Toolkit）必须在我们上面才调得到我们的实现，所以追加到末尾。
rem  同时写 64 位与 32 位(WOW6432Node)两份：32 位应用读 32 位那份清单，
rem  清单指向 bin\win32\OSC2GazeLayer.dll（x86 编译的同源代码）。
rem  清单和 DLL 会复制到 C:\Program Files\OSC2Gaze\openxr_layer 再注册。
rem ============================================================
echo 正在注册 OpenXR API 层（64 位 + 32 位，会弹 UAC 提示）...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0layer_registry.ps1" -Action register -Manifest "%~dp0openxr_layer.json"
if errorlevel 1 (
    echo [失败] 注册未完成。可手动右键“以管理员身份运行”本脚本。
    if not defined OSC2GAZE_NOPAUSE pause
    exit /b 1
)
if not defined OSC2GAZE_NOPAUSE pause
exit /b 0
