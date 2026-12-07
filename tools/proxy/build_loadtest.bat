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

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" ( echo [FAIL] vswhere.exe not found & exit /b 1 )
set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if "%VSPATH%"=="" ( echo [FAIL] Visual Studio with C++ tools not found & exit /b 1 )

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 ( echo [FAIL] vcvars64.bat failed & exit /b 1 )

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
