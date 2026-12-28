@echo off
REM ============================================================
REM  Verify the self-cleanup path end to end (ASCII only, CRLF).
REM
REM  Steps:
REM    1. create an isolated test dir
REM    2. copy hid.dll + proxy_selftest.exe into it
REM    3. drop the cleanup flag so the DLL arms its cleanup
REM    4. run the selftest (this loads hid.dll as a proxy)
REM    5. wait, then check whether hid.dll is GONE
REM
REM  This never touches the real game directory.
REM  R1: heartbeat logs are opt-in; this script sets R3NZSKIN_DIAG_LOG=1
REM  only for the selftest process so the heartbeat tail below is shown.
REM ============================================================

setlocal
set "ROOT=%~dp0..\.."
for %%i in ("%ROOT%") do set "ROOT=%%~fi"
set "OUT=%ROOT%\artifacts\_probe"
set "T=%TEMP%\r3nz_selfclean_test"

if not exist "%OUT%\hid.dll" (
    echo [FAIL] hid.dll missing - run build_proxy.bat first
    exit /b 1
)

rmdir /s /q "%T%" 2>nul
mkdir "%T%" 2>nul
copy /y "%OUT%\hid.dll" "%T%\" >nul
copy /y "%OUT%\proxy_selftest.exe" "%T%\" >nul

REM arm the cleanup
echo 1 > "%TEMP%\r3nz_proxy_cleanup.flag"
del /q "%TEMP%\r3nz_proxy_attach_*.log" 2>nul

echo ===== before =====
dir /b "%T%"

echo.
echo ===== running selftest (loads hid.dll) =====
set "R3NZSKIN_DIAG_LOG=1"
"%T%\proxy_selftest.exe" > "%OUT%\selfclean_selftest_out.txt" 2>&1
echo selftest exit=%ERRORLEVEL%

echo.
echo ===== waiting 8s for the detached cleanup to fire =====
ping -n 9 127.0.0.1 >nul

echo.
echo ===== after =====
if exist "%T%\hid.dll" (
    echo [FAIL] hid.dll STILL PRESENT - cleanup did not work
) else (
    echo [OK] hid.dll GONE - self-cleanup worked
)
dir /b "%T%"

echo.
echo ===== heartbeat tail =====
for %%f in ("%TEMP%\r3nz_proxy_attach_*.log") do type "%%~ff"

del /q "%TEMP%\r3nz_proxy_cleanup.flag" 2>nul
rmdir /s /q "%T%" 2>nul
exit /b 0
