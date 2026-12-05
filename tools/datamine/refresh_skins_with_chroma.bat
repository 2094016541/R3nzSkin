@echo off
REM ============================================================
REM  refresh_skins_with_chroma.bat
REM
REM  One-shot: pull the full skin+chroma table from the running League
REM  Client, rebuild SkinTable.gen.hpp, then rebuild hid.dll.
REM
REM  ASCII only, CRLF. Requires:
REM    - the League Client running (NOT the in-game client)
REM    - Python at C:\Python314\python.exe
REM
REM  Why the client must be running: the LCU publishes its port+password in
REM  <root>\LeagueClient\lockfile only while the client is up. That file is the
REM  only way to reach /lol-game-data/assets/v1/skins.json, which is where the
REM  chroma names live. Data Dragon cannot supply them (boolean flag only).
REM ============================================================

setlocal
REM This script lives in tools\datamine\, so the repo root is two levels up.
set "ROOT=%~dp0..\.."
for %%i in ("%ROOT%") do set "ROOT=%%~fi"
set "PY=C:\Python314\python.exe"
set "LOGDIR=%ROOT%\artifacts"
if not exist "%LOGDIR%" mkdir "%LOGDIR%"

echo [1/4] fetching skins + chromas from the League Client...
"%PY%" "%ROOT%\tools\datamine\lcu_fetch_skins.py" --wait 180 > "%LOGDIR%\_lcu.log" 2>&1
if errorlevel 1 (
    echo.
    echo FAILED - see %LOGDIR%\_lcu.log
    type "%LOGDIR%\_lcu.log"
    echo.
    echo Most common cause: the League Client is not running, or you started
    echo the in-game client instead. Start League, wait for the login screen,
    echo then run this again.
    exit /b 1
)
type "%LOGDIR%\_lcu.log"

echo.
echo [2/4] rebuilding SkinTable.gen.hpp with chromas...
"%PY%" "%ROOT%\tools\datamine\merge_lcu_into_skin_table.py" --lcu "%LOGDIR%\lcu_skins.json" > "%LOGDIR%\_merge.log" 2>&1
if errorlevel 1 (
    echo FAILED - see %LOGDIR%\_merge.log
    type "%LOGDIR%\_merge.log"
    exit /b 1
)
type "%LOGDIR%\_merge.log"

echo.
echo [3/4] rebuilding hid.dll...
call "%ROOT%\tools\proxy\build_proxy_full.bat" > "%LOGDIR%\_build.log" 2>&1
if errorlevel 1 (
    echo FAILED - see %LOGDIR%\_build.log
    findstr /C:"error" "%LOGDIR%\_build.log"
    exit /b 1
)
findstr /C:"BUILD OK" /C:"hid.dll" "%LOGDIR%\_build.log"

echo.
echo [4/4] deploying to the game directory...
REM The game path contains non-ASCII characters, so it is NOT hard-coded here:
REM .bat files must stay ASCII. Instead resolve it from a sidecar text file that
REM the Python tools write with the correct encoding.
set "GAMEDIRFILE=%ROOT%\artifacts\game_dir.txt"
if not exist "%GAMEDIRFILE%" (
    echo WARN: %GAMEDIRFILE% not found.
    echo       Create it containing the game directory path, e.g.
    echo       D:\Game\weGameApps\<game>\Game
    echo       Then copy artifacts\proxy\hid.dll there manually.
    exit /b 0
)
set /p GAME=<"%GAMEDIRFILE%"
if not exist "%GAME%" (
    echo WARN: game directory from sidecar not found: %GAME%
    echo       Fix artifacts\game_dir.txt and copy hid.dll manually.
    exit /b 0
)
tasklist /FI "IMAGENAME eq League of Legends.exe" 2>nul | find /I "League of Legends.exe" >nul
if not errorlevel 1 (
    echo WARN: the game is running, hid.dll is locked. Exit the game first.
    exit /b 1
)
copy /y "%ROOT%\artifacts\proxy\hid.dll" "%GAME%\hid.dll" >nul
if errorlevel 1 (
    echo FAILED to copy hid.dll
    exit /b 1
)
echo deployed: %GAME%\hid.dll

echo.
echo DONE. Start the game and open the menu with the configured key.
endlocal
exit /b 0
