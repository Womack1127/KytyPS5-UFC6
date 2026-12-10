$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$zig = Join-Path $projectRoot '.tools/ziglang/zig.exe'
$vulkan = Join-Path $projectRoot 'vendor/vulkan-headers/include'
if (!(Test-Path -LiteralPath $zig)) { throw 'Zig compiler missing' }
Push-Location -LiteralPath $PSScriptRoot
try {
    New-Item -ItemType Directory -Path dist -Force | Out-Null
    $u4Sources = @('../src/quit_menu.c', '../src/input_icons.c', '../src/exact_hooks.c', '../src/lobby_bridge.c', '../src/overlay_preferences.c', '../src/save_backups.c', '../src/audio_session_mute.c', 'src/screenshot_folder.c', '../src/gamebar_shortcut.c', '../src/gamebar_monitor.c', '../src/launch_config.c', '../src/launcher_dialog.c', 'src/ufc4_live_cheats.c', 'src/ufc4_photo_mode.c', 'src/ufc4_replay.c', 'src/ufc4_compat_stubs.c')
    & $zig cc -target x86_64-windows-gnu -O2 -Wall -Wextra -shared -DUFC4_OVERLAY -Isrc -I../src @u4Sources -lhid -lgdi32 -luser32 -lkernel32 -lshell32 -lole32 -luuid -ladvapi32 -lcomdlg32 -lwinhttp -o dist/ufc4_actions_core.dll
    if ($LASTEXITCODE) { throw 'Core build failed' }
    & $zig cc -target x86_64-windows-gnu -O2 -Wall -Wextra -shared -DUFC4_TEST -Isrc -I../src src/ufc4_core.c src/ufc4_live_cheats.c src/screenshot_folder.c ../src/audio_session_mute.c -lgdi32 -luser32 -lkernel32 -lshell32 -lole32 -luuid -o dist/ufc4_actions_core_test.dll
    if ($LASTEXITCODE) { throw 'Core test build failed' }
    & $zig cc -target x86_64-windows-gnu -O2 -Wall -Wextra -shared "-I$vulkan" -Isrc src/vulkan_menu_layer.c src/screenshot_png.c src/screenshot_folder.c src/vulkan_layer.def -lkernel32 -lole32 -lwindowscodecs -luuid -lshell32 -o dist/ufc4_actions_layer.dll
    if ($LASTEXITCODE) { throw 'Layer build failed' }
    & $zig cc -target x86_64-windows-gnu -O2 -Wall -Wextra -shared src/ufc4_winmm.c src/ufc4_winmm.def -lkernel32 -o dist/winmm.dll
    if ($LASTEXITCODE) { throw 'Bridge build failed' }
    & $zig cc -target x86_64-windows-gnu -O2 -Wall -Wextra -municode src/ufc4_restart.c -lkernel32 -lshell32 '-Wl,--subsystem,windows' -o dist/ufc4_actions_restart.exe
    if ($LASTEXITCODE) { throw 'Restart helper build failed' }
    Copy-Item -LiteralPath src/ufc4_actions_layer.json -Destination dist/ufc4_actions_layer.json -Force
    $font = Join-Path $PSScriptRoot 'src/ufc4_keyboard/keyboard-art/font/BarlowCondensed-Bold.ttf'
    $kenneyZip = Join-Path $PSScriptRoot 'src/ufc4_keyboard/keyboard-art/kenney_kb_prompts.zip'
    $tail = Join-Path $PSScriptRoot 'src/ufc4_buttonart_xbox_tail.bin'
    $klpsZip = Join-Path $PSScriptRoot 'src/ufc4_xbox_gnf.zip'
    $optionalIconData = @()
    if (Test-Path -LiteralPath $klpsZip) { $optionalIconData += "--add-data=$klpsZip;." }
    & python -m PyInstaller --onefile --noconfirm --clean --exclude-module numpy --name ufc4_keycap_sync --paths src --paths src/ufc4_keyboard "--add-data=$font;ufc4_keyboard/keyboard-art/font" "--add-data=$kenneyZip;ufc4_keyboard/keyboard-art" "--add-data=$tail;." @optionalIconData --distpath dist --workpath (Join-Path $PSScriptRoot '.build/ufc4-keycap') --specpath (Join-Path $PSScriptRoot '.build') src/ufc4_keycap_sync.py
    if ($LASTEXITCODE) { throw 'UFC 4 keyboard sync helper build failed' }
    & python -m PyInstaller --onefile --noconfirm --clean --console --exclude-module numpy --name ufc4_fight_report_watcher --paths tools --paths ../scripts --distpath dist --workpath (Join-Path $PSScriptRoot '.build/ufc4-reports') --specpath (Join-Path $PSScriptRoot '.build') tools/watch_fight_reports.py
    if ($LASTEXITCODE) { throw 'UFC 4 fight-report watcher build failed' }
    Write-Host 'Built UFC 4 overlay prototype in dist.'
}
finally {
    Pop-Location
}
