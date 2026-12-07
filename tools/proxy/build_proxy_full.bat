@echo off
REM ============================================================
REM  Build the FULL hid.dll proxy: forwarding + R3nzSkin payload.
REM  ASCII only, CRLF. Output: artifacts\proxy\hid.dll
REM
REM  This supersedes build_proxy.bat (probe-only). Keep both:
REM    build_proxy.bat      probe only  -> artifacts\_probe\hid.dll
REM    build_proxy_full.bat full build  -> artifacts\proxy\hid.dll
REM
REM  Usage:
REM    tools\proxy\build_proxy_full.bat          incremental build
REM    tools\proxy\build_proxy_full.bat clean    wipe intermediates + output
REM
REM  Key point: one module, one DllMain.
REM  hid_proxy.cpp provides it; R3nzSkin.cpp yields under R3NZSKIN_AS_PROXY.
REM ============================================================

setlocal
set "ROOT=%~dp0..\.."
for %%i in ("%ROOT%") do set "ROOT=%%~fi"
set "OUT=%ROOT%\artifacts\proxy"
set "OBJ=%ROOT%\artifacts\_probe\obj_full"

REM ---- clean mode -------------------------------------------------
REM Why this exists: the link step below globs "%OBJ%\*.obj". A stale
REM object left behind by a renamed/deleted source file would be linked
REM into the DLL, producing a module that does not match the sources.
REM That is a silent, very confusing failure -- the build succeeds and
REM the product behaves like an older version. Deleting an .obj here is
REM the only reliable way to guarantee "sources in repo == code in DLL".
if /i "%~1"=="clean" (
    echo [clean] removing intermediates and output
    if exist "%OBJ%" rmdir /s /q "%OBJ%"
    if exist "%OUT%\hid.dll" del /q "%OUT%\hid.dll"
    echo [clean] done - run without arguments to rebuild
    exit /b 0
)

if not exist "%OUT%" mkdir "%OUT%"
if not exist "%OBJ%" mkdir "%OBJ%"

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" ( echo [FAIL] vswhere.exe not found & exit /b 1 )
set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if "%VSPATH%"=="" ( echo [FAIL] Visual Studio with C++ tools not found & exit /b 1 )

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 ( echo [FAIL] vcvars64.bat failed & exit /b 1 )

pushd "%ROOT%\R3nzSkin"

REM Common flags. /MT to match both projects. /EHsc because ImGui and the
REM R3nzSkin sources use exceptions (std::filesystem, std::string).
REM /D_RIOT is required by the R3nzSkin sources (checked in SDK headers).
REM No inner quotes: the workspace path has no spaces, and a nested quote pair
REM breaks set "" parsing so trailing defines get swallowed.
set "CFLAGS=/nologo /utf-8 /MT /O2 /W3 /EHsc /std:c++latest /D_UNICODE /DUNICODE /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /D__SSE2__ /D_RIOT /DR3NZSKIN_AS_PROXY /DNDEBUG"
set "INC=/I %ROOT%\R3nzSkin"
REM ImGui configuration override.
REM   ImGui ships no imconfig.h by default; IMGUI_USER_CONFIG is the supported
REM   way to inject one. R3nzSkin\imconfig.h redirects IM_ASSERT to the
REM   heartbeat log instead of assert().
REM   Without it, a failed assertion inside the game pops a CRT dialog or
REM   terminates the host -- that is exactly what killed the process when
REM   ImGui::EndTabBar() was missing (IDStack mismatch, imgui.cpp:7379).
REM   /DNDEBUG above only disables the CRT's own assert; ImGui uses IM_ASSERT.
set "INC=%INC% /DIMGUI_USER_CONFIG=\"imconfig.h\""

REM Linking with link.exe directly (not via cl) means cl never injects the default
REM CRT libraries. Under /MT every CRT symbol is therefore unresolved:
REM   libcpmt.lib  static C++ std lib
REM   libcmt.lib   static C run-time
REM   libvcruntime.lib / libucrt.lib  static vcruntime + ucrt
set "LIBS=libcpmt.lib libcmt.lib libvcruntime.lib libucrt.lib d3d11.lib dxgi.lib dwmapi.lib Shlwapi.lib version.lib user32.lib gdi32.lib advapi32.lib shell32.lib ole32.lib setupapi.lib"

echo [1/5] version resource (lets the GUI recognise its own builds)
rc /nologo /fo "%OBJ%\proxy.res" "%ROOT%\tools\proxy\proxy.rc"
if errorlevel 1 goto fail

echo [2/5] proxy entry + forwarding (hid_proxy.cpp)
cl %CFLAGS% %INC% /Fo:"%OBJ%\hid_proxy.obj" /c "%ROOT%\tools\proxy\hid_proxy.cpp"
if errorlevel 1 goto fail

echo [3/5] skin payload (R3nzSkin core)
set "SRCS=R3nzSkin.cpp Config.cpp Hooks.cpp GUI.cpp Memory.cpp SkinDatabase.cpp Utils.cpp stack_probe.cpp list_probe.cpp SDK\AIBaseCommon.cpp SDK\AIMinionClient.cpp SDK\CharacterDataStack.cpp"
for %%s in (%SRCS%) do (
    cl %CFLAGS% %INC% /Fo:"%OBJ%\%%~ns.obj" /c "%%s"
    if errorlevel 1 goto fail
)

echo [4/5] imgui
set "IMGUI=imgui\imgui.cpp imgui\imgui_draw.cpp imgui\imgui_tables.cpp imgui\imgui_widgets.cpp imgui\imgui_impl_dx11.cpp imgui\imgui_impl_win32.cpp"
for %%s in (%IMGUI%) do (
    cl %CFLAGS% %INC% /Fo:"%OBJ%\%%~ns.obj" /c "%%s"
    if errorlevel 1 goto fail
)

echo [5/5] link hid.dll
REM Link into the staging dir first. A failed link DELETES its output, and %OUT% holds
REM the LIVE deployment source that the GUI copies into the game directory.
REM A failed build must never destroy it.
link /nologo /DLL /OUT:"%OBJ%\hid.dll" /IMPLIB:"%OBJ%\hid.lib" /ENTRY:_DllMainCRTStartup ^
  "%OBJ%\*.obj" "%OBJ%\proxy.res" %LIBS%
if errorlevel 1 goto fail

copy /y "%OBJ%\hid.dll" "%OUT%\hid.dll" >nul
if errorlevel 1 goto fail

popd

echo.
echo BUILD OK -^> %OUT%\hid.dll
for %%f in ("%OUT%\hid.dll") do for %%s in ("%%~f") do echo   hid.dll  %%~zs bytes
exit /b 0

:fail
popd
echo.
echo BUILD FAILED
exit /b 1
