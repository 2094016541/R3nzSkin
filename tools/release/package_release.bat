@echo off
REM ============================================================
REM  Package a GitHub Release: one zip users can download and use.
REM
REM  Output:  artifacts\release\R3nzSkin-CN-<tag>.zip
REM           artifacts\release\SHA256SUMS.txt
REM
REM  Usage:
REM    tools\release\package_release.bat            tag from VERSION file
REM    tools\release\package_release.bat v1.0.0     explicit tag
REM
REM  ASCII ONLY. CRLF. Do not add non-ASCII bytes to this file.
REM  cmd.exe parses .bat as raw bytes in the OEM codepage. UTF-8 CJK inside
REM  quotes can contain bytes that look like a quote once reinterpreted as
REM  GBK, at which point cmd executes the rest of the line as commands.
REM  The first draft of this script did exactly that.
REM  Chinese user-facing text lives in tools\release\install_note.txt and is
REM  copied by PowerShell, so cmd never has to read it.
REM
REM  Check this file after editing:
REM    C:\Python314\python.exe tools\release\normalize_bat.py tools\release\*.bat
REM ============================================================

setlocal enabledelayedexpansion
set "ROOT=%~dp0..\.."
for %%i in ("%ROOT%") do set "ROOT=%%~fi"

set "DLL=%ROOT%\artifacts\proxy\hid.dll"
set "NOTE=%ROOT%\tools\release\install_note.txt"
set "REL=%ROOT%\artifacts\release"
set "VERFILE=%ROOT%\VERSION"
set "STAGE=%REL%\_stage"

REM ---- resolve the tag ----------------------------------------------
set "TAG=%~1"
if "%TAG%"=="" (
    if exist "%VERFILE%" (
        set /p TAG=<"%VERFILE%"
    )
)
if "%TAG%"=="" (
    echo [FAIL] no tag given and VERSION is missing or empty
    echo        Usage: tools\release\package_release.bat v1.0.0
    exit /b 1
)
REM Trim spaces/tabs and a stray CR that an editor may have left in VERSION.
for /f "tokens=1 delims=	 " %%t in ("!TAG!") do set "TAG=%%t"

REM ---- preconditions -------------------------------------------------
if not exist "%DLL%" (
    echo [FAIL] product not found: %DLL%
    echo        Run tools\proxy\build_proxy_full.bat first.
    exit /b 1
)
if not exist "%NOTE%" (
    echo [FAIL] install note not found: %NOTE%
    exit /b 1
)
if not exist "%ROOT%\LICENSE" (
    echo [FAIL] LICENSE not found at repo root.
    exit /b 1
)

REM ---- build keepalive.exe (watchdog + GUI, single exe) --------------
if exist "%ROOT%\tools\keepalive\build_keepalive.bat" (
    echo [0/4] building keepalive.exe
    call "%ROOT%\tools\keepalive\build_keepalive.bat" >nul
    if errorlevel 1 (
        echo [FAIL] keepalive.exe build failed - run tools\keepalive\build_keepalive.bat to see why
        exit /b 1
    )
)
if not exist "%ROOT%\artifacts\keepalive\keepalive.exe" (
    echo [FAIL] keepalive.exe not found: %ROOT%\artifacts\keepalive\keepalive.exe
    exit /b 1
)

REM ---- refuse to ship a stale build --------------------------------
REM The DLL must not be older than any source file, otherwise the zip would
REM carry code that predates the working tree. Standalone `package_release`
REM used to abort here (leaving the previous zip in place, which looks like
REM "packaging produced a zip without the new exe"). Now we rebuild hid.dll
REM automatically and continue; a build failure still stops the release.
set "STALE=0"
powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$dll=Get-Item -LiteralPath '%DLL%';" ^
  "$src=@(Get-ChildItem -LiteralPath '%ROOT%\R3nzSkin' -Recurse -Include *.cpp,*.hpp);" ^
  "$src+=(Get-Item -LiteralPath '%ROOT%\tools\proxy\hid_proxy.cpp');" ^
  "$new=$src | Where-Object { $_.LastWriteTime -gt $dll.LastWriteTime };" ^
  "if ($new) { $new | ForEach-Object { Write-Host ('[stale] ' + $_.Name + ' is newer than hid.dll') }; exit 1 }"
if errorlevel 1 set "STALE=1"
if "%STALE%"=="1" (
    echo [0b/4] hid.dll is stale - rebuilding
    call "%ROOT%\tools\proxy\build_proxy_full.bat"
    if errorlevel 1 (
        echo [FAIL] hid.dll rebuild failed - run tools\proxy\build_proxy_full.bat to see why
        exit /b 1
    )
    if not exist "%DLL%" (
        echo [FAIL] rebuild reported success but hid.dll is missing
        exit /b 1
    )
)

if not exist "%REL%" mkdir "%REL%"
if exist "%STAGE%" rmdir /s /q "%STAGE%"
mkdir "%STAGE%" >nul 2>&1
if not exist "%STAGE%" (
    echo [FAIL] cannot create staging dir: %STAGE%
    exit /b 1
)

echo [1/4] staging files
REM Chinese filenames and the Chinese guide path live in stage_release.ps1,
REM not here: cmd.exe parses .bat as raw OEM bytes and a UTF-8 CJK byte can
REM read as a quote, after which cmd executes the rest of the line.
powershell -NoProfile -ExecutionPolicy Bypass -File "%ROOT%\tools\release\stage_release.ps1" ^
  -StageDir "%STAGE%" ^
  -RepoRoot "%ROOT%"
if errorlevel 1 goto fail

echo [2/4] writing SHA256SUMS.txt
REM Hashes go in a file NEXT TO the zip, not inside it. A checksum list that
REM travels inside the archive it describes is circular: if the zip were
REM tampered with, the attacker would rewrite the list too. Keeping it beside
REM the zip lets the user verify the download before opening it.
REM write_sums.ps1 hashes hid.dll and the staged injector exe (whose Chinese
REM filename cannot be written inline in this ASCII-only .bat).
powershell -NoProfile -ExecutionPolicy Bypass -File "%ROOT%\tools\release\write_sums.ps1" ^
  -StageDir "%STAGE%" -OutFile "%REL%\SHA256SUMS.txt"
if errorlevel 1 goto fail

echo [3/4] zipping
set "ZIP=%REL%\R3nzSkin-CN-%TAG%.zip"
if exist "%ZIP%" del /q "%ZIP%"
REM make_zip.ps1 adds all staged files explicitly (CJK exe name survives) and
REM verifies the archive really contains hid.dll + an .exe.
powershell -NoProfile -ExecutionPolicy Bypass -File "%ROOT%\tools\release\make_zip.ps1" ^
  -StageDir "%STAGE%" -ZipPath "%ZIP%"
if errorlevel 1 goto fail
if not exist "%ZIP%" goto fail

echo [4/4] appending the zip's own hash to SHA256SUMS.txt
REM Two lines now: the DLL (what the user checks after installing) and the zip
REM (what the user can check before even opening it).
powershell -NoProfile -ExecutionPolicy Bypass -Command ^
  "$h=(Get-FileHash -LiteralPath '%ZIP%' -Algorithm SHA256).Hash.ToLower();" ^
  "Add-Content -LiteralPath '%REL%\SHA256SUMS.txt' -Value ($h + '  R3nzSkin-CN-%TAG%.zip') -Encoding ASCII"
if errorlevel 1 goto fail

rmdir /s /q "%STAGE%"

echo.
echo RELEASE OK
for %%f in ("%ZIP%") do echo   %%~nxf  %%~zf bytes
echo   SHA256SUMS.txt
echo.
echo Tag: %TAG%
echo Next: create the git tag, then attach BOTH files to the GitHub release.
echo See tools\release\RELEASE-HOWTO.md
exit /b 0

:fail
if exist "%STAGE%" rmdir /s /q "%STAGE%" 2>nul
echo.
echo RELEASE PACKAGING FAILED
exit /b 1
