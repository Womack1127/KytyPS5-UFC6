# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# End-to-end test of UFC6-Cheats.exe against a stand-in game (fakegame.c built as e2e\UFC 6.exe).
# It exercises the real code path: finding the process, suspending it, reading thread contexts, writing the patches,
# the search for the move data, setting levels, clearing the practice flags, and leaving PORTHEON's own patch alone.
# The tool runs with UFC6CHEATS_TESTKEY set, so the user's own ticks in the registry are not touched.
# Exit code 0 = every check passed.
$ErrorActionPreference = 'Stop'
$d = Split-Path -Parent $MyInvocation.MyCommand.Path
$fake = "$d\e2e\UFC 6.exe"; $status = "$d\e2e\status.txt"; $tool = "$d\UFC6-Cheats.exe"
$script:fails = 0
function Check($what, $ok) { if ($ok) { "  ok    $what" } else { "  FAIL  $what"; $script:fails++ } }
function Status { $h = @{}; foreach ($l in (Get-Content $status)) { $p = $l -split ' ', 2; $h[$p[0]] = $p[1] }; $h }
function RunTool($script) { $p = Start-Process $tool -ArgumentList '--script', "`"$script`"" -PassThru -WindowStyle Minimized; if (-not $p.WaitForExit(60000)) { $p.Kill(); throw "the tool did not finish: $script" }; Start-Sleep -Milliseconds 400 }
function StartFake($arg) { Remove-Item $status -ErrorAction SilentlyContinue; $a = @("`"$status`""); if ($arg) { $a += $arg }; $g = Start-Process $fake -ArgumentList $a -PassThru -WindowStyle Hidden; Start-Sleep -Milliseconds 1200; $g }

$other = Get-Process 'UFC 6','UFC 6 compat','UFC 6 novo','UFC 6 Parsec','kyty_emulator' -ErrorAction SilentlyContinue | Where-Object { $_.Path -ne $fake }
if ($other) { 'The real game is running: the test is skipped (it must not run beside it).'; exit 3 }
if (Get-Process 'UFC6-Cheats*' -ErrorAction SilentlyContinue) { 'The cheat tool is open: close it first.'; exit 3 }
$env:UFC6CHEATS_TESTKEY = '1'
Remove-Item 'HKCU:\Software\UFC6-Cheats-test' -Recurse -ErrorAction SilentlyContinue
$ids = 'weekly_points','peak_fitness','top_rating','sim_sparring','move_xp','free_attributes','free_skills','no_injuries','longevity','money','hype100','fans_x10','camp_hype_x5','stamina','no_damage'

'--- 1. everything on'
$g = StartFake $null
try {
    $s = Status; Check 'the stand-in starts with every window untouched' (-not ($ids | Where-Object { $s[$_] -match 'on|other' }))
    RunTool 'on:all;money:250000;both:stamina:0;both:no_damage:1;wait:3500;quit'
    $s = Status
    Check 'every cheat is fully on' (-not ($ids | Where-Object { $s[$_] -match 'off|other' }))
    Check 'money holds the chosen amount (250000)' ($s['money'] -eq 'on:250000')
    Check 'stamina: only you (the second store is a nop)' ($s['stamina'] -match '^on:4202255 on$')
    Check 'no damage: both fighters' ($s['no_damage'] -match '^on:135156873 on$')
    Check 'practice flags follow: stamina 1 0, damage 1 1' ($s['flag_stamina'] -eq '1 0' -and $s['flag_no_damage'] -eq '1 1')
    Check 'the stand-in is running again (not left suspended)' ((Status)['tick'] -ne $s['tick'] -or $(Start-Sleep -Milliseconds 400; (Status)['tick'] -ne $s['tick']))

    '--- 2. a restart of the tool keeps the ticks and changes nothing'
    RunTool 'wait:2000;quit'
    $s = Status; Check 'still fully on after a second start' (-not ($ids | Where-Object { $s[$_] -match 'off|other' }))

    '--- 3. the move data'
    RunTool 'wait:1200;find;wait:9000;levels:5;wait:2500;quit'
    $s = Status
    Check 'all 191 shown moves are level 5' ($s['levels'] -match 'n5=191 ')
    Check 'the 4 hidden slots were not written' ($s['levels'] -match 'hidden_changed=0')

    '--- 4. another amount, the other choice'
    RunTool 'money:1000000;both:stamina:1;both:no_damage:0;wait:3000;quit'
    $s = Status
    Check 'money now 1000000' ($s['money'] -eq 'on:1000000')
    Check 'stamina now both, damage now only you' ($s['stamina'] -match '^on:134763657 on$' -and $s['no_damage'] -match '^on:4202255 on$')
    Check 'the second damage flag was cleared' ($s['flag_no_damage'] -eq '1 0')

    '--- 5. everything off'
    RunTool 'off:all;wait:3500;quit'
    $s = Status
    Check 'every ordinary window holds the game''s bytes again' (-not ($ids | Where-Object { $_ -notin 'stamina','no_damage' -and $s[$_] -match 'on|other' }))
    Check 'the two hooks are gone, their code caves are kept' ($s['stamina'] -match '^on:\d+ off$' -and $s['no_damage'] -match '^on:\d+ off$')
    Check 'all practice flags are 0 again' ($s['flag_stamina'] -eq '0 0' -and $s['flag_no_damage'] -eq '0 0')
} finally { $g | Stop-Process -Force -ErrorAction SilentlyContinue }

'--- 6. infinite stamina already on when the tool starts (as PORTHEON does): left alone unless the user takes it over'
Remove-Item 'HKCU:\Software\UFC6-Cheats-test' -Recurse -ErrorAction SilentlyContinue
$g = StartFake 'prepatch'
try {
    RunTool 'wait:2500;quit'
    $s = Status; Check 'PORTHEON''s stamina patch is untouched' ($s['stamina'] -match '^on:134763657 on$')
    RunTool 'on:stamina;wait:2000;off:stamina;wait:2500;quit'
    $s = Status; Check 'ticked and unticked by the user: now off' ($s['stamina'] -match '^on:\d+ off$' -and $s['flag_stamina'] -eq '0 0')
} finally { $g | Stop-Process -Force -ErrorAction SilentlyContinue }

'--- 7. an older game version: the same code at other places'
Remove-Item 'HKCU:\Software\UFC6-Cheats-test' -Recurse -ErrorAction SilentlyContinue
$g = StartFake 'moved'; $fight = 'stamina','no_damage'
try {
    RunTool 'on:all;money:250000;wait:5000;quit'
    $s = Status
    Check 'every cheat but the two fight cheats is fully on' (-not ($ids | Where-Object { $_ -notin $fight -and $s[$_] -match 'off|other' }))
    Check 'the two fight cheats were left alone' (-not ($fight | Where-Object { $s[$_] -match 'on|other' }))
    RunTool 'wait:1500;find;wait:9000;levels:5;wait:2500;quit'
    $s = Status; Check 'the move data is found and set to level 5' ($s['levels'] -match 'n5=191 ' -and $s['levels'] -match 'hidden_changed=0')
    RunTool 'off:all;wait:4000;quit'
    $s = Status; Check 'opened again, the tool gives back every byte' (-not ($ids | Where-Object { $s[$_] -match 'on|other' }))
} finally { $g | Stop-Process -Force -ErrorAction SilentlyContinue }

'--- 8. version 4 ticks are taken over by name'
Remove-Item 'HKCU:\Software\UFC6-Cheats-test' -Recurse -ErrorAction SilentlyContinue
New-Item 'HKCU:\Software\UFC6-Cheats-test' -Force | Out-Null
Set-ItemProperty 'HKCU:\Software\UFC6-Cheats-test' -Name On -Value 734 -Type DWord
Set-ItemProperty 'HKCU:\Software\UFC6-Cheats-test' -Name Money -Value 250000 -Type DWord
$g = StartFake $null
try {
    RunTool 'wait:3000;quit'
    $s = Status; $want = 'peak_fitness','top_rating','free_attributes','free_skills','camp_hype_x5','move_xp','money'
    Check 'exactly the seven cheats of the old mask are on' (-not ($ids | Where-Object { ($_ -in $want) -ne ($s[$_] -match '^on') }))
} finally { $g | Stop-Process -Force -ErrorAction SilentlyContinue }
Remove-Item 'HKCU:\Software\UFC6-Cheats-test' -Recurse -ErrorAction SilentlyContinue
if ($script:fails) { "$($script:fails) check(s) FAILED"; exit 1 } else { 'all checks passed'; exit 0 }
