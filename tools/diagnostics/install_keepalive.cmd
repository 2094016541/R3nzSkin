@echo off
setlocal
cd /d "%~dp0"
echo ==========================================
echo   R3nzSkin keepalive installer (no Python)
echo ==========================================
echo.
echo  This will:
echo    1. back up hid.dll into %LOCALAPPDATA%\R3nzSkin
echo    2. add an auto-start entry for the watcher
echo    3. put hid.dll back and start the watcher now
echo.
echo  Right-click - Run as administrator is recommended.
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install_keepalive.ps1" %*
echo.
pause
