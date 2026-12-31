# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# cmake -DSOURCE=<src folder> -DOUT=<file> -P cut.cmake
# Cuts what players_tests runs of the engine's window code out of its own files, as they are in this build. Each part stands
# behind an #ifdef PLAYERS_<name>. A part that is not where it was leaves an #error in OUT: this test stops, and nothing else.
set(text "// Made by tests/players/cut.cmake from the engine's files.\n")
function(cut name file from to)
	file(READ "${SOURCE}/${file}" all)
	string(FIND "${all}" "${from}" begin)
	string(FIND "${all}" "${from}" last REVERSE)
	set(end -1)
	if(NOT begin EQUAL -1 AND begin EQUAL last)
		string(SUBSTRING "${all}" ${begin} -1 rest)
		string(FIND "${rest}" "${to}" end)
	endif()
	if(end EQUAL -1)
		message(WARNING "players_tests: ${name} is not where it was in ${file}. Adapt tests/players/cut.cmake.")
		set(part "#error \"players_tests: adapt tests/players/cut.cmake to ${file}\"\n")
	else()
		string(SUBSTRING "${rest}" 0 ${end} part)
	endif()
	set(text "${text}#ifdef PLAYERS_${name}\n// ${file}\n${part}\n#endif\n" PARENT_SCOPE)
endfunction()

set(presentation graphics/presentation)
# What opens our menu from a gamepad and moves in it.
cut(PADS ${presentation}/systemOverlay.cpp "	if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && !g_input_active" "	// Only presses: a release reaches the game")
# The menu: whether it has the row that swaps the players, what the row does, and the menu's keys.
cut(ROW ${presentation}/performanceOverlay.cpp "	if (Controller::CanSwapPlayers()) {" "	rows.push_back(MenuRow::Quit);")
cut(SWAP ${presentation}/performanceOverlay.cpp "		case MenuRow::SwapPlayers:\n			//" "		case MenuRow::Quit:")
cut(KEYS ${presentation}/performanceOverlay.cpp "void PressDebugMenuKey(" "void PerformanceOverlayLoadFonts(")
# The keyboard's presses.
cut(KEYBOARD ${presentation}/window/hostInput.cpp "void SetButton(uint32_t button, bool down) {" "void SetTouchPad(float x, bool down) {")
cut(KEYBOARD ${presentation}/window/hostInput.cpp "void SetStickAxis(" "void CycleSettingOnPress(")
file(WRITE "${OUT}" "${text}")
