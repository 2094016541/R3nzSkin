# make_zip.ps1 -- create the release zip and verify its contents.
#
# Why not inline Compress-Archive in package_release.bat:
#   * the staged injector has a Chinese filename, which .bat can't contain;
#   * a zip that silently misses the exe must never be reported as success.
# This script adds every staged file explicitly, then re-opens the archive and
# asserts that hid.dll and at least one .exe are present. On failure it removes
# the broken zip and exits 1.
#
# ASCII only (no BOM needed). Invoked via:
#   powershell -NoProfile -ExecutionPolicy Bypass -File make_zip.ps1 -StageDir <dir> -ZipPath <zip>

param(
    [Parameter(Mandatory = $true)][string]$StageDir,
    [Parameter(Mandatory = $true)][string]$ZipPath
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$files = @(Get-ChildItem -LiteralPath $StageDir -File | Sort-Object Name)
if ($files.Count -eq 0) {
    Write-Host "[FAIL] staging dir is empty: $StageDir"
    exit 1
}
$stagedExe = @($files | Where-Object { $_.Extension -ieq '.exe' })
$stagedDll = @($files | Where-Object { $_.Name -ieq 'hid.dll' })
if ($stagedExe.Count -eq 0) {
    Write-Host "[FAIL] staging dir has no .exe (injector build missing?): $StageDir"
    exit 1
}
if ($stagedDll.Count -eq 0) {
    Write-Host "[FAIL] staging dir has no hid.dll: $StageDir"
    exit 1
}

if (Test-Path -LiteralPath $ZipPath) { Remove-Item -LiteralPath $ZipPath -Force }

$zip = [System.IO.Compression.ZipFile]::Open(
    $ZipPath,
    [System.IO.Compression.ZipArchiveMode]::Create,
    [System.Text.Encoding]::UTF8)
try {
    foreach ($f in $files) {
        [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $zip, $f.FullName, $f.Name,
            [System.IO.Compression.CompressionLevel]::Optimal)
        Write-Host ("  + {0}  ({1} bytes)" -f $f.Name, $f.Length)
    }
} finally {
    $zip.Dispose()
}

# Verify by reading the archive back: the exact failure mode we are guarding
# against is a zip that exists and looks fine but lacks the exe.
$zr = [System.IO.Compression.ZipFile]::OpenRead($ZipPath)
try {
    $names = @($zr.Entries | ForEach-Object { $_.FullName })
    $hasDll = @($names | Where-Object { $_ -ieq 'hid.dll' }).Count -gt 0
    $exeNames = @($names | Where-Object { $_.ToLowerInvariant().EndsWith('.exe') })
    if (-not $hasDll -or $exeNames.Count -eq 0 -or $names.Count -lt $files.Count) {
        Write-Host "[FAIL] zip verification failed: hid.dll=$hasDll exe=$($exeNames.Count) entries=$($names.Count)/$($files.Count)"
        $zr.Dispose()
        Remove-Item -LiteralPath $ZipPath -Force -ErrorAction SilentlyContinue
        exit 1
    }
    Write-Host ("  verified {0} entries, exe: {1}" -f $names.Count, ($exeNames -join ', '))
} finally {
    if ($zr) { $zr.Dispose() }
}
exit 0
