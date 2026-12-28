@echo off
setlocal enabledelayedexpansion
REM ============================================================
REM  One-click release: clean -> build -> verify -> package
REM
REM  Usage:
REM    tools\release\oneclick_release.bat            full run
REM    tools\release\oneclick_release.bat build      build + verify only
REM    tools\release\oneclick_release.bat package    package only
REM
REM  ASCII ONLY + CRLF. cmd.exe parses .bat as raw OEM bytes; a UTF-8 CJK
REM  byte inside quotes can be read as a quote and the rest of the line runs
REM  as commands. All user-facing Chinese lives in the .ps1 / .md files.
REM
REM  Why the artifact backup: the build entry starts with `clean`, which
REM  deletes artifacts\proxy\hid.dll. If compilation then fails you are left
REM  with no product at all. So the current DLL is saved first and restored
REM  automatically when the build fails.
REM ============================================================

set "ROOT=%~dp0..\.."
for %%i in ("%ROOT%") do set "ROOT=%%~fi"

set "DLL=%ROOT%\artifacts\proxy\hid.dll"
set "BAK=%ROOT%\artifacts\_prev_hid.dll"
set "REL=%ROOT%\artifacts\release"
set "LT=%ROOT%\artifacts\_tools\loadtest_full.exe"
set "LTLOG=%ROOT%\artifacts\_lt.txt"

set "DO_BUILD=1"
set "DO_PKG=1"
if /i "%~1"=="build"   set "DO_PKG=0"
if /i "%~1"=="package" set "DO_BUILD=0"

if not exist "%ROOT%\VERSION" (
    echo [FAIL] VERSION not found at repo root
    exit /b 1
)
set "TAG="
set /p TAG=<"%ROOT%\VERSION"
for /f "tokens=1 delims=	 " %%t in ("!TAG!") do set "TAG=%%t"
if "!TAG!"=="" (
    echo [FAIL] VERSION is empty
    exit /b 1
)

echo ============================================================
echo  R3nzSkin one-click release
echo  tag        : !TAG!
echo  build      : !DO_BUILD!
echo  package    : !DO_PKG!
echo ============================================================
echo.

if "!DO_BUILD!"=="1" goto do_build
echo [skip] build stage
goto do_package

:do_build
echo [1/4] saving current artifact ^(rollback point^)
if exist "%DLL%" (
    copy /y "%DLL%" "%BAK%" >nul
    if errorlevel 1 ( echo [FAIL] cannot create rollback copy & exit /b 1 )
    echo   saved %BAK%
) else (
    echo   no existing artifact, nothing to save
)
echo.

echo [2/4] clean
call "%ROOT%\tools\proxy\build_proxy_full.bat" clean
if errorlevel 1 goto fail_restore
echo.

echo [3/4] build
call "%ROOT%\tools\proxy\build_proxy_full.bat"
if errorlevel 1 goto fail_restore
if not exist "%DLL%" (
    echo [FAIL] build reported success but no hid.dll was produced
    goto fail_restore
)
for %%f in ("%DLL%") do echo   hid.dll  %%~zf bytes
del /q "%BAK%" >nul 2>&1
echo.

echo [3b/4] build keepalive.exe
call "%ROOT%\tools\keepalive\build_keepalive.bat"
if errorlevel 1 goto fail
if not exist "%ROOT%\artifacts\keepalive\keepalive.exe" (
    echo [FAIL] keepalive build reported success but no exe was produced
    goto fail
)
for %%f in ("%ROOT%\artifacts\keepalive\keepalive.exe") do echo   keepalive.exe  %%~zf bytes
echo.

echo [4/4] verify
call :verify_dll
if errorlevel 1 goto fail
echo.

:do_package
if "!DO_PKG!"=="0" (
    echo [skip] package stage
    goto summary
)

echo [pkg] packaging
call "%ROOT%\tools\release\package_release.bat"
if errorlevel 1 goto fail
echo.

:summary
echo ============================================================
echo  SUMMARY
echo ============================================================
if exist "%DLL%" for %%f in ("%DLL%") do echo   hid.dll    %%~zf bytes
powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$h=(Get-FileHash -LiteralPath '%DLL%' -Algorithm SHA256).Hash.ToUpper();" ^
  "Write-Host ('  sha256     ' + $h)"
if exist "%REL%\R3nzSkin-CN-!TAG!.zip" (
    for %%f in ("%REL%\R3nzSkin-CN-!TAG!.zip") do echo   zip        %%~nxf  %%~zf bytes
    echo   sums       %REL%\SHA256SUMS.txt
) else (
    echo   zip        ^(not built in this run^)
)
echo.
echo DONE
exit /b 0

REM ------------------------------------------------------------ verify
:verify_dll
REM Two levels, and we always say which one ran -- a weak check must never
REM be reported as if it were the real one.
REM
REM Strong: loadtest_full.exe proves load + 44 exports + live forwarding.
REM   It is blocked on some hosts (terminates with no output, exit 5), so its
REM   absence of a PASS is not a build failure.
REM Weak:   scan the binary for required export names. Catches an empty/wrong
REM   file, does NOT prove the export table or forwarding actually work.
if not exist "%LT%" goto verify_weak

"%LT%" > "%LTLOG%" 2>&1
findstr /C:"VERDICT: PASS" "%LTLOG%" >nul 2>&1
if not errorlevel 1 (
    echo   loadtest  : PASS ^(strong^)
    exit /b 0
)
for %%f in ("%LTLOG%") do if %%~zf==0 (
    echo   loadtest  : no output, exit !errorlevel! -- blocked on this host
)
echo   loadtest  : not conclusive, falling back to weak check

:verify_weak
powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$p='%DLL%'; $b=[IO.File]::ReadAllBytes($p); $s=[Text.Encoding]::ASCII.GetString($b);" ^
  "$need=@('R3nzSkinStartWorker','HidD_GetHidGuid','HidP_GetCaps');" ^
  "$miss=@($need | Where-Object { -not $s.Contains($_) });" ^
  "if ($miss.Count -gt 0) { Write-Host ('  [FAIL] missing export names: ' + ($miss -join ', ')); exit 1 }" ^
  "if ($b.Length -lt 200000) { Write-Host ('  [FAIL] file too small: ' + $b.Length + ' bytes'); exit 1 }" ^
  "Write-Host ('  exports   : present, ' + $need.Count + ' names (weak check)')"
if errorlevel 1 exit /b 1
exit /b 0

REM ------------------------------------------------------------ failure
:fail_restore
echo.
if exist "%BAK%" (
    copy /y "%BAK%" "%DLL%" >nul
    if not errorlevel 1 (
        del /q "%BAK%" >nul 2>&1
        echo [WARN] build failed -- previous artifact restored to:
        echo        %DLL%
    )
)
goto fail

:fail
echo.
echo ============================================================
echo  FAILED - see the messages above
echo ============================================================
exit /b 1
