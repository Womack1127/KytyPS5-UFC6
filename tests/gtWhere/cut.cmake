# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

# cmake -DSOURCE=<src folder> -DOUT=<folder> -P cut.cmake
# Cuts what gt_where_tests and gt_stops_tests run of the engine out of its own files, as they are in this build:
# gt_stops_cut.inc, gt_where_cut.inc, gt_draw_lines_cut.inc and gt_parts_cut.inc in OUT. A part that is not where it was leaves an #error there: these tests stop, and
# nothing else (they are no part of a normal build). In the parts for gt_where_tests what lets time pass (a pause, a yield, a
# clock) is given to the test's clock.
function(cut out file from to)
	file(READ "${SOURCE}/${file}" all)
	string(FIND "${all}" "${from}" begin)
	string(FIND "${all}" "${from}" last REVERSE)
	string(MAKE_C_IDENTIFIER "${from}" name)
	set(${out} "#error \"adapt tests/gtWhere/cut.cmake: ${name} in ${file}\"\n" PARENT_SCOPE)
	if(begin EQUAL -1 OR NOT begin EQUAL last)
		message(WARNING "gt_where_tests: '${from}' is not in ${file} exactly once. Adapt tests/gtWhere/cut.cmake.")
		return()
	endif()
	string(SUBSTRING "${all}" ${begin} -1 rest)
	string(FIND "${rest}" "${to}" end)
	if(end EQUAL -1)
		message(WARNING "gt_where_tests: '${to}' does not follow '${from}' in ${file}. Adapt tests/gtWhere/cut.cmake.")
		return()
	endif()
	string(SUBSTRING "${rest}" 0 ${end} part)
	set(${out} "// ${file}\n${part}\n" PARENT_SCOPE)
endfunction()
# The places of a file where each of these follows the one before it, all in one function. Its line in `out` is true or false.
function(in_order out file)
	file(READ "${SOURCE}/${file}" rest)
	foreach(text ${ARGN})
		string(FIND "${rest}" "${text}" at)
		if(at EQUAL -1)
			message(WARNING "gt_where_tests: '${text}' is not in ${file} where it was.")
			set(${out} false PARENT_SCOPE)
			return()
		endif()
		string(SUBSTRING "${rest}" ${at} -1 rest)
	endforeach()
	set(${out} true PARENT_SCOPE)
endfunction()

# All that is between `from` (once in the file) and the first `to` behind it, without the rest of the file: for the two below.
function(region out file from to)
	cut(part ${file} "${from}" "${to}")
	set(${out} "${part}" PARENT_SCOPE)
endfunction()
# The one block that begins with `text` in a region, up to its closing line (as far in as its first line).
function(block_of out region text file)
	string(FIND "${region}" "${text}" begin)
	set(${out} "#error \"adapt tests/gtWhere/cut.cmake: a block of ${file}\"\n" PARENT_SCOPE)
	if(begin EQUAL -1)
		message(WARNING "gt_stops_tests: '${text}' is not in ${file} where it was.")
		return()
	endif()
	string(SUBSTRING "${region}" ${begin} -1 rest)
	string(FIND "${rest}" "\n	}\n" end)
	math(EXPR end "${end} + 4")
	string(SUBSTRING "${rest}" 0 ${end} part)
	set(${out} "	${part}" PARENT_SCOPE)
endfunction()
# Every statement that matches in a file, or in the part of it from `from` to `to`, in the file's order.
function(statements out file pattern)
	if(ARGC GREATER 3)
		cut(all ${file} "${ARGV3}" "${ARGV4}")
		string(FIND "${all}" "#error" at)
		if(at EQUAL 0)
			set(${out} "${all}" PARENT_SCOPE)
			set(${out}_count 0 PARENT_SCOPE)
			return()
		endif()
	else()
		file(READ "${SOURCE}/${file}" all)
	endif()
	string(REGEX MATCHALL "${pattern}\\([^;]*\\)" found "${all}")
	list(LENGTH found n)
	set(text "")
	foreach(one ${found})
		string(APPEND text "	${one}; STEP\n")
	endforeach()
	set(${out} "${text}" PARENT_SCOPE)
	set(${out}_count ${n} PARENT_SCOPE)
endfunction()
# How often a text is in a file.
function(times out file text)
	file(READ "${SOURCE}/${file}" all)
	string(REPLACE ";" "" all "${all}")
	string(LENGTH "${all}" with)
	string(REPLACE "${text}" "" all "${all}")
	string(LENGTH "${all}" without)
	string(LENGTH "${text}" one)
	math(EXPR n "(${with} - ${without}) / ${one}")
	set(${out} ${n} PARENT_SCOPE)
endfunction()

set(renderer graphics/host_gpu/renderer)
# --- gt_stops_tests
cut(places graphics/guest_gpu/graphicsRun.cpp "// KYTY_GT_WHERE, around each packet's handler:" "void CommandProcessor::ProcessPm4(")
cut(draws graphics/guest_gpu/graphicsRun.cpp "static bool IsDrawOpcode(" "static bool IsDispatchOpcode(")
cut(look graphics/guest_gpu/graphicsRun.cpp "void CommandProcessor::LookForStop(" "bool CommandProcessor::IsRangeGpuDirtyHint(")
cut(own graphics/guest_gpu/graphicsRun.cpp "static void QueueSyncWrite(const char* kind" "template void CommandProcessor::WaitRegMem<uint32_t>")
cut(pairs graphics/guest_gpu/command_processor/pm4Handlers.cpp "static uint32_t* ReadIndirectPairs(" "KYTY_CP_OP_PARSER(CpOpIndirectCxRegs) {")
cut(clean kernel/memory.cpp "bool TryReadGpuCleanBacking(" "bool TryReadBufferBacking(")
cut(shader ${renderer}/pipeline/pipelineCache.cpp "// KYTY_GT_WHERE, for a draw or compute step that is looked at (GtStops)" "// The draw speculation thread's reader context:")
# What a draw and a compute step run for KYTY_GT_WHERE besides: the engine's own lines, one behind the other. (Marks of ways that
# exclude each other all run: a real draw has fewer.) Anything new that they call has no stand-in in the test, which then
# stops; a lock or an allocation in them is counted there (gt_stops_tests, TestDrawPath).
cut(phases ${renderer}/debug.h "struct DrawPhaseTimer {" "

// With KYTY_DEBUG_DRAW_PHASES: the render thread's time in each PM4")
cut(asked ${renderer}/debug.cpp "uint8_t DrawPhaseTimer::Wanted() {" "// KYTY_DEBUG_FULL_BARRIERS_FILE=<path> turns them on")
cut(ended ${renderer}/debug.cpp "void DrawPhaseTimer::End(uint64_t pixel_hash) {" "	Mark(Tail);")
cut(watched ${renderer}/renderDraw.cpp "static bool DrawRepeatEnabled() {" "struct DrawRepeat {")
cut(noted ${renderer}/renderDraw.cpp "// A draw is behind the caches' tests." "void DrawRepeatFlip() {")
region(indexed ${renderer}/renderDraw.cpp "void RenderExecutor::DrawIndex(uint64_t submit_id" "void RenderExecutor::DrawAuto(uint64_t submit_id")
block_of(indexed_tests "${indexed}" "if (DrawTestsWatched())" ${renderer}/renderDraw.cpp)
region(automatic ${renderer}/renderDraw.cpp "void RenderExecutor::DrawAuto(uint64_t submit_id" "g_draw_phases.End(")
block_of(automatic_tests "${automatic}" "if (DrawTestsWatched())" ${renderer}/renderDraw.cpp)
statements(program_marks ${renderer}/pipeline/pipelineCache.cpp "\n	*g_draw_phases\\.Mark(Through)?")
statements(binding_marks ${renderer}/pipeline/descriptors.cpp "\n	*(\\(void\\))?g_draw_phases\\.Mark")
statements(draw_marks ${renderer}/renderDraw.cpp "\n	*(\\(void\\))?g_draw_phases\\.Mark(Through)?")
statements(compute_marks ${renderer}/renderCompute.cpp "(GtWhere::Mark|g_draw_phases\\.(Begin|End)Step)")
# The marks that count something, or that take a place by themselves: each is a function here, with the engine's lines in it. parts.h has
# the way of a draw and of a compute step with them, for both tests.
set(descriptors ${renderer}/pipeline/descriptors.cpp)
cut(part_stage ${descriptors} "	if (g_draw_phases.Marking()) [[unlikely]] {
		if (program.stage" "	prepared.runtime = &runtime;")
cut(part_textures ${descriptors} "	if (g_draw_phases.Mark(DrawPhaseTimer::StageTextures, GtWhere::Views))" "	// KYTY_SAMPLER_GROUP=1 (toggle")
cut(part_samplers ${descriptors} "	(void)g_draw_phases.Mark(DrawPhaseTimer::StageSamplers, " "	{
		KYTY_PROFILER_BLOCK(\"PrepareBindings::Bindless\")")
cut(part_images ${descriptors} "	uint8_t marked = 0;" "	const bool stands = ")
cut(part_buffers ${descriptors} "	if (g_draw_phases.Mark(DrawPhaseTimer::BufferViews, GtWhere::Kinds))" "	KYTY_PROFILER_BLOCK(\"RebindBuffers::Uploads\")")
cut(part_vertex ${renderer}/renderDraw.cpp "	if (g_draw_phases.Mark(DrawPhaseTimer::GraphicsBindings, GtWhere::Targets))" "	vk::ImageAspectFlags feedback_aspects;")
cut(part_targets ${renderer}/renderDraw.cpp "	if (g_draw_phases.Mark(DrawPhaseTimer::RenderTargets, GtWhere::Pipelines))" "	if (DrawResourcesEnabled())")
cut(part_pipeline ${renderer}/renderDraw.cpp "	if (g_draw_phases.Mark(DrawPhaseTimer::Pipeline, " "	if (g_draw_phases.Active() && BindStatsEnabled())")
cut(part_template ${renderer}/renderDraw.cpp "		(void)g_draw_phases.Mark(DrawPhaseTimer::Targets, " "		if (state.color_count == 0")
cut(part_memo ${descriptors} "	(void)g_draw_phases.Mark(DrawPhaseTimer::StageTextures, " "	DrawMemoBufferCounts counts;")
file(WRITE "${OUT}/gt_parts_cut.inc" "// Made by tests/gtWhere/cut.cmake from the engine's files.\n\
static void StageBegins(const Program& program, const Prepared& prepared, int runtime = 0) {\n${part_stage}}\n\
static void TexturesDone([[maybe_unused]] const Program& program, const Prepared& prepared) {\n${part_textures}}\n\
static void SamplersDone(const Program& program) {\n${part_samplers}}\n\
template <class Work>\nstatic void Images(const Program& program, bool group_kept, Work&& work) {\n${part_images}	work();\n}\n\
static void BuffersDone(const Program& program, uint32_t tight_hits) {\n${part_buffers}}\n\
static void VertexDone(const VertexBindings& vertex_bindings, const IndexBinding& index_binding) {\n${part_vertex}}\n\
static void TargetsDone(const State& state, bool m_draw_chain_taken) {\n${part_targets}}\n\
static void PipelineDone(bool gpu_args, bool mesh_active, bool short_key) {\n${part_pipeline}}\n\
static void TemplateFound() {\n${part_template}}\nstatic void MemoImagesDone() {\n${part_memo}}\n")
# (Each new place in renderDraw.cpp that asks for the switch has to come here, too.)
times(asks ${renderer}/renderDraw.cpp "DrawTestsWatched()")
file(WRITE "${OUT}/gt_draw_lines_cut.inc" "// Made by tests/gtWhere/cut.cmake from the engine's files.\n${phases}\n${asked}${ended}\n}\n#include \"../gtWhere/parts.h\"\n${watched}${noted}\
static void DrawIndexTests(const HW::Shader& sh_ctx) {\n${indexed_tests}}\nstatic void DrawAutoTests(const HW::Shader& sh_ctx) {\n${automatic_tests}}\n\
static void DrawMarks() {\n	using Parts::ShaderType;\n	const Parts::Program program;\n${program_marks}${binding_marks}${draw_marks}}\nstatic void ComputeMarks() {\n${compute_marks}}\n\
constexpr int Marks = ${program_marks_count} + ${binding_marks_count} + ${draw_marks_count}, StepMarks = ${compute_marks_count}, Asks = ${asks};\n")
file(WRITE "${OUT}/gt_stops_cut.inc" "// Made by tests/gtWhere/cut.cmake from the engine's files.\n#if defined(GT_STOPS_MEMORY)\n${clean}#elif defined(GT_STOPS_PLACES)\n\
${places}#elif defined(GT_STOPS_SHADER)\n${shader}#else\n${look}${own}${pairs}#endif\n")

# --- gt_where_tests
cut(stream ${renderer}/commandHooks.cpp "struct CommandStream::Impl {" "// Streams by the command buffer each routes.")
cut(drain ${renderer}/commandHooks.cpp "void CommandStream::Impl::Drain() {" "namespace {")
cut(join ${renderer}/cache/bufferCache.cpp "	static bool AssistJoin() {" "};
AsyncUploads g_async_uploads;")
cut(semaphore ${renderer}/masterSemaphore.cpp "void MasterSemaphore::Wait(uint64_t tick) {" "} // namespace Libs::Graphics")
cut(cap graphics/guest_gpu/graphicsRun.cpp "static void DebugFrameLimit(CommandScheduler& scheduler) {" "// With KYTY_DEBUG_MRT_SHADER set")
cut(flip ${renderer}/sync.cpp "uint64_t PrepareVideoOutFlip(" "void WriteAtEndOfPipeWithInterruptWriteBackFlip32(")
cut(compute ${renderer}/pipeline/pipelineCache.cpp "	vk::Pipeline pipeline = nullptr;
	{
		KYTY_PROFILER_BLOCK(\"PipelineCache::WaitForCompute\");" "	const auto waited = ")
cut(fast ${renderer}/pipeline/pipelineCache.cpp "PipelineCache::Pipeline* PipelineCache::FastComputePipeline(uint64_t id) {" "void PipelineCache::RememberComputePipeline(")
cut(short_key ${renderer}/renderDraw.cpp "	const bool               chain_on       = PipelineChainEnabled();" "	// KYTY_HTILE_LATE_CLEAR=1: a draw dropped here")
cut(library ${renderer}/pipeline/pipelineLibrary.cpp "PipelineLibraryCache::Found PipelineLibraryCache::Find(" "bool PipelineLibraryCache::Ready(")
cut(wanted ${renderer}/debug.cpp "uint8_t DrawPhaseTimer::Wanted() {" "// KYTY_DEBUG_FULL_BARRIERS_FILE=<path> turns them on")
cut(finish ${renderer}/debug.cpp "void DrawPhaseTimer::End(uint64_t pixel_hash) {" "	Mark(Tail);")
set(finish "${finish}\n}\n")
foreach(part stream drain join semaphore cap flip compute library)
	string(REPLACE "_mm_pause()" "Pause()" ${part} "${${part}}")
	string(REPLACE "std::this_thread::yield()" "Pause()" ${part} "${${part}}")
	string(REPLACE "std::this_thread::sleep_until(" "SleepUntil(" ${part} "${${part}}")
	string(REPLACE "DrainStats::SteadyTime(" "TestTime(" ${part} "${${part}}")
	string(REPLACE "std::chrono::steady_clock::now()" "TestClock::now()" ${part} "${${part}}")
	string(REPLACE "std::chrono::steady_clock" "TestClock" ${part} "${${part}}")
endforeach()
# What cannot run here: that a draw's and a compute step's places come behind the work they stand for, in the engine's order.
in_order(indexed ${renderer}/renderDraw.cpp "void RenderExecutor::DrawIndex(uint64_t submit_id" "g_draw_phases.Begin()" "StampGpuWrites()"
	"mutex->Lock()" "ConsumeMetadataColorOperation(" "ResolveColorTargets(" "DrawTestsWatched()" "NoteDrawTests(sh_ctx)"
	"ResolvePrimitiveRestart(" "PrepareDrawRenderState(" "ExecutePreparedDraw(" "g_draw_phases.End(")
in_order(automatic ${renderer}/renderDraw.cpp "void RenderExecutor::DrawAuto(uint64_t submit_id" "g_draw_phases.Begin(true)" "StampGpuWrites()"
	"LockGuard lock(" "ConsumeMetadataColorOperation(" "ResolveColorTargets(" "DrawTestsWatched()" "NoteDrawTests(sh_ctx)"
	"PrepareDrawRenderState(" "ExecutePreparedDraw(" "g_draw_phases.End(")
in_order(programs ${renderer}/renderDraw.cpp "static void RefreshShaders(CommandBuffer& buffer" "g_draw_phases.Mark(DrawPhaseTimer::Setup)" "GetGraphicsPrograms(")
in_order(locks ${renderer}/pipeline/pipelineCache.cpp "PipelineCache::GetGraphicsPrograms(" "// Past here the stages' resources are read" "GtWhere::LockGuard lock(m_mutex)"
	"PipelineCache::GetComputeProgram(" "PrepareProgram(regs, sh, input_info)" "GtWhere::LockGuard lock(m_mutex)" "m_program_cache->Get(params")
in_order(direct ${renderer}/renderCompute.cpp "bool RenderExecutor::DispatchDirect(" "LockGuard lock(" "GtWhere::Mark(GtWhere::LookUp)"
	"GetComputeProgram(" "g_draw_phases.BeginStep()" "TryConsumeComputeMetaClear(" "GetComputePipeline(" "PrepareBindings(" "FindBuffers(" "PrepareBda()"
	"RebindImages(" "RebindBuffers(" "g_draw_phases.EndStep()" "CommitBindings(" "vk_buffer.dispatch(")
in_order(indirect ${renderer}/renderCompute.cpp "bool RenderExecutor::DispatchIndirect(" "LockGuard lock " "GtWhere::Mark(GtWhere::LookUp)"
	"GetComputeProgram(" "g_draw_phases.BeginStep()" "GetComputePipeline(" "PrepareBindings(" "FindBuffers(" "PrepareBda()" "RebindImages(" "RebindBuffers("
	"GtWhere::Mark(GtWhere::Caches)" "m_dispatch_groups->Record(" "g_draw_phases.EndStep()" "CommitBindings(")
# The parts of the caches' work.
in_order(targets ${renderer}/renderDraw.cpp "bool RenderExecutor::PrepareDrawRenderState(" "RefreshShaders(buffer, draw" "ResolveRenderColorTarget(" "ResolveRenderDepthTarget("
	"TakeDrawChain(" "m_draw_chain_taken = true;" "resolve_targets(state)" "g_draw_phases.Mark(DrawPhaseTimer::Targets);")
in_order(stage ${descriptors} "void RenderExecutor::PrepareBindings(" "g_draw_phases.Marking()" "FindStagePlan(" "ImageGroupStandsOrRevalidates(" "ResolveTextureInto("
	"g_draw_phases.Mark(DrawPhaseTimer::StageTextures, GtWhere::Views)" "NativeSampler(" "g_draw_phases.Mark(DrawPhaseTimer::StageSamplers, "
	"PrepareBindlessHeaps(runtime, prepared)" "void RenderExecutor::FindBuffers(" "void RenderExecutor::RebindBuffers(" "NativeStorageBuffer("
	"g_draw_phases.Mark(DrawPhaseTimer::BufferViews, GtWhere::Kinds)" "NativeUpload(" "void RenderExecutor::RebindImages(" "g_draw_phases.Marking()"
	"ImageGroupStandsOrRevalidates(" "ResolveTextureInto(" "FindTexture(" "void RenderExecutor::PrepareGraphicsBindings(" "FindBuffers(" "PrepareBda()"
	"RebindImages(" "GtWhere::Part place(GtWhere::Targets)" "FindImage(target.desc)" "RebindBuffers(")
in_order(prepared ${renderer}/renderDraw.cpp "void RenderExecutor::ExecutePreparedDraw(" "auto* const memo       = m_draw_memo_draw.hit" "StageRecord(" "PrepareBindings("
	"g_draw_phases.Mark(DrawPhaseTimer::StageBindings)" "PrepareGraphicsBindings(" "AcquireVertexBuffers(" "PrepareIndexBuffer("
	"g_draw_phases.Mark(DrawPhaseTimer::GraphicsBindings, GtWhere::Targets)" "AcquireRenderTargets(" "g_draw_phases.Mark(DrawPhaseTimer::RenderTargets, GtWhere::Pipelines)"
	"GetGraphicsPipeline(" "EmitPipelineChainKey(" "lookup_pipeline()" "g_draw_phases.Mark(DrawPhaseTimer::Pipeline, " "GetDrawRecordBuffer()"
	"g_draw_phases.Mark(DrawPhaseTimer::Records)" "CommitBindings(")
in_order(bindless ${descriptors} "void RenderExecutor::PrepareBindlessHeaps(" "!table.Enabled()" "return;" "GtWhere::Part place(GtWhere::Textures)" "PrepareBindlessSamplers(runtime")
in_order(addresses ${renderer}/renderContext.cpp "void RenderContext::PrepareBda() {" "if (epoch == m_bda_synced_epoch" "return;" "GtWhere::Part place(GtWhere::Addresses)"
	"SynchronizeBdaSelective(")
in_order(views ${renderer}/image/imageView.cpp "vk::ImageView Image::FindView(" "return cached.view;" "if (!may_create)" "GtWhere::Part place(GtWhere::Views)" "createImageView(")
in_order(builds ${renderer}/pipeline/pipelineCache.cpp "PipelineCache::ComputePipelineReady(" "FastComputePipeline(" "GtWhere::Part place(GtWhere::Pipelines)" "m_mutex"
	"PipelineCache::GetComputePipeline(" "FastComputePipeline(" "GtWhere::Part place_of_miss(GtWhere::Pipelines)" "m_mutex")
in_order(presenter graphics/presentation/window/swapchain.cpp "LockGuard render_lock(" "GtWhere::RenderLockTaken render_lock_taken;" "LockGuard render_lock("
	"GtWhere::RenderLockTaken render_lock_taken;" "LockGuard render_lock(" "GtWhere::RenderLockTaken render_lock_taken;")
in_order(leave graphics/guest_gpu/graphicsRun.cpp "static void GtLeavePacket(" "GtWhere::Set(GtWhere::Registers)" "g_draw_phases.StopPlacing()" "void CommandProcessor::ProcessPm4(")
in_order(thread graphics/guest_gpu/graphicsRun.cpp "void GuestGpu::ThreadRun(" "GtWhere::Attach()" "GtWhere::Detach()" "for (;;)")
# Every file of the engine that stores a place or counts, and how often its text does. A mark that nobody wrote down here would be at work
# without a test: the tests above run only the lines they know. (What the switch itself is made of is left out: gtWhere and debug.h.)
file(GLOB_RECURSE sources RELATIVE "${SOURCE}" "${SOURCE}/*.cpp" "${SOURCE}/*.h" "${SOURCE}/*.inc")
list(SORT sources)
set(uses "")
foreach(source ${sources})
	if(source MATCHES "renderer/(gtWhere\\.(h|cpp)|debug\\.h)$")
		continue()
	endif()
	file(READ "${SOURCE}/${source}" all)
	string(REGEX MATCHALL "GtWhere::(Mark|Set|Scope|Part|LockGuard|RenderLockTaken|On|t_on|g_place)[^A-Za-z_]|g_draw_phases\\.(Place|Mark|MarkThrough|Begin|End|BeginStep|EndStep|StopPlacing)\\(" places "${all}")
	string(REGEX MATCHALL "GtWhere::(Add|g_counts)[^A-Za-z_]" counts "${all}")
	list(LENGTH places places)
	list(LENGTH counts counts)
	if(NOT places EQUAL 0 OR NOT counts EQUAL 0)
		string(APPEND uses "	{\"${source}\", ${places}, ${counts}},\n")
	endif()
endforeach()
file(WRITE "${OUT}/gt_where_cut.inc" "// Made by tests/gtWhere/cut.cmake from the engine's files.\n#if defined(GT_WHERE_STREAM)\n${stream}${drain}#elif defined(GT_WHERE_JOIN)\n${join}\
#elif defined(GT_WHERE_COMPUTE)\n${compute}#elif defined(GT_WHERE_FAST)\n${fast}#elif defined(GT_WHERE_SHORT_KEY)\n${short_key}#else\n${wanted}${finish}${semaphore}${cap}${flip}${library}\
constexpr std::array<std::pair<const char*, bool>, 16> InOrder {{{\"DrawIndex\", ${indexed}}, {\"DrawAuto\", ${automatic}}, {\"RefreshShaders\", ${programs}},
	{\"the program cache's lock\", ${locks}}, {\"DispatchDirect\", ${direct}}, {\"DispatchIndirect\", ${indirect}}, {\"the present thread's locks\", ${presenter}}, {\"ThreadRun\", ${thread}},
	{\"PrepareDrawRenderState\", ${targets}}, {\"what draws and compute steps share\", ${stage}}, {\"ExecutePreparedDraw\", ${prepared}},
	{\"PrepareBindlessHeaps\", ${bindless}}, {\"PrepareBda\", ${addresses}}, {\"FindView\", ${views}}, {\"compute pipelines\", ${builds}}, {\"the packet loop\", ${leave}}}};
constexpr Use Uses[] = {\n${uses}};
#endif\n")
