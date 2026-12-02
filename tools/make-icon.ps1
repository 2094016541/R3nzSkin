# 把源图（JPEG/PNG）转换成 Windows ICO，生成多尺寸图标。
#
# 为什么用 System.Drawing：本机没有 Pillow，pip 装不上（网络受限），
# 而 System.Drawing 是 Windows 自带的 GDI+ 封装，能直接解码 JPEG 并缩放。
#
# 输出：单个 ICO 文件，内含 16/24/32/48/64/128/256 七个尺寸，
# 每个尺寸以 32 位 BMP（DIB）存放，兼容性最好（Windows 7+ 与 VS 资源编译器均识别）。
#
# 用法：
#   pwsh -File tools\make-icon.ps1 -Source <jpg/png> -Output <ico>

param(
    [Parameter(Mandatory = $true)][string]$Source,
    [Parameter(Mandatory = $true)][string]$Output,
    [int[]]$Sizes = @(16, 24, 32, 48, 64, 128, 256)
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

if (-not (Test-Path $Source)) { throw "源图不存在: $Source" }

$src = [System.Drawing.Image]::FromFile((Resolve-Path $Source).Path)
try {
    Write-Host ("源图: {0}x{1}  格式: {2}" -f $src.Width, $src.Height, $src.RawFormat)
    if ($src.Width -ne $src.Height) {
        Write-Warning ("源图不是正方形 ({0}x{1})，ICO 会被拉伸，建议先裁剪" -f $src.Width, $src.Height)
    }

    # ---- 逐尺寸生成 32bpp BMP（DIB）数据 ----
    $images = @()   # 每项: @{ Size; Data(byte[]) }

    foreach ($size in ($Sizes | Sort-Object)) {
        $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        try {
            $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
            $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
            $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
            $g.Clear([System.Drawing.Color]::Transparent)
            $g.DrawImage($src, 0, 0, $size, $size)
        } finally { $g.Dispose() }

        # 取 32bpp ARGB 像素
        $rect = New-Object System.Drawing.Rectangle(0, 0, $size, $size)
        $data = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly,
                              [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        try {
            $stride = $data.Stride
            $bytes = New-Object byte[] ($stride * $size)
            [System.Runtime.InteropServices.Marshal]::Copy($data.Scan0, $bytes, 0, $bytes.Length)
        } finally { $bmp.UnlockBits($data) }
        $bmp.Dispose()

        # 组装 BITMAPINFOHEADER（40 字节）。高度写 2 倍，因为 ICO 要求 XOR + AND 掩码
        $ms = New-Object System.IO.MemoryStream
        $bw = New-Object System.IO.BinaryWriter($ms)
        $bw.Write([uint32]40)          # biSize
        $bw.Write([int32]$size)        # biWidth
        $bw.Write([int32]($size * 2))  # biHeight（双倍）
        $bw.Write([uint16]1)           # biPlanes
        $bw.Write([uint16]32)          # biBitCount
        $bw.Write([uint32]0)           # biCompression = BI_RGB
        $bw.Write([uint32]($size * $size * 4))  # biSizeImage
        $bw.Write([int32]0); $bw.Write([int32]0)  # 分辨率
        $bw.Write([uint32]0); $bw.Write([uint32]0) # 调色板

        # 写 XOR 位图：GDI+ 给出的是自上而下 BGRA，ICO DIB 要求自下而上
        for ($y = $size - 1; $y -ge 0; $y--) {
            $bw.Write($bytes, $y * $stride, $size * 4)
        }

        # AND 掩码（1bpp，按 4 字节对齐）。32bpp 图标可全 0，系统用 alpha 通道
        $maskRow = [math]::Ceiling($size / 32.0) * 4
        $maskRow = [int]$maskRow
        $zero = New-Object byte[] $maskRow
        for ($y = 0; $y -lt $size; $y++) { $bw.Write($zero, 0, $maskRow) }

        $bw.Flush()
        $images += [pscustomobject]@{ Size = $size; Data = $ms.ToArray() }
        $bw.Dispose(); $ms.Dispose()
        Write-Host ("  已生成 {0}x{0}  ({1} 字节)" -f $size, $images[-1].Data.Length)
    }

    # ---- 组装 ICO 容器 ----
    # 用绝对路径，避免 Join-Path 与已给出的绝对路径互相干扰
    $outPath = if ([System.IO.Path]::IsPathRooted($Output)) { $Output }
               else { Join-Path (Get-Location).Path $Output }
    $fs = [System.IO.File]::Create($outPath)
    $w = New-Object System.IO.BinaryWriter($fs)
    try {
        $w.Write([uint16]0); $w.Write([uint16]1)          # reserved, type=1(icon)
        $w.Write([uint16]$images.Count)                    # 数量

        # 目录项 16 字节 × N
        $offset = 6 + 16 * $images.Count
        foreach ($img in $images) {
            $s = $img.Size
            $w.Write([byte]($(if ($s -ge 256) { 0 } else { $s })))  # width（256 记 0）
            $w.Write([byte]($(if ($s -ge 256) { 0 } else { $s })))  # height
            $w.Write([byte]0)                              # 调色板数
            $w.Write([byte]0)                              # reserved
            $w.Write([uint16]1)                            # 平面
            $w.Write([uint16]32)                           # 位深
            $w.Write([uint32]$img.Data.Length)             # 数据大小
            $w.Write([uint32]$offset)                      # 偏移
            $offset += $img.Data.Length
        }
        foreach ($img in $images) { $w.Write($img.Data) }
    } finally { $w.Dispose(); $fs.Dispose() }

    $fi = Get-Item $outPath
    Write-Host ""
    Write-Host ("已写出: {0}" -f $fi.FullName)
    Write-Host ("大小: {0} 字节, 含 {1} 个尺寸" -f $fi.Length, $images.Count)
}
finally { $src.Dispose() }
