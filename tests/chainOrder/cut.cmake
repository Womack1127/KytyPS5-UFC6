# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# cmake -DSOURCE=<src folder> -DOUT=<folder> -P cut.cmake
# Cuts what chain_order_tests runs out of the engine's own files, as they are in this build, from one text up to another,
# into OUT/<name>.inc. A text that is not there exactly once leaves an #error in that file: only this test stops then
# (it is no part of a normal build).
function(cut name file from to)
	file(READ "${SOURCE}/graphics/${file}" all)
	string(FIND "${all}" "${from}" begin)
	string(FIND "${all}" "${from}" last REVERSE)
	set(end -1)
	if(NOT begin EQUAL -1 AND begin EQUAL last)
		string(SUBSTRING "${all}" ${begin} -1 rest)
		string(FIND "${rest}" "${to}" end)
	endif()
	if(end EQUAL -1)
		message(WARNING "chain_order_tests: ${name} is not where it was in ${file}. Adapt tests/chainOrder/cut.cmake.")
		set(part "#error \"chain_order_tests: ${name} is not where it was. Adapt tests/chainOrder/cut.cmake.\"\n")
	else()
		string(SUBSTRING "${rest}" 0 ${end} part)
	endif()
	file(WRITE "${OUT}/${name}.inc" "// ${file}\n${part}")
endfunction()

set(renderer host_gpu/renderer)
# The state of a command buffer's compute chain, and the functions that change it.
cut(command_methods ${renderer}/render.h
	"	[[nodiscard]] vk::CommandBuffer Handle() const;" "	[[nodiscard]] GraphicContext&   GetGraphics()")
cut(command_members ${renderer}/render.h
	"	mutable bool        m_compute_access_pending = false;" "	mutable vk::PipelineStageFlags m_pending_shader_writes;")
cut(command_functions ${renderer}/context.cpp
	"bool CommandBuffer::IsInvalid() const {" "void CommandBuffer::SetDebugInfo(")
cut(command_end_rendering ${renderer}/context.cpp
	"void CommandBuffer::EndRendering(" "} // namespace Libs::Graphics")
# The game's flushes, waits and end-of-pipe events.
cut(guest_flush guest_gpu/graphicsRun.cpp
	"static void ExecuteEmitGlobalBarrier(RenderContext& renderer, uint32_t source) {"
	"void CommandProcessor::EmitGlobalBarrier(")
cut(guest_wait guest_gpu/graphicsRun.cpp
	"static void ExecuteBreakComputeChain(RenderContext& renderer) {" "void CommandProcessor::BreakComputeChain() {")
# The barriers themselves.
cut(barriers ${renderer}/pipeline/shaderResourceBarrier.cpp
	"vk::MemoryBarrier MakeShaderWriteDependency() {" "} // namespace Libs::Graphics")
cut(later_access host_gpu/vulkanCommon.h
	"inline constexpr vk::AccessFlags LaterAccess =" "template <typename Handle, typename... Args>")
cut(later_access_functions host_gpu/vulkanCommon.cpp "bool LaterAccessEnabled() noexcept {" "namespace {")
cut(thread_count_before ${renderer}/dispatchThreadGroups.cpp
	"	if (emit_before) {" "	// The shader data is uploaded at a storage-aligned offset")
cut(thread_count_after ${renderer}/dispatchThreadGroups.cpp
	"void DispatchThreadGroups::RecordPostBarrier(" "// The report is read as the GPU left it by now")
cut(gds_binding ${renderer}/pipeline/descriptors.cpp
	"		if (descriptors.gds.buffer != nullptr) {" "		// Bindless textures are sampled through set 1")
cut(image_transit ${renderer}/image/image.cpp
	"	const bool skippable = std::ranges::all_of(barriers" "void Image::Upload(")
# The dispatches: what they note about the chain, and what they record from the first look at it to the last.
cut(dispatch_functions ${renderer}/renderCompute.cpp
	"static bool IndirectInChainOn() {" "// KYTY_DEBUG_DISPATCH_BINDINGS=1:")
cut(dispatch_direct ${renderer}/renderCompute.cpp
	"	auto&      scheduler = m_context.GetCommandScheduler();\n	AsyncSlice async_slice;"
	"	// KYTY_DEBUG_DUMP_AT_CS=<hash> (the title black tiles)")
cut(dispatch_indirect ${renderer}/renderCompute.cpp
	"	const bool tcbatch_on          = ThreadCountBatchOn();"
	"	if (bda_capture.active) [[unlikely]] {\n		FinishBdaCapture(")
