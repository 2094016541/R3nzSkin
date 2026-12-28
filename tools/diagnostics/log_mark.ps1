# log_mark.ps1 -- record the current EOF offset of every R3nzSkin log we care about.
#
# Why not just delete the logs:
#   %LOCALAPPDATA%\Temp may be read-only for the agent sandbox. Instead of moving
#   files aside we record each file's current byte length; report_logs.ps1 then
#   prints only the bytes appended after this mark.
#
# Snapshot format: plain text, one "LEN<TAB>PATH" line per file. Deliberately
# NOT JSON -- ConvertFrom-Json under Windows PowerShell 5.1 repeatedly mangled
# an array into a single object (once with a BOM, once by flattening the array),
# which made report_logs.ps1 report all-False while the DLL was working fine.
# A tab-separated list cannot fail that way.
#
# ASCII only. Run from the repo root:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\diagnostics\log_mark.ps1
#
# R1: diagnostic logs are opt-in (R3NZSKIN_DIAG_LOG=1) and single-location
# (GetTempPathW of the process). Without the switch no new bytes are appended.

$ErrorActionPreference = 'SilentlyContinue'

$gameDir = 'D:\Game\weGameApps\英雄联盟\Game'
if (Test-Path 'artifacts\game_dir.txt') {
    $g = (Get-Content 'artifacts\game_dir.txt' -TotalCount 1)
    if ($g) { $gameDir = $g.Trim() }
}

$tempRoot = Join-Path $env:LOCALAPPDATA 'Temp'
$names = @('r3nz_dll.log', 'r3nz_sig.log', 'r3nz_inj.log', 'r3nz_gc_k1.txt', 'r3nz_gc_k2.txt')

$paths = @()
foreach ($n in $names) {
    $paths += (Join-Path $tempRoot $n)
    $paths += (Join-Path $gameDir $n)
}
# dsh-isolated TEMP subtree, in case the game was launched from a DSH shell
$paths += @(Get-ChildItem -LiteralPath $tempRoot -Filter 'r3nz_dll.log' -Recurse -File |
            ForEach-Object { $_.FullName })

$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("# r3nz log snapshot  " + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
$lines.Add("# format: LEN<TAB>PATH   (-1 = file absent at mark time)")

$count = 0
foreach ($p in ($paths | Sort-Object -Unique)) {
    $len = -1
    if (Test-Path -LiteralPath $p) {
        $len = (Get-Item -LiteralPath $p).Length
    }
    $lines.Add([string]$len + "`t" + $p)
    $count++
}

$out = Join-Path (Get-Location) 'artifacts\_logsnap.txt'
[System.IO.File]::WriteAllLines($out, $lines, (New-Object System.Text.UTF8Encoding($false)))

Write-Host ("mark: {0} entries -> {1}   {2}" -f $count, $out, (Get-Date -Format 'HH:mm:ss'))
foreach ($ln in $lines) {
    if ($ln.StartsWith('#')) { continue }
    $tab = $ln.IndexOf("`t")
    Write-Host ("  {0,10}  {1}" -f $ln.Substring(0, $tab), $ln.Substring($tab + 1))
}
