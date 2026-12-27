# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# Cuts what lock_diet_tests tests out of the engine's files, from one text up to another, into KYTY_LOCK_DIET_DIR.
# Included by CMakeLists.txt; also runs alone: cmake -DKYTY_SOURCE_DIR=<src> -DKYTY_LOCK_DIET_DIR=<dir> -P <this file>
set(KYTY_LOCK_DIET_SOURCES "")
function(kyty_lock_diet_cut name file begin end)
	set(path "${KYTY_SOURCE_DIR}/graphics/host_gpu/renderer/${file}")
	set(KYTY_LOCK_DIET_SOURCES ${KYTY_LOCK_DIET_SOURCES} "${path}" PARENT_SCOPE)
	file(READ "${path}" text)
	string(FIND "${text}" "${begin}" from)
	if(NOT from EQUAL -1)
		string(SUBSTRING "${text}" ${from} -1 text)
		string(FIND "${text}" "${end}" length)
	endif()
	if(from EQUAL -1 OR length EQUAL -1)
		# Only this test stops then (it is not part of a normal build); the engine still builds.
		message(WARNING "lock_diet_tests: ${name} is not where it was in ${file}")
		set(text "#error \"lock_diet_tests: update ${name} in tests/lockDietSources.cmake\"\n")
	else()
		string(SUBSTRING "${text}" 0 ${length} text)
	endif()
	file(WRITE "${KYTY_LOCK_DIET_DIR}/${name}.inc" "${text}")
endfunction()

# PopPendingOperations, DeferOperation, DeferPriorityOperation, QueueOperation
kyty_lock_diet_cut(pending_operations commandScheduler.cpp
	"void CommandScheduler::PopPendingOperations(" "bool CommandScheduler::HasPendingPriorityOperations(")
# HudCountDrawLocked, HudCountDraw
kyty_lock_diet_cut(hud_count renderDraw.cpp
	"static void HudCountDrawLocked(" "// A draw command for the card was recorded.")
# ObtainBuffer: the rest of its block for a written buffer
kyty_lock_diet_cut(written_buffer cache/bufferCache.cpp
	"		GpuRangeCacheEntry* range_slot = nullptr;" "	return {&buffer, buffer.Offset(vaddr)};")
kyty_lock_diet_cut(range_entry cache/bufferCache.h
	"	struct GpuRangeCacheEntry {" "	static constexpr size_t                           GpuRangeCacheSlots")
# TextureCache: the known DCC ranges, where they grow and where they are asked
kyty_lock_diet_cut(dcc_generation cache/textureCache.h
	"	[[nodiscard]] uint64_t DccMetadataGeneration()" "	// A GPU write was recorded to guest memory.")
kyty_lock_diet_cut(dcc_members cache/textureCache.h
	"	RangeSet                                          m_dcc_metadata_seen" "	struct DccCheckedSlice {")
kyty_lock_diet_cut(dcc_add cache/textureCache.cpp
	"		if (DrainStats::Enabled() && range.Valid()" "		if (range.size == 0 || desc.info.resources.levels != 1) {")
kyty_lock_diet_cut(dcc_known cache/textureCache.cpp
	"bool TextureCache::IsKnownDccMetadata(" "// Draws ask about the same depth surface over and over.")
