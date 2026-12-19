<#
keepalive.ps1 -- R3nzSkin 的 hid.dll 守护（安装 + 运行，单文件）。

## 为什么需要

issue #1 反馈：客户端在**启动游戏时**就会删掉 Game\hid.dll（不只是手动点「修复」）。
用户态挡不住删除（根因见 docs/38），只能"删了立刻放回"。

## 一个文件，四种用法

  双击同目录的 keepalive.cmd          -> 安装（等价于 -Install）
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
        return @(Get-CimInstance Win32_Process -Filter "Name='powershell.exe'" -ErrorAction Stop |
            Where-Object {
                $_.CommandLine -and
                ($_.CommandLine -match 'keepalive\.ps1') -and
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

# ---------------------------------------------------------------- 分发

if ($Watch)         { Start-Watch }
elseif ($Uninstall) { Invoke-Uninstall }
elseif ($Status)    { Show-Status }
else                { Start-Install }
