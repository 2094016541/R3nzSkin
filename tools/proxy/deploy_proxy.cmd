@echo off
REM ============================================================
REM  hid.dll proxy  ----  DEPLOY / RECOVER / STATUS
REM
REM  ASCII only. The game directory is AUTO-DETECTED so that this
REM  file never has to contain non-ASCII path characters (the CJK
REM  install path gets mangled by codepage conversion otherwise).
REM
REM    deploy_proxy.cmd --deploy    put hid.dll into the game dir
REM    deploy_proxy.cmd --recover   remove it again (ALWAYS do this)
REM    deploy_proxy.cmd --status    show whether it is installed
REM
REM  Run as administrator for --deploy / --recover.
REM ============================================================

setlocal enabledelayedexpansion
set "HERE=%~dp0"
REM Resolve the proxy from the real build output. This script sits in tools\proxy,
REM but the product DLL lives in artifacts\proxy (GUI copies it from there).
REM Prefer the artifacts copy; fall back to a local one for ad-hoc builds.
set "SRC=%HERE%..\..\artifacts\proxy\hid.dll"
if not exist "%SRC%" set "SRC=%HERE%hid.dll"
set "GAMEDIR="

REM ---- auto-detect: the directory holding League of Legends.exe ----
REM 1) from the running process (most reliable)
for /f "usebackq delims=" %%p in (`powershell -NoProfile -Command "(Get-Process -Name 'League of Legends' -ErrorAction SilentlyContinue | Select-Object -First 1).Path"`) do (
    if not defined GAMEDIR set "GAMEDIR=%%~dp_p"
)
REM 2) from the WeGame install root, scanning for the exe
if not defined GAMEDIR (
    for /f "usebackq delims=" %%p in (`powershell -NoProfile -Command "Get-ChildItem -Path 'D:\Game','C:\Program Files','D:\Program Files' -Filter 'League of Legends.exe' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty DirectoryName"`) do (
        if not defined GAMEDIR set "GAMEDIR=%%p"
    )
)

if not defined GAMEDIR (
    echo [FAIL] could not locate the game directory automatically.
    echo        Start the game once, or pass the path explicitly:
    echo          %~nx0 --deploy "X:\path\to\Game"
    exit /b 1
)
REM strip trailing backslash
if "%GAMEDIR:~-1%"=="\" set "GAMEDIR=%GAMEDIR:~0,-1%"

set "DST=%GAMEDIR%\hid.dll"
set "BAK=%GAMEDIR%\hid.dll.r3nz_backup"

REM allow explicit override:  --deploy "path"
if not "%~2"=="" (
    set "GAMEDIR=%~2"
    set "DST=%GAMEDIR%\hid.dll"
    set "BAK=%GAMEDIR%\hid.dll.r3nz_backup"
)

if "%~1"=="" goto usage
if /i "%~1"=="--status" goto status
if /i "%~1"=="--recover" goto recover
if /i "%~1"=="--deploy" goto deploy
if /i "%~1"=="--cleanup-on" goto cleanup_on
if /i "%~1"=="--cleanup-off" goto cleanup_off
goto usage

:status
echo game dir : "%GAMEDIR%"
if not exist "%GAMEDIR%" (
    echo [FAIL] game dir does not exist
    exit /b 1
)
if exist "%DST%" (
    for %%f in ("%DST%") do echo [INSTALLED] hid.dll  %%~zs bytes  %%~tf
) else (
    echo [absent] hid.dll is NOT in the game dir  ^(clean state^)
)
if exist "%BAK%" echo [info] leftover backup: "%BAK%"
echo.
echo heartbeat files (opt-in: set R3NZSKIN_DIAG_LOG=1 before launching the game):
dir /b "%TEMP%\r3nz_proxy_attach_*.log" 2>nul || echo   (none)
exit /b 0

:deploy
if not exist "%GAMEDIR%" (
    echo [FAIL] game dir not found: "%GAMEDIR%"
    exit /b 1
)
if not exist "%SRC%" (
    echo [FAIL] source not found: "%SRC%"
    echo        run tools\proxy\build_proxy.bat first
    exit /b 1
)

tasklist /fi "imagename eq League of Legends.exe" 2>nul | find /i "League of Legends.exe" >nul
if not errorlevel 1 (
    echo [FAIL] League of Legends.exe is running. Close the game first.
    exit /b 1
)

echo.
echo === DEPLOYING hid.dll proxy ===
echo source : "%SRC%"
echo target : "%DST%"
echo.
echo This places a file into the game install directory.
echo   * the game will load OUR hid.dll instead of System32\hid.dll
echo   * all 44 real exports are forwarded 1:1 to the system DLL
echo   * fully reversible: run --recover afterwards
echo.
choice /c YN /m "Proceed"
if errorlevel 2 exit /b 1
echo.

if exist "%DST%" (
    echo [info] existing hid.dll found, backing it up first
    copy /y "%DST%" "%BAK%" >nul
)

copy /y "%SRC%" "%DST%" >nul
if errorlevel 1 (
    echo [FAIL] copy failed - run this as administrator
    exit /b 1
)
for %%f in ("%DST%") do echo [OK] installed  %%~zs bytes
echo.
echo NEXT STEPS:
echo   1. start the game and enter a TRAINING GAME
echo   2. play ~30 seconds so HID input paths are exercised
echo   3. diagnostic logs are OFF by default. To get the proxy heartbeat,
echo      set R3NZSKIN_DIAG_LOG=1 in the environment that launches the game,
echo      then check the single location (no fallback):
echo        dir "%%TEMP%%\r3nz_proxy_attach_*.log"
echo      file r3nz_proxy_attach_^<gamepid^>.log present  =  PROXY LOADED
echo   4. close the game, then:  %~nx0 --recover
echo.
exit /b 0

:recover
echo.
echo === RECOVERING ===
if exist "%DST%" (
    del /f /q "%DST%"
    if exist "%DST%" (
        echo [FAIL] could not delete - is the game still running?
        exit /b 1
    )
    echo [OK] removed "%DST%"
) else (
    echo [info] nothing to remove
)
if exist "%BAK%" (
    copy /y "%BAK%" "%DST%" >nul
    del /f /q "%BAK%"
    echo [OK] restored original from backup
) else (
    echo [info] no backup existed ^(game shipped no hid.dll, clean is correct^)
)
echo.
echo game directory restored to original state.
echo.
exit /b 0

:cleanup_on
echo 1 > "%TEMP%\r3nz_proxy_cleanup.flag"
echo [OK] self-cleanup ENABLED ^(flag: %%TEMP%%\r3nz_proxy_cleanup.flag^)
echo.
echo WARNING - read docs\10 section 11.5 before using this.
echo Self-cleanup spawns cmd.exe from inside the game process, which is a
echo MORE visible behaviour than leaving a static file in place.
echo.
exit /b 0

:cleanup_off
del /q "%TEMP%\r3nz_proxy_cleanup.flag" 2>nul
echo [OK] self-cleanup DISABLED ^(recommended default^)
exit /b 0

:usage
echo.
echo usage: %~nx0 --deploy [gamedir] ^| --recover [gamedir] ^| --status [gamedir]
echo        %~nx0 --cleanup-on ^| --cleanup-off
echo.
exit /b 1
