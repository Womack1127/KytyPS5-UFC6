# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# cmake -DSOURCE=<src folder> -DOUT=<file> -P cut.cmake
# Cuts what fork_tables_tests runs of the engine out of its own files, as they are in this build: the fork functions of
# graphicsRun.cpp, and what BufferCache knows of bytes the card wrote (its members, then its functions). A part that is
# not where it was leaves an #error in OUT: this test stops, and nothing else (it is no part of a normal build).
set(stopped FALSE)
function(cut out file from to)
	file(READ "${SOURCE}/graphics/${file}" all)
	string(FIND "${all}" "${from}" begin)
	string(FIND "${all}" "${from}" last REVERSE)
	if(NOT begin EQUAL last OR (begin EQUAL -1 AND NOT ARGN STREQUAL "MAY_BE_MISSING"))
		message(WARNING "fork_tables_tests: '${from}' is not in ${file} exactly once. Adapt tests/forkTables/cut.cmake.")
		set(${out} "#error \"fork_tables_tests: adapt tests/forkTables/cut.cmake to ${file}\"\n" PARENT_SCOPE)
		return()
	endif()
	if(begin EQUAL -1)
		set(${out} "" PARENT_SCOPE)
		return()
	endif()
	string(SUBSTRING "${all}" ${begin} -1 rest)
	string(FIND "${rest}" "${to}" end)
	if(end EQUAL -1)
		message(WARNING "fork_tables_tests: '${to}' does not follow '${from}' in ${file}. Adapt tests/forkTables/cut.cmake.")
		set(${out} "#error \"fork_tables_tests: adapt tests/forkTables/cut.cmake to ${file}\"\n" PARENT_SCOPE)
		return()
	endif()
	string(SUBSTRING "${rest}" 0 ${end} part)
	set(${out} "// ${file}\n${part}\n" PARENT_SCOPE)
endfunction()

set(cache host_gpu/renderer/cache/bufferCache)
cut(downloads ${cache}.h "	struct InFlightDownload {" "	struct GpuWrite {")
cut(writes ${cache}.h "	struct GpuWrite {" "	// HasGpuDirtyBytes: tracker pages found clean")
cut(pages ${cache}.h "	struct CleanPage {" "	// ObtainBuffer's stream-ring copies")
# (An engine without these still builds this test, which then shows what the workers do without them. One that has them under
# another name does not: drawForker.cpp asks for them.)
cut(newest ${cache}.h "	enum class NewestBytes" "	// Changes whenever bytes become GPU-dirty" MAY_BE_MISSING)
cut(notes ${cache}.h "	// For m_old_tables: a download is recorded" "	void               EnsureBdaZeroPage" MAY_BE_MISSING)
cut(old ${cache}.h "	mutable OldTables         m_old_tables;" "	struct InFlightDownload {" MAY_BE_MISSING)
cut(request ${cache}.cpp "struct BufferCache::QueuedReadback {" "static bool EnvOn(")
cut(noted ${cache}.cpp "void BufferCache::NoteGpuWrite(" "void BufferCache::StampGpuWrites(")
cut(inflight ${cache}.cpp "uint64_t BufferCache::InflightWriteTick(" "namespace {
// KYTY_DEBUG_READBACK_AGE=1")
cut(publish ${cache}.cpp "void BufferCache::PublishQueuedReadback(" "void BufferCache::ReadMemoryAsync(")
cut(functions ${cache}.cpp "bool BufferCache::HasGpuDirtyBytes(" "bool BufferCache::IsRegionCpuModified(")
cut(tick ${cache}.cpp "void BufferCache::TickFrame(" "void BufferCache::SetPageTableProbe(")
cut(fork guest_gpu/graphicsRun.cpp "void CommandProcessor::JoinForkWindow(" "void CommandProcessor::RestartSpeculation(")
file(WRITE "${OUT}" "// Made by tests/forkTables/cut.cmake from the engine's files.\n#if defined(FORK_TABLES_MEMBERS)\n${newest}${notes}${old}${downloads}\
${writes}${pages}#elif defined(FORK_TABLES_CACHE)\n${request}${noted}${inflight}${publish}${functions}${tick}#else\n${fork}#endif\n")
