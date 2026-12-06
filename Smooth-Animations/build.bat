@echo off
setlocal
set "output=SmoothAnimations.exe"
if not "%2"=="" goto :usage
if /i "%~1"=="staged" (
    set "output=build\SmoothAnimations.exe"
) else if not "%1"=="" (
    goto :usage
)
where cl.exe >nul 2>&1
if errorlevel 1 (
    echo Run build.bat from the x64 Native Tools Command Prompt for Visual Studio.
    exit /b 1
)
where fxc.exe >nul 2>&1
if errorlevel 1 (
    echo The Windows SDK shader compiler fxc.exe must be on PATH.
    exit /b 1
)
pushd "%~dp0" || exit /b 1
if not exist build mkdir build
fxc /nologo /T vs_4_0 /E shape /O3 /Qstrip_reflect /Qstrip_debug /Fh build\genie_vs.h /Vn GenieVertex src\genie.hlsl || goto :failed
fxc /nologo /T ps_4_0 /E color /O3 /Qstrip_reflect /Qstrip_debug /Fh build\genie_ps.h /Vn GeniePixel src\genie.hlsl || goto :failed
cl /nologo /EHsc /std:c++17 /O2 /W4 /MT /DWINVER=0x0A00 /D_WIN32_WINNT=0x0A00 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN ^
  /Ibuild /Fobuild\ /Fe"%output%" src\main.cpp src\graphics.cpp ^
  /link user32.lib gdi32.lib advapi32.lib ole32.lib oleaut32.lib uuid.lib ^
  dwmapi.lib
set "result=%errorlevel%"
popd
exit /b %result%

:failed
popd
exit /b 1

:usage
echo Usage: build.bat [staged]
exit /b 1
