@echo off
rem ============================================================
rem  Build the OSC2Gaze OpenXR API layer:
rem    bin\OSC2GazeLayer.dll          x64  (openxr_layer.json)
rem    bin\win32\OSC2GazeLayer.dll    x86  (openxr_layer_x86.json, 32-bit apps)
rem    bin\layertest.exe              x64 console self-test
rem  Run from bash:  MSYS_NO_PATHCONV=1 cmd /c ".\openxr_layer\build.bat"
rem ============================================================
setlocal
cd /d "%~dp0"
if not exist bin mkdir bin
if not exist bin\win32 mkdir bin\win32

set "VSDIR=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build"
call "%VSDIR%\vcvars64.bat" >nul
if errorlevel 1 (
    echo [build] vcvars64.bat failed
    exit /b 1
)

echo [build] bin\OSC2GazeLayer.dll (x64)
cl /nologo /LD /MT /std:c++17 /O2 /EHsc /utf-8 /D_CRT_SECURE_NO_WARNINGS /DNDEBUG ^
   /Fo"bin\\" ^
   /I..\third_party\openxr ^
   src\log.cpp src\gaze.cpp src\layer.cpp ^
   /link /DEF:exports.def /OUT:bin\OSC2GazeLayer.dll
if errorlevel 1 (
    echo [build] x64 layer DLL failed
    exit /b 1
)

echo [build] bin\layertest.exe
cl /nologo /MT /std:c++17 /O2 /EHsc /utf-8 /D_CRT_SECURE_NO_WARNINGS /DNDEBUG ^
   /Fo"bin\\" ^
   src\layertest.cpp ^
   /Fe:bin\layertest.exe
if errorlevel 1 (
    echo [build] layertest failed
    exit /b 1
)

call "%VSDIR%\vcvars32.bat" >nul
if errorlevel 1 (
    echo [build] vcvars32.bat failed
    exit /b 1
)

echo [build] bin\win32\OSC2GazeLayer.dll (x86)
cl /nologo /LD /MT /std:c++17 /O2 /EHsc /utf-8 /D_CRT_SECURE_NO_WARNINGS /DNDEBUG ^
   /Fo"bin\win32\\" ^
   /I..\third_party\openxr ^
   src\log.cpp src\gaze.cpp src\layer.cpp ^
   /link /DEF:exports.def /OUT:bin\win32\OSC2GazeLayer.dll
if errorlevel 1 (
    echo [build] x86 layer DLL failed
    exit /b 1
)

echo [build] OK
if exist log.lib del /q log.lib
if exist log.exp del /q log.exp
exit /b 0
