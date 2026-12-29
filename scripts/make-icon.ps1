# SPDX-License-Identifier: GPL-3.0-or-later
#
# Draws the project's icon, a pineapple of four cells, to docs/icon.png and src/ibolo64.ico.
#
#   scripts/make-icon.ps1
param([string]$Root = (Split-Path -Parent $PSScriptRoot))
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

function Get-Color([string]$Hex) { [Drawing.ColorTranslator]::FromHtml($Hex) }
function New-Point([double]$X, [double]$Y) { New-Object Drawing.PointF $X, $Y }

function New-Cell([double]$X, [double]$Y, [double]$Side, [double]$Radius) {
  $path = New-Object Drawing.Drawing2D.GraphicsPath
  $d = 2 * $Radius
  $path.AddArc($X, $Y, $d, $d, 180, 90)
  $path.AddArc($X + $Side - $d, $Y, $d, $d, 270, 90)
  $path.AddArc($X + $Side - $d, $Y + $Side - $d, $d, $d, 0, 90)
  $path.AddArc($X, $Y + $Side - $d, $d, $d, 90, 90)
  $path.CloseFigure()
  $path
}

# A leaf that stands at the origin, $Length high, turned by $Angle degrees.
function Add-Leaf($Canvas, [double]$Angle, [double]$Length, [double]$Width, [string]$Color) {
  $state = $Canvas.Save()
  $Canvas.TranslateTransform(256, 196)
  $Canvas.RotateTransform($Angle)
  $path = New-Object Drawing.Drawing2D.GraphicsPath
  $path.AddBezier((New-Point 0 0), (New-Point (-$Width) (-$Length * 0.35)), (New-Point (-$Width * 0.55) (-$Length * 0.75)), (New-Point 0 (-$Length)))
  $path.AddBezier((New-Point 0 (-$Length)), (New-Point ($Width * 0.55) (-$Length * 0.75)), (New-Point $Width (-$Length * 0.35)), (New-Point 0 0))
  $brush = New-Object Drawing.SolidBrush (Get-Color $Color)
  $Canvas.FillPath($brush, $path)
  $brush.Dispose(); $path.Dispose()
  $Canvas.Restore($state)
}

# The icon as a PNG file of $Size pixels a side. Drawn on 512 units.
function Get-Picture([int]$Size) {
  $bitmap = New-Object Drawing.Bitmap $Size, $Size
  $canvas = [Drawing.Graphics]::FromImage($bitmap)
  $canvas.SmoothingMode = 'AntiAlias'
  $canvas.PixelOffsetMode = 'HighQuality'
  $canvas.ScaleTransform($Size / 512, $Size / 512)
  Add-Leaf $canvas -62 150 46 '#1F8A4C'
  Add-Leaf $canvas 62 150 46 '#1F8A4C'
  Add-Leaf $canvas -32 178 46 '#2FA862'
  Add-Leaf $canvas 32 178 46 '#2FA862'
  Add-Leaf $canvas 0 188 44 '#4CC47C'
  $canvas.TranslateTransform(256, 322)
  $canvas.RotateTransform(45)
  $side = 124; $gap = 7
  # Clockwise from the cell that is on top once turned.
  $cells = @(-($side + $gap), -($side + $gap), '#FFD34D'), @($gap, -($side + $gap), '#FBB522'), @($gap, $gap, '#F0930F'), @(-($side + $gap), $gap, '#FBB522')
  foreach ($cell in $cells) {
    $path = New-Cell $cell[0] $cell[1] $side 26
    $brush = New-Object Drawing.SolidBrush (Get-Color $cell[2])
    $canvas.FillPath($brush, $path)
    $brush.Dispose(); $path.Dispose()
    if ($Size -ge 48) {
      $eye = New-Cell ($cell[0] + $side / 2 - 17) ($cell[1] + $side / 2 - 17) 34 10
      $brush = New-Object Drawing.SolidBrush (Get-Color '#C96F06')
      $canvas.FillPath($brush, $eye)
      $brush.Dispose(); $eye.Dispose()
    }
  }
  $canvas.Dispose()
  $file = New-Object IO.MemoryStream
  $bitmap.Save($file, [Drawing.Imaging.ImageFormat]::Png)
  $bitmap.Dispose()
  , $file.ToArray()
}

# The icon as an icon file's bitmap: header, rows from the bottom up, empty mask.
function Get-IconBitmap([int]$Size) {
  $bitmap = New-Object Drawing.Bitmap (New-Object IO.MemoryStream (, (Get-Picture $Size)))
  $file = New-Object IO.MemoryStream
  $writer = New-Object IO.BinaryWriter $file
  $writer.Write([uint32]40); $writer.Write([int]$Size); $writer.Write([int](2 * $Size))
  $writer.Write([uint16]1); $writer.Write([uint16]32)
  $writer.Write((New-Object byte[] 24))
  for ($y = $Size - 1; $y -ge 0; --$y) {
    for ($x = 0; $x -lt $Size; ++$x) { $writer.Write([int]$bitmap.GetPixel($x, $y).ToArgb()) }
  }
  $writer.Write((New-Object byte[] ([Math]::Ceiling($Size / 32) * 4 * $Size)))
  $bitmap.Dispose()
  , $file.ToArray()
}

New-Item -ItemType Directory -Force (Join-Path $Root 'docs') | Out-Null
[IO.File]::WriteAllBytes((Join-Path $Root 'docs\icon.png'), (Get-Picture 512))

$sizes = 16, 20, 24, 32, 48, 64, 256
# Not every reader of icons takes PNG for the small sizes: those are stored as bitmaps.
$pictures = foreach ($size in $sizes) { if ($size -lt 256) { , (Get-IconBitmap $size) } else { , (Get-Picture $size) } }
$icon = New-Object IO.MemoryStream
$writer = New-Object IO.BinaryWriter $icon
$writer.Write([uint16]0); $writer.Write([uint16]1); $writer.Write([uint16]$sizes.Count)
$offset = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; ++$i) {
  $side = [byte]($sizes[$i] % 256)  # 0 stands for 256
  $writer.Write($side); $writer.Write($side); $writer.Write([uint16]0)
  $writer.Write([uint16]1); $writer.Write([uint16]32)
  $writer.Write([uint32]$pictures[$i].Length); $writer.Write([uint32]$offset)
  $offset += $pictures[$i].Length
}
foreach ($picture in $pictures) { $writer.Write([byte[]]$picture) }
[IO.File]::WriteAllBytes((Join-Path $Root 'src\ibolo64.ico'), $icon.ToArray())
