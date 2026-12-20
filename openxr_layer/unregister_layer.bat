@echo off
setlocal EnableExtensions
chcp 936 >nul
rem ============================================================
rem  注销 OSC2Gaze OpenXR API 层：从 HKLM 64 位、HKLM 32 位(WOW6432Node)
rem  与 HKCU 中移除本层条目，并删除复制的安装目录（需要管理员）
rem ============================================================
echo 正在注销 OpenXR API 层（会弹 UAC 提示）...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0layer_registry.ps1" -Action unregister -Manifest "%~dp0openxr_layer.json"
if errorlevel 1 (
    echo [失败] 注销未完成。可手动右键“以管理员身份运行”本脚本。
    if not defined OSC2GAZE_NOPAUSE pause
    exit /b 1
)
if not defined OSC2GAZE_NOPAUSE pause
exit /b 0
