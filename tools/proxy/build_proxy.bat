@echo off
REM ============================================================
REM  Build the hid.dll proxy probe (ASCII only, CRLF).
REM  Output: artifacts\_probe\hid.dll  (x64)
REM ============================================================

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

echo [1/2] hid.dll  (x64 proxy, static CRT)
REM Stage the link output, then copy. A failed link deletes its output - the old
REM probe DLL is test evidence and must survive a failed rebuild.
if not exist "%OUT%\_stage" mkdir "%OUT%\_stage"
cl /nologo /utf-8 /MT /O2 /LD /W3 /EHsc /Fo:"%OUT%\hid_proxy.obj" /Fe:"%OUT%\_stage\hid.dll" hid_proxy.cpp
if errorlevel 1 goto fail
copy /y "%OUT%\_stage\hid.dll" "%OUT%\hid.dll" >nul
if errorlevel 1 goto fail

echo [2/2] proxy_selftest.exe  (links against the proxy by import table)
cl /nologo /utf-8 /MT /O2 /W3 /EHsc /Fo:"%OUT%\proxy_selftest.obj" /Fe:"%OUT%\proxy_selftest.exe" proxy_selftest.cpp "%OUT%\_stage\hid.lib" setupapi.lib
if errorlevel 1 goto fail

popd
del /q "%OUT%\hid_proxy.obj" >nul 2>&1
del /q "%OUT%\proxy_selftest.obj" >nul 2>&1
del /q "%OUT%\hid.exp" >nul 2>&1

echo.
echo BUILD OK -^> %OUT%
for %%f in ("%OUT%\hid.dll" "%OUT%\proxy_selftest.exe") do if exist "%%~f" for %%s in ("%%~f") do echo   %%~nxf  %%~zs bytes
exit /b 0
:fail
popd
echo.
echo BUILD FAILED
exit /b 1
