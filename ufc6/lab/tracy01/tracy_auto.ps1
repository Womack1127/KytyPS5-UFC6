# Waits for the live game (started by the user with the Play-perf word "tracy"), then takes a 20 s Tracy capture
# every 60 s until the game exits or 12 captures. Never starts or stops the game.
param([int]$WaitMin = 30, [int]$Max = 12, [int]$Every = 60, [int]$Len = 20)
$cap = "<repo>\lab\tracy-0.14.1\tracy-capture.exe"
$out = "<repo>\run\_Logs"
$deadline = (Get-Date).AddMinutes($WaitMin)
while (-not (Get-Process kyty_emulator-merge -ErrorAction SilentlyContinue)) {
    if ((Get-Date) -gt $deadline) { "no game within $WaitMin min"; exit 1 }
    Start-Sleep 5
}
$stamp = Get-Date -Format "yyyyMMdd_HHmmss"
"game seen $stamp"
Start-Sleep 60   # skip boot
for ($i = 1; $i -le $Max; $i++) {
    if (-not (Get-Process kyty_emulator-merge -ErrorAction SilentlyContinue)) { "game closed"; break }
    $t0 = Get-Date
    $f = Join-Path $out ("{0}_tracy_auto_{1:D2}.tracy" -f $stamp, $i)
    & $cap -o $f -s $Len -f *> $null
    "{0:HH:mm:ss} capture {1}: {2}" -f $t0, $i, $(if (Test-Path $f) { "{0:N0} MB" -f ((Get-Item $f).Length / 1MB) } else { "none" })
    $left = $Every - ((Get-Date) - $t0).TotalSeconds
    if ($left -gt 0) { Start-Sleep ([int]$left) }
}
"done"
