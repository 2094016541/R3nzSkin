@echo off
REM Build the minimal hook probe. ASCII only on purpose (no codepage traps).
REM Output goes to artifacts\_probe\ so it never collides with _run* artifacts.

setlocal
set "ROOT=%~dp0..\.."
for %%i in ("%ROOT%") do set "ROOT=%%~fi"
set "OUT=%ROOT%\artifacts\_probe"
if not exist "%OUT%" mkdir "%OUT%"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [FAIL] vswhere.exe not found
    exit /b 1
)
set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if "%VSPATH%"=="" (
    echo [FAIL] Visual Studio with C++ tools not found
    exit /b 1
)

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
    echo [FAIL] vcvars64.bat failed
    exit /b 1
)

pushd "%~dp0"

echo [1/5] hookprobe.dll  static CRT, no D3DCOMPILER, no MSVCP
cl /nologo /utf-8 /MT /O2 /LD /Fe:"%OUT%\hookprobe.dll" hookprobe.cpp user32.lib
if errorlevel 1 goto fail

echo [2/5] hookprobe_crt.dll  DYNAMIC CRT (/MD) - replicates _run5 dependency set
cl /nologo /utf-8 /MD /O2 /LD /EHsc /Fe:"%OUT%\hookprobe_crt.dll" hookprobe_crt.cpp user32.lib
if errorlevel 1 goto fail

echo [3/5] hook_probe.exe static CRT
cl /nologo /utf-8 /MT /O2 /EHsc /Fe:"%OUT%\hook_probe.exe" hook_probe.cpp user32.lib advapi32.lib psapi.lib
if errorlevel 1 goto fail

echo [4/5] testhost.exe   static CRT, plain Win32 message loop
cl /nologo /utf-8 /MT /O2 /Fe:"%OUT%\testhost.exe" testhost.cpp user32.lib
if errorlevel 1 goto fail

echo [5/5] inject_probe.exe  cross-process primitives + integrity levels
cl /nologo /utf-8 /MT /O2 /EHsc /Fe:"%OUT%\inject_probe.exe" inject_probe.cpp user32.lib advapi32.lib psapi.lib
if errorlevel 1 goto fail

popd
del /q *.obj >nul 2>&1
del /q *.exp *.lib >nul 2>&1

echo.
echo BUILD OK -^> %OUT%
for %%f in ("%OUT%\hookprobe.dll" "%OUT%\hookprobe_crt.dll" "%OUT%\hook_probe.exe" "%OUT%\testhost.exe" "%OUT%\inject_probe.exe") do (
    if exist "%%~f" for %%s in ("%%~f") do echo   %%~nxf  %%~zs bytes
)
exit /b 0

:fail
popd
echo.
echo BUILD FAILED
exit /b 1
