@echo off
REM ============================================================
REM  Build the load-test harness: artifacts\_tools\loadtest_full.exe
REM
REM  Why this script exists
REM  ----------------------
REM  tools\proxy\loadtest_full.cpp is the ONLY way to prove the merged
REM  hid.dll can be loaded without breaking HID forwarding. Before this
REM  script existed the exe was produced by hand, so a fresh clone could
REM  not reproduce the verification step at all -- the artifact was there
REM  but nothing in the repo could regenerate it.
REM
REM  Run it AFTER build_proxy_full.bat: the harness defaults to
REM  artifacts\proxy\hid.dll.
REM
REM  Usage:
REM    tools\proxy\build_loadtest.bat
REM    artifacts\_tools\loadtest_full.exe
REM    artifacts\_tools\loadtest_full.exe <path-to-hid.dll>
REM
REM  Exit code 0 = all checks passed. ASCII only, CRLF.
REM ============================================================

setlocal
set "ROOT=%~dp0..\.."
for %%i in ("%ROOT%") do set "ROOT=%%~fi"
set "OUT=%ROOT%\artifacts\_tools"
if not exist "%OUT%" mkdir "%OUT%"

set "VSPATH="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
)

where cl.exe >nul 2>&1
if not errorlevel 1 (
    where link.exe >nul 2>&1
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
pushd "%ROOT%\tools\proxy"

REM /MT matches the DLL so the harness has no CRT redistributable dependency.
REM The source uses <string>, so the static C++ runtime is required.
set "CFLAGS=/nologo /utf-8 /MT /O2 /W3 /EHsc /std:c++latest /D_UNICODE /DUNICODE /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /DNDEBUG"
set "LIBS=libcpmt.lib libcmt.lib libvcruntime.lib libucrt.lib advapi32.lib"

echo [1/2] compile loadtest_full.cpp
cl %CFLAGS% /Fo:"%OUT%\loadtest_full.obj" /c loadtest_full.cpp
if errorlevel 1 goto fail

echo [2/2] link loadtest_full.exe
REM /SUBSYSTEM:CONSOLE because it uses wmain and prints a report.
link /nologo /OUT:"%OUT%\loadtest_full.exe" /SUBSYSTEM:CONSOLE ^
  "%OUT%\loadtest_full.obj" %LIBS%
if errorlevel 1 goto fail

REM The .obj is an intermediate; keep the output directory clean.
del /q "%OUT%\loadtest_full.obj" >nul 2>&1

popd

echo.
echo LOADTEST OK -^> %OUT%\loadtest_full.exe
for %%f in ("%OUT%\loadtest_full.exe") do echo   loadtest_full.exe  %%~zf bytes
exit /b 0

:fail
popd
echo.
echo LOADTEST BUILD FAILED
exit /b 1
