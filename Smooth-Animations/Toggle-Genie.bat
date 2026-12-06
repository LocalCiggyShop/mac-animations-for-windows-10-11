@echo off
setlocal
if not exist "%~dp0SmoothAnimations.exe" (
    echo SmoothAnimations.exe must be in the same folder as this file.
    pause
    exit /b 1
)
if not "%2"=="" goto :usage
set "action=--toggle"
if "%1"=="" goto :run
if /i "%~1"=="off" (
    set "action=--off"
    goto :run
)
goto :usage

:run
"%~dp0SmoothAnimations.exe" %action%
if errorlevel 1 (
    pause
    exit /b 1
)
exit /b 0

:usage
echo Usage: Toggle-Genie.bat [off]
exit /b 1
