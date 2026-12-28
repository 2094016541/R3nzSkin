<#
keepalive.ps1 -- R3nzSkin 的 hid.dll 守护（安装 + 运行，单文件）。

## 为什么需要

issue #1 反馈：客户端在**启动游戏时**就会删掉 Game\hid.dll（不只是手动点「修复」）。
用户态挡不住删除（根因见 docs/38），只能"删了立刻放回"。

## 一个文件，多种用法

  双击同目录的 keepalive.cmd          -> 图形界面（推荐；一键安装 / 查看状态 / 卸载）
  keepalive.ps1 -Gui                  -> 图形界面（同上）
  keepalive.ps1 -Install              -> 备份 hid.dll、写登录自启、放回、后台起守护
  keepalive.ps1 -Watch                -> 守护本体（由安装器/启动项调用）
  keepalive.ps1 -Status               -> 只报告状态，不写任何文件
  keepalive.ps1 -Uninstall            -> 停守护、删启动项、删安装目录

## 为什么不用 FileSystemWatcher

本机实测 .NET 的 WaitForChanged 在该宿主上**不投递删除事件**（带不带
EnableRaisingEvents 都静止不触发）。故用 50ms 轮询 + 静态 IO，
实测恢复延迟 41-88ms，与 Python 版（35-48ms）同量级，且零运行时依赖。

## 安全约束

  1. 只在目标**不存在**时写入 -> 绝不覆盖客户端放回的官方 hid.dll
  2. 原子写：先 .tmp 再 move -> 游戏不会读到半写文件
  3. 只碰 Game\hid.dll 这一个路径
  4. 安装全程只写文件，不建计划任务、不写注册表（见 docs/10 11.8「静默比动作安全」）

## 升级跟随

游戏目录里换成我们的新版构建时，备份会自动跟着更新。
不这么做的话，用户升级后被删会补回**旧版本** —— 文件在、菜单能开、
换肤却像旧版，是最难归因的一类故障。
#>
[CmdletBinding()]
param(
    [switch]$Install,
    [switch]$Watch,
    [switch]$Status,
    [switch]$Uninstall,
    [switch]$Gui,
    # 仅用于自动化回归：构建界面并刷新一次状态后立刻退出（不显示窗口）
    [switch]$GuiSelfTest,
    [string]$GameDir = '',
    [string]$Backup = '',
    [string]$TargetRoot = '',
    [string]$StartupDir = '',
    [string]$Config = '',
    [int]$IntervalMs = 50,
    [string]$Log = '',
    # 下面两个只给自动化测试用：避免测试污染真实"启动"文件夹或遗留后台进程
    [switch]$NoStartup,
    [switch]$NoLaunch
)

$ErrorActionPreference = 'Continue'
$SelfDir = $PSScriptRoot
if (-not $TargetRoot) { $TargetRoot = Join-Path $env:LOCALAPPDATA 'R3nzSkin' }
if (-not $StartupDir) { $StartupDir = [Environment]::GetFolderPath('Startup') }
$StartupCmd = Join-Path $StartupDir 'R3nzSkinKeepAlive.cmd'
$InstalledPs1 = Join-Path $TargetRoot 'keepalive.ps1'
$InstalledDll = Join-Path $TargetRoot 'hid.dll'
$InstalledLog = Join-Path $TargetRoot 'keepalive.log'

function Write-Log([string]$m) {
    if ($Log) {
        try {
            $dir = Split-Path -Parent $Log
            if ($dir -and -not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }
            Add-Content -LiteralPath $Log -Value ((Get-Date -Format 'yyyy-MM-dd HH:mm:ss.fff') + '  ' + $m)
        } catch {}
    }
}

function Find-GameDir {
    if ($GameDir) { return $GameDir }
    # 包含 WeGame 的两种常见布局：
    #   新: D:\Game\weGameApps\英雄联盟\Game
    #   旧: D:\WeGameApps\rail_apps\英雄联盟(N)\Game
    # 机器上装了多份游戏时不能取"最先扫到的那份"（可能早已不用），
    # 收集全部候选后按 exe 修改时间取最新的一份。
    $cands = @()
    foreach ($r in @('D:\Game','D:\WeGameApps','C:\WeGameApps','E:\WeGameApps','F:\WeGameApps','C:\Program Files','D:\Program Files','E:\Game','F:\Game','C:\Game')) {
        if (Test-Path -LiteralPath $r) {
            $hit = Get-ChildItem -LiteralPath $r -Recurse -Filter 'League of Legends.exe' -ErrorAction SilentlyContinue -Depth 6
            if ($hit) { $cands += $hit }
        }
    }
    if ($cands.Count -eq 0) { return '' }
    $best = $cands | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    return $best.DirectoryName
}

# 判断"这是我们的构建"：官方 System32\hid.dll 只有 ~37KB 且不含我们的导出名。
# 两条都满足才认，避免把客户端放回的官方文件误当新版而污染备份。
function Test-IsOurBuild([string]$p) {
    try {
        $fs = [IO.File]::OpenRead($p)
        try {
            if ($fs.Length -lt 200000) { return $false }
            $buf = New-Object byte[] $fs.Length
            [void]$fs.Read($buf, 0, $buf.Length)
        } finally { $fs.Dispose() }
        return ([Text.Encoding]::ASCII.GetString($buf)).Contains('R3nzSkinStartWorker')
    } catch { return $false }
}

# ---------------------------------------------------------------- 守护

function Start-Watch {
    # 自启项 .cmd 必须是纯 ASCII（docs/26 7.4），不能把带中文的 -GameDir 写进去。
    # 路径统一放在 UTF-8 的 watch.json 里，.cmd 只传 -Config。
    if ($Config) {
        if (-not [IO.File]::Exists($Config)) {
            Write-Host "[FAIL] 配置文件不存在：$Config"
            exit 3
        }
        try {
            $cfg = (Get-Content -LiteralPath $Config -Raw -Encoding UTF8) | ConvertFrom-Json
            if (-not $GameDir -and $cfg.GameDir) { $GameDir = [string]$cfg.GameDir }
            if (-not $Backup -and $cfg.Backup)  { $Backup  = [string]$cfg.Backup }
            if (-not $Log -and $cfg.Log)        { $Log     = [string]$cfg.Log }
        } catch {
            Write-Host "[FAIL] 配置文件读取失败：$($_.Exception.Message)"
            exit 3
        }
    }
    if (-not $GameDir) {
        Write-Host '[FAIL] -Watch 需要 -GameDir 或 -Config'
        exit 3
    }
    if (-not $Backup) { $Backup = Join-Path $TargetRoot 'hid.dll' }
    $dst = Join-Path $GameDir 'hid.dll'
    $tmp = Join-Path $GameDir 'hid.r3nz.tmp'

    if (-not [IO.File]::Exists($Backup)) {
        Write-Log "FATAL backup missing: $Backup"
        Write-Host "[FAIL] 备份不存在：$Backup"
        exit 3
    }
    if (-not [IO.Directory]::Exists($GameDir)) {
        Write-Log "FATAL game dir missing: $GameDir"
        Write-Host "[FAIL] 游戏目录不存在：$GameDir"
        exit 3
    }

    function Restore-Hid {
        try {
            if ([IO.File]::Exists($dst)) { return $false }
            if ([IO.File]::Exists($tmp)) { [IO.File]::Delete($tmp) }
            [IO.File]::Copy($Backup, $tmp, $false)
            [IO.File]::Move($tmp, $dst)
            Write-Log 'RESTORED'
            return $true
        } catch {
            if ([IO.File]::Exists($tmp)) { try { [IO.File]::Delete($tmp) } catch {} }
            $msg = $_.Exception.Message
            if ($_.Exception.InnerException) { $msg = $_.Exception.InnerException.Message }
            Write-Log ("RESTORE-FAIL " + $msg)
            return $false
        }
    }

    function Update-BackupIfUpgraded {
        if (-not [IO.File]::Exists($dst)) { return }
        if (-not (Test-IsOurBuild $dst)) { return }
        try {
            $hDst = (Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash
            $hBak = (Get-FileHash -LiteralPath $Backup -Algorithm SHA256).Hash
            if ($hDst -ne $hBak) {
                Copy-Item -LiteralPath $dst -Destination $Backup -Force
                Write-Log ("BACKUP-UPDATED " + $hBak.Substring(0,8) + " -> " + $hDst.Substring(0,8))
            }
        } catch {
            Write-Log ("BACKUP-UPDATE-FAIL " + $_.Exception.Message)
        }
    }

    Write-Log "START gamedir=$GameDir backup=$Backup interval=${IntervalMs}ms"
    Write-Host "守护中：$dst"
    Write-Host "备份  ：$Backup"
    Write-Host "间隔  ：${IntervalMs}ms   Ctrl+C 退出"

    # 停止标记：-Uninstall 会先写这个文件，让守护**自己**退出。
    # 为什么不用强杀：Stop-Process 会打断调用方（keepalive.cmd）的输出流，
    # 实测会让 -Uninstall 以 exit -1 中断，后面的删目录一步根本执行不到。
    # 守护自退只影响自己，调用方照常拿到返回值。
    $stopFlag = Join-Path (Split-Path -Parent $Backup) 'stop.flag'

    [void](Restore-Hid)
    [void](Update-BackupIfUpgraded)

    # 只在目标大小/mtime 变化时才比对哈希：升级是罕见事件，不必每轮扫 1.7MB。
    $lastSig = ''
    while ($true) {
        if ([IO.File]::Exists($stopFlag)) {
            Write-Log 'STOP requested by uninstall'
            Write-Host '收到卸载请求，守护退出。'
            break
        }
        if (-not [IO.File]::Exists($dst)) {
            [void](Restore-Hid)
        } else {
            try {
                $fi = [IO.FileInfo]::new($dst)
                $sig = "$($fi.Length)|$($fi.LastWriteTimeUtc.Ticks)"
            } catch { $sig = '' }
            if ($sig -and $sig -ne $lastSig) {
                $lastSig = $sig
                Update-BackupIfUpgraded
            }
        }
        Start-Sleep -Milliseconds $IntervalMs
    }
}

# ---------------------------------------------------------------- 安装

function Start-Install {
    $srcDll = Join-Path $SelfDir 'hid.dll'
    if (-not (Test-Path -LiteralPath $srcDll)) {
        Write-Host "[FAIL] 本脚本同目录下没有 hid.dll：$srcDll"
        Write-Host '       请把 hid.dll、keepalive.ps1、keepalive.cmd 放在同一个文件夹里。'
        exit 1
    }

    $gd = Find-GameDir
    if (-not $gd -or -not (Test-Path -LiteralPath $gd)) {
        Write-Host '[FAIL] 没找到 League of Legends.exe，请指定游戏目录，例如：'
        Write-Host '       keepalive.cmd -GameDir "D:\Game\weGameApps\英雄联盟\Game"'
        exit 3
    }
    $GameDir = $gd
    Write-Host "游戏目录：$GameDir"

    if (-not (Test-Path -LiteralPath $TargetRoot)) { New-Item -ItemType Directory -Path $TargetRoot -Force | Out-Null }

    # 把自身与 hid.dll 复制进安装目录（源与目标相同时跳过，避免自我复制报错）
    if ([IO.Path]::GetFullPath($PSCommandPath) -ne [IO.Path]::GetFullPath($InstalledPs1)) {
        Copy-Item -LiteralPath $PSCommandPath -Destination $InstalledPs1 -Force
    }
    Copy-Item -LiteralPath $srcDll -Destination $InstalledDll -Force
    Write-Host "已备份到：$TargetRoot"

    # GameDir 可能含中文（英雄联盟 / 英雄联盟(26)）：把它写进 UTF-8 的 watch.json，
    # 而不是写进必须纯 ASCII 的自启 .cmd。否则自启会拿到 "????" 路径直接退出。
    $cfgPath = Join-Path $TargetRoot 'watch.json'
    $cfgObj = [ordered]@{
        GameDir    = $GameDir
        Backup     = $InstalledDll
        Log        = $InstalledLog
        IntervalMs = $IntervalMs
    }
    [IO.File]::WriteAllText($cfgPath, ($cfgObj | ConvertTo-Json -Compress), (New-Object Text.UTF8Encoding($false)))

    # 登录自启：写"启动"文件夹，不建计划任务、不写注册表
    if (-not $NoStartup) {
        # 默认安装目录位于 %LOCALAPPDATA%\R3nzSkin；.cmd 里写环境变量而不是展开后的
        # 绝对路径，这样连用户名含中文的机器也能保持纯 ASCII。
        $sameRoot = $false
        try {
            $sameRoot = ([IO.Path]::GetFullPath($TargetRoot).TrimEnd('\')) -eq
                        ([IO.Path]::GetFullPath((Join-Path $env:LOCALAPPDATA 'R3nzSkin')).TrimEnd('\'))
        } catch {}
        if ($sameRoot) {
            $ps1Ref = '%LOCALAPPDATA%\R3nzSkin\keepalive.ps1'
            $cfgRef = '%LOCALAPPDATA%\R3nzSkin\watch.json'
        } else {
            $ps1Ref = $InstalledPs1
            $cfgRef = $cfgPath
        }
        $line = '@echo off' + "`r`n" +
                'rem R3nzSkin keepalive - generated by keepalive.ps1 -Install' + "`r`n" +
                'rem delete this .cmd to disable autostart' + "`r`n" +
                'start "" /min powershell -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "' + $ps1Ref + '" -Watch -Config "' + $cfgRef + '"'
        [IO.File]::WriteAllText($StartupCmd, $line, [Text.Encoding]::ASCII)
        Write-Host "已添加登录自启：$StartupCmd"
    }

    # 放回游戏目录（已存在就不动 —— 绝不覆盖客户端放回的文件）
    # 用 tmp + Move 原子写，与 -Watch 的 Restore-Hid 一致：游戏若恰好此刻启动，
    # 加载器不会读到半写的 DLL。
    $dst = Join-Path $GameDir 'hid.dll'
    if (-not (Test-Path -LiteralPath $dst)) {
        $tmpDeploy = Join-Path $GameDir 'hid.r3nz.install.tmp'
        try {
            Copy-Item -LiteralPath $InstalledDll -Destination $tmpDeploy -Force
            [IO.File]::Move($tmpDeploy, $dst)
            Write-Host "已放回：$dst"
        } catch {
            if (Test-Path -LiteralPath $tmpDeploy) {
                Remove-Item -LiteralPath $tmpDeploy -Force -ErrorAction SilentlyContinue
            }
            if (Test-Path -LiteralPath $dst) {
                Write-Host "目标已存在，不覆盖：$dst"
            } else {
                Write-Host "[WARN] 放回失败（可能需要管理员权限）：$($_.Exception.Message)"
            }
        }
    } else {
        Write-Host "目标已存在，不覆盖：$dst"
    }

    # 后台起守护
    #
    # 【2026-12-10 关键修复】必须用 Start-Process，不能用 ProcessStartInfo。
    #
    # ProcessStartInfo + UseShellExecute=$false 启动的子进程会**继承父进程的
    # stdout/stderr 句柄**。守护是常驻进程，只要它活着，父 cmd.exe 的输出流
    # 就不会关闭 —— 调用方（keepalive.cmd）一直等不到结束，表现为
    # 「cmd 窗口不返回、keepalive.cmd 被占用、卸载后删不掉该文件」。
    #
    # 即使加了 RedirectStandard* 并立即 Close()，在管道重定向场景下父进程
    # 仍可能等待（实测 exit code 1 且无输出）。Start-Process 走独立的启动
    # 路径，不继承任何句柄，是这里唯一可靠的写法。
    if (-not $NoLaunch) {
        $argLine = '-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "' + $InstalledPs1 + '" -Watch -GameDir "' + $GameDir + '" -Backup "' + $InstalledDll + '" -Log "' + $InstalledLog + '"'
        try {
            $proc = Start-Process -FilePath 'powershell.exe' -ArgumentList $argLine -WindowStyle Hidden -PassThru
            Write-Host "守护已在后台启动（PID $($proc.Id)）。"
        } catch {
            Write-Host "[WARN] 后台启动失败：$($_.Exception.Message)"
        }
    }

    Write-Host ''
    Write-Host '完成。以后不需要再手动复制 hid.dll；被删会自动补回（约 50ms 内）。'
    Write-Host '查看状态：keepalive.cmd -Status'
    Write-Host "取消自启：删除 $StartupCmd"
    Write-Host '彻底卸载：keepalive.cmd -Uninstall'
}

# ---------------------------------------------------------------- 状态/卸载

# 枚举正在运行的守护进程。
#
# 【为什么不用 Get-Process 的 CommandLine】
# Windows PowerShell 5.1 的 Process 对象**没有 CommandLine 属性**（那是 PS7 才加的），
# 取到的是 $null，`-like` 判断恒为假 —— 结果是卸载时一个进程都停不掉，
# 而守护仍然占着安装目录里的 keepalive.ps1，"删安装目录"于是静默失败。
# 改用 CIM 读真实命令行。
#
# 【必须强制转 int 再比 $PID】
# CIM 的 ProcessId 是 UInt32，$PID 是 Int32。直接 `-ne` 在部分情形下不会判等，
# 结果把自己也算成守护进程 —— -Uninstall 于是先把自己杀掉，
# 命令以 exit -1 中断，后面的删目录一步根本执行不到。
# 真机现象：-Status 显示"2 个"，其中一个就是它自己。
function Get-KeepaliveProcesses {
    try {
        $selfPid = [int]$PID
        # 只统计真正的守护进程（命令行含 -Watch 的 powershell）。GUI 窗口、
        # -Status/-Install 调用者虽然命令行里也有 keepalive.ps1，但不是守护；
        # 不过滤的话 GUI 打开时 -Uninstall 会把它误认为守护而空等 2 秒。
        return @(Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" -ErrorAction Stop |
            Where-Object {
                $_.CommandLine -and
                ($_.CommandLine -match 'keepalive\.ps1') -and
                ($_.CommandLine -match '(?i)\s-Watch\b') -and
                ([int]$_.ProcessId -ne $selfPid)
            })
    } catch {
        return @()
    }
}

function Show-Status {
    $gd = Find-GameDir
    Write-Host "安装目录 ：$TargetRoot"
    Write-Host "备份文件 ：$InstalledDll  $(if (Test-Path -LiteralPath $InstalledDll) {'[存在]'} else {'[缺失]'})"
    Write-Host "登录自启 ：$StartupCmd  $(if (Test-Path -LiteralPath $StartupCmd) {'[已启用]'} else {'[未启用]'})"
    $procs = Get-KeepaliveProcesses
    if ($procs.Count -gt 0) {
        $ids = ($procs | ForEach-Object { $_.ProcessId }) -join ', '
        Write-Host "守护进程 ：运行中（$($procs.Count) 个，PID $ids）"
    } else {
        Write-Host '守护进程 ：未运行'
    }
    if ($gd) {
        $d = Join-Path $gd 'hid.dll'
        if (Test-Path -LiteralPath $d) {
            $len = (Get-Item -LiteralPath $d).Length
            $kind = if (Test-IsOurBuild $d) { '我们的构建' } else { '非我们的文件' }
            Write-Host "游戏目录 ：$d  [存在 $len 字节 / $kind]"
        } else {
            Write-Host "游戏目录 ：$d  [缺失]"
        }
    } else {
        Write-Host '游戏目录 ：未找到（用 -GameDir 指定）'
    }
}

function Invoke-Uninstall {
    # 1) 先请守护**自己**退出（写停止标记，守护 50ms 轮询一次）。
    #
    #    【为什么不做强杀兜底】
    #    Stop-Process 会连带打断调用方（keepalive.cmd）的输出流，实测让整个
    #    -Uninstall 以 exit -1 中断 —— 后面的删启动项、删目录一步都跑不到，
    #    比"删不干净"更糟。所以这里只请求、不强杀。
    #    真机上还遇到过一次误判：守护已经写了 STOP 日志，但 1 秒后 CIM 仍
    #    返回它的 PID（进程表未刷新），于是被判成"未退出"而触发强杀。
    #
    #    旧版守护不认这个标记，只会占着目录 —— 那种情况在删目录失败时
    #    明确提示"重启后删除"，不用强杀把事情搞复杂。
    $procs = @(Get-KeepaliveProcesses)
    if ($procs.Count -gt 0) {
        $stopFlag = Join-Path $TargetRoot 'stop.flag'
        try { [IO.File]::WriteAllText($stopFlag, 'stop') } catch {}
        Write-Host "已请求 $($procs.Count) 个守护进程退出（等待 2 秒）..."
        Start-Sleep -Seconds 2
    } else {
        Write-Host '守护进程：未在运行'
    }

    # 2) 删登录自启
    if (Test-Path -LiteralPath $StartupCmd) {
        Remove-Item -LiteralPath $StartupCmd -Force -ErrorAction SilentlyContinue
        if (Test-Path -LiteralPath $StartupCmd) {
            Write-Host "[WARN] 启动项删除失败：$StartupCmd（请手动删除）"
        } else {
            Write-Host "已删除登录自启：$StartupCmd"
        }
    }

    # 3) 删安装目录，带重试。
    #    重试要够长：刚被 Stop 的进程句柄释放有延迟，而 hid.dll / 日志还可能
    #    正被安全软件扫描。真机实测 6x300ms(1.8s) 不够，会留下 hid.dll 与日志。
    if (Test-Path -LiteralPath $TargetRoot) {
        $ok = $false
        for ($i = 0; $i -lt 15 -and -not $ok; ++$i) {
            Remove-Item -LiteralPath $TargetRoot -Recurse -Force -ErrorAction SilentlyContinue
            if (-not (Test-Path -LiteralPath $TargetRoot)) { $ok = $true }
            else { Start-Sleep -Milliseconds 400 }
        }
        if ($ok) {
            Write-Host "已删除安装目录：$TargetRoot"
        } else {
            Write-Host "[WARN] 安装目录未完全删除：$TargetRoot"
            Get-ChildItem -LiteralPath $TargetRoot -ErrorAction SilentlyContinue |
                ForEach-Object { Write-Host "       残留：$($_.Name)" }
            Write-Host '       原因通常有两个：'
            Write-Host '         · 安全软件正在扫描这些文件 —— 过几秒再运行一次 -Uninstall'
            Write-Host '         · 守护进程是旧版本、不响应停止请求 —— 重启电脑后删除该目录'
        }
    }

    Write-Host ''
    Write-Host '卸载完成。游戏目录里的 hid.dll 未动（需要的话手动删除）。'
    Write-Host '本窗口会自行关闭，之后即可删除 keepalive.cmd / keepalive.ps1 所在文件夹。'
}

# ---------------------------------------------------------------- 图形界面（WPF）

# WPF 界面（Windows PowerShell 5.1 自带PresentationFramework，零外部依赖）。
# 所有实际动作仍由本文件的 -Install / -Status / -Uninstall 子进程完成，
# GUI 只负责展示与转发，这样命令行用法与自动化测试完全不受影响。

function Invoke-KeepaliveCli {
    param([string[]]$CliArgs)
    $all = @('-NoProfile', '-WindowStyle', 'Hidden', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath) + $CliArgs
    $out = & powershell.exe @all 2>&1 | Out-String
    $code = $LASTEXITCODE
    return [pscustomobject]@{ Code = $code; Output = (($out -as [string]).Trim()) }
}

function Set-GuiMessage {
    param([string]$Text, [string]$Kind = 'muted')
    $brush = $script:WpfBrushMuted
    if ($Kind -eq 'ok') { $brush = $script:WpfBrushOk }
    elseif ($Kind -eq 'warn') { $brush = $script:WpfBrushWarn }
    elseif ($Kind -eq 'err') { $brush = $script:WpfBrushDanger }
    $script:WpfTxtMsg.Text = $Text
    $script:WpfTxtMsg.Foreground = $brush
}

function Update-GuiPump {
    try {
        $script:WpfWindow.UpdateLayout()
        $script:WpfWindow.Dispatcher.Invoke(
            [System.Windows.Threading.DispatcherPriority]::Render,
            [Action]{})
    } catch {}
}

function Set-GuiBusy {
    param([bool]$Busy)
    $enabled = -not $Busy
    $script:WpfBtnInstall.IsEnabled = $enabled
    $script:WpfBtnRefresh.IsEnabled = $enabled
    $script:WpfBtnOpenDir.IsEnabled = $enabled
    $script:WpfBtnUninstall.IsEnabled = $enabled
    $script:WpfBtnBrowse.IsEnabled = $enabled
    $script:WpfWindow.Cursor = if ($Busy) {
        [System.Windows.Input.Cursors]::Wait
    } else {
        [System.Windows.Input.Cursors]::Arrow
    }
    Update-GuiPump
}

function Update-GuiStatus {
    $gd = $script:WpfTxtGameDir.Text.Trim()
    if (-not $gd) {
        try { $gd = Find-GameDir } catch { $gd = '' }
    }
    if ($gd) {
        $script:WpfTxtGameVal.Text = $gd
        $script:WpfTxtGameVal.Foreground = $script:WpfBrushText
        $dll = Join-Path $gd 'hid.dll'
        if ([IO.File]::Exists($dll)) {
            $len = (Get-Item -LiteralPath $dll).Length
            if (Test-IsOurBuild $dll) {
                $script:WpfTxtDllVal.Text = ("存在 · {0:N0} 字节 · 我们的构建" -f $len)
                $script:WpfTxtDllVal.Foreground = $script:WpfBrushOk
            } else {
                $script:WpfTxtDllVal.Text = ("存在 · {0:N0} 字节 · 非我们的文件" -f $len)
                $script:WpfTxtDllVal.Foreground = $script:WpfBrushWarn
            }
        } else {
            $script:WpfTxtDllVal.Text = '缺失'
            $script:WpfTxtDllVal.Foreground = $script:WpfBrushWarn
        }
    } else {
        $script:WpfTxtGameVal.Text = '未找到（请点「选择文件夹」）'
        $script:WpfTxtGameVal.Foreground = $script:WpfBrushWarn
        $script:WpfTxtDllVal.Text = '—'
        $script:WpfTxtDllVal.Foreground = $script:WpfBrushMuted
    }

    $procs = @(Get-KeepaliveProcesses)
    if ($procs.Count -gt 0) {
        $ids = ($procs | ForEach-Object { $_.ProcessId }) -join ', '
        $script:WpfTxtProcVal.Text = "运行中 · $($procs.Count) 个（PID $ids）"
        $script:WpfTxtProcVal.Foreground = $script:WpfBrushOk
        $script:WpfTxtBadge.Text = '守护运行中'
        $script:WpfTxtBadge.Foreground = $script:WpfBrushOk
        $script:WpfBadge.Background = $script:WpfBrushOkBg
    } else {
        $script:WpfTxtProcVal.Text = '未运行'
        $script:WpfTxtProcVal.Foreground = $script:WpfBrushWarn
        $script:WpfTxtBadge.Text = '守护未运行'
        $script:WpfTxtBadge.Foreground = $script:WpfBrushMuted
        $script:WpfBadge.Background = $script:WpfBrushMutedBg
    }

    if (Test-Path -LiteralPath $StartupCmd) {
        $script:WpfTxtAutoVal.Text = '已启用'
        $script:WpfTxtAutoVal.Foreground = $script:WpfBrushOk
    } else {
        $script:WpfTxtAutoVal.Text = '未启用'
        $script:WpfTxtAutoVal.Foreground = $script:WpfBrushMuted
    }

    if (Test-Path -LiteralPath $InstalledDll) {
        $blen = (Get-Item -LiteralPath $InstalledDll).Length
        $script:WpfTxtBakVal.Text = ("存在 · {0:N0} 字节" -f $blen)
        $script:WpfTxtBakVal.Foreground = $script:WpfBrushText
    } else {
        $script:WpfTxtBakVal.Text = '缺失（尚未安装）'
        $script:WpfTxtBakVal.Foreground = $script:WpfBrushMuted
    }

    try {
        if ([IO.File]::Exists($InstalledLog)) {
            $lines = @(Get-Content -LiteralPath $InstalledLog -Tail 5 -ErrorAction SilentlyContinue)
            if ($lines.Count -gt 0) {
                $script:WpfTxtLog.Text = ($lines -join "`r`n")
                return
            }
        }
        $script:WpfTxtLog.Text = '（暂无日志）'
    } catch {
        $script:WpfTxtLog.Text = '（日志读取失败）'
    }
}

function Start-Gui {
    param([switch]$SelfTest)

    Add-Type -AssemblyName PresentationFramework
    Add-Type -AssemblyName PresentationCore
    Add-Type -AssemblyName WindowsBase
    Add-Type -AssemblyName System.Windows.Forms

    $xaml = @'
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation"
        xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
        Title="R3nzSkin 守护"
        Width="640" Height="606"
        WindowStartupLocation="CenterScreen"
        ResizeMode="NoResize"
        Background="#F8FAFC"
        FontFamily="Microsoft YaHei UI, Segoe UI"
        FontSize="13"
        UseLayoutRounding="True"
        SnapsToDevicePixels="True">
  <Window.Resources>
    <SolidColorBrush x:Key="BrushText" Color="#0F172A"/>
    <SolidColorBrush x:Key="BrushMuted" Color="#64748B"/>
    <SolidColorBrush x:Key="BrushPrimary" Color="#1E3A8A"/>
    <SolidColorBrush x:Key="BrushDanger" Color="#DC2626"/>
    <SolidColorBrush x:Key="BrushOk" Color="#15803D"/>
    <SolidColorBrush x:Key="BrushWarn" Color="#B45309"/>
    <SolidColorBrush x:Key="BrushOkBg" Color="#DCFCE7"/>
    <SolidColorBrush x:Key="BrushMutedBg" Color="#E2E8F0"/>
    <SolidColorBrush x:Key="BrushBorder" Color="#E2E8F0"/>
    <SolidColorBrush x:Key="BrushLine" Color="#CBD5E1"/>
    <SolidColorBrush x:Key="BrushCard" Color="#FFFFFF"/>

    <Style x:Key="BtnBase" TargetType="Button">
      <Setter Property="FontFamily" Value="Microsoft YaHei UI, Segoe UI"/>
      <Setter Property="FontSize" Value="13"/>
      <Setter Property="FontWeight" Value="SemiBold"/>
      <Setter Property="Height" Value="40"/>
      <Setter Property="Padding" Value="12,0"/>
      <Setter Property="Cursor" Value="Hand"/>
      <Setter Property="BorderThickness" Value="0"/>
      <Setter Property="FocusVisualStyle" Value="{x:Null}"/>
      <Setter Property="Template">
        <Setter.Value>
          <ControlTemplate TargetType="Button">
            <Border x:Name="Bd" Background="{TemplateBinding Background}"
                    BorderBrush="{TemplateBinding BorderBrush}"
                    BorderThickness="{TemplateBinding BorderThickness}"
                    CornerRadius="6" SnapsToDevicePixels="True">
              <ContentPresenter HorizontalAlignment="Center" VerticalAlignment="Center"
                                RecognizesAccessKey="True"/>
            </Border>
            <ControlTemplate.Triggers>
              <Trigger Property="IsMouseOver" Value="True">
                <Setter TargetName="Bd" Property="Opacity" Value="0.88"/>
              </Trigger>
              <Trigger Property="IsPressed" Value="True">
                <Setter TargetName="Bd" Property="Opacity" Value="0.76"/>
              </Trigger>
              <Trigger Property="IsEnabled" Value="False">
                <Setter TargetName="Bd" Property="Opacity" Value="0.45"/>
              </Trigger>
            </ControlTemplate.Triggers>
          </ControlTemplate>
        </Setter.Value>
      </Setter>
    </Style>

    <Style x:Key="BtnPrimary" TargetType="Button" BasedOn="{StaticResource BtnBase}">
      <Setter Property="Background" Value="{StaticResource BrushPrimary}"/>
      <Setter Property="Foreground" Value="White"/>
    </Style>
    <Style x:Key="BtnSecondary" TargetType="Button" BasedOn="{StaticResource BtnBase}">
      <Setter Property="Background" Value="White"/>
      <Setter Property="Foreground" Value="{StaticResource BrushPrimary}"/>
      <Setter Property="BorderBrush" Value="{StaticResource BrushLine}"/>
      <Setter Property="BorderThickness" Value="1"/>
    </Style>
    <Style x:Key="BtnDanger" TargetType="Button" BasedOn="{StaticResource BtnBase}">
      <Setter Property="Background" Value="White"/>
      <Setter Property="Foreground" Value="{StaticResource BrushDanger}"/>
      <Setter Property="BorderBrush" Value="#FECACA"/>
      <Setter Property="BorderThickness" Value="1"/>
    </Style>
    <Style x:Key="BtnLink" TargetType="Button" BasedOn="{StaticResource BtnBase}">
      <Setter Property="Background" Value="Transparent"/>
      <Setter Property="Foreground" Value="{StaticResource BrushPrimary}"/>
      <Setter Property="Height" Value="24"/>
      <Setter Property="Padding" Value="4,0"/>
      <Setter Property="FontWeight" Value="Normal"/>
      <Setter Property="FontSize" Value="12"/>
      <Setter Property="BorderThickness" Value="0"/>
    </Style>

    <Style x:Key="InputBox" TargetType="TextBox">
      <Setter Property="Height" Value="34"/>
      <Setter Property="Padding" Value="8,0"/>
      <Setter Property="VerticalContentAlignment" Value="Center"/>
      <Setter Property="Background" Value="White"/>
      <Setter Property="Foreground" Value="{StaticResource BrushText}"/>
      <Setter Property="BorderBrush" Value="{StaticResource BrushLine}"/>
      <Setter Property="BorderThickness" Value="1"/>
      <Setter Property="FontSize" Value="12.5"/>
    </Style>
  </Window.Resources>

  <Grid Margin="30,22,30,20">
    <Grid.RowDefinitions>
      <RowDefinition Height="Auto"/>
      <RowDefinition Height="Auto"/>
      <RowDefinition Height="Auto"/>
      <RowDefinition Height="Auto"/>
      <RowDefinition Height="Auto"/>
      <RowDefinition Height="Auto"/>
      <RowDefinition Height="Auto"/>
      <RowDefinition Height="*"/>
    </Grid.RowDefinitions>

    <Grid Grid.Row="0">
      <TextBlock Text="R3nzSkin 守护" FontSize="24" FontWeight="Bold"
                 Foreground="{StaticResource BrushText}" VerticalAlignment="Center"/>
      <Border x:Name="Badge" HorizontalAlignment="Right" VerticalAlignment="Center"
              CornerRadius="12" Background="{StaticResource BrushMutedBg}" Padding="10,4">
        <TextBlock x:Name="TxtBadge" Text="守护未运行" FontSize="11"
                   FontWeight="SemiBold" Foreground="{StaticResource BrushMuted}"/>
      </Border>
    </Grid>

    <TextBlock Grid.Row="1" Margin="0,6,0,18"
               Text="自动放回被客户端删除的 hid.dll · 删除后约 50ms 恢复"
               FontSize="12" Foreground="{StaticResource BrushMuted}"/>

    <Grid Grid.Row="2" Margin="0,0,0,16">
      <Grid.ColumnDefinitions>
        <ColumnDefinition Width="72"/>
        <ColumnDefinition Width="*"/>
        <ColumnDefinition Width="Auto"/>
      </Grid.ColumnDefinitions>
      <TextBlock Grid.Column="0" Text="游戏目录" VerticalAlignment="Center"
                 FontSize="12.5" Foreground="{StaticResource BrushMuted}"/>
      <TextBox x:Name="TxtGameDir" Grid.Column="1" Style="{StaticResource InputBox}" Margin="0,0,10,0"/>
      <Button x:Name="BtnBrowse" Grid.Column="2" Content="选择文件夹"
              Style="{StaticResource BtnSecondary}" Height="34" FontSize="12" Padding="12,0"/>
    </Grid>

    <Border Grid.Row="3" Background="{StaticResource BrushCard}"
            BorderBrush="{StaticResource BrushBorder}" BorderThickness="1"
            CornerRadius="8" Padding="22,16" Margin="0,0,0,12">
      <StackPanel>
        <Grid Margin="0,0,0,10">
          <Grid.ColumnDefinitions>
            <ColumnDefinition Width="104"/>
            <ColumnDefinition Width="*"/>
          </Grid.ColumnDefinitions>
          <TextBlock Grid.Column="0" Text="游戏目录" FontSize="12.5" Foreground="{StaticResource BrushMuted}"/>
          <TextBlock x:Name="TxtGameVal" Grid.Column="1" Text="—" FontSize="12.5"
                     Foreground="{StaticResource BrushText}" TextWrapping="Wrap"/>
        </Grid>
        <Grid Margin="0,0,0,10">
          <Grid.ColumnDefinitions>
            <ColumnDefinition Width="104"/>
            <ColumnDefinition Width="*"/>
          </Grid.ColumnDefinitions>
          <TextBlock Grid.Column="0" Text="hid.dll" FontSize="12.5" Foreground="{StaticResource BrushMuted}"/>
          <TextBlock x:Name="TxtDllVal" Grid.Column="1" Text="—" FontSize="12.5"
                     Foreground="{StaticResource BrushText}" TextWrapping="Wrap"/>
        </Grid>
        <Grid Margin="0,0,0,10">
          <Grid.ColumnDefinitions>
            <ColumnDefinition Width="104"/>
            <ColumnDefinition Width="*"/>
          </Grid.ColumnDefinitions>
          <TextBlock Grid.Column="0" Text="守护进程" FontSize="12.5" Foreground="{StaticResource BrushMuted}"/>
          <TextBlock x:Name="TxtProcVal" Grid.Column="1" Text="未运行" FontSize="12.5"
                     Foreground="{StaticResource BrushText}" TextWrapping="Wrap"/>
        </Grid>
        <Grid Margin="0,0,0,10">
          <Grid.ColumnDefinitions>
            <ColumnDefinition Width="104"/>
            <ColumnDefinition Width="*"/>
          </Grid.ColumnDefinitions>
          <TextBlock Grid.Column="0" Text="登录自启" FontSize="12.5" Foreground="{StaticResource BrushMuted}"/>
          <TextBlock x:Name="TxtAutoVal" Grid.Column="1" Text="未启用" FontSize="12.5"
                     Foreground="{StaticResource BrushText}"/>
        </Grid>
        <Grid>
          <Grid.ColumnDefinitions>
            <ColumnDefinition Width="104"/>
            <ColumnDefinition Width="*"/>
          </Grid.ColumnDefinitions>
          <TextBlock Grid.Column="0" Text="备份文件" FontSize="12.5" Foreground="{StaticResource BrushMuted}"/>
          <TextBlock x:Name="TxtBakVal" Grid.Column="1" Text="缺失" FontSize="12.5"
                     Foreground="{StaticResource BrushText}"/>
        </Grid>
      </StackPanel>
    </Border>

    <Border Grid.Row="4" Background="{StaticResource BrushCard}"
            BorderBrush="{StaticResource BrushBorder}" BorderThickness="1"
            CornerRadius="8" Padding="18,10,18,12" Margin="0,0,0,16">
      <StackPanel>
        <Grid Margin="0,0,0,4">
          <TextBlock Text="最近日志" FontSize="11.5" Foreground="{StaticResource BrushMuted}"
                     VerticalAlignment="Center"/>
          <Button x:Name="BtnLog" Content="打开日志文件" HorizontalAlignment="Right"
                  Style="{StaticResource BtnLink}"/>
        </Grid>
        <TextBox x:Name="TxtLog" IsReadOnly="True" BorderThickness="0" Background="White"
                 Foreground="{StaticResource BrushMuted}" FontFamily="Consolas" FontSize="11.5"
                 Height="84" TextWrapping="Wrap" VerticalScrollBarVisibility="Auto"
                 HorizontalScrollBarVisibility="Disabled" IsTabStop="False"/>
      </StackPanel>
    </Border>

    <Grid Grid.Row="5" Margin="0,0,0,12">
      <Grid.ColumnDefinitions>
        <ColumnDefinition Width="Auto"/>
        <ColumnDefinition Width="*"/>
        <ColumnDefinition Width="Auto"/>
        <ColumnDefinition Width="Auto"/>
        <ColumnDefinition Width="Auto"/>
      </Grid.ColumnDefinitions>
      <Button x:Name="BtnInstall" Grid.Column="0" Content="安装并启动守护"
              Style="{StaticResource BtnPrimary}" Width="184"/>
      <Button x:Name="BtnRefresh" Grid.Column="2" Content="刷新状态"
              Style="{StaticResource BtnSecondary}" Width="94" Margin="0,0,10,0"/>
      <Button x:Name="BtnOpenDir" Grid.Column="3" Content="打开安装目录"
              Style="{StaticResource BtnSecondary}" Width="114" Margin="0,0,10,0"/>
      <Button x:Name="BtnUninstall" Grid.Column="4" Content="卸载守护"
              Style="{StaticResource BtnDanger}" Width="94"/>
    </Grid>

    <TextBlock x:Name="TxtMsg" Grid.Row="6" Text="准备就绪。" FontSize="12"
               Foreground="{StaticResource BrushMuted}" TextWrapping="Wrap"/>
  </Grid>
</Window>
'@

    $reader = [System.Xml.XmlReader]::Create([System.IO.StringReader]::new($xaml))
    try {
        $window = [System.Windows.Markup.XamlReader]::Load($reader)
    } finally {
        $reader.Close()
    }
    $script:WpfWindow = $window

    foreach ($n in 'Badge', 'TxtBadge', 'TxtGameDir', 'TxtGameVal', 'TxtDllVal',
                   'TxtProcVal', 'TxtAutoVal', 'TxtBakVal', 'TxtLog', 'TxtMsg',
                   'BtnBrowse', 'BtnInstall', 'BtnRefresh', 'BtnOpenDir', 'BtnUninstall', 'BtnLog') {
        Set-Variable -Name ("Wpf" + $n) -Value $window.FindName($n) -Scope Script
    }
    $script:WpfBrushText     = $window.Resources['BrushText']
    $script:WpfBrushMuted    = $window.Resources['BrushMuted']
    $script:WpfBrushOk       = $window.Resources['BrushOk']
    $script:WpfBrushWarn     = $window.Resources['BrushWarn']
    $script:WpfBrushDanger   = $window.Resources['BrushDanger']
    $script:WpfBrushOkBg     = $window.Resources['BrushOkBg']
    $script:WpfBrushMutedBg  = $window.Resources['BrushMutedBg']
    # FindName 返回的命名元素在资源之外，按 x:Name 取引用
    $script:WpfBadge = $window.FindName('Badge')

    # ---- 事件 ----
    $script:WpfBtnBrowse.Add_Click({
        $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
        $dlg.Description = '选择 League of Legends.exe 所在的 Game 目录'
        $dlg.ShowNewFolderButton = $false
        $cur = $script:WpfTxtGameDir.Text.Trim()
        if ($cur -and (Test-Path -LiteralPath $cur)) { $dlg.SelectedPath = $cur }
        if ($dlg.ShowDialog() -eq [System.Windows.Forms.DialogResult]::OK) {
            $script:WpfTxtGameDir.Text = $dlg.SelectedPath
            Update-GuiStatus
            Set-GuiMessage '已更新游戏目录。' 'muted'
        }
        $dlg.Dispose()
    })

    $script:WpfBtnRefresh.Add_Click({
        Set-GuiBusy $true
        Update-GuiStatus
        Set-GuiBusy $false
        Set-GuiMessage '状态已刷新。' 'muted'
    })

    $script:WpfBtnInstall.Add_Click({
        $gd = $script:WpfTxtGameDir.Text.Trim()
        if (-not $gd) {
            Set-GuiMessage '请先选择游戏目录（League of Legends.exe 所在目录）。' 'err'
            return
        }
        if (-not (Test-Path -LiteralPath (Join-Path $gd 'League of Legends.exe'))) {
            Set-GuiMessage '所选目录下没有 League of Legends.exe，请重新选择 Game 目录。' 'err'
            return
        }
        if (-not (Test-Path -LiteralPath (Join-Path $SelfDir 'hid.dll'))) {
            Set-GuiMessage '当前文件夹里没有 hid.dll，请把 hid.dll 与脚本放在同一文件夹。' 'err'
            return
        }
        Set-GuiBusy $true
        Set-GuiMessage '正在安装并启动守护…' 'muted'
        $r = Invoke-KeepaliveCli -CliArgs @('-Install', '-GameDir', $gd)
        Set-GuiBusy $false
        Update-GuiStatus
        if ($r.Code -eq 0) {
            Set-GuiMessage '安装完成，守护已在后台运行；以后被删会自动补回。' 'ok'
        } else {
            Set-GuiMessage ("安装失败（退出码 " + $r.Code + "）。可用 keepalive.cmd -Install 查看详细输出。") 'err'
        }
    })

    $script:WpfBtnUninstall.Add_Click({
        $ans = [System.Windows.MessageBox]::Show(
            $script:WpfWindow,
            "确定要卸载守护吗？`r`n`r`n将停止守护进程、删除登录自启与安装目录。`r`n游戏目录里的 hid.dll 不会被删除。",
            '卸载确认',
            [System.Windows.MessageBoxButton]::YesNo,
            [System.Windows.MessageBoxImage]::Question)
        if ($ans -ne [System.Windows.MessageBoxResult]::Yes) { return }
        Set-GuiBusy $true
        Set-GuiMessage '正在停止守护并清理…' 'muted'
        $r = Invoke-KeepaliveCli -CliArgs @('-Uninstall')
        Set-GuiBusy $false
        Update-GuiStatus
        if ($r.Code -eq 0) {
            Set-GuiMessage '已卸载完成。需要时重新点「安装并启动守护」即可。' 'ok'
        } else {
            Set-GuiMessage ("卸载未完全成功（退出码 " + $r.Code + "）。请稍后重试。") 'err'
        }
    })

    $script:WpfBtnOpenDir.Add_Click({
        if (Test-Path -LiteralPath $TargetRoot) {
            Start-Process -FilePath 'explorer.exe' -ArgumentList ('"' + $TargetRoot + '"')
        } else {
            Set-GuiMessage ("安装目录还不存在：$TargetRoot（尚未安装）") 'muted'
        }
    })

    $script:WpfBtnLog.Add_Click({
        if ([IO.File]::Exists($InstalledLog)) {
            Start-Process -FilePath 'notepad.exe' -ArgumentList ('"' + $InstalledLog + '"')
        } else {
            Set-GuiMessage '还没有日志（守护尚未运行过）。' 'muted'
        }
    })

    # 初始填充 + 刷新
    Set-GuiBusy $true
    Set-GuiMessage '正在查找游戏目录…' 'muted'
    try {
        $auto = Find-GameDir
        if ($auto) { $script:WpfTxtGameDir.Text = $auto }
    } catch {}
    Update-GuiStatus
    Set-GuiBusy $false
    if ($script:WpfTxtMsg.Text -eq '正在查找游戏目录…') {
        Set-GuiMessage '准备就绪。点击「安装并启动守护」即可。' 'muted'
    }

    if ($SelfTest) {
        Write-Output ("GUI_SELFTEST OK gamedir={0} watchers={1} backup={2} startup={3}" -f `
            $script:WpfTxtGameVal.Text, $script:WpfTxtProcVal.Text, $script:WpfTxtBakVal.Text, $script:WpfTxtAutoVal.Text)
        $window.Close()
        return
    }

    [void]$window.ShowDialog()
}

# ---------------------------------------------------------------- 分发

if ($Watch)           { Start-Watch }
elseif ($Uninstall)   { Invoke-Uninstall }
elseif ($Status)      { Show-Status }
elseif ($Install)     { Start-Install }
elseif ($Gui -or $PSBoundParameters.Count -eq 0) { Start-Gui -SelfTest:$GuiSelfTest }
else                  { Start-Gui }
