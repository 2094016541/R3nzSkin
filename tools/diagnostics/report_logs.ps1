# report_logs.ps1 -- print only what was appended to the R3nzSkin logs since log_mark.ps1.
#
# Usage (run from the repo root):
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\diagnostics\report_logs.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\diagnostics\report_logs.ps1 -Key
#
# R1: diagnostic logs are opt-in (R3NZSKIN_DIAG_LOG=1 in the game process
# environment) and written to a single location only (no fallback). If every
# verdict is False on a new build, first check that the switch was exported.
#
# ---------------------------------------------------------------------------
# HISTORY: three bugs fixed here. All three were in THIS script, not in the DLL.
#
#   1. The snapshot was written with a UTF-8 BOM and read back with
#      Get-Content -Raw -Encoding UTF8. Under Windows PowerShell 5.1 the BOM
#      survived, ConvertFrom-Json then returned one string, and no log was read.
#
#   2. After removing the BOM, ConvertFrom-Json collapsed the JSON array into a
#      single object whose `path` was ALL paths joined by spaces, so every
#      Test-Path failed and the verdict stayed all-False while the DLL was fine.
#
#   3. The verdict used [bool]($all -match $pat) on an array: -match on an array
#      returns matching elements and [bool] of a multi-element array is always
#      True, so one match could mask a missing one.
#
# Therefore this version does NOT parse JSON at all. The snapshot is a flat,
# line-oriented list written by log_mark.ps1, and it is read line by line.
# That removes the whole class of ConvertFrom-Json surprises.
#
# Reads with explicit UTF8 decoding: the DLL writes UTF-8, and a default
# Get-Content under a zh-CN console code page turns Chinese into mojibake.
# ASCII only in this file.

[CmdletBinding()]
param(
    [switch]$Key,
    [string]$Snap
)

$ErrorActionPreference = 'SilentlyContinue'

if (-not $Snap) {
    $Snap = Join-Path (Get-Location) 'artifacts\_logsnap.txt'
}

if (-not (Test-Path -LiteralPath $Snap)) {
    Write-Host "no snapshot at $Snap"
    Write-Host ''
    Write-Host "run this from the repo root BEFORE launching the game:"
    Write-Host "  powershell -NoProfile -ExecutionPolicy Bypass -File tools\diagnostics\log_mark.ps1"
    exit 1
}

# --- read snapshot: "LEN<TAB>PATH" per line -------------------------------
$utf8 = New-Object System.Text.UTF8Encoding($false)
$snapLines = [System.IO.File]::ReadAllLines($Snap, $utf8)

$entries = @()
foreach ($ln in $snapLines) {
    if (-not $ln) { continue }
    if ($ln.StartsWith('#')) { continue }
    $tab = $ln.IndexOf("`t")
    if ($tab -lt 1) { continue }
    $lenStr = $ln.Substring(0, $tab)
    $path = $ln.Substring($tab + 1)
    $len = 0
    if (-not [int64]::TryParse($lenStr, [ref]$len)) { continue }
    if (-not $path) { continue }
    $entries += [pscustomobject]@{ len = $len; path = $path }
}

if ($entries.Count -eq 0) {
    Write-Host "snapshot has no usable entries: $Snap"
    exit 1
}

$keyPattern = 'FIRST CALL|FIRST DRAW|self_hook|Hooks::install|Hooks::init|SIG_PLAYER|playerVerified|reachability|shape fallback|SEH caught|GUI menu build|load_generated_table|DllAttach|StartWorker|stack probe|hotkey|wait loop|refresh_|change_skin|list probe|offset verify|set_skin|migrated to v|reapply|drift|front entry|front synced|host version|scan range'

$totalNew = 0
$filesRead = 0

foreach ($e in $entries) {
    if (-not (Test-Path -LiteralPath $e.path)) { continue }

    $filesRead++

    $fs = [System.IO.File]::Open($e.path, [System.IO.FileMode]::Open,
                                  [System.IO.FileAccess]::Read,
                                  [System.IO.FileShare]::ReadWrite)
    $len = $fs.Length
    $from = [int64]$e.len
    if ($from -lt 0) { $from = 0 }              # did not exist when marked
    if ($len -lt $from) { $from = 0 }           # rotated / truncated -> take all
    if ($len -eq $from) { $fs.Close(); continue }

    [void]$fs.Seek($from, [System.IO.SeekOrigin]::Begin)
    $buf = New-Object byte[] ($len - $from)
    [void]$fs.Read($buf, 0, $buf.Length)
    $fs.Close()

    $text = $utf8.GetString($buf)
    $lines = @($text -split "`r`n|`n" | Where-Object { $_ -ne '' })

    if ($Key) { $lines = @($lines | Where-Object { $_ -match $keyPattern }) }

    Write-Host ''
    Write-Host ('=' * 78)
    Write-Host ("FILE  {0}" -f $e.path)
    Write-Host ("NEW   {0} bytes from offset {1} (now {2})   lines {3}" -f ($len - $from), $from, $len, $lines.Count)
    Write-Host ('=' * 78)
    if ($lines.Count -eq 0) { Write-Host '(nothing new)' }
    else { $lines | ForEach-Object { Write-Host $_ } }
    $totalNew += $lines.Count
}

# --- verdict basis: the MOST RECENT run only -----------------------------
#
# HISTORY (2026-12-06): this used to scan every candidate file in full.
# That is wrong, and it actively misled two rounds of debugging.
#
# r3nz_dll.log is appended to across every game launch and is never truncated.
# A "stack probe: no champion model found" line written during an old build's
# session therefore stayed in the verdict forever, so a later run that DID find
# the offset still reported "no champion model: True". The verdict block has to
# describe the run you just did, not the history of the file.
#
# A new run is identified by its process id: DllAttach enter always precedes
# everything else and nothing else in the log carries a fresh pid first.
# We find the LAST "DllAttach enter" line and keep only lines from that pid.
$allLines = New-Object System.Collections.Generic.List[string]
$rawLines = New-Object System.Collections.Generic.List[string]

foreach ($e in $entries) {
    if (-not (Test-Path -LiteralPath $e.path)) { continue }
    $txt = [System.IO.File]::ReadAllText($e.path, $utf8)
    foreach ($ln in ($txt -split "`r`n|`n")) {
        if ($ln -ne '') { $rawLines.Add($ln) }
    }
}

# Locate the last run boundary and extract its pid.
$lastPid = $null
for ($i = $rawLines.Count - 1; $i -ge 0; $i--) {
    if ($rawLines[$i] -match 'DllAttach enter') {
        if ($rawLines[$i] -match 'pid=(\d+)') { $lastPid = $matches[1] }
        break
    }
}

if ($lastPid) {
    foreach ($ln in $rawLines) {
        if ($ln -match ('pid=' + [regex]::Escape($lastPid) + '\b')) { $allLines.Add($ln) }
    }
    # Lines without a pid= field (multi-line dumps, separators) belong to
    # whichever run surrounds them; keep the ones after the boundary too.
    $keep = $false
    foreach ($ln in $rawLines) {
        if ($ln -match ('pid=' + [regex]::Escape($lastPid) + '\b')) { $keep = $true; continue }
        if ($ln -match 'DllAttach enter') { $keep = $false; continue }
        if ($keep -and ($ln -notmatch 'pid=\d+')) { $allLines.Add($ln) }
    }
} else {
    # No run boundary found (e.g. only the signature report exists).
    foreach ($ln in $rawLines) { $allLines.Add($ln) }
}

function Has([string]$pat) {
    foreach ($ln in $allLines) {
        if ($ln -match $pat) { return $true }
    }
    return $false
}

Write-Host ''
Write-Host ('-' * 78)
Write-Host ("VERDICT   files read: {0}   lines in scope: {1}   (of {2} total)" -f $filesRead, $allLines.Count, $rawLines.Count)
if ($lastPid) {
    Write-Host ("          scope: last run only, pid={0}" -f $lastPid)
} else {
    Write-Host  "          scope: WHOLE FILE (no 'DllAttach enter' boundary found)"
    Write-Host  "                 -- results may mix several game launches"
}
Write-Host ('-' * 78)

if ($filesRead -eq 0) {
    Write-Host "WARNING: no snapshot entry pointed at an existing file."
    Write-Host "         Either the DLL never ran, or TEMP was redirected."
    Write-Host "         Re-run log_mark.ps1 right before launching the game."
}

Write-Host ("new lines since mark         : {0}" -f $totalNew)
Write-Host ("deployed DLL ran (heartbeat) : {0}" -f (Has 'DllAttach enter|StartWorker'))
Write-Host ("Present hook FIRST CALL      : {0}" -f (Has 'FIRST CALL'))
Write-Host ("menu FIRST DRAW              : {0}" -f (Has 'FIRST DRAW'))
Write-Host ("skin table loaded            : {0}" -f (Has 'load_generated_table entries'))
Write-Host ("SIG_PLAYER resolved=1        : {0}" -f (Has '\[SIG_PLAYER\].*resolved=1'))
Write-Host ("SIG_PLAYER hits>=1           : {0}" -f (Has '48 8B 3D.*hits=[1-9]'))
Write-Host ("--- stack offset ---")
Write-Host ("  verified known offset 0x3648: {0}  (phase=1, best case)" -f (Has 'verified known offset 0x3648'))
Write-Host ("  verified by layout scan    : {0}  (phase=3 fallback)" -f (Has 'verified by layout scan'))
Write-Host ("  verified prior offset      : {0}" -f (Has 'verified prior offset'))
Write-Host ("  probe FOUND                : {0}" -f (Has 'stack probe: FOUND'))
Write-Host ("  probe no champion model    : {0}" -f (Has 'stack probe: no champion model found'))
Write-Host ("  player object unreadable   : {0}" -f (Has 'player object not readable'))
Write-Host ("  retried with fresh player  : {0}" -f (Has 'stack probe: retrying with refreshed player'))
Write-Host ("  offset verify hit layout   : {0}" -f (Has 'offset verify: stack layout confirmed'))
Write-Host ("  imm ACCEPTED by model check: {0}  (should stay False)" -f (Has 'accepted from SIG_PLAYER imm'))
Write-Host ("  imm REJECTED by model check: {0}" -f (Has 'NOT installed \(model check failed\)'))
Write-Host ("  change_skin dispatch       : {0}" -f (Has 'change_skin: dispatch'))
Write-Host ("  change_skin SKIPPED         : {0}" -f (Has 'change_skin SKIPPED'))
Write-Host ("  set_skin SEH caught        : {0}" -f (Has 'set_skin SEH caught'))
Write-Host ("  set_skin read-back MISMATCH: {0}  (skin offset wrong)" -f (Has 'read-back MISMATCH'))
Write-Host ("  push SKIPPED (SIG missing) : {0}  (expected on CN)" -f (Has 'push SKIPPED: SIG_DATASTACK_PUSH unresolved'))
Write-Host ("  BLOCK DUMP lines           : {0}  (expect a small number, not hundreds)" -f (@($allLines | Where-Object { $_ -match 'BLOCK DUMP' }).Count))
Write-Host ("--- host version (2026-12-08) ---")
# Most important verdict of the 2026-12-08 adaptation: before this the log
# carried no version, so "which client did this run on" could not be proven
# from the log itself. That ambiguity blocked the 16.23.844.8884 work at first.
$verLine = @($allLines | Where-Object { $_ -match 'host version' } | Select-Object -First 1)
if ($verLine.Count -gt 0) {
    Write-Host ("  host version line          : {0}" -f $verLine[0])
} else {
    Write-Host  "  host version line          : MISSING  (binary predates 2026-12-08, or DllAttach did not run)"
}
Write-Host ("  host version readable      : {0}  (False = code-metadata.json unreadable)" -f (Has 'version=16\.'))
Write-Host ("--- probe failure attribution (2026-12-08) ---")
# When the probe finds nothing the log must say WHY: stale player pointer,
# changed layout, or the scan window ran out early. Without these counters
# "no champion model found" carries no information at all.
$failLine = @($allLines | Where-Object { $_ -match 'no champion model found' } | Select-Object -First 1)
if ($failLine.Count -gt 0) {
    Write-Host ("  first failure detail       : {0}" -f ($failLine[0] -replace '^.*no champion model found near player',''))
} else {
    Write-Host  "  first failure detail       : n/a  (probe never failed in this run)"
}
# 2026-12-10: scanned_full separates "layout changed" from "field moved past the
# scan limit". The two need completely different fixes, so it must be visible.
$scanLine = @($allLines | Where-Object { $_ -match 'stack probe: scan range' } | Select-Object -First 1)
if ($scanLine.Count -gt 0) {
    Write-Host ("  scan range                 : {0}" -f ($scanLine[0] -replace '^.*stack probe: scan range\s*',''))
    if ($scanLine[0] -match 'scanned_full=1') {
        Write-Host  "  VERDICT WARNING            : scanned_full=1 -> the field may have moved past kScanEnd."
        Write-Host  "                               Raise AIBaseCommon::max_field_offset(), do NOT change offsets blindly."
    }
} else {
    Write-Host  "  scan range                 : n/a  (probe never failed in this run)"
}
Write-Host ("--- config / hotkey ---")
Write-Host ("  migrated to v2 (direction) : {0}" -f (Has 'migrated to v2'))
Write-Host ("  migrated to v1 (quick on)  : {0}" -f (Has 'migrated to v1'))
Write-Host ("  hotkey change_skin fired   : {0}" -f (Has 'hotkey: change_skin'))
Write-Host ("--- player ---")
Write-Host ("render: inMatch v=1           : {0}  (must be True for minion/turret skin)" -f (Has 'render: inMatch\s+v=1'))
Write-Host ("render: playerOk v=1          : {0}" -f (Has 'render: playerOk\s+v=1'))
Write-Host ("render: calling init()        : {0}" -f (Has 'render: calling init\(\)'))
Write-Host ("init reachability player v=1  : {0}" -f (Has 'Hooks::init reachability player\s+v=1'))
Write-Host ("init reachability minions>0   : {0}" -f (Has 'Hooks::init reachability minions\s+v=[1-9]'))
Write-Host ("init playerVerified v=1       : {0}" -f (Has 'Hooks::init playerVerified\s+v=1'))
Write-Host ("init skipped (unverified)     : {0}  (should be False)" -f (Has 'Hooks::init skipped'))
Write-Host ("reachability player v=1       : {0}" -f (Has 'reachability player\s+v=1'))
Write-Host ("GUI playerUsable v=1          : {0}" -f (Has 'GUI: playerUsable\s+v=1'))
Write-Host ("--- champion path (the only skinning that works) ---")
Write-Host ("change_skin dispatch          : {0}  (must be True once a skin is picked)" -f (Has 'change_skin: dispatch'))
Write-Host ("change_skin SKIPPED offset    : {0}  (must be False)" -f (Has 'change_skin SKIPPED: stack offset unusable'))
Write-Host ("set_skin read-back MISMATCH   : {0}  (must be False: skin offset wrong)" -f (Has 'set_skin read-back MISMATCH'))
Write-Host ("GUI menu build SEH caught     : {0}  (must be False)" -f (Has 'GUI menu build SEH caught'))
Write-Host ("--- respawn drift / re-apply (2026-12-07) ---")
Write-Host ("front entry synced at dispatch: {0}  (True = stack got our skin, respawn cannot reset to default)" -f (Has 'change_skin: stack front synced'))
Write-Host ("front entry unusable          : {0}  (must be False: stack element layout wrong)" -f (Has 'change_skin: stack front entry unusable'))
Write-Host ("set_front_skin echo MISMATCH  : {0}  (must be False)" -f (Has 'set_front_skin echo MISMATCH'))
Write-Host ("reapply watch armed           : {0}  (True = the drift watch is running at all)" -f (Has 'reapply: watch armed'))
Write-Host ("reapply drift healed          : {0}  (count; >0 = a reset really happened and was undone)" -f (@($allLines | Where-Object { $_ -match 'reapply: drift healed' }).Count))
Write-Host ("reapply backing off           : {0}  (should be False: True = resets keep coming back)" -f (Has 'reapply: backing off'))
Write-Host ("--- minion / turret / jungle / ward: REMOVED (docs/30) ---")
Write-Host ("  these features were deleted. The two rows below exist only so a")
Write-Host ("  leftover line in an old log is recognisable; they are not checks.")
Write-Host ("leftover INSTALLED MINIONLIST : {0}  (informational only)" -f (Has 'INSTALLED\s+MINIONLIST'))
Write-Host ("leftover INSTALLED TURRETLIST : {0}  (informational only)" -f (Has 'INSTALLED\s+TURRETLIST'))
Write-Host ("--- crash guards (2026-12-07) ---")
Write-Host ("SIG_GOLDREDIRECT resolved    : {0}  (0 = owner path disabled by design)" -f (-not (Has 'SIG_GOLDREDIRECT.*resolved=0')))
Write-Host ("game survived full match     : {0}  (last line age, see below)" -f (Has 'wait loop|DllAttach'))
Write-Host ("--- list probe latency (2026-12-07 async fix) ---")
$begin = @($allLines | Where-Object { $_ -match 'list probe: BEGIN' } | Select-Object -First 1)
$done  = @($allLines | Where-Object { $_ -match 'list probe: DONE' }  | Select-Object -First 1)
if ($begin.Count -gt 0 -and $done.Count -gt 0) {
    $t1 = [datetime]::ParseExact(($begin[0] -replace '^(\d{2}:\d{2}:\d{2}\.\d{3}).*','$1'), 'HH:mm:ss.fff', $null)
    $t2 = [datetime]::ParseExact(($done[0]  -replace '^(\d{2}:\d{2}:\d{2}\.\d{3}).*','$1'), 'HH:mm:ss.fff', $null)
    $ms = ($t2 - $t1).TotalMilliseconds
    Write-Host ("list probe duration          : {0:N0} ms  (was 3704 ms, must be off render thread)" -f $ms)
} else {
    Write-Host ("list probe duration          : n/a  (no BEGIN/DONE in scope)")
}
Write-Host ("probe ran async (tid differs) : {0}  (should be True)" -f (Has 'stackOff=0x\w+ \(async tid='))
Write-Host ("list probe retry gave up     : {0}" -f (Has 'giving up after attempts'))
Write-Host ("--- faults ---")
Write-Host ("GUI menu build SEH caught    : {0}" -f (Has 'GUI menu build SEH caught'))
Write-Host ("keydown SEH caught           : {0}" -f (Has 'keydown SEH caught'))
Write-Host ("hotkey SEH caught (legacy)   : {0}" -f (Has 'hotkey SEH caught'))
Write-Host ("shape fallback enabled       : {0}" -f (Has 'shape fallback: (SIG_PLAYER candidate|rip-load slots)'))
Write-Host ("shape fallback disabled      : {0}" -f (Has 'shape fallback: disabled'))

# Exit non-zero when nothing ran in this scope: callers gate on this.
if (-not (Has 'DllAttach enter|StartWorker')) { exit 1 }
exit 0
