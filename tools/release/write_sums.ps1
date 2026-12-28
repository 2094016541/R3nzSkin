# write_sums.ps1 -- write SHA256SUMS.txt for the staged release payload.
#
# Lives in a .ps1 (not inline in package_release.bat) because the injector exe
# is staged under a Chinese filename; .bat files must stay pure ASCII.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File write_sums.ps1 `
#       -StageDir <dir> -OutFile <SHA256SUMS.txt>

param(
    [Parameter(Mandatory = $true)][string]$StageDir,
    [Parameter(Mandatory = $true)][string]$OutFile
)

$ErrorActionPreference = 'Stop'
$dll = Join-Path $StageDir 'hid.dll'
$exe = Get-ChildItem -LiteralPath $StageDir -Filter '*.exe' -File | Select-Object -First 1
if (-not (Test-Path -LiteralPath $dll)) { Write-Host '[FAIL] missing staged hid.dll'; exit 1 }
if (-not $exe) { Write-Host '[FAIL] missing staged exe'; exit 1 }

$lines = @()
foreach ($item in @(@($dll, 'hid.dll'), @($exe.FullName, $exe.Name))) {
    $h = (Get-FileHash -LiteralPath $item[0] -Algorithm SHA256).Hash.ToLower()
    $lines += ($h + '  ' + $item[1])
}

# UTF-8 without BOM so the Chinese exe filename survives and tools that parse
# sha256sum-style lines do not see a BOM on the first line.
$enc = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllLines($OutFile, [string[]]$lines, $enc)
exit 0
