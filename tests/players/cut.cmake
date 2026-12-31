# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# cmake -DSOURCE=<src folder> -DOUT=<file> -P cut.cmake
# Cuts the overlay's part for gamepad presses (what opens our menu and moves in it) out of systemOverlay.cpp, as it is in this
# build, for players_tests. If it is not where it was, OUT gets an #error: this test stops, and nothing else.
set(file graphics/presentation/systemOverlay.cpp)
set(from "	if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && !g_input_active")
set(to "	// Only presses: a release reaches the game")
file(READ "${SOURCE}/${file}" all)
string(FIND "${all}" "${from}" begin)
string(FIND "${all}" "${from}" last REVERSE)
string(FIND "${all}" "${to}" end)
if(begin EQUAL -1 OR NOT begin EQUAL last OR end LESS begin)
	message(WARNING "players_tests: the gamepad part is not where it was in ${file}. Adapt tests/players/cut.cmake.")
	set(part "#error \"players_tests: adapt tests/players/cut.cmake to ${file}\"\n")
else()
	math(EXPR length "${end} - ${begin}")
	string(SUBSTRING "${all}" ${begin} ${length} part)
endif()
file(WRITE "${OUT}" "// Made by tests/players/cut.cmake from ${file}.\n${part}\n")
