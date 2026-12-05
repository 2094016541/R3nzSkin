@echo off
REM Build the self-clean feasibility probe (ASCII only, CRLF).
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
    echo [FAIL] Visual Studio C++ tools not found
    exit /b 1
)

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
    echo [FAIL] vcvars64.bat failed
    exit /b 1
)

pushd "%~dp0"

echo [1/1] selfclean_probe.exe
cl /nologo /utf-8 /MT /O2 /W3 /EHsc /Fo:"%OUT%\selfclean_probe.obj" /Fe:"%OUT%\selfclean_probe.exe" selfclean_probe.cpp advapi32.lib
if errorlevel 1 goto fail

popd
del /q "%OUT%\selfclean_probe.obj" >nul 2>&1

echo.
echo BUILD OK -^> %OUT%\selfclean_probe.exe
for %%f in ("%OUT%\selfclean_probe.exe") do if exist "%%~f" for %%s in ("%%~f") do echo   selfclean_probe.exe  %%~zs bytes
exit /b 0

:fail
popd
echo.
echo BUILD FAILED
exit /b 1
