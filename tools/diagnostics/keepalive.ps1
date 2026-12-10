<#
keepalive.ps1 -- 不依赖 Python 的 hid.dll 守护（Windows 自带 PowerShell 即可）。

为什么需要：issue #1 反馈客户端在**启动游戏时**就会删掉 Game\hid.dll。
用户态挡不住删除（根因见 docs/38），只能"删了立刻放回"。

为什么不直接用 FileSystemWatcher：本机实测 WaitForChanged 在该宿主上
不投递删除事件（无论是否设 EnableRaisingEvents），空转不触发。
改用 50ms 轮询 + .NET 静态 IO，实测恢复延迟 41-88ms，与 Python 版
（35-48ms）同一量级，且没有任何运行时依赖。

安全约束（与 r3nz_keepalive.py 保持一致）：
  1. 只在目标**不存在**时写入 -> 绝不会覆盖客户端放回的官方文件
  2. 原子写：先 .tmp 再 move -> 游戏不会读到半写文件
  3. 只碰 Game\hid.dll 这一个路径

升级跟随：游戏目录里若换成了我们的新版构建，会把备份更新过去。
不做这件事的话，用户升级 hid.dll 后被删会被补回**旧版本**，
表现为"文件在、换肤却像旧版"的诡异故障，且极难归因。

参数：
  -GameDir    游戏 Game 目录（必填）
  -Backup     备份的 hid.dll 路径（必填，安装器会放好）
  -IntervalMs 轮询间隔，默认 50
  -Log        日志文件路径（可选）
#>
param(
    [Parameter(Mandatory=$true)][string]$GameDir,
    [Parameter(Mandatory=$true)][string]$Backup,
    [int]$IntervalMs = 50,
    [string]$Log = ''
)

$ErrorActionPreference = 'Continue'
$dst = Join-Path $GameDir 'hid.dll'
$tmp = Join-Path $GameDir 'hid.r3nz.tmp'

function Write-Log([string]$m) {
    if ($Log) {
        try { Add-Content -LiteralPath $Log -Value ((Get-Date -Format 'yyyy-MM-dd HH:mm:ss.fff') + '  ' + $m) } catch {}
    }
}

if (-not [IO.File]::Exists($Backup)) {
    Write-Log "FATAL backup missing: $Backup"
    Write-Host "[FAIL] backup not found: $Backup"
    exit 3
}
if (-not [IO.Directory]::Exists($GameDir)) {
    Write-Log "FATAL game dir missing: $GameDir"
    Write-Host "[FAIL] game dir not found: $GameDir"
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

# 判断"这是我们的构建"不用文件大小猜：官方 System32\hid.dll 只有 ~37KB，
# 且不含我们的导出名 R3nzSkinStartWorker。两者都满足才认，避免把客户端放回的
# 官方文件误当新版备份（那样以后就永远补回官方 DLL 了）。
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

function Update-BackupIfUpgraded {
    if (-not [IO.File]::Exists($dst)) { return }
    if (-not (Test-IsOurBuild $dst)) { return }
    try {
        $hDst = (Get-FileHash -LiteralPath $dst -Algorithm SHA256).Hash
        $hBak = (Get-FileHash -LiteralPath $Backup -Algorithm SHA256).Hash
        if ($hDst -ne $hBak) {
            Copy-Item -LiteralPath $dst -Destination $Backup -Force
            Write-Log ("BACKUP-UPDATED followed upgrade " + $hBak.Substring(0,8) + " -> " + $hDst.Substring(0,8))
        }
    } catch {
        Write-Log ("BACKUP-UPDATE-FAIL " + $_.Exception.Message)
    }
}

Write-Log "START gamdir=$GameDir backup=$Backup interval=${IntervalMs}ms"
Write-Host "守护中：$dst"
Write-Host "备份  ：$Backup"
Write-Host "间隔  ：${IntervalMs}ms   Ctrl+C 退出"

[void](Restore-Hid)
[void](Update-BackupIfUpgraded)

# 只在目标的大小/mtime 变化时才比对哈希：升级是罕见事件，不必每轮都算 1.7MB。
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
