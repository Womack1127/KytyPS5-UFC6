# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# Waits 75 s, captures the game window (or the primary screen), saves it, prints the share of near-white pixels
# in the window's right half, where the main menu's 3D background is. Used by Verify-white.cmd.
param([string]$Out)
Add-Type -AssemblyName System.Drawing, System.Windows.Forms
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class W { [StructLayout(LayoutKind.Sequential)] public struct R { public int L, T, Ri, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out R r); }
'@
Start-Sleep 75
$p = Get-Process kyty_emulator-merge -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
$r = New-Object W+R
if ($p -and [W]::GetWindowRect($p.MainWindowHandle, [ref]$r)) { $x = $r.L; $y = $r.T; $w = $r.Ri - $r.L; $h = $r.B - $r.T }
else { $b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds; $x = 0; $y = 0; $w = $b.Width; $h = $b.Height }
$bmp = New-Object System.Drawing.Bitmap $w, $h
$g = [System.Drawing.Graphics]::FromImage($bmp); $g.CopyFromScreen($x, $y, 0, 0, $bmp.Size); $g.Dispose()
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
$white = 0; $black = 0; $n = 0
for ($j = [int]($h * 0.15); $j -lt [int]($h * 0.85); $j += 8) {
  for ($i = [int]($w * 0.5); $i -lt $w - 8; $i += 8) {
    $c = $bmp.GetPixel($i, $j); $n++
    if ($c.R -gt 225 -and $c.G -gt 225 -and $c.B -gt 225) { $white++ }
    if ($c.R -lt 12 -and $c.G -lt 12 -and $c.B -lt 12) { $black++ }
  }
}
$bmp.Dispose()
"{0} white={1:P0} black={2:P0}" -f $Out, ($white / [math]::Max($n, 1)), ($black / [math]::Max($n, 1))
