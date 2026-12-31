# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# Cuts what fork_draw_counts_tests tests out of the engine's files, from one text up to another, into
# KYTY_FORK_COUNTS_DIR (as lockDietSources.cmake does).
# Included by CMakeLists.txt; also runs alone: cmake -DKYTY_SOURCE_DIR=<src> -DKYTY_FORK_COUNTS_DIR=<dir> -P <this file>
set(KYTY_FORK_COUNTS_SOURCES "")
function(kyty_fork_counts_cut name file begin end)
	set(path "${KYTY_SOURCE_DIR}/graphics/${file}")
	set(KYTY_FORK_COUNTS_SOURCES ${KYTY_FORK_COUNTS_SOURCES} "${path}" PARENT_SCOPE)
	file(READ "${path}" text)
	string(FIND "${text}" "${begin}" from)
	if(NOT from EQUAL -1)
		string(SUBSTRING "${text}" ${from} -1 text)
		string(FIND "${text}" "${end}" length)
	endif()
	if(from EQUAL -1 OR length EQUAL -1)
		# Only these tests stop then (they are not part of a normal build); the engine still builds.
		message(WARNING "fork counts tests: ${name} is not where it was in ${file}")
		set(text "#error \"fork counts tests: update ${name} in tests/forkCountsSources.cmake\"\n")
	else()
		string(SUBSTRING "${text}" 0 ${length} text)
	endif()
	file(WRITE "${KYTY_FORK_COUNTS_DIR}/${name}.inc" "${text}")
endfunction()

# HudCountDrawLocked, HudCountDraw, CountCardDraw, NoteFrameDraw
kyty_fork_counts_cut(card_draws host_gpu/renderer/renderDraw.cpp
	"static void HudCountDrawLocked(" "static void DebugResolution(")
# JoinForkWindow, EndForkLane, ForkLoopCheck, ForkLeave, ForkAfterDraw
kyty_fork_counts_cut(fork_functions guest_gpu/graphicsRun.cpp
	"void CommandProcessor::JoinForkWindow(" "void CommandProcessor::RestartSpeculation(")
