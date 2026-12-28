@echo off
REM ============================================================
REM  Build keepalive.exe (R3nzSkin injector: native Win32 GUI + watchdog).
REM  ASCII only, CRLF. Output: artifacts\keepalive\keepalive.exe
REM  Release zip ships this exe as R3nzSkin注入程序.exe (see stage_release.ps1).
REM
REM  Usage:
REM    tools\keepalive\build_keepalive.bat          incremental build
REM    tools\keepalive\build_keepalive.bat clean    wipe intermediates + output
REM ============================================================

setlocal
set "ROOT=%~dp0..\.."
for %%i in ("%ROOT%") do set "ROOT=%%~fi"
set "OUT=%ROOT%\artifacts\keepalive"
set "OBJ=%ROOT%\artifacts\_tools\obj_keepalive"

if /i "%~1"=="clean" (
    echo [clean] removing intermediates and output
    if exist "%OBJ%" rmdir /s /q "%OBJ%"
    if exist "%OUT%\keepalive.exe" del /q "%OUT%\keepalive.exe"
    echo [clean] done - run without arguments to rebuild
    exit /b 0
)

if not exist "%OUT%" mkdir "%OUT%"
if not exist "%OBJ%" mkdir "%OBJ%"

REM ---- compiler environment (same fallback as build_proxy_full.bat) ----
set "VSPATH="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
)
if not "%VSPATH%"=="" (
    call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
)

where cl.exe >nul 2>&1
if not errorlevel 1 (
    where rc.exe >nul 2>&1
    if not errorlevel 1 goto env_ready
)

echo [WARN] vcvars gave no usable toolchain (reg.exe blocked?); using fixed paths.
set "MSVC="
if not "%VSPATH%"=="" (
    for /d %%d in ("%VSPATH%\VC\Tools\MSVC\*") do set "MSVC=%%~d"
)
if not defined MSVC (
    for %%r in ("C:\Program Files\Microsoft Visual Studio" "C:\Program Files (x86)\Microsoft Visual Studio" "D:\Microsoft Visual Studio" "E:\Microsoft Visual Studio" "F:\Microsoft Visual Studio") do (
        if exist "%%~r" (
            for /d %%v in ("%%~r\*") do (
                if exist "%%~v\VC\Tools\MSVC" (
                    for /d %%d in ("%%~v\VC\Tools\MSVC\*") do set "MSVC=%%~d"
                )
            )
        )
    )
)
if not defined MSVC ( echo [FAIL] MSVC toolset not found & exit /b 1 )

set "SDKROOT="
for %%r in ("C:\Program Files (x86)\Windows Kits\10" "C:\Program Files\Windows Kits\10" "D:\Windows Kits\10" "E:\Windows Kits\10" "F:\Windows Kits\10") do (
    if not defined SDKROOT if exist "%%~r\Include" set "SDKROOT=%%~r"
)
if not defined SDKROOT ( echo [FAIL] Windows SDK not found & exit /b 1 )
set "SDKVER="
for /d %%d in ("%SDKROOT%\Include\*") do set "SDKVER=%%~nxd"
if not defined SDKVER ( echo [FAIL] Windows SDK version not found & exit /b 1 )

set "PATH=%MSVC%\bin\Hostx64\x64;%SDKROOT%\bin\%SDKVER%\x64;%PATH%"
set "INCLUDE=%MSVC%\include;%SDKROOT%\Include\%SDKVER%\ucrt;%SDKROOT%\Include\%SDKVER%\um;%SDKROOT%\Include\%SDKVER%\shared;%SDKROOT%\Include\%SDKVER%\winrt;%SDKROOT%\Include\%SDKVER%\cppwinrt"
set "LIB=%MSVC%\lib\x64;%SDKROOT%\Lib\%SDKVER%\ucrt\x64;%SDKROOT%\Lib\%SDKVER%\um\x64"
echo [env] MSVC = %MSVC%
echo [env] SDK  = %SDKROOT%\%SDKVER%

:env_ready
set "CFLAGS=/nologo /utf-8 /MT /O2 /W3 /EHsc /std:c++17 /DUNICODE /D_UNICODE /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /DNDEBUG"
set "LIBS=libcpmt.lib libcmt.lib libvcruntime.lib libucrt.lib user32.lib gdi32.lib shell32.lib ole32.lib advapi32.lib version.lib"

echo [1/3] version resource
REM app.ico is referenced relative to the .rc file, so run rc from its folder.
pushd "%ROOT%\tools\keepalive"
rc /nologo /fo "%OBJ%\keepalive.res" "keepalive.rc"
set "RCERR=%ERRORLEVEL%"
popd
if not "%RCERR%"=="0" goto fail

echo [2/3] compile keepalive.cpp
cl %CFLAGS% /Fo:"%OBJ%\keepalive.obj" /c "%ROOT%\tools\keepalive\keepalive.cpp"
if errorlevel 1 goto fail

echo [3/3] link keepalive.exe
link /nologo /SUBSYSTEM:WINDOWS /OUT:"%OBJ%\keepalive.exe" "%OBJ%\keepalive.obj" "%OBJ%\keepalive.res" %LIBS%
if errorlevel 1 goto fail

copy /y "%OBJ%\keepalive.exe" "%OUT%\keepalive.exe" >nul
if errorlevel 1 goto fail

echo.
echo BUILD OK -^> %OUT%\keepalive.exe
for %%f in ("%OUT%\keepalive.exe") do for %%s in ("%%~f") do echo   keepalive.exe  %%~zs bytes
exit /b 0

:fail
echo.
echo BUILD FAILED
exit /b 1
