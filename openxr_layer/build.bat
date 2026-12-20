@echo off
rem ============================================================
rem  Build OSC2Gaze OpenXR API layer (OSC2GazeLayer.dll)
rem  and the console self-test (layertest.exe). MSVC x64.
rem  Run from bash with:  cmd //c build.bat
rem ============================================================
setlocal
cd /d "%~dp0"
if not exist bin mkdir bin

call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo [build] vcvars64.bat failed
    exit /b 1
)

echo [build] bin\OSC2GazeLayer.dll
cl /nologo /LD /MT /std:c++17 /O2 /EHsc /utf-8 /D_CRT_SECURE_NO_WARNINGS /DNDEBUG ^
   /Fo"bin\\" ^
   /I..\third_party\openxr ^
   src\log.cpp src\gaze.cpp src\layer.cpp ^
   /link /DEF:exports.def /OUT:bin\OSC2GazeLayer.dll
if errorlevel 1 (
    echo [build] layer DLL failed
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

echo [build] OK
rem remove linker leftovers (import lib / exp are not needed for a loader layer)
if exist log.lib del /q log.lib
if exist log.exp del /q log.exp
exit /b 0
