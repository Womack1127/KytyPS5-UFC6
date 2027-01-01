# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# Captures the interface in demo mode (made-up data, no game needed): one PNG per page into .\shots
# Pages: 5=Home, 6=Display, 7=Graphics, 8=Audio, 9=Controls, 10=Game, 11=Advanced(collapsed), 12=Advanced(expanded), 0..4=Cheats
param([string[]]$Pages = @('5', '6', '7', '8', '9', '10', '11', '12', '0', '1', '2', '3', '4'), [string]$Mode = '--demo', [string]$Exe = 'UFC6-Launcher.exe')
$d = Split-Path -Parent $MyInvocation.MyCommand.Path
New-Item -ItemType Directory -Force "$d\shots" | Out-Null
Add-Type -AssemblyName System.Drawing
Add-Type -Namespace Shot -Name W -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
[DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
[DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
[DllImport("user32.dll")] public static extern IntPtr SendMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
[StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
'@
[void][Shot.W]::SetProcessDPIAware()
foreach ($pg in $Pages) {
    $arg = if ($Mode -eq '--demo') { "--demo $pg" } else { $Mode }
    $p = Start-Process "$d\$Exe" -ArgumentList $arg -PassThru
    Start-Sleep -Milliseconds 1500; $p.Refresh(); $h = $p.MainWindowHandle
    if ($Mode -ne '--demo') { [void][Shot.W]::SendMessage($h, 0x0100, [IntPtr](0x31 + [int]$pg), [IntPtr]0); Start-Sleep -Milliseconds 600 }
    $r = New-Object Shot.W+RECT; [void][Shot.W]::GetWindowRect($h, [ref]$r); $w = $r.R - $r.L; $hh = $r.B - $r.T
    $bmp = New-Object System.Drawing.Bitmap $w, $hh; $g = [System.Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
    [void][Shot.W]::PrintWindow($h, $dc, 2); $g.ReleaseHdc($dc); $g.Dispose(); $bmp.Save("$d\shots\page$pg.png"); $bmp.Dispose()
    Stop-Process -Id $p.Id -Force -Confirm:$false
    "page $pg ${w}x${hh}"
}
