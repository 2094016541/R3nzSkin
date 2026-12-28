# make_icon.ps1 -- build tools\keepalive\app.ico from tools\keepalive\app-icon.jpg
#
# Why this exists: the exe icon is a binary resource that must live in git so a
# fresh clone can build keepalive.exe without the original JPG sitting on
# someone's Desktop. This script regenerates app.ico from the checked-in JPG.
#
# Uses only System.Drawing (built into Windows PowerShell 5.1), no PIL.
# Output: multi-resolution ICO with PNG-compressed frames (16..256 px).
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\keepalive\make_icon.ps1

$ErrorActionPreference = 'Stop'
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$src = Join-Path $dir 'app-icon.jpg'
$out = Join-Path $dir 'app.ico'
if (-not (Test-Path -LiteralPath $src)) { Write-Host "[FAIL] missing $src"; exit 1 }

Add-Type -AssemblyName System.Drawing
$sizes = @(16, 24, 32, 48, 64, 128, 256)
$img = [System.Drawing.Image]::FromFile($src)
$pngs = New-Object System.Collections.Generic.List[byte[]]
try {
    foreach ($s in $sizes) {
        $bmp = New-Object System.Drawing.Bitmap($s, $s, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
        $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
        $g.Clear([System.Drawing.Color]::Transparent)
        $g.DrawImage($img, 0, 0, $s, $s)
        $g.Dispose()
        $ms = New-Object System.IO.MemoryStream
        $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
        $pngs.Add($ms.ToArray())
        $ms.Dispose()
        $bmp.Dispose()
    }
} finally {
    $img.Dispose()
}

$fs = [System.IO.File]::Create($out)
$bw = New-Object System.IO.BinaryWriter($fs)
try {
    $bw.Write([UInt16]0)                 # reserved
    $bw.Write([UInt16]1)                 # type: icon
    $bw.Write([UInt16]$sizes.Count)      # image count
    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; $i++) {
        $s = $sizes[$i]
        $d = if ($s -ge 256) { 0 } else { $s }
        $bw.Write([byte]$d)              # width
        $bw.Write([byte]$d)              # height
        $bw.Write([byte]0)               # palette colors
        $bw.Write([byte]0)               # reserved
        $bw.Write([UInt16]1)             # planes
        $bw.Write([UInt16]32)            # bit count
        $bw.Write([UInt32]$pngs[$i].Length)
        $bw.Write([UInt32]$offset)
        $offset += $pngs[$i].Length
    }
    foreach ($p in $pngs) { $bw.Write($p) }
} finally {
    $bw.Close()
    $fs.Close()
}
Write-Host ("[OK] " + $out + "  " + (Get-Item -LiteralPath $out).Length + " bytes")
