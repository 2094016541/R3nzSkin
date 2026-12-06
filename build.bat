@echo off
setlocal enabledelayedexpansion

REM ============================================================
REM  R3nzSkin 通用构建器
REM
REM  一条命令产出全部交付物：
REM    artifacts\R3nzSkin.dll
REM    artifacts\R3nzSkin_Injector.exe
REM
REM  用法：
REM    build.bat                    构建，默认 ChinaServer x64
REM    build.bat RiotGamesServers   构建外服配置
REM    build.bat clean              清理产物与中间文件
REM    build.bat check              只做环境检查，不构建
REM
REM  项目改动后只需重跑本脚本，不必记任何命令行。
REM ============================================================

set "CONFIG=%~1"
if "%CONFIG%"=="" set "CONFIG=ChinaServer"
if /i "%CONFIG%"=="clean" goto :clean
if /i "%CONFIG%"=="check" goto :check

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"
set "OUTDIR=%ROOT%\artifacts"

echo.
echo ============================================================
echo   R3nzSkin 构建
echo   配置: %CONFIG%  ^| 平台: x64
echo   输出: %OUTDIR%
echo ============================================================
echo.

REM ---------- 1. 查找 Visual Studio ----------
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [错误] 找不到 vswhere.exe
    echo        请安装 Visual Studio 2026，并勾选「使用 C++ 的桌面开发」
    exit /b 1
)

set "VSPATH="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if "%VSPATH%"=="" (
    echo [错误] 未找到装有 C++ 工具集的 Visual Studio
    echo        请在 VS Installer 中勾选「使用 C++ 的桌面开发」
    exit /b 1
)
echo [1/5] Visual Studio: %VSPATH%

set "MSBUILD=%VSPATH%\MSBuild\Current\Bin\MSBuild.exe"
if not exist "%MSBUILD%" (
    echo [错误] 找不到 MSBuild: %MSBUILD%
    exit /b 1
)

REM ---------- 2. 校验工具集是否为 v145 ----------
findstr /c:"<PlatformToolset>v145</PlatformToolset>" "%ROOT%\R3nzSkin\R3nzSkin.vcxproj" >nul 2>&1
if errorlevel 1 (
    echo [警告] R3nzSkin.vcxproj 的 PlatformToolset 不是 v145
    echo        若构建失败于 MSB8020，请改为 v145
)

REM ---------- 3. 检查 v145 工具集是否已安装 ----------
set "MSVCROOT=%VSPATH%\VC\Tools\MSVC"
set "HAS145="
for /d %%d in ("%MSVCROOT%\14.5*") do set "HAS145=%%d"
REM v145 (MSVC 14.5x) matches <PlatformToolset>v145</PlatformToolset> in the vcxproj.
REM A missing toolset used to abort here, which made CI depend on the runner image
REM happening to ship that exact minor version. Report it and let MSBuild decide
REM instead: if the toolset really is absent, MSBuild fails with MSB8020, which is
REM a far more actionable error than a bare exit 1 from this script.
if "%HAS145%"=="" (
    echo [警告] 未检测到 MSVC 14.5x 工具集（v145）
    echo        工程声明的是 v145；若 MSBuild 报 MSB8020，请在 VS Installer 的
    echo        「单个组件」中勾选「MSVC v145 - VS 2026 C++ x64/x86 生成工具」
    echo        继续尝试构建...
) else (
    echo [2/5] 工具集: %HAS145%
)

REM ---------- 4. 编译 DLL ----------
if not exist "%OUTDIR%" mkdir "%OUTDIR%"
echo [3/5] 编译 R3nzSkin.dll ...
"%MSBUILD%" "%ROOT%\R3nzSkin\R3nzSkin.vcxproj" /nologo /m /v:m ^
    /p:Platform=x64 /p:Configuration=%CONFIG% /p:OutDir=%OUTDIR%\
if errorlevel 1 (
    echo.
    echo [失败] DLL 编译失败
    exit /b 1
)
if not exist "%OUTDIR%\R3nzSkin.dll" (
    echo [失败] 未生成 R3nzSkin.dll
    exit /b 1
)

REM ---------- 5. 编译注入器 ----------
echo [4/5] 编译 R3nzSkin_Injector.exe ...
set "VCVARS=%VSPATH%\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo [错误] 找不到 vcvars64.bat
    exit /b 1
)

call "%VCVARS%" >nul 2>&1
pushd "%ROOT%\tools\injector"
REM /utf-8 必需：源码含中文注释，默认 GBK 解析会报语法错误
REM rc.exe 先把图标编成 .res，再与 .cpp 一起链接
set "RCED="
for /d %%d in ("%VSPATH%\..\..\..\Windows Kits\10\bin\*") do if exist "%%d\x64\rc.exe" set "RCED=%%d\x64\rc.exe"
if "%RCED%"=="" for /d %%d in ("C:\Program Files (x86)\Windows Kits\10\bin\*") do if exist "%%d\x64\rc.exe" set "RCED=%%d\x64\rc.exe"
if "%RCED%"=="" for /d %%d in ("D:\Windows Kits\10\bin\*") do if exist "%%d\x64\rc.exe" set "RCED=%%d\x64\rc.exe"
if not "%RCED%"=="" ( "%RCED%" /nologo /I res /fo injector.res injector.rc )
cl /nologo /utf-8 /std:c++17 /O2 /EHsc /Fe:"%OUTDIR%\R3nzSkin_Injector.exe" injector.cpp injector.res
set "CLERR=%ERRORLEVEL%"
popd
del /q "%ROOT%\tools\injector\*.obj" >nul 2>&1
del /q "%ROOT%\tools\injector\*.res" >nul 2>&1
del /q "%ROOT%\tools\injector\RCa*" >nul 2>&1

if not "%CLERR%"=="0" (
    echo.
    echo [失败] 注入器编译失败
    echo        若提示 LNK1104，说明上一次的 exe 还在运行，先关掉它
    exit /b 1
)
if not exist "%OUTDIR%\R3nzSkin_Injector.exe" (
    echo [失败] 未生成 R3nzSkin_Injector.exe
    exit /b 1
)

REM ---------- 6. 校验产物 ----------
echo [5/5] 校验产物 ...
for %%f in ("%OUTDIR%\R3nzSkin.dll" "%OUTDIR%\R3nzSkin_Injector.exe") do (
    if exist %%f (
        for %%s in (%%f) do echo       %%~nxf  %%~zs 字节
    ) else (
        echo [失败] 缺少 %%~nxf
        exit /b 1
    )
)

echo.
echo ============================================================
echo   构建成功
echo ============================================================
echo   产物目录: %OUTDIR%
echo.
echo   下一步:
echo     1. 以管理员身份运行 R3nzSkin_Injector.exe
echo     2. 再启动游戏，进入任意对局
echo     3. 等待打印「注入成功」
echo     4. 游戏内按 Insert 打开菜单
echo.
echo   只读诊断（不注入）:
echo     python tools\diagnostics\r3nz_diag.py
echo ============================================================
exit /b 0

:check
set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"
echo.
echo === 环境检查 ===
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" ( echo [X] 未安装 Visual Studio & exit /b 1 )
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if "%VSPATH%"=="" ( echo [X] 未找到 C++ 工具集 & exit /b 1 )
echo [OK] VS: %VSPATH%
set "HAS145="
for /d %%d in ("%VSPATH%\VC\Tools\MSVC\14.5*") do set "HAS145=%%d"
if "%HAS145%"=="" ( echo [X] 缺 v145 工具集 & exit /b 1 )
echo [OK] v145: %HAS145%
if exist "%ROOT%\R3nzSkin\R3nzSkin.vcxproj" ( echo [OK] 工程文件存在 ) else ( echo [X] 缺 vcxproj & exit /b 1 )
findstr /c:"<PlatformToolset>v145</PlatformToolset>" "%ROOT%\R3nzSkin\R3nzSkin.vcxproj" >nul 2>&1
if errorlevel 1 ( echo [!] PlatformToolset 非 v145 ) else ( echo [OK] PlatformToolset = v145 )
echo === 检查通过，可以构建 ===
exit /b 0

:clean
set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"
echo 清理构建产物...
if exist "%ROOT%\R3nzSkin\x64" rmdir /s /q "%ROOT%\R3nzSkin\x64"
if exist "%ROOT%\R3nzSkin\Win32" rmdir /s /q "%ROOT%\R3nzSkin\Win32"
del /q "%ROOT%\tools\injector\*.obj" >nul 2>&1
del /q "%ROOT%\tools\injector\*.res" >nul 2>&1
del /q "%ROOT%\tools\injector\RCa*" >nul 2>&1
del /q "%ROOT%\artifacts\R3nzSkin.dll" >nul 2>&1
del /q "%ROOT%\artifacts\R3nzSkin_Injector.exe" >nul 2>&1
del /q "%ROOT%\artifacts\R3nzSkin_Injector_new.exe" >nul 2>&1
del /q "%ROOT%\artifacts\R3nzSkin.exp" >nul 2>&1
del /q "%ROOT%\artifacts\R3nzSkin.lib" >nul 2>&1
echo 完成。
exit /b 0
