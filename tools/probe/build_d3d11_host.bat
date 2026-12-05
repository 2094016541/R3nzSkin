@echo off
REM ============================================================
REM  Build d3d11_host.exe -- controlled D3D11 Present host used to
REM  verify that the in-place IDXGISwapChain vtable rewrite actually
REM  intercepts Present. ASCII only, CRLF.
REM
REM  Output: artifacts\_probe\d3d11_host.exe
REM ============================================================

setlocal
set "ROOT=%~dp0..\.."
for %%i in ("%ROOT%") do set "ROOT=%%~fi"
set "OUT=%ROOT%\artifacts\_probe"
if not exist "%OUT%" mkdir "%OUT%"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" ( echo [FAIL] vswhere.exe not found & exit /b 1 )
set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if "%VSPATH%"=="" ( echo [FAIL] VS with C++ tools not found & exit /b 1 )

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 ( echo [FAIL] vcvars64.bat failed & exit /b 1 )

pushd "%ROOT%\tools\probe"

echo [1/1] compiling d3d11_host.cpp
cl /nologo /utf-8 /MT /O2 /W3 /EHsc /std:c++latest /D_UNICODE /DUNICODE /DNOMINMAX ^
   /Fo:"%OUT%\d3d11_host.obj" /c d3d11_host.cpp
if errorlevel 1 goto fail

link /nologo /OUT:"%OUT%\d3d11_host.exe" "%OUT%\d3d11_host.obj" ^
   libcmt.lib libvcruntime.lib libucrt.lib ^
   d3d11.lib dxgi.lib user32.lib gdi32.lib
if errorlevel 1 goto fail

popd
echo.
echo BUILD OK -^> %OUT%\d3d11_host.exe
exit /b 0

:fail
popd
echo.
echo BUILD FAILED
exit /b 1
