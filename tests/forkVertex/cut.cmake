# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# cmake -DSOURCE=<src folder> -DOUT=<file> -P cut.cmake
# Cuts what fork_vertex_tests runs of the engine out of its own files, as they are in this build: from the vertex tables in
# guest memory to a draw's vertex buffers. Each part stands behind an #ifdef FORK_VERTEX_<name>. A part that is not where it
# was leaves an #error in OUT: this test stops, and nothing else (it is no part of a normal build).
set(text "// Made by tests/forkVertex/cut.cmake from the engine's files.\n")
function(cut name file from to)
	file(READ "${SOURCE}/${file}" all)
	string(FIND "${all}" "${from}" begin)
	string(FIND "${all}" "${from}" last REVERSE)
	set(part "")
	if(begin EQUAL -1 AND ARGN STREQUAL "MAY_BE_MISSING")
		# (An engine without it still builds this test, which then shows what the workers do without it.)
	elseif(begin EQUAL -1 OR NOT begin EQUAL last)
		set(why "'${from}' is not in ${file} exactly once")
	else()
		string(SUBSTRING "${all}" ${begin} -1 rest)
		string(FIND "${rest}" "${to}" end)
		if(end EQUAL -1)
			set(why "'${to}' does not follow '${from}' in ${file}")
		else()
			string(SUBSTRING "${rest}" 0 ${end} part)
		endif()
	endif()
	if(DEFINED why)
		message(WARNING "fork_vertex_tests: ${why}. Adapt tests/forkVertex/cut.cmake.")
		set(part "#error \"fork_vertex_tests: adapt tests/forkVertex/cut.cmake to ${file}\"\n")
	endif()
	if(name STREQUAL "MEMORY")
		# Reads at a guest address go through the model of guest memory, where a held page faults.
		string(REPLACE "std::memcpy(" "CopyFromGuest(" part "${part}")
	endif()
	set(text "${text}#ifdef FORK_VERTEX_${name}\n// ${file}\n${part}\n#endif\n" PARENT_SCOPE)
endfunction()

set(pipeline graphics/host_gpu/renderer/pipeline)
# What a prepared draw is made of.
cut(TYPES graphics/shader/shader.h "enum class ShaderType {" "namespace ShaderRecompiler::IR {")
cut(TYPES graphics/shader/shader.h "constexpr uint32_t DstSel(" "inline uint8_t GetDstSel(")
cut(TYPES graphics/shader/shader.h "struct ShaderVertexInputInfo {" "struct ShaderComputeInputInfo")
cut(TYPES graphics/shader/shader.h "struct ShaderSemantic {" "struct Shader {")
cut(TYPES graphics/shader/shader.h "struct VertexTableReads {" "// Copies the parts of a prepared vertex stage input")
cut(TYPES ${pipeline}/drawSpeculation.h "[[nodiscard]] inline uint64_t HashSpeculatedReadDwords(" "// Pure function of (program, snapshot)")
cut(TYPES ${pipeline}/drawSpeculation.h "struct PreparedGraphicsStages {" "// What preparing a dispatch's compute stage inputs reads")
cut(TYPES ${pipeline}/drawSpeculation.h "struct SpeculatedDraw {" "// The GPU thread's current draw, when it was speculated")
cut(DECLARATIONS ${pipeline}/pipelineCache.h "	// KYTY_FORK_VERTEX_CHECK=1 (off" "	// The same for a dispatch's compute stage" MAY_BE_MISSING)
# Guest memory, as every thread reads it, and the tables.
cut(MEMORY kernel/memory.h "inline thread_local bool t_read_held_page = false;" "bool                   " MAY_BE_MISSING)
cut(MEMORY kernel/memory.cpp "bool TryReadGpuCleanBacking(" "bool TryReadBufferBacking(")
cut(MEMORY kernel/memory.cpp "void ReadGuestOnGpuThread(" "bool TryReadGuestPlainOnGpuThread(")
cut(SHADER graphics/shader/shader.cpp "static void ResetVertexInputInfo(" "static bool ShaderGetStaticVertexInputInfo(")
cut(SHADER graphics/shader/shader.cpp "static void ShaderDetectBuffers(" "static uint32_t ShaderCalcPsSystemInputBase(")
cut(SHADER graphics/shader/shader.cpp "static inline bool SameVertexTables(" "bool VertexTableReadsUnchanged(" MAY_BE_MISSING)
cut(SHADER graphics/shader/shader.cpp "bool VertexTableReadsUnchanged(" "bool SameVertexInputInfo(")
# Preparing a draw ahead, whether what it read still stands, and taking it.
cut(PREPARE ${pipeline}/pipelineCache.cpp "bool PipelineCache::VertexTableCheck()" "bool PipelineCache::SpeculateGraphicsPrograms(" MAY_BE_MISSING)
cut(PREPARE ${pipeline}/pipelineCache.cpp "bool PipelineCache::SpeculateGraphicsPrograms(" "uint64_t HashPlanDescriptors(")
cut(CURRENT graphics/guest_gpu/command_processor/drawSpeculator.cpp "bool DrawSpeculator::ReadsCurrent(" "void DrawSpeculator::Release(")
cut(TAKE ${pipeline}/pipelineCache.cpp "	const auto take_prepared = [&]() -> SpeculatedDraw* {" "	ShaderVertexInputInfo& active_vertex_info =")
file(WRITE "${OUT}" "${text}")
