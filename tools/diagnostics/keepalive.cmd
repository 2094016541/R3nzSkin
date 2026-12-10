@echo off
setlocal
rem ============================================================
rem  R3nzSkin keepalive entry.
rem  Double-click = install (backup hid.dll, autostart, start watcher).
rem  With args     = pass through, e.g.
rem      keepalive.cmd -Status
rem      keepalive.cmd -Uninstall
rem      keepalive.cmd -GameDir "D:\Game\weGameApps\<CJK path>\Game"
rem  Right-click - Run as administrator is recommended.
rem
rem  ASCII ONLY + CRLF (docs/26 7.4). All logic lives in keepalive.ps1;
rem  this file exists only because double-clicking a .ps1 opens Notepad.
rem ============================================================
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0keepalive.ps1" %*
echo.
pause
