@echo off
REM Build the section-mapping probe (NtMapViewOfSection route).
REM ASCII only on purpose. Output goes to artifacts\_probe\.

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

echo [1/2] hookprobe.dll  (payload, static CRT, 2 imports)
cl /nologo /utf-8 /MT /O2 /LD /Fe:"%OUT%\hookprobe.dll" hookprobe.cpp user32.lib
if errorlevel 1 goto fail

echo [2/2] mapview_probe.exe  (section mapping + remote PEB/Ldr parse)
cl /nologo /utf-8 /MT /O2 /EHsc /W3 /Fe:"%OUT%\mapview_probe.exe" mapview_probe.cpp user32.lib advapi32.lib psapi.lib
if errorlevel 1 goto fail

popd
del /q *.obj >nul 2>&1
del /q *.exp *.lib >nul 2>&1

echo.
echo BUILD OK -^> %OUT%
for %%f in ("%OUT%\hookprobe.dll" "%OUT%\mapview_probe.exe") do (
    if exist "%%~f" for %%s in ("%%~f") do echo   %%~nxf  %%~zs bytes
)
exit /b 0

:fail
popd
echo.
echo BUILD FAILED
exit /b 1
