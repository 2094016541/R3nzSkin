@echo off
REM Build R3nzSkin.exe (single GUI program: status + clean). ASCII only, CRLF.
setlocal
set "ROOT=%~dp0..\.."
for %%i in ("%ROOT%") do set "ROOT=%%~fi"
set "OUT=%ROOT%\artifacts"
if not exist "%OUT%" mkdir "%OUT%"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if "%VSPATH%"=="" ( echo [FAIL] VS tools not found & exit /b 1 )

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 ( echo [FAIL] vcvars64 failed & exit /b 1 )

pushd "%~dp0"

echo [1/3] resource compile (icon + version info)
rc /nologo /fo "%OUT%\_r3nz.res" injector.rc
if errorlevel 1 goto fail

echo [2/3] compile injector_gui.cpp
cl /nologo /utf-8 /MT /O2 /W3 /EHsc /D_UNICODE /DUNICODE /Fo:"%OUT%\_r3nz_gui.obj" /c injector_gui.cpp
if errorlevel 1 goto fail

echo [3/3] link R3nzSkin.exe
REM Link to a staging path, then move into place.
REM Reason: antivirus real-time scanning (or a still-open GUI window) can hold a
REM handle on the target exe for a few seconds, making link.exe fail with LNK1104.
REM A failed link also DELETES its output, so never point it at the product path.
set "STAGE=%OUT%\_stage"
if not exist "%STAGE%" mkdir "%STAGE%"
link /nologo /OUT:"%STAGE%\R3nzSkin.exe" /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup ^
  "%OUT%\_r3nz_gui.obj" "%OUT%\_r3nz.res" ^
  comctl32.lib user32.lib gdi32.lib shell32.lib advapi32.lib kernel32.lib version.lib
if errorlevel 1 goto fail

REM Retry the move: a transient AV scan on the freshly written exe is normal.
REM Use ping for the delay, not timeout: timeout needs console stdin and fails
REM under output redirection ("Input redirection is not supported").
set "MOVED="
for /L %%r in (1,1,10) do (
    if not defined MOVED (
        move /y "%STAGE%\R3nzSkin.exe" "%OUT%\R3nzSkin.exe" >nul 2>&1
        if not errorlevel 1 set "MOVED=1"
        if not defined MOVED ping -n 2 127.0.0.1 >nul 2>&1
    )
)
if not defined MOVED (
    echo [FAIL] cannot replace %OUT%\R3nzSkin.exe ^(close the GUI / retry after AV scan^)
    goto fail
)

popd
del /q "%OUT%\_r3nz_gui.obj" >nul 2>&1
del /q "%OUT%\_r3nz.res" >nul 2>&1

echo.
echo BUILD OK -^> %OUT%\R3nzSkin.exe
for %%f in ("%OUT%\R3nzSkin.exe") do if exist "%%~f" for %%s in ("%%~f") do echo   R3nzSkin.exe  %%~zs bytes
exit /b 0

:fail
popd
echo.
echo BUILD FAILED
exit /b 1
