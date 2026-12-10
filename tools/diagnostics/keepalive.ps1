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
    [int]$IntervalMs = 50,
    [string]$Log = '',
    # 下面两个只给自动化测试用：避免测试污染真实"启动"文件夹或遗留后台进程
    [switch]$NoStartup,
    [switch]$NoLaunch
)

$ErrorActionPreference = 'Continue'
$SelfDir = $PSScriptRoot
if (-not $TargetRoot) { $TargetRoot = Join-Path $env:LOCALAPPDATA 'R3nzSkin' }
$StartupDir = [Environment]::GetFolderPath('Startup')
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
    foreach ($r in @('D:\Game','C:\Program Files','D:\Program Files','E:\Game','F:\Game','C:\Game')) {
        if (Test-Path -LiteralPath $r) {
            $hit = Get-ChildItem -LiteralPath $r -Recurse -Filter 'League of Legends.exe' -ErrorAction SilentlyContinue -Depth 6 | Select-Object -First 1
            if ($hit) { return $hit.DirectoryName }
        }
    }
    return ''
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
    if (-not $GameDir) {
        Write-Host '[FAIL] -Watch 需要 -GameDir'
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

    [void](Restore-Hid)
    [void](Update-BackupIfUpgraded)

    # 只在目标大小/mtime 变化时才比对哈希：升级是罕见事件，不必每轮扫 1.7MB。
    $lastSig = ''
    while ($true) {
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

    # 登录自启：写"启动"文件夹，不建计划任务、不写注册表
    if (-not $NoStartup) {
        $line = '@echo off' + "`r`n" +
                'rem R3nzSkin keepalive - generated by keepalive.ps1 -Install' + "`r`n" +
                'rem delete this .cmd to disable autostart' + "`r`n" +
                'start "" /min powershell -NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "' + $InstalledPs1 + '" -Watch -GameDir "' + $GameDir + '" -Backup "' + $InstalledDll + '" -Log "' + $InstalledLog + '"'
        [IO.File]::WriteAllText($StartupCmd, $line, [Text.Encoding]::ASCII)
        Write-Host "已添加登录自启：$StartupCmd"
    }

    # 放回游戏目录（已存在就不动 —— 绝不覆盖客户端放回的文件）
    $dst = Join-Path $GameDir 'hid.dll'
    if (-not (Test-Path -LiteralPath $dst)) {
        try {
            Copy-Item -LiteralPath $InstalledDll -Destination $dst -Force
            Write-Host "已放回：$dst"
        } catch {
            Write-Host "[WARN] 放回失败（可能需要管理员权限）：$($_.Exception.Message)"
        }
    } else {
        Write-Host "目标已存在，不覆盖：$dst"
    }

    # 后台起守护
    if (-not $NoLaunch) {
        $psi = New-Object Diagnostics.ProcessStartInfo
        $psi.FileName = 'powershell.exe'
        $psi.Arguments = '-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File "' + $InstalledPs1 + '" -Watch -GameDir "' + $GameDir + '" -Backup "' + $InstalledDll + '" -Log "' + $InstalledLog + '"'
        $psi.UseShellExecute = $false
        $psi.CreateNoWindow = $true
        try { [void][Diagnostics.Process]::Start($psi); Write-Host '守护已在后台启动。' } catch { Write-Host "[WARN] 后台启动失败：$($_.Exception.Message)" }
    }

    Write-Host ''
    Write-Host '完成。以后不需要再手动复制 hid.dll；被删会自动补回（约 50ms 内）。'
    Write-Host '查看状态：keepalive.cmd -Status'
    Write-Host "取消自启：删除 $StartupCmd"
    Write-Host '彻底卸载：keepalive.cmd -Uninstall'
}

# ---------------------------------------------------------------- 状态/卸载

function Show-Status {
    $gd = Find-GameDir
    Write-Host "安装目录 ：$TargetRoot"
    Write-Host "备份文件 ：$InstalledDll  $(if (Test-Path -LiteralPath $InstalledDll) {'[存在]'} else {'[缺失]'})"
    Write-Host "登录自启 ：$StartupCmd  $(if (Test-Path -LiteralPath $StartupCmd) {'[已启用]'} else {'[未启用]'})"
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
    if (Test-Path -LiteralPath $StartupCmd) {
        Remove-Item -LiteralPath $StartupCmd -Force
        Write-Host "已删除登录自启：$StartupCmd"
    }
    if (Test-Path -LiteralPath $TargetRoot) {
        Remove-Item -LiteralPath $TargetRoot -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host "已删除安装目录：$TargetRoot"
    }
    Write-Host '卸载完成。游戏目录里的 hid.dll 未动（需要的话手动删除）。'
    Write-Host '注意：已在运行的守护会继续到进程结束；重启后不再自启。'
}

# ---------------------------------------------------------------- 分发

if ($Watch)         { Start-Watch }
elseif ($Uninstall) { Invoke-Uninstall }
elseif ($Status)    { Show-Status }
else                { Start-Install }
