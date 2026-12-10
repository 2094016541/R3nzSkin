# stage_release.ps1 -- stage the release payload into a directory.
#
# Why this is a separate .ps1 and not inline in the .bat
# ------------------------------------------------------
# The files inside the release zip have Chinese names on purpose
# (README-使用方法.md, 安装说明.txt): the audience reads Chinese, and a file
# called "README.md" in a folder full of Chinese instructions is worse than
# useless. But cmd.exe parses .bat as raw OEM bytes, and UTF-8 CJK inside a
# .bat breaks quote pairing -- the script then executes fragments of the
# Chinese text as commands. That is not theoretical; it happened twice here.
#
# PowerShell reads .ps1 as UTF-8 with BOM or as the system codepage, handles
# -LiteralPath for names containing spaces or CJK, and never makes cmd look
# at the characters. So: .bat stays pure ASCII and just calls this, this file
# holds the names.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File stage_release.ps1 `
#       -StageDir <dir> -DllPath <path> -GuidePath <path> -NotePath <path> -LicensePath <path>

param(
    [Parameter(Mandatory = $true)][string]$StageDir,
    [Parameter(Mandatory = $true)][string]$RepoRoot
)

$ErrorActionPreference = 'Stop'

# Paths with Chinese components are resolved here rather than passed in from
# the .bat, so the .bat never has to contain a non-ASCII byte at all.
#
# The user guide used to live at artifacts\README-使用方法.md. artifacts/ is
# gitignored, so a fresh clone did not have it and packaging failed with
# "missing source" -- the release could only be built on the machine that
# already had a build. It now lives in tools\release\user-guide.md, which is
# tracked, and it is renamed on the way into the zip.
$dllPath     = Join-Path $RepoRoot 'artifacts\proxy\hid.dll'
$guidePath   = Join-Path $RepoRoot 'tools\release\user-guide.md'
$notePath    = Join-Path $RepoRoot 'tools\release\install_note.txt'
$licensePath = Join-Path $RepoRoot 'LICENSE'
# 守护脚本随包发布：用户的机器上通常没有 Python，靠这两个文件自助恢复
# 被客户端删掉的 hid.dll（见 docs/38）。它们是普通数据文件，不是构建产物。
$keepPs1Path = Join-Path $RepoRoot 'tools\diagnostics\keepalive.ps1'
$keepCmdPath = Join-Path $RepoRoot 'tools\diagnostics\keepalive.cmd'

# Names as they should appear to the user inside the zip.
$targets = @(
    @{ Src = $dllPath;   Name = 'hid.dll' },
    @{ Src = $guidePath; Name = 'README-使用方法.md' },
    @{ Src = $notePath;  Name = '安装说明.txt' },
    @{ Src = $licensePath; Name = 'LICENSE' },
    @{ Src = $keepPs1Path; Name = 'keepalive.ps1' },
    @{ Src = $keepCmdPath; Name = 'keepalive.cmd' }
)

foreach ($t in $targets) {
    if (-not (Test-Path -LiteralPath $t.Src)) {
        Write-Host "[FAIL] missing source: $($t.Src)"
        exit 1
    }
    $dst = Join-Path $StageDir $t.Name
    Copy-Item -LiteralPath $t.Src -Destination $dst -Force
    if (-not (Test-Path -LiteralPath $dst)) {
        Write-Host "[FAIL] copy did not produce: $dst"
        exit 1
    }
    Write-Host ("  staged " + $t.Name)
}

# The one file whose absence would make the release useless.
if (-not (Test-Path -LiteralPath (Join-Path $StageDir 'hid.dll'))) {
    Write-Host '[FAIL] hid.dll was not staged'
    exit 1
}

exit 0
