# collect_hb_log.ps1 -- gather R3nzSkin in-process heartbeat logs (r3nz_dll.log)
#
# Why this exists:
#   heartbeat.hpp writes to GetTempPathW() of the GAME process. When the game is
#   started from a shell whose TEMP was redirected (observed: DSH session shells,
#   TEMP=C:\Users\<u>\AppData\Local\Temp\dsh-XXXX), the log lands in that subdir
#   instead of the top-level TEMP. A plain Get-Content on the top-level path then
#   reports "file missing" even though the DLL ran fine.
#
# Usage:
#   .\collect_hb_log.ps1 -Clean     # before the game run: move old logs aside
#   .\collect_hb_log.ps1            # after the game run: print every log found
#   .\collect_hb_log.ps1 -Key       # after the game run: print only verdict lines
#
# R1 (ban-risk research): diagnostic logs are OFF by default. New logs are
# only written when R3NZSKIN_DIAG_LOG=1 is set in the environment of the game
# process, and only to the single location GetTempPathW()\r3nz_dll.log (no
# fallback to LOCALAPPDATA or the DLL/Game directory). This script still
# scans the legacy locations so old logs remain readable.
#
# ASCII only on purpose (no BOM needed, safe under any console code page).

[CmdletBinding()]
param(
    [switch]$Clean,
    [switch]$Key,
    [string]$TempRoot = (Join-Path $env:LOCALAPPDATA 'Temp')
)

$ErrorActionPreference = 'SilentlyContinue'

if (-not (Test-Path -LiteralPath $TempRoot)) {
    Write-Host "TEMP root not found: $TempRoot"
    exit 1
}

$logs = @(Get-ChildItem -LiteralPath $TempRoot -Filter 'r3nz_dll.log' -Recurse -File)

if ($Clean) {
    if ($logs.Count -eq 0) {
        Write-Host "clean: no r3nz_dll.log found under $TempRoot -- nothing to do"
        exit 0
    }
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    foreach ($f in $logs) {
        $bak = "$($f.FullName).bak-$stamp"
        Move-Item -LiteralPath $f.FullName -Destination $bak -Force
        if ($?) { Write-Host "clean: moved -> $bak" }
        else    { Write-Host "clean: MOVE FAILED -> $($f.FullName)" }
    }
    Write-Host "clean: done. Now start the game."
    exit 0
}

if ($logs.Count -eq 0) {
    Write-Host "collect: NO r3nz_dll.log found under $TempRoot"
    Write-Host "collect: -> the worker thread never ran, or the DLL was never loaded"
    exit 2
}

$keyPattern = 'FIRST CALL|self_hook|Hooks::install|init_imgui|init_device|DllAttach|StartWorker|wait loop|vtable'

foreach ($f in ($logs | Sort-Object LastWriteTime)) {
    Write-Host ''
    Write-Host ('=' * 78)
    Write-Host ("FILE  {0}" -f $f.FullName)
    Write-Host ("TIME  {0}   SIZE {1} B" -f $f.LastWriteTime, $f.Length)
    Write-Host ('=' * 78)

    $lines = Get-Content -LiteralPath $f.FullName
    if ($Key) {
        $hit = $lines | Select-String -Pattern $keyPattern
        if ($hit) { $hit | ForEach-Object { $_.Line } }
        else      { Write-Host '(no verdict lines matched)' }
    }
    else {
        $lines | ForEach-Object { $_ }
    }
}

Write-Host ''
Write-Host ('-' * 78)
Write-Host 'VERDICT CHECK'
Write-Host ('-' * 78)

$all = @()
foreach ($f in $logs) { $all += (Get-Content -LiteralPath $f.FullName) }

function Has($p) { [bool]($all | Select-String -Pattern $p -Quiet) }

Write-Host ("FIRST CALL present        : {0}" -f (Has 'FIRST CALL'))
Write-Host ("in-place vtable rewrite   : {0}" -f (Has 'vtable|shared vtable|virtual table'))
Write-Host ("vtable not writable       : {0}" -f (Has 'not writable'))
Write-Host ("self_hook SUCCEEDED       : {0}" -f (Has 'self_hook SUCCEEDED'))
Write-Host ("self_hook FAILED          : {0}" -f (Has 'self_hook FAILED'))
Write-Host ("init_imgui returned       : {0}" -f (Has 'init_imgui returned'))
Write-Host ("DllAttach enter           : {0}" -f (Has 'DllAttach enter'))
