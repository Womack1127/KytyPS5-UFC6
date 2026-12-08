# Draws the program icon (the red tile with a 6, as in the sidebar) into app.ico: sizes 16 to 256, each stored as PNG.
$d = Split-Path -Parent $MyInvocation.MyCommand.Path
Add-Type -AssemblyName System.Drawing
$sizes = 16, 24, 32, 48, 64, 256; $pngs = @()
foreach ($s in $sizes) {
    $bmp = New-Object System.Drawing.Bitmap $s, $s; $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'; $g.TextRenderingHint = 'AntiAlias'; $g.Clear([System.Drawing.Color]::Transparent)
    $r = [single]($s * 0.22); $w = [single]($s - 1); $p = New-Object System.Drawing.Drawing2D.GraphicsPath
    $p.AddArc(0, 0, 2 * $r, 2 * $r, 180, 90); $p.AddArc($w - 2 * $r, 0, 2 * $r, 2 * $r, 270, 90)
    $p.AddArc($w - 2 * $r, $w - 2 * $r, 2 * $r, 2 * $r, 0, 90); $p.AddArc(0, $w - 2 * $r, 2 * $r, 2 * $r, 90, 90); $p.CloseFigure()
    $g.FillPath((New-Object System.Drawing.SolidBrush ([System.Drawing.Color]::FromArgb(0xE5, 0x48, 0x4D))), $p)
    $f = New-Object System.Drawing.Font 'Segoe UI', ([single]($s * 0.62)), ([System.Drawing.FontStyle]::Bold), ([System.Drawing.GraphicsUnit]::Pixel)
    $sf = New-Object System.Drawing.StringFormat; $sf.Alignment = 'Center'; $sf.LineAlignment = 'Center'
    $g.DrawString('6', $f, [System.Drawing.Brushes]::White, (New-Object System.Drawing.RectangleF 0, ([single]($s * 0.02)), $s, $s), $sf)
    $g.Dispose(); $ms = New-Object System.IO.MemoryStream
    if ($s -eq 256) { $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png) }
    else {                                                  # small sizes as a classic 32-bit bitmap: header, rows bottom-up, empty mask
        $bd = $bmp.LockBits((New-Object System.Drawing.Rectangle 0, 0, $s, $s), 'ReadOnly', 'Format32bppArgb')
        $px = New-Object byte[] ($s * $s * 4); [System.Runtime.InteropServices.Marshal]::Copy($bd.Scan0, $px, 0, $px.Length); $bmp.UnlockBits($bd)
        $w2 = New-Object System.IO.BinaryWriter $ms; $mask = [int]([math]::Ceiling($s / 32)) * 4 * $s
        $w2.Write([uint32]40); $w2.Write([int32]$s); $w2.Write([int32](2 * $s)); $w2.Write([uint16]1); $w2.Write([uint16]32)
        $w2.Write([uint32]0); $w2.Write([uint32]($px.Length + $mask)); $w2.Write([int32]0); $w2.Write([int32]0); $w2.Write([uint32]0); $w2.Write([uint32]0)
        for ($y = $s - 1; $y -ge 0; $y--) { $w2.Write($px, $y * $s * 4, $s * 4) }
        $w2.Write((New-Object byte[] $mask))
    }
    $bmp.Dispose(); $pngs += , $ms.ToArray()
}
$out = New-Object System.IO.MemoryStream; $bw = New-Object System.IO.BinaryWriter $out
$bw.Write([uint16]0); $bw.Write([uint16]1); $bw.Write([uint16]$sizes.Count); $off = 6 + 16 * $sizes.Count
for ($i = 0; $i -lt $sizes.Count; $i++) {
    $bw.Write([byte]($sizes[$i] % 256)); $bw.Write([byte]($sizes[$i] % 256)); $bw.Write([byte]0); $bw.Write([byte]0)
    $bw.Write([uint16]1); $bw.Write([uint16]32); $bw.Write([uint32]$pngs[$i].Length); $bw.Write([uint32]$off); $off += $pngs[$i].Length
}
foreach ($b in $pngs) { $bw.Write($b) }
[System.IO.File]::WriteAllBytes("$d\app.ico", $out.ToArray()); "app.ico $($out.Length) bytes"
