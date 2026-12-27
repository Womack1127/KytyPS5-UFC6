// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/forkJoin.h"
#include "graphics/host_gpu/renderer/passCensus.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"

#include "graphics/host_gpu/renderer/cache/bufferCache.h"
#include "graphics/host_gpu/renderer/threadSampler.h"

#include "common/assert.h"
#include "common/debugCounters.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/switches.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/commandHooks.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/renderer/gpuZones.h"
#include "graphics/host_gpu/renderer/hotPathLocks.h"
#include "graphics/host_gpu/renderer/lastWork.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <optional>
#include <array>
#include <string>
#include <system_error>
#include <utility>

namespace Libs::Graphics {

static thread_local CommandScheduler* g_deferred_callback_scheduler = nullptr;
// KYTY_ASYNC_QUEUE: the scheduler whose async buffers the observer checks (the render one).
static CommandScheduler* g_async_scheduler = nullptr;

HairQueue HairQueueMode() noexcept {
	static const HairQueue mode = [] {
		const char* text = KYTY_GETENV("KYTY_HAIR_QUEUE");
		if (text == nullptr || text[0] == '\0' || text[0] == '0') {
			return HairQueue::Off;
		}
		return std::strcmp(text, "dry") == 0    ? HairQueue::Dry
		       : std::strcmp(text, "join") == 0 ? HairQueue::Join
		       : std::strcmp(text, "1") == 0    ? HairQueue::On
		                                        : HairQueue::Off;
	}();
	return mode;
}

namespace {

void ReportVulkanFatal(const char* what, vk::Result result, uint64_t tick, uint32_t debug_op,
                       uint64_t debug_submit, uint32_t arg0, uint32_t arg1, uint32_t arg2,
                       uint32_t arg3, uint64_t arg4) {
	LOGF("%s failed: %s (%d), tick=%" PRIu64 " debug_op=%u debug_submit=%" PRIu64
	     " args=%u,%u,%u,%u,0x%016" PRIx64 "\n",
	     what, vk::to_string(result).c_str(), static_cast<int>(result), tick, debug_op,
	     debug_submit, arg0, arg1, arg2, arg3, arg4);
	std::printf("%s failed: %s (%d), tick=%" PRIu64 " debug_op=%u debug_submit=%" PRIu64
	            " args=%u,%u,%u,%u,0x%016" PRIx64 "\n",
	            what, vk::to_string(result).c_str(), static_cast<int>(result), tick, debug_op,
	            debug_submit, arg0, arg1, arg2, arg3, arg4);
	std::fflush(stdout);
}

} // namespace

CommandScheduler::CommandPool::CommandPool(GraphicContext& graphics, MasterSemaphore& master,
                                           uint32_t family)
    : m_graphics(graphics), m_master(master) {
	EXIT_IF(family == static_cast<uint32_t>(-1));
	vk::CommandPoolCreateInfo create {};
	create.queueFamilyIndex = family;
	create.flags            = vk::CommandPoolCreateFlagBits::eTransient |
	                          vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
	const auto result       = graphics.device.createCommandPool(&create, nullptr, &m_pool);
	EXIT_NOT_IMPLEMENTED(result != vk::Result::eSuccess || m_pool == nullptr);
}

CommandScheduler::CommandPool::~CommandPool() {
	m_graphics.device.destroyCommandPool(m_pool, nullptr);
}

size_t CommandScheduler::CommandPool::Grow() {
	const auto first = m_ticks.size();
	m_ticks.resize(first + GrowStep);
	m_buffers.resize(first + GrowStep);

	vk::CommandBufferAllocateInfo allocate {};
	allocate.commandPool        = m_pool;
	allocate.level              = vk::CommandBufferLevel::ePrimary;
	allocate.commandBufferCount = static_cast<uint32_t>(GrowStep);
	EXIT_IF(m_graphics.device.allocateCommandBuffers(&allocate, m_buffers.data() + first) !=
	        vk::Result::eSuccess);
	return first;
}

vk::CommandBuffer CommandScheduler::CommandPool::Commit() {
	auto       gpu_tick = m_master.KnownGpuTick();
	const auto search   = [this, &gpu_tick](size_t begin, size_t end) -> std::optional<size_t> {
		for (size_t index = begin; index < end; ++index) {
			if (gpu_tick >= m_ticks[index]) {
				m_ticks[index] = m_master.CurrentTick();
				return index;
			}
		}
		return std::nullopt;
	};

	auto found = search(m_hint, m_ticks.size());
	if (!found) {
		m_master.Refresh();
		gpu_tick = m_master.KnownGpuTick();
		found    = search(m_hint, m_ticks.size());
	}
	if (!found) {
		found = search(0, m_hint);
	}
	if (!found) {
		found           = Grow();
		m_ticks[*found] = m_master.CurrentTick();
	}

	m_hint = (*found + 1) % m_ticks.size();
	return m_buffers[*found];
}

bool CommandScheduler::InDeferredOperation() noexcept {
	return g_deferred_callback_scheduler != nullptr;
}

CommandScheduler::CommandScheduler(RenderContext& context, GraphicContext& graphics)
    : m_master(graphics), m_context(context), m_graphics(graphics),
      m_command_pool(graphics, m_master, graphics.queue_family), m_command(*this),
      m_priority_thread([this](std::stop_token stop) { PriorityOperationsThread(stop); }) {}

CommandScheduler::~CommandScheduler() {
	Shutdown();
	LastWork::Stop(m_master.CurrentTickCell());
	if (m_cost_map && !m_cost_map_flushed) {
		FlushCostMapCsv();
	}
	if (GpuZones::g_context == this) {
		GpuZones::g_marker         = nullptr;
		GpuZones::g_context        = nullptr;
		GpuZones::g_cost_map_flush = nullptr;
	}
	if (m_timestamp_pool != nullptr) {
		m_graphics.device.destroyQueryPool(m_timestamp_pool, nullptr);
	}
	if (m_zone_pool != nullptr) {
		m_graphics.device.destroyQueryPool(m_zone_pool, nullptr);
	}
	if (g_async_scheduler == this) {
		g_async_observer  = nullptr;
		g_async_scheduler = nullptr;
	}
	if (m_async_queue) {
		m_graphics.device.destroySemaphore(m_gfx_semaphore, nullptr);
		m_graphics.device.destroySemaphore(m_async_semaphore, nullptr);
	}
}

void CommandScheduler::Shutdown() {
	{
		std::unique_lock lock(m_operation_mutex);
		if (m_operation_state == OperationState::Closed) {
			return;
		}
		if (g_deferred_callback_scheduler == this) {
			EXIT_IF(m_operation_state == OperationState::Open);
			// A priority callback cannot join its own runner, while a normal callback can be
			// executing inside the shutdown owner's final PopPendingOperations. The owning
			// thread will finish shutdown after this callback returns.
			return;
		}
		if (m_operation_state == OperationState::Draining) {
			m_operation_available.wait(
			    lock, [this] { return m_operation_state == OperationState::Closed; });
			return;
		}
		m_operation_state = OperationState::Draining;
	}
	if (!m_command.IsInvalid()) {
		Submit();
	}
	m_master.Wait(CurrentTick() - 1);
	PopPendingOperations();
	DrainPriorityOperations();
	m_priority_thread.request_stop();
	m_operation_available.notify_all();
	if (m_priority_thread.joinable()) {
		m_priority_thread.join();
	}
	// Every tick was waited on above, so the submit thread has nothing left to submit.
	StopSubmitThread();
	{
		std::lock_guard lock(m_operation_mutex);
		EXIT_IF(!m_pending_operations.empty() || !m_priority_operations.empty() ||
		        m_priority_active);
		m_operation_state = OperationState::Closed;
	}
	m_operation_available.notify_all();
}

void CommandScheduler::Begin(HW::Context& registers, HW::UserConfig& user_config,
                             HW::Shader& shaders) {
	{
		std::lock_guard lock(m_operation_mutex);
		EXIT_IF(m_operation_state != OperationState::Open);
	}
	m_command.Bind(registers, user_config, shaders);

	if (m_command.IsInvalid()) {
		BeginNext();
	}
}

void CommandScheduler::BeginRendering(const RenderState& state) {
	Current().BeginRendering(state);
}

void CommandScheduler::EndRendering(std::source_location from) {
	if (Active() && !m_command.IsInvalid()) {
		Current().EndRendering(from);
	}
}

void CommandScheduler::Flush() {
	SubmitInfo submit;
	Flush(submit);
}

void CommandScheduler::Flush(SubmitInfo& submit) {
	ForkGuard("submit");
	Submit(submit);
	BeginNext();
}

void CommandScheduler::FlushAndWait() {
	PassCensus::NoteEnd(PassCensus::EndReason::ForcedGpuWait);
	DrainStats::WaitTimer timer(DrainStats::Kind::FullDrain);
	const auto            tick = Submit();
	m_master.Wait(tick);
	BeginNext();
}

// When each tick reached vkQueueSubmit (steady clock ns), for the slow-drain report below.
static std::array<std::atomic<uint64_t>, 1024> g_tick_submitted_ns {};
static uint64_t SteadyNs() {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
	                                 std::chrono::steady_clock::now().time_since_epoch())
	                                 .count());
}

void CommandScheduler::Finish() {
	ForkGuard("submit");
	CheckActive();
	{
		DrainStats::WaitTimer timer(DrainStats::Kind::FullDrain);
		const uint64_t start = SteadyNs();
		if (!m_command.IsInvalid()) {
			Submit();
		}
		const uint64_t tick = CurrentTick() - 1;
		m_master.Wait(tick);
		// A drain over 20 ms: was the time before vkQueueSubmit (submit thread) or after (GPU)?
		if (const uint64_t end = SteadyNs(); end - start > 20'000'000 && DrainStats::Enabled()) {
			const uint64_t submitted = g_tick_submitted_ns[tick & 1023u].load(std::memory_order_relaxed);
			const bool     known     = submitted >= start && submitted <= end;
			std::printf("slow-drain: %.1f ms tick=%llu reason=%u: until vkQueueSubmit %s ms, then GPU %s ms\n",
			            static_cast<double>(end - start) / 1e6, static_cast<unsigned long long>(tick),
			            static_cast<unsigned>(DrainStats::CurrentReason()),
			            known ? std::to_string(static_cast<double>(submitted - start) / 1e6).c_str() : "?",
			            known ? std::to_string(static_cast<double>(end - submitted) / 1e6).c_str() : "?");
			std::fflush(stdout);
		}
		BeginNext();
	}
	PopPendingOperations();
}

void CommandScheduler::Wait(uint64_t tick) {
	EXIT_IF(tick > CurrentTick());
	if (ForkReadOnly()) [[unlikely]] {
		// The fork worker neither submits nor waits for the GPU.
		if (!IsFree(tick)) {
			ForkGuard("tick wait");
		}
		return;
	}
	if (tick == CurrentTick()) {
		ForkNote("submit");
		CheckActive();
		PassCensus::NoteEnd(PassCensus::EndReason::ForcedGpuWait);
		DrainStats::WaitTimer timer(DrainStats::Kind::FullDrain);
		// A stream-buffer wrap can wait while a draw is being prepared through a reference to
		// Current(). The wrapper stays stable while its pooled Vulkan buffer is retired. Deferred
		// resources are released only at the next GPU operation boundary.
		const auto submitted_tick = Submit();
		EXIT_IF(submitted_tick != tick);
		m_master.Wait(tick);
		BeginNext();
	} else if (DrainStats::Enabled() && !IsFree(tick)) {
		DrainStats::WaitTimer timer(DrainStats::Kind::TickWait);
		m_master.Wait(tick);
	} else {
		m_master.Wait(tick);
	}
}

void CommandScheduler::PopPendingOperations(bool wait_for_priority) {
	if (ForkWorker()) [[unlikely]] {
		return;
	}
	// KYTY_DEBUG_AB=prioritywait: draw and dispatch entry wait as the draining callers do, in
	// alternate windows.
	static const bool wait_ab = AbSelected("prioritywait");
	wait_for_priority |= wait_ab && AbFeatureOff();
	// Draws arrive every few microseconds, the GPU completes submissions every few milliseconds,
	// and no one waits on these operations (deletions, recycling, fault processing): query the
	// GPU's progress at most once per interval. IsFree and the command pool query on demand.
	static constexpr auto RefreshInterval = std::chrono::microseconds(200);
	// The clock read itself cost ~0.5 % of the GPU thread at ~250k calls a second: read it on
	// every 16th call only (~60 us apart in a fight frame, well inside the interval).
	static const bool ab = AbSelected("pending");
	if (ab && AbFeatureOff()) {
		m_master.Refresh();
	} else if ((++m_pending_calls & 15u) == 0) {
		const auto now = std::chrono::steady_clock::now();
		if (now - m_last_pending_refresh >= RefreshInterval) {
			m_master.Refresh();
			m_last_pending_refresh = now;
		}
	}
	for (;;) {
		// Mostly nothing is queued or its tick still runs: no lock for that answer.
		if (!LockedHotPath() && !m_master.IsFree(m_pending_operations.FrontTick())) {
			return;
		}
		PendingOperation operation;
		{
			std::lock_guard lock(m_operation_mutex);
			if (m_pending_operations.empty() ||
			    !m_master.IsFree(m_pending_operations.front().tick)) {
				return;
			}
			const auto tick = m_pending_operations.front().tick;
			if (!wait_for_priority &&
			    ((m_priority_active && m_priority_active_tick <= tick) ||
			     (!m_priority_operations.empty() && m_priority_operations.front().tick <= tick))) {
				// The priority thread is still publishing this tick: a later call runs it.
				return;
			}
			operation = std::move(m_pending_operations.front());
			m_pending_operations.pop();
		}
		if (wait_for_priority) {
			WaitPriorityOperations(operation.tick);
		}
		RunOperation(std::move(operation.callback));
	}
}

void CommandScheduler::DeferOperation(Common::UniqueFunction<void>&& operation) {
	// The queue belongs to the GPU thread: only the worker stops here. (No note on the GPU thread:
	// it may hold a cache lock here that the worker waits for, and queuing changes nothing the
	// worker reads. What led to the deferral has its own guard.)
	if (ForkReadOnly()) [[unlikely]] {
		ForkGuard("deferred operation");
	}
	QueueOperation(std::move(operation), false);
}

void CommandScheduler::DeferPriorityOperation(Common::UniqueFunction<void>&& operation) {
	QueueOperation(std::move(operation), true);
}

void CommandScheduler::QueueOperation(Common::UniqueFunction<void>&& operation, bool priority) {
	CheckActive();
	EXIT_IF(!operation);
	std::unique_lock lock(m_operation_mutex);
	if (m_operation_state == OperationState::Open) {
		auto& queue = priority ? m_priority_operations : m_pending_operations;
		queue.push({std::move(operation), CurrentTick()});
		lock.unlock();
		if (priority) {
			// notify_all: Thread_Gpu can be waiting on the same condition (WaitPriorityOperations).
			// notify_one could wake it instead of the priority thread, which then slept with work
			// queued until the next post: 40-60 ms hitches in fights (2026-12-11).
			m_operation_available.notify_all();
		}
		return;
	}
	if (g_deferred_callback_scheduler != this) {
		m_operation_available.wait(lock,
		                           [this] { return m_operation_state == OperationState::Closed; });
	}
	lock.unlock();
	operation();
}

bool CommandScheduler::HasPendingPriorityOperations() {
	std::lock_guard lock(m_operation_mutex);
	return !m_priority_operations.empty() || m_priority_active;
}

void CommandScheduler::PriorityOperationsThread(std::stop_token stop) {
	KYTY_PROFILER_THREAD("GpuPriorityOps");
	while (!stop.stop_requested()) {
		PendingOperation operation;
		{
			std::unique_lock lock(m_operation_mutex);
			m_operation_available.wait(lock, [this, &stop] {
				return stop.stop_requested() || !m_priority_operations.empty();
			});
			if (stop.stop_requested()) {
				return;
			}
			operation = std::move(m_priority_operations.front());
			m_priority_operations.pop();
			m_priority_active      = true;
			m_priority_active_tick = operation.tick;
		}
		m_master.Wait(operation.tick);
		if (!stop.stop_requested()) {
			RunOperation(std::move(operation.callback));
		}
		{
			std::lock_guard lock(m_operation_mutex);
			m_priority_active      = false;
			m_priority_active_tick = 0;
		}
		m_operation_available.notify_all();
	}
}

void CommandScheduler::DrainPriorityOperations() {
	EXIT_IF(g_deferred_callback_scheduler == this);
	std::unique_lock lock(m_operation_mutex);
	m_operation_available.wait(
	    lock, [this] { return m_priority_operations.empty() && !m_priority_active; });
}

void CommandScheduler::WaitPriorityOperations(uint64_t tick) {
	EXIT_IF(g_deferred_callback_scheduler == this);
	std::unique_lock lock(m_operation_mutex);
	const auto       done = [this, tick] {
		const bool active_before_or_at = m_priority_active && m_priority_active_tick <= tick;
		const bool queued_before_or_at =
		    !m_priority_operations.empty() && m_priority_operations.front().tick <= tick;
		return !active_before_or_at && !queued_before_or_at;
	};
	if (done()) {
		return;
	}
	DrainStats::WaitTimer timer(DrainStats::Kind::PriorityWait);
	m_operation_available.wait(lock, done);
}

void CommandScheduler::RunOperation(Common::UniqueFunction<void>&& operation) {
	auto* previous                = g_deferred_callback_scheduler;
	g_deferred_callback_scheduler = this;
	operation();
	g_deferred_callback_scheduler = previous;
}

bool CommandScheduler::IsPublished(uint64_t tick) {
	if (!IsFree(tick)) {
		return false;
	}
	std::lock_guard lock(m_operation_mutex);
	const bool queued = !m_priority_operations.empty() && m_priority_operations.front().tick <= tick;
	const bool active = m_priority_active && m_priority_active_tick <= tick;
	return !queued && !active;
}

uint64_t CommandScheduler::MicrosSinceSubmit() const noexcept {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
	                                 std::chrono::steady_clock::now() - m_last_submit)
	                                 .count());
}

bool CommandScheduler::IsFree(uint64_t tick) {
	if (m_master.IsFree(tick)) {
		return true;
	}
	m_master.Refresh();
	return m_master.IsFree(tick);
}

bool CommandScheduler::ForkPossible() const noexcept {
	return m_stream != nullptr && CommandRecordingDeferred() && Active() && !m_command.IsInvalid() &&
	       !m_command_async && !m_async_slice && !AsyncOutstanding();
}

CommandBuffer& CommandScheduler::PrepareForkCommand(uint32_t lane, HW::Context& registers,
                                                    HW::UserConfig& user_config,
                                                    HW::Shader& shaders) {
	if (m_fork_command[lane] == nullptr) {
		m_fork_command[lane].reset(new CommandBuffer(*this));
		m_fork_capture[lane] = std::make_unique<CommandCapture>();
	}
	// Records a pending compute-chain barrier and deferred dispatches now, so that the worker's
	// Handle() has nothing to record.
	(void)m_command.Handle();
	auto& fork = *m_fork_command[lane];
	fork.Bind(registers, user_config, shaders);
	fork.m_buffer                 = m_command.m_buffer;
	fork.m_rendering              = m_command.m_rendering;
	fork.m_render_state           = m_command.m_render_state;
	fork.m_compute_access_pending = false;
	fork.m_indirect_visible       = false;
	fork.m_chain_writes.clear();
	fork.ResetChainDeps();
	fork.m_pending_shader_writes = m_command.m_pending_shader_writes;
	fork.InvalidateGraphicsState();
	return fork;
}

bool CommandScheduler::ForkCommandCurrent() const noexcept {
	return m_fork_command[0] != nullptr && m_fork_command[0]->m_buffer == m_command.m_buffer &&
	       m_fork_command[0]->m_rendering == m_command.m_rendering &&
	       (!m_command.m_rendering || m_fork_command[0]->m_render_state == m_command.m_render_state);
}

void CommandScheduler::SpliceFork(uint32_t lane, uint64_t from, uint64_t to) {
	EXIT_IF(m_stream == nullptr);
	EXIT_IF(m_fork_command[lane]->m_buffer != m_command.m_buffer);
	m_fork_capture[lane]->Splice(*m_stream, from, to);
	// One small packet stands for many commands: the consumer may sleep through it otherwise.
	m_stream->Wake();
	const auto& fork                  = *m_fork_command[lane];
	m_command.m_rendering             = fork.m_rendering;
	m_command.m_render_state          = fork.m_render_state;
	m_command.m_pending_shader_writes |= fork.m_pending_shader_writes;
	m_command.m_compute_access_pending = fork.m_compute_access_pending;
	m_command.m_indirect_visible      = fork.m_indirect_visible;
	m_command.m_chain_writes          = fork.m_chain_writes;
	m_command.m_dep_before            = fork.m_dep_before;
	m_command.m_dep_current           = fork.m_dep_current;
	m_command.m_dep_unplaced          = fork.m_dep_unplaced;
	m_command.m_dep_deferred          = fork.m_dep_deferred;
	m_command.m_dep_fenced            = fork.m_dep_fenced;
	// The worker's draws left their own pipeline and dynamic state behind.
	m_command.InvalidateGraphicsState();
}

void CommandScheduler::CheckActive() const {
	EXIT_IF(!Active());
}

CommandBuffer& CommandScheduler::Current() {
	// The fork worker records through its own command buffer object (PrepareForkCommand).
	if (ForkWorker()) [[unlikely]] {
		return *m_fork_command[t_fork->index];
	}
	CheckActive();
	return m_command;
}

CommandBuffer& CommandScheduler::BeginCommand() {
	EXIT_IF(!m_command.IsInvalid());
	// KYTY_ASYNC_QUEUE: inside a slice the buffer is for the async queue (its own pool: the queue
	// may be of another family).
	m_command_async    = m_async_slice && !m_async_dry;
	m_command.m_buffer = m_command_async ? m_async_pool->Commit() : m_command_pool.Commit();
	if (m_command_async) {
		m_async_buffer.store(m_command.m_buffer, std::memory_order_relaxed);
	}
	if (m_async_submit) {
		MarkCommandHookThread();
		LastWork::Attach(0);
	}
	if (m_stream != nullptr) {
		// Its Begin and every command the GPU thread records into it go through the stream.
		// KYTY_DEBUG_AB=recorder records directly in every other window (after draining).
		static const bool ab    = AbSelected("recorder");
		const bool        route = !(ab && AbFeatureOff());
		m_stream->Route(route ? m_command.m_buffer : VK_NULL_HANDLE);
	}
	m_command.Begin();
	// cloud-21b: no timestamps or zones in an async slice (compute-only queue; keeps gpu-gap linear).
	// KYTY_HAIR_QUEUE: timestamps, or the frame's GPU time would miss what runs there alone.
	if (m_async_submit && DrainStats::Enabled() &&
	    (!m_command_async || HairQueueMode() != HairQueue::Off)) {
		m_command_frame = m_zone_sample_period != 0       ? DrainStats::FrameCount()
		                  : DrainStats::FrameLogEnabled() ? DrainStats::FrameLogFrame()
		                                                  : 0;
		WriteStartTimestamp();
		if (m_zones && !m_command_async &&
		    (m_zone_sample_period == 0 || IsZoneSampledFrame(m_command_frame))) {
			BeginZones();
		}
	}
	if (m_async_submit && m_cost_map && !m_command_async &&
	    GpuZones::g_cost_map_measuring.load(std::memory_order_acquire)) {
		const uint32_t f = GpuZones::g_cost_map_frames.load(std::memory_order_relaxed);
		if (m_cost_map_sample_period <= 1u || (f % m_cost_map_sample_period) == 0u) {
			BeginCostMapZones();
		}
	}
	return m_command;
}

void CommandScheduler::WriteStartTimestamp() {
	if (m_timestamp_pool == nullptr) {
		vk::QueryPoolCreateInfo info {};
		info.queryType  = vk::QueryType::eTimestamp;
		info.queryCount = TimestampSlots * 2;
		RequireVulkanSuccess(m_graphics.device.createQueryPool(&info, nullptr, &m_timestamp_pool),
		                     "create GPU timestamp pool");
	}
	m_timestamp_slot = m_timestamp_next++ % TimestampSlots;
	m_command.m_buffer.resetQueryPool(m_timestamp_pool, m_timestamp_slot * 2, 2);
	m_command.m_buffer.writeTimestamp(vk::PipelineStageFlagBits::eTopOfPipe, m_timestamp_pool,
	                                  m_timestamp_slot * 2);
	DrainStats::NoteBarrier("timestamp drain-stats buffer", vk::PipelineStageFlagBits::eTopOfPipe, 0);
}

void CommandScheduler::WriteEndTimestamp() {
	const auto slot  = m_timestamp_slot;
	m_timestamp_slot = UINT32_MAX;
	m_command.m_buffer.writeTimestamp(vk::PipelineStageFlagBits::eBottomOfPipe, m_timestamp_pool,
	                                  slot * 2 + 1);
	DrainStats::NoteBarrier("timestamp drain-stats buffer", vk::PipelineStageFlagBits::eBottomOfPipe, 0);
	// Runs on this thread once the buffer's tick completes, in tick order.
	const auto      frame = m_command_frame;
	std::lock_guard lock(m_operation_mutex);
	m_pending_operations.push({[this, slot, frame] { ReadTimestamps(slot, frame); }, CurrentTick()});
}

void CommandScheduler::MarkZoneThunk(void* context, vk::CommandBuffer buffer,
                                     DrainStats::Zone zone, uint64_t key, uint64_t pixels) {
	auto* self = static_cast<CommandScheduler*>(context);
	if (self->m_zone_chunk != UINT32_MAX && buffer == self->m_command.m_buffer) {
		self->MarkZone(zone, key, pixels);
	}
	// Zones and checkpoints together: a run with KYTY_GPU_ZONES=1 used to record no checkpoints
	// at all (Ghost of Yotei's device loss reported "0 entries").
	if (self->m_graphics.checkpoints_enabled) {
		CheckpointThunk(context, buffer, zone, key, pixels);
	}
}

void CommandScheduler::LabelThunk(void* context, vk::CommandBuffer buffer, DrainStats::Zone zone,
                                  uint64_t key, uint64_t /*pixels*/) {
	auto* self = static_cast<CommandScheduler*>(context);
	if (buffer != self->m_command.m_buffer ||
	    (self->m_label_open && self->m_label_zone == zone && self->m_label_key == key)) {
		return;
	}
	self->EndLabel();
	const char* kind = "other";
	switch (zone) {
		case DrainStats::Zone::GameDraw:
		case DrainStats::Zone::GameDrawPredicated: kind = "draw"; break;
		case DrainStats::Zone::GameDispatch:
		case DrainStats::Zone::GameDispatchAsync: kind = "dispatch"; break;
		case DrainStats::Zone::Tiler: kind = "tiler"; break;
		case DrainStats::Zone::Blit: kind = "blit"; break;
		case DrainStats::Zone::ImageCopy: kind = "image-copy"; break;
		case DrainStats::Zone::BufferCopy: kind = "buffer-copy"; break;
		case DrainStats::Zone::DccClear: kind = "dcc-clear"; break;
		case DrainStats::Zone::MeshArgs: kind = "mesh-args"; break;
		case DrainStats::Zone::FaultBuffer: kind = "fault-buffer"; break;
		default: break;
	}
	// Game work is named by its 8-digit shader hash (as zones_avg.py and gpu-zone lines); copies
	// and helpers by kind alone, so they aggregate.
	const bool game = std::strcmp(kind, "draw") == 0 || std::strcmp(kind, "dispatch") == 0;
	char       name[48];
	if (game) {
		std::snprintf(name, sizeof(name), "%s %08x", kind, static_cast<uint32_t>(key >> 32u));
	} else {
		std::snprintf(name, sizeof(name), "%s", kind);
	}
	vk::DebugUtilsLabelEXT label {};
	label.pLabelName = name;
	buffer.beginDebugUtilsLabelEXT(&label);
	self->m_label_open   = true;
	self->m_label_zone   = zone;
	self->m_label_key    = key;
	self->m_label_thread = std::this_thread::get_id();
}

void CommandScheduler::EndLabel() {
	if (m_label_open) {
		m_command.m_buffer.endDebugUtilsLabelEXT();
		m_label_open = false;
	}
}

// A barrier ends the open label and opens "barrier <source>" until the next mark, so its wait
// shows as its own row instead of inside the previous draw or dispatch. Only on the thread that
// is recording the labelled buffer, and only while a label is open in it (so the buffer is being
// recorded); a barrier recorded into another buffer may still close the label a little early.
void CommandScheduler::BarrierLabelThunk(const char* source) noexcept {
	auto* self = static_cast<CommandScheduler*>(GpuZones::g_context);
	if (self == nullptr || !self->m_label_open || self->m_label_thread != std::this_thread::get_id()) {
		return;
	}
	self->EndLabel();
	char name[64];
	std::snprintf(name, sizeof(name), "barrier %s", source);
	vk::DebugUtilsLabelEXT label {};
	label.pLabelName = name;
	self->m_command.m_buffer.beginDebugUtilsLabelEXT(&label);
	self->m_label_open = true;
	self->m_label_zone = DrainStats::Zone::Unmarked; // the next mark always opens its own label
	self->m_label_key  = 0;
}

void CommandScheduler::CheckpointThunk(void* context, vk::CommandBuffer buffer,
                                       DrainStats::Zone zone, uint64_t key, uint64_t /*pixels*/) {
	// Marks come from the thread recording `buffer`; the checkpoint value indexes the ring.
	const auto index = GpuZones::g_checkpoint_next.fetch_add(1, std::memory_order_relaxed);
	GpuZones::g_checkpoints[index % GpuZones::CheckpointRing] = {zone, key, GpuZones::t_detail};
	GpuZones::g_checkpoint_ticks[index % GpuZones::CheckpointRing] =
	    static_cast<CommandScheduler*>(context)->CurrentTick();
	GpuZones::t_detail = {};
	buffer.setCheckpointNV(reinterpret_cast<const void*>(static_cast<uintptr_t>(index)));
}

void CommandScheduler::OpRingThunk(void* context, vk::CommandBuffer buffer,
                                   DrainStats::Zone zone, uint64_t key, uint64_t /*pixels*/) {
	const auto index = GpuZones::g_checkpoint_next.fetch_add(1, std::memory_order_relaxed);
	GpuZones::g_checkpoints[index % GpuZones::CheckpointRing] = {zone, key, GpuZones::t_detail};
	GpuZones::g_checkpoint_ticks[index % GpuZones::CheckpointRing] =
	    static_cast<CommandScheduler*>(context)->CurrentTick();
	GpuZones::t_detail = {};
	if (GpuZones::g_op_marker_buffer) {
		buffer.writeBufferMarkerAMD(vk::PipelineStageFlagBits::eBottomOfPipe, GpuZones::g_op_marker_buffer, 4,
		                            static_cast<uint32_t>(index));
		buffer.writeBufferMarkerAMD(vk::PipelineStageFlagBits::eTopOfPipe, GpuZones::g_op_marker_buffer, 0,
		                            static_cast<uint32_t>(index));
	}
}

void CommandScheduler::BeginZones() {
	if (m_zone_pool == nullptr) {
		vk::QueryPoolCreateInfo info {};
		info.queryType  = vk::QueryType::eTimestamp;
		info.queryCount = ZoneChunkQueries * ZoneChunks;
		RequireVulkanSuccess(m_graphics.device.createQueryPool(&info, nullptr, &m_zone_pool),
		                     "create GPU zone timestamp pool");
	}
	m_zone_chunk = m_zone_next_chunk++ % ZoneChunks;
	if (const auto last = m_zone_chunk_ticks[m_zone_chunk]; last != 0 && !IsFree(last)) {
		if (last >= CurrentTick()) {
			// KYTY_ASYNC_QUEUE: a chunk of an earlier buffer of the open tick (one tick can have
			// many): waiting for that tick would never return. This buffer goes without zones.
			m_zone_chunk = UINT32_MAX;
			return;
		}
		m_master.Wait(last);
	}
	m_command.m_buffer.resetQueryPool(m_zone_pool, m_zone_chunk * ZoneChunkQueries,
	                                  ZoneChunkQueries);
	m_zone_marks.clear();
	MarkZone(DrainStats::Zone::Unmarked, 0);
}

void CommandScheduler::MarkZone(DrainStats::Zone zone, uint64_t key, uint64_t pixels) {
	if (!m_zone_marks.empty() && m_zone_marks.back().zone == zone &&
	    m_zone_marks.back().key == key &&
	    !(DrainStats::ZoneOrderEnabled() &&
	      DrainStats::g_zone_order_break.load(std::memory_order_relaxed))) {
		return;
	}
	// The chunk's last query closes the buffer; work past a full chunk joins the current zone.
	if (m_zone_marks.size() + 1 >= ZoneChunkQueries) {
		return;
	}
	// Bottom of pipe: the timestamp lands once the work recorded before it has finished.
	m_command.m_buffer.writeTimestamp(
	    vk::PipelineStageFlagBits::eBottomOfPipe, m_zone_pool,
	    m_zone_chunk * ZoneChunkQueries + static_cast<uint32_t>(m_zone_marks.size()));
	DrainStats::NoteBarrier("timestamp gpu-zone", vk::PipelineStageFlagBits::eBottomOfPipe, 0);
	m_zone_marks.push_back({zone, key, pixels});
	if (DrainStats::ZoneOrderEnabled()) {
		DrainStats::g_zone_order_break.store(false, std::memory_order_relaxed);
		m_zone_marks.back().order = DrainStats::g_zone_order.fetch_add(1, std::memory_order_relaxed) + 1;
		m_zone_marks.back().queue = DrainStats::CurrentGuestQueue();
	}
}

void CommandScheduler::CostMapThunk(void* context, vk::CommandBuffer buffer,
                                    DrainStats::Zone zone, uint64_t key, uint64_t pixels) {
	auto* self = static_cast<CommandScheduler*>(context);
	if (self->m_zone_chunk != UINT32_MAX && buffer == self->m_command.m_buffer) {
		self->MarkCostMapZone(zone, key);
	}
	if (self->m_graphics.checkpoints_enabled) {
		CheckpointThunk(context, buffer, zone, key, pixels);
	} else {
		GpuZones::t_detail = {};
	}
	GpuZones::t_translation_xxh3 = 0;
	GpuZones::t_replaced         = false;
}

void CommandScheduler::FlushCostMapThunk() {
	if (auto* self = static_cast<CommandScheduler*>(GpuZones::g_context); self != nullptr) {
		self->FlushCostMapCsv();
	}
}

void CommandScheduler::BeginCostMapZones() {
	if (m_zone_pool == nullptr) {
		vk::QueryPoolCreateInfo info {};
		info.queryType  = vk::QueryType::eTimestamp;
		info.queryCount = ZoneChunkQueries * ZoneChunks;
		RequireVulkanSuccess(m_graphics.device.createQueryPool(&info, nullptr, &m_zone_pool),
		                     "create pipeline cost map query pool");
	}
	m_zone_chunk = m_zone_next_chunk++ % ZoneChunks;
	if (const auto last = m_zone_chunk_ticks[m_zone_chunk]; last != 0 && !IsFree(last)) {
		if (last >= CurrentTick()) {
			m_zone_chunk = UINT32_MAX;
			return;
		}
		m_master.Wait(last);
	}
	m_command.m_buffer.resetQueryPool(m_zone_pool, m_zone_chunk * ZoneChunkQueries,
	                                  ZoneChunkQueries);
	m_cost_marks.clear();
	MarkCostMapZone(DrainStats::Zone::Unmarked, 0);
}

void CommandScheduler::MarkCostMapZone(DrainStats::Zone zone, uint64_t key) {
	const bool     is_draw = zone == DrainStats::Zone::GameDraw ||
	                         zone == DrainStats::Zone::GameDrawPredicated;
	const uint64_t vs_hash = is_draw ? GpuZones::t_detail[1] : 0u;
	const uint64_t tx_hash = GpuZones::t_translation_xxh3;
	const bool     repl    = GpuZones::t_replaced || (key != 0 && m_replaced_hashes.contains(key)) ||
	                         (vs_hash != 0 && m_replaced_hashes.contains(vs_hash));
	if (!m_cost_marks.empty() && m_cost_marks.back().zone == zone &&
	    m_cost_marks.back().ps_or_cs_hash == key && m_cost_marks.back().vs_hash == vs_hash &&
	    m_cost_marks.back().translation_xxh3 == tx_hash) {
		// Coalesce consecutive identical pipeline marks to avoid per-draw timestamp stalls,
		// while preserving exact calls/frame.
		m_cost_marks.back().calls++;
		m_cost_marks.back().replaced = m_cost_marks.back().replaced || repl;
		return;
	}
	if (m_cost_marks.size() + 1 >= ZoneChunkQueries) {
		return;
	}
	m_command.m_buffer.writeTimestamp2(
	    vk::PipelineStageFlagBits2::eBottomOfPipe, m_zone_pool,
	    m_zone_chunk * ZoneChunkQueries + static_cast<uint32_t>(m_cost_marks.size()));
	m_cost_marks.push_back({zone, key, vs_hash, tx_hash, 1u, repl});
}

void CommandScheduler::EndCostMapZones() {
	if (!m_cost_map || m_zone_chunk == UINT32_MAX) {
		return;
	}
	const auto chunk = m_zone_chunk;
	m_zone_chunk     = UINT32_MAX;
	m_command.m_buffer.writeTimestamp2(
	    vk::PipelineStageFlagBits2::eBottomOfPipe, m_zone_pool,
	    chunk * ZoneChunkQueries + static_cast<uint32_t>(m_cost_marks.size()));
	m_zone_chunk_ticks[chunk] = CurrentTick();
	std::lock_guard lock(m_operation_mutex);
	m_pending_operations.push(
	    {[this, chunk, marks = std::move(m_cost_marks)] { ReadCostMapZones(chunk, marks); },
	     CurrentTick()});
	m_cost_marks = {};
}

void CommandScheduler::ReadCostMapZones(uint32_t chunk, const std::vector<CostMapMark>& marks) {
	if (marks.empty()) return;
	std::vector<uint64_t> values(marks.size() + 1u);
	const auto result = m_graphics.device.getQueryPoolResults(
	    m_zone_pool, chunk * ZoneChunkQueries, static_cast<uint32_t>(values.size()),
	    values.size() * sizeof(uint64_t), values.data(), sizeof(uint64_t),
	    vk::QueryResultFlagBits::e64);
	if (result != vk::Result::eSuccess) return;
	const double    period = m_graphics.GetPhysicalDeviceProperties().limits.timestampPeriod;
	std::lock_guard lock(m_cost_mutex);
	for (size_t i = 0; i < marks.size(); ++i) {
		if (values[i + 1u] < values[i]) return;
		const uint64_t ns =
		    static_cast<uint64_t>(static_cast<double>(values[i + 1u] - values[i]) * period);
		const CostMapKey k {marks[i].zone, marks[i].ps_or_cs_hash, marks[i].vs_hash,
		                    marks[i].translation_xxh3};
		auto& agg = m_cost_table[k];
		agg.total_ns += ns;
		agg.total_calls += marks[i].calls;
		agg.replaced = agg.replaced || marks[i].replaced;
		m_cost_total_ns += ns;
	}
}

void CommandScheduler::FlushCostMapCsv() {
	if (!m_cost_map || m_cost_map_flushed || m_cost_map_path.empty()) return;
	m_cost_map_flushed = true;
	// Drain any pending timestamp readbacks that already finished on the GPU.
	PopPendingOperations();
	std::vector<std::pair<CostMapKey, CostMapAgg>> rows;
	uint64_t                                       total_ns = 0;
	{
		std::lock_guard lock(m_cost_mutex);
		total_ns = m_cost_total_ns;
		rows.assign(m_cost_table.begin(), m_cost_table.end());
	}
	std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
		return a.second.total_ns > b.second.total_ns;
	});
	const uint32_t raw_frames = GpuZones::g_cost_map_frames.load(std::memory_order_acquire);
	const double   measured_frames =
	    std::max(1.0, static_cast<double>(raw_frames) / static_cast<double>(m_cost_map_sample_period));
	const auto stage_str = [](DrainStats::Zone z) -> const char* {
		switch (z) {
			case DrainStats::Zone::GameDraw:           return "draw";
			case DrainStats::Zone::GameDrawPredicated: return "draw_pred";
			case DrainStats::Zone::GameDispatch:       return "dispatch";
			case DrainStats::Zone::GameDispatchAsync:  return "dispatch_async";
			case DrainStats::Zone::MeshArgs:           return "mesh_args";
			case DrainStats::Zone::Tiler:              return "tiler";
			case DrainStats::Zone::DccClear:           return "dcc_clear";
			case DrainStats::Zone::FaultBuffer:        return "fault_buffer";
			case DrainStats::Zone::Blit:               return "blit";
			case DrainStats::Zone::ImageCopy:          return "image_copy";
			case DrainStats::Zone::BufferCopy:         return "buffer_copy";
			default:                                   return "unmarked";
		}
	};
	std::ofstream out(m_cost_map_path, std::ios::trunc);
	if (!out) {
		std::printf("Pipeline cost map: failed to open %s\n", m_cost_map_path.c_str());
		return;
	}
	out << "stage,vs_hash,ps_or_cs_hash,translation_xxh3,calls_per_frame,gpu_ms_per_frame,share_pct,replaced\n";
	char line[256];
	for (const auto& [k, agg]: rows) {
		const double calls_f = static_cast<double>(agg.total_calls) / measured_frames;
		const double ms_f    = (static_cast<double>(agg.total_ns) / 1e6) / measured_frames;
		const double share   = total_ns != 0 ? (100.0 * static_cast<double>(agg.total_ns) / static_cast<double>(total_ns)) : 0.0;
		std::snprintf(line, sizeof(line), "%s,%016" PRIx64 ",%016" PRIx64 ",%016" PRIx64 ",%.3f,%.4f,%.2f,%d\n",
		              stage_str(k.zone), k.vs_hash, k.ps_or_cs_hash, k.translation_xxh3,
		              calls_f, ms_f, share, agg.replaced ? 1 : 0);
		out << line;
	}
	out.flush();
	std::printf("Pipeline cost map: wrote %zu entries over %.1f sampled frames (total %.2f ms/f) to %s\n",
	            rows.size(), measured_frames, (static_cast<double>(total_ns) / 1e6) / measured_frames,
	            m_cost_map_path.c_str());
	std::fflush(stdout);
}

void CommandScheduler::EndZones() {
	if (m_zone_chunk == UINT32_MAX) {
		return;
	}
	const auto chunk = m_zone_chunk;
	m_zone_chunk     = UINT32_MAX;
	m_command.m_buffer.writeTimestamp(
	    vk::PipelineStageFlagBits::eBottomOfPipe, m_zone_pool,
	    chunk * ZoneChunkQueries + static_cast<uint32_t>(m_zone_marks.size()));
	DrainStats::NoteBarrier("timestamp gpu-zone", vk::PipelineStageFlagBits::eBottomOfPipe, 0);
	m_zone_chunk_ticks[chunk] = CurrentTick();
	const auto      frame     = m_command_frame;
	std::lock_guard lock(m_operation_mutex);
	m_pending_operations.push(
	    {[this, chunk, frame, marks = std::move(m_zone_marks)] { ReadZones(chunk, marks, frame); },
	     CurrentTick()});
	m_zone_marks = {};
}

bool CommandScheduler::IsZoneSampledFrame(uint64_t frame) const noexcept {
	return m_zone_sample_period != 0 && frame >= m_zone_sample_period &&
	       (frame % m_zone_sample_period) < m_zone_sample_burst;
}

CommandScheduler::SampledFrameRecord& CommandScheduler::FindOrAddFrameRecord(uint64_t frame) {
	for (auto it = m_frame_samples.rbegin(); it != m_frame_samples.rend(); ++it) {
		if (it->frame == frame) {
			return *it;
		}
		if (it->frame < frame) {
			break;
		}
	}
	auto& rec   = m_frame_samples.emplace_back();
	rec.frame   = frame;
	rec.sampled = IsZoneSampledFrame(frame);
	return rec;
}

void CommandScheduler::RetireSampledFrames(uint64_t current_frame) {
	for (auto& rec: m_frame_samples) {
		if (!rec.sampled || rec.committed) {
			continue;
		}
		const uint64_t burst_start = rec.frame - (rec.frame % m_zone_sample_period);
		const uint64_t burst_end   = burst_start + m_zone_sample_burst - 1;
		if (current_frame <= burst_end + SampleNeighbourRadius) {
			break;
		}
		uint64_t neighbour_sum_ns = 0;
		uint32_t neighbour_count  = 0;
		for (const auto& nb: m_frame_samples) {
			if (nb.sampled || nb.gpu_busy_ns == 0) {
				continue;
			}
			const bool pre = nb.frame < burst_start &&
			                 nb.frame + SampleNeighbourRadius >= burst_start;
			const bool post = nb.frame > burst_end &&
			                  nb.frame <= burst_end + SampleNeighbourRadius;
			if (pre || post) {
				neighbour_sum_ns += nb.gpu_busy_ns;
				neighbour_count++;
			}
		}
		const uint64_t neighbour_avg_ns =
		    neighbour_count != 0 ? neighbour_sum_ns / neighbour_count : 0;
		if (!rec.samples.empty()) {
			DrainStats::RecordSampledZoneFrame(rec.samples.data(), rec.samples.size(),
			                                   rec.gpu_busy_ns, neighbour_avg_ns);
			const double busy_ms = static_cast<double>(rec.gpu_busy_ns) / 1e6;
			const double zone_ms = static_cast<double>(rec.zone_ns) / 1e6;
			const double ratio   = busy_ms > 0.0 ? zone_ms / busy_ms : 0.0;
			if (neighbour_avg_ns != 0) {
				const double nb_ms   = static_cast<double>(neighbour_avg_ns) / 1e6;
				const double diff_ms = busy_ms - nb_ms;
				const double pct     = nb_ms > 0.0 ? 100.0 * diff_ms / nb_ms : 0.0;
				std::printf("gpu-zone-sample: frame=%" PRIu64 " gpu-busy=%.2fms zones=%.2fms "
				            "(ratio=%.2fx) neighbours=%.2fms (n=%u) overhead=%+.2fms (%+.1f%%)\n",
				            rec.frame, busy_ms, zone_ms, ratio, nb_ms, neighbour_count, diff_ms,
				            pct);
			} else {
				std::printf("gpu-zone-sample: frame=%" PRIu64 " gpu-busy=%.2fms zones=%.2fms "
				            "(ratio=%.2fx) neighbours=n/a\n",
				            rec.frame, busy_ms, zone_ms, ratio);
			}
			std::fflush(stdout);
		}
		rec.committed = true;
		rec.samples.clear();
		rec.samples.shrink_to_fit();
	}
	const uint64_t keep = m_zone_sample_burst + SampleNeighbourRadius + 4;
	while (!m_frame_samples.empty() &&
	       (!m_frame_samples.front().sampled || m_frame_samples.front().committed) &&
	       m_frame_samples.front().frame + keep < current_frame) {
		m_frame_samples.pop_front();
	}
}

void CommandScheduler::ReadZones(uint32_t chunk, const std::vector<ZoneMark>& marks,
                                 uint64_t frame) {
	if (marks.empty()) {
		return;
	}
	std::vector<uint64_t> values(marks.size() + 1);
	const auto            result = m_graphics.device.getQueryPoolResults(
        m_zone_pool, chunk * ZoneChunkQueries, static_cast<uint32_t>(values.size()),
        values.size() * sizeof(uint64_t), values.data(), sizeof(uint64_t),
        vk::QueryResultFlagBits::e64);
	if (result != vk::Result::eSuccess) {
		return;
	}
	const double period = m_graphics.GetPhysicalDeviceProperties().limits.timestampPeriod;
	std::vector<DrainStats::ZoneSample> samples;
	samples.reserve(marks.size());
	for (size_t i = 0; i < marks.size(); i++) {
		// A later buffer that reused this chunk before the read leaves values out of order.
		if (values[i + 1] < values[i]) {
			return;
		}
		samples.push_back(
		    {marks[i].zone, marks[i].key, marks[i].pixels,
		     static_cast<uint64_t>(static_cast<double>(values[i + 1] - values[i]) * period)});
	}
	if (DrainStats::ZoneOrderEnabled()) {
		for (size_t i = 0; i < marks.size(); i++) {
			std::printf("zo %" PRIu64 " %" PRIu64 " %u %016" PRIx64 " %u %.1f\n", frame, marks[i].order,
			            static_cast<uint32_t>(marks[i].zone), marks[i].key, marks[i].queue,
			            static_cast<double>(samples[i].ns) / 1000.0);
		}
	}
	if (m_zone_sample_period != 0) {
		auto& rec = FindOrAddFrameRecord(frame);
		for (const auto& sample: samples) {
			rec.zone_ns += sample.ns;
		}
		rec.samples.insert(rec.samples.end(), samples.begin(), samples.end());
	} else {
		DrainStats::RecordZones(samples.data(), samples.size());
		if (DrainStats::FrameLogEnabled()) [[unlikely]] {
			DrainStats::FrameLogZones(frame, samples.data(), samples.size());
		}
	}
	// The buffer's "tl cb" line was printed just before (same tick, queued in that order): its
	// heaviest zones, as zone:key:us.
	if (const auto handover = std::exchange(m_timeline_cb, 0); handover != 0) {
		std::vector<DrainStats::ZoneSample> merged;
		for (const auto& sample: samples) {
			const auto it = std::find_if(merged.begin(), merged.end(), [&](const auto& m) {
				return m.zone == sample.zone && m.key == sample.key;
			});
			if (it == merged.end()) {
				merged.push_back(sample);
			} else {
				it->ns += sample.ns;
			}
		}
		std::sort(merged.begin(), merged.end(),
		          [](const auto& a, const auto& b) { return a.ns > b.ns; });
		std::string line = "tl zones " + std::to_string(handover);
		for (size_t i = 0; i < merged.size() && i < 8; i++) {
			char text[64];
			std::snprintf(text, sizeof(text), " %u:%016" PRIx64 ":%" PRIu64,
			              static_cast<uint32_t>(merged[i].zone), merged[i].key, merged[i].ns / 1000);
			line += text;
		}
		std::printf("%s n=%zu\n", line.c_str(), samples.size());
	}
}

void CommandScheduler::ReadTimestamps(uint32_t slot, uint64_t frame) {
	uint64_t   values[2] {};
	const auto result = m_graphics.device.getQueryPoolResults(
	    m_timestamp_pool, slot * 2, 2, sizeof(values), values, sizeof(uint64_t),
	    vk::QueryResultFlagBits::e64);
	if (result != vk::Result::eSuccess || values[1] < values[0]) {
		return;
	}
	const double period = m_graphics.GetPhysicalDeviceProperties().limits.timestampPeriod;
	const auto   to_ns  = [period](uint64_t ticks) {
        return static_cast<uint64_t>(static_cast<double>(ticks) * period);
	};
	// Busy time is the union of command-buffer intervals; a gap is GPU time with no buffer.
	const auto [start, end] = std::pair {values[0], values[1]};
	{
		const auto gpu_start = static_cast<int64_t>(to_ns(start));
		const auto gpu_end   = static_cast<int64_t>(to_ns(end));
		if (const auto close = m_slot_close_ns[slot]; close != 0) {
			m_gpu_cpu_offset = std::min(m_gpu_cpu_offset, gpu_start - static_cast<int64_t>(close));
		}
		if (m_gpu_cpu_offset != INT64_MAX) {
			DrainStats::TraceGpuRun(static_cast<uint64_t>(gpu_start - m_gpu_cpu_offset),
			                        static_cast<uint64_t>(gpu_end - m_gpu_cpu_offset), m_slot_tick[slot],
			                        m_timeline_cause[slot], static_cast<uint32_t>(m_slot_calls[slot] >> 32u),
			                        static_cast<uint32_t>(m_slot_calls[slot]), m_slot_upload[slot],
			                        m_slot_shaders[slot].data());
		}
	}
	m_timeline_cb           = std::exchange(m_timeline_handover[slot], 0);
	if (m_timeline_cb != 0) {
		std::printf("tl cb %" PRIu64 " %" PRIu64 " %" PRIu64 " %u %u\n", m_timeline_cb, to_ns(start),
		            to_ns(end), m_timeline_cause[slot] & 0xffffu, m_timeline_cause[slot] >> 16u);
	}
	// cloud-21b: charge gap and busy time to the packet that submitted this command buffer (saved at
	// SubmitOpen), not to whichever packet the reading thread happens to run (was DRAW_INDEX_2).
	const auto cause_op     = m_timeline_cause[slot] & 0xffffu;
	const auto cause_reason = static_cast<DrainStats::Reason>(m_timeline_cause[slot] >> 16u);
	if (m_gpu_last_end != 0 && start > m_gpu_last_end) {
		DrainStats::Record(DrainStats::Kind::GpuGap, cause_reason, cause_op,
		                   to_ns(start - m_gpu_last_end));
	}
	const auto     from    = std::max(start, m_gpu_last_end);
	const uint64_t busy_ns = end > from ? to_ns(end - from) : 0;
	if (busy_ns != 0) {
		// (When it ended, so that the "hitch:" line does not charge an earlier frame's work to this one. 0: now.)
		const auto on_cpu = static_cast<int64_t>(to_ns(end)) - (m_gpu_cpu_offset != INT64_MAX ? m_gpu_cpu_offset : 0);
		DrainStats::RecordUntil(DrainStats::Kind::GpuBusy, cause_reason, cause_op, busy_ns,
		                        m_gpu_cpu_offset != INT64_MAX && on_cpu > 0 ? static_cast<uint64_t>(on_cpu) : 0u);
		g_gpu_busy_ns.fetch_add(busy_ns, std::memory_order_relaxed);
	}
	m_gpu_last_end = std::max(m_gpu_last_end, end);
	if (m_zone_sample_period == 0 && DrainStats::FrameLogEnabled()) [[unlikely]] {
		DrainStats::FrameLogGpu(frame, to_ns(start), to_ns(end), busy_ns);
	}
	if (m_zone_sample_period != 0) {
		auto& rec = FindOrAddFrameRecord(frame);
		rec.gpu_busy_ns += busy_ns;
		RetireSampledFrames(frame);
	}
}

// KYTY_LATE_UPLOAD_JOIN=1 (with deferred recording): the submit thread, not the GPU thread, waits
// for a command buffer's helper copies (JoinAsyncUploads(ticket)) right before submitting it. The
// GPU thread spun for them at every submit (~60 a frame in the title).
static bool LateUploadJoinEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_LATE_UPLOAD_JOIN");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	if (!enabled) {
		return false;
	}
	// KYTY_LATE_UPLOAD_JOIN_OFF_FILE=<path>: the GPU thread joins again while that file exists
	// (in-run A/B; either way the copies are done before the buffer is submitted).
	static FileSwitch off(KYTY_GETENV("KYTY_LATE_UPLOAD_JOIN_OFF_FILE"), "late-upload-join");
	return !off.Exists();
}

uint64_t CommandScheduler::Submit(SubmitInfo submit) {
	CloseAsyncBundle(); // A tick ends with a graphics buffer.
	return SubmitOpen(submit, false);
}

// `part` (KYTY_ASYNC_QUEUE): the buffer is submitted but the tick stays open, so the work recorded
// next belongs to the same tick; the tick's last buffer ends it (see SubmitToQueues).
uint64_t CommandScheduler::SubmitOpen(SubmitInfo submit, bool part) {
	EXIT_IF(ForkWorker()); // A guard is missing on the path that got here.
	// Records into the open buffer only while a batch is queued, which needs an open buffer.
	// cloud-21b: never flush graphics-stage upload barriers into a compute-only async slice buffer.
	if (m_pre_submit != nullptr && !m_command_async) {
		m_pre_submit(m_pre_submit_context);
	}
	const bool late_join = m_async_submit && m_stream != nullptr && LateUploadJoinEnabled();
	if (!late_join) {
		if (DrainStats::Enabled()) {
			const auto join_start = std::chrono::steady_clock::now();
			JoinAsyncUploads();
			DrainStats::g_frame_join_ns.fetch_add(
			    static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
			                              std::chrono::steady_clock::now() - join_start)
			                              .count()),
			    std::memory_order_relaxed);
		} else {
			JoinAsyncUploads();
		}
	}
	EXIT_IF(m_command.IsInvalid());
	EXIT_IF(submit.num_wait_semaphores > SubmitInfo::MaxSemaphores ||
	        submit.num_signal_semaphores >= SubmitInfo::MaxSemaphores);

	if (m_timestamp_slot != UINT32_MAX) {
		m_timeline_handover[m_timestamp_slot] =
		    DrainStats::TimelineActive() ? DrainStats::TimelineNow() : 0;
		m_timeline_cause[m_timestamp_slot] =
		    DrainStats::t_pm4_op | (static_cast<uint32_t>(DrainStats::CurrentReason()) << 16u);
		m_slot_close_ns[m_timestamp_slot] = SteadyNs();
		m_slot_tick[m_timestamp_slot]     = CurrentTick();
		m_slot_calls[m_timestamp_slot] =
		    (DrainStats::g_buffer_draws.exchange(0, std::memory_order_relaxed) << 32u) |
		    (DrainStats::g_buffer_dispatches.exchange(0, std::memory_order_relaxed) & 0xffffffffu);
		m_slot_upload[m_timestamp_slot] = DrainStats::g_buffer_upload_bytes.exchange(0, std::memory_order_relaxed);
		for (uint32_t i = 0; i < DrainStats::BufferShaderSlots; i++) {
			m_slot_shaders[m_timestamp_slot][i] = DrainStats::g_buffer_shaders[i].exchange(0, std::memory_order_relaxed);
		}
		WriteEndTimestamp();
	}
	if (m_cost_map) {
		EndCostMapZones();
	} else {
		EndZones();
	}
	EndLabel();
	m_last_submit = std::chrono::steady_clock::now();
	m_command.End();
	EXIT_IF(m_graphics.queue == nullptr);

	SubmitJob job {
	    .buffer       = m_command.m_buffer,
	    .submit       = submit,
	    .debug_op     = m_command.m_debug_op,
	    .debug_submit = m_command.m_debug_submit_id,
	    .debug_arg0   = m_command.m_debug_arg0,
	    .debug_arg1   = m_command.m_debug_arg1,
	    .debug_arg2   = m_command.m_debug_arg2,
	    .debug_arg3   = m_command.m_debug_arg3,
	    .debug_arg4   = m_command.m_debug_arg4,
	    .reason       = static_cast<uint8_t>(DrainStats::CurrentReason()),
	    .pm4_op       = DrainStats::t_pm4_op,
	};
	m_command.m_buffer = nullptr;
	if (m_async_queue) {
		job.part  = part;
		job.async = m_command_async;
		if (m_command_async) {
			m_async_buffer.store(VK_NULL_HANDLE, std::memory_order_relaxed);
			m_command_async = false;
			if (!m_async_counted) {
				CountAsyncSlice();
			}
			m_async_counted = false;
		} else {
			if (m_join_request.exchange(false, std::memory_order_relaxed)) {
				JoinAsync("other-thread");
			}
			// "join" decides everything as "1" does, but the drawing waits whatever was decided.
			job.async_wait = HairQueueMode() == HairQueue::Join ? m_async_recorded : m_gfx_wait_async;
		}
	}
	if (m_async_dry && m_join_request.exchange(false, std::memory_order_relaxed)) {
		JoinAsync("other-thread");
	}
	if (part) {
		// Ends no tick: every stage of the tick is still recording into it.
		EXIT_IF(!m_async_queue || !m_async_submit || m_stream == nullptr);
		job.tick = CurrentTick();
		m_stream->Route(VK_NULL_HANDLE);
		const uint64_t ticket = late_join ? AsyncUploadTicket() : 0;
		m_stream->Push([this, job, ticket]() mutable {
			if (ticket != 0) {
				JoinAsyncUploads(ticket);
			}
			QueueSubmit(job);
		});
		m_stream->Wake();
		return job.tick;
	}
	if (!m_async_submit) {
		QueueSubmit(job);
		return job.tick;
	}
	if (m_stream != nullptr) {
		// The submit thread records the stream's commands and submits in order.
		job.tick = m_master.NextTick();
		if (!m_async_queue) {
			// With it the join queue signals the tick (SubmitToQueues).
			job.submit.AddSignal(m_master.Handle(), job.tick);
		}
		m_stream->Route(VK_NULL_HANDLE);
		const uint64_t ticket = late_join ? AsyncUploadTicket() : 0;
		m_stream->Push([this, job, ticket]() mutable {
			if (ticket != 0) {
				JoinAsyncUploads(ticket);
			}
			QueueSubmit(job);
		});
		m_stream->Wake();
		return job.tick;
	}
	{
		// Ticks are allocated in queue order, so the timeline is signaled in order.
		std::lock_guard lock(m_submit_mutex);
		job.tick = m_master.NextTick();
		job.submit.AddSignal(m_master.Handle(), job.tick);
		m_submit_jobs.push_back(job);
	}
	m_submit_available.notify_one();
	return job.tick;
}

// One vkQueueSubmit of `buffer` (none if null) with the semaphores of `submit`.
static vk::Result SubmitBatch(vk::Queue queue, const SubmitInfo& submit,
                              const vk::CommandBuffer* buffer) {
	vk::TimelineSemaphoreSubmitInfo timeline_info {};
	timeline_info.waitSemaphoreValueCount   = submit.num_wait_semaphores;
	timeline_info.pWaitSemaphoreValues      = submit.wait_ticks.data();
	timeline_info.signalSemaphoreValueCount = submit.num_signal_semaphores;
	timeline_info.pSignalSemaphoreValues    = submit.signal_ticks.data();

	vk::SubmitInfo submit_info {};
	submit_info.pNext                = &timeline_info;
	submit_info.waitSemaphoreCount   = submit.num_wait_semaphores;
	submit_info.pWaitSemaphores      = submit.wait_semaphores.data();
	submit_info.pWaitDstStageMask    = submit.wait_stages.data();
	submit_info.commandBufferCount   = buffer != nullptr ? 1 : 0;
	submit_info.pCommandBuffers      = buffer;
	submit_info.signalSemaphoreCount = submit.num_signal_semaphores;
	submit_info.pSignalSemaphores    = submit.signal_semaphores.data();

	DrainStats::TraceQueue("submit", reinterpret_cast<uint64_t>(static_cast<VkQueue>(queue)),
	                       uint64_t {submit.num_wait_semaphores} << 8u | (buffer != nullptr ? 1u : 0u));
	const auto submitted = queue.submit(1, &submit_info, nullptr);
	DrainStats::TraceQueue("submitted", reinterpret_cast<uint64_t>(static_cast<VkQueue>(queue)));
	return submitted;
}

void CommandScheduler::QueueSubmit(SubmitJob& job) {
	auto&      graphics     = m_graphics;
	const auto reason       = static_cast<DrainStats::Reason>(job.reason);
	const bool stats        = DrainStats::Enabled();
	const auto submit_start = stats ? std::chrono::steady_clock::now()
	                                : std::chrono::steady_clock::time_point {};
	const auto elapsed_ns   = [&submit_start] {
		return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
		                                 std::chrono::steady_clock::now() - submit_start)
		                                 .count());
	};
	vk::Result result;
	if (!m_async_submit) {
		// After what the GPU thread's command stream still holds, and outside the queue lock.
		DrainGpuThreadCommands();
	}
	{
		Common::LockGuard lock(m_queue_mutex != nullptr ? *m_queue_mutex : graphics.queue_mutex);
		if (stats) {
			DrainStats::Record(DrainStats::Kind::QueueLockWait, reason, job.pm4_op, elapsed_ns());
		}
		if (!m_async_submit) {
			job.tick = m_master.NextTick();
			job.submit.AddSignal(m_master.Handle(), job.tick);
		}
		if (m_async_queue) {
			SubmitToQueues(job, result);
		} else {
			result = SubmitBatch(m_queue ? m_queue : graphics.queue, job.submit, &job.buffer);
		}
	}
	if (stats) {
		DrainStats::Record(DrainStats::Kind::Submit, reason, job.pm4_op, elapsed_ns());
	}
	Common::DebugCounters::Add(Common::DebugCounters::Counter::QueueSubmits);
	g_tick_submitted_ns[job.tick & 1023u].store(SteadyNs(), std::memory_order_relaxed);

	if (result != vk::Result::eSuccess) {
		ReportVulkanFatal("vkQueueSubmit", result, job.tick, job.debug_op, job.debug_submit,
		                  job.debug_arg0, job.debug_arg1, job.debug_arg2, job.debug_arg3,
		                  job.debug_arg4);
		m_master.ReportFault(result);
	}
	EXIT_NOT_IMPLEMENTED(result != vk::Result::eSuccess);
	if (m_async_submit && !job.part) {
		LastWork::Submitted(job.tick);
	}
}

void CommandScheduler::EnableAsyncSubmit() {
	// Switching needs no other submitter running; the owner enables it during construction.
	EXIT_IF(m_async_submit);
	m_async_submit  = true;
	// What the card was given last, for the report of a lost device. (Only the render scheduler submits
	// asynchronously; the presenter's ticks are others.)
	LastWork::Start(m_master.CurrentTickCell(), m_master.BelievedGpuTickCell(), &m_master.RefusedGpuTickCell());
	InstallCommandHooks();
	if (CommandRecordingDeferred()) {
		m_stream = std::make_unique<CommandStream>();
	}
	// Only the render scheduler submits asynchronously, so it alone owns the zone marker.
	static const uint64_t zone_sample_period = [] {
		const char* text = KYTY_GETENV("KYTY_GPU_ZONES_SAMPLE");
		return text != nullptr ? std::strtoull(text, nullptr, 10) : uint64_t {0};
	}();
	static const uint64_t zone_sample_burst = [] {
		const char* text  = KYTY_GETENV("KYTY_GPU_ZONES_SAMPLE_BURST");
		const auto  value = text != nullptr ? std::strtoull(text, nullptr, 10) : uint64_t {1};
		return value > 0 ? value : uint64_t {1};
	}();
	if (const char* cost_csv = KYTY_GETENV("KYTY_PIPELINE_COST_MAP");
	    cost_csv != nullptr && cost_csv[0] != '\0' && GpuZones::g_marker == nullptr) {
		m_cost_map      = true;
		m_cost_map_path = cost_csv;
		if (const char* sp = KYTY_GETENV("KYTY_PIPELINE_COST_MAP_SAMPLE"); sp != nullptr) {
			const auto v = std::strtoul(sp, nullptr, 10);
			if (v > 1u) m_cost_map_sample_period = static_cast<uint32_t>(v);
		}
		if (const char* rdir = KYTY_GETENV("KYTY_SHADER_REPLACE"); rdir != nullptr && rdir[0] != '\0') {
			std::error_code ec;
			for (const auto& entry: std::filesystem::directory_iterator(rdir, ec)) {
				const auto name = entry.path().filename().string();
				if (name.size() >= 17 && name[16] == '_' && name.ends_with(".spv")) {
					m_replaced_hashes.insert(std::strtoull(name.substr(0, 16).c_str(), nullptr, 16));
				}
			}
		}
		GpuZones::g_context        = this;
		GpuZones::g_marker         = &CostMapThunk;
		GpuZones::g_cost_map_flush = &FlushCostMapThunk;
		std::printf("Pipeline cost map: KYTY_PIPELINE_COST_MAP=%s (vkCmdWriteTimestamp2, "
		            "sample=1/%u, known_replacements=%zu)\n",
		            m_cost_map_path.c_str(), m_cost_map_sample_period, m_replaced_hashes.size());
		std::fflush(stdout);
	} else if (const char* zones = KYTY_GETENV("KYTY_GPU_ZONES");
	           ((zones != nullptr && zones[0] == '1') || zone_sample_period != 0) &&
	           GpuZones::g_marker == nullptr) {
		m_zones             = true;
		GpuZones::g_context = this;
		GpuZones::g_marker  = &MarkZoneThunk;
		if (zone_sample_period != 0) {
			m_zone_sample_period = zone_sample_period;
			m_zone_sample_burst  = std::min(zone_sample_burst, zone_sample_period);
			std::printf("GPU zones: sampled (1/%" PRIu64 " frames, burst=%" PRIu64 ")\n",
			            m_zone_sample_period, m_zone_sample_burst);
			std::fflush(stdout);
		}
	} else if (const char* labels = KYTY_GETENV("KYTY_NSIGHT_LABELS");
	           labels != nullptr && labels[0] == '1' && GpuZones::g_marker == nullptr &&
	           VULKAN_HPP_DEFAULT_DISPATCHER.vkCmdBeginDebugUtilsLabelEXT != nullptr) {
		GpuZones::g_context = this;
		GpuZones::g_marker  = &LabelThunk;
		DrainStats::g_barrier_label = &BarrierLabelThunk;
		std::printf("Nsight labels: on (one debug label per shader change, one per barrier)\n");
	} else if (m_graphics.checkpoints_enabled && GpuZones::g_marker == nullptr) {
		GpuZones::g_context = this;
		GpuZones::g_marker  = &CheckpointThunk;
		std::printf("GPU checkpoints: on (each draw, dispatch and copy)\n");
	} else if (KYTY_GETENV("KYTY_DEBUG_OP_RING") != nullptr && GpuZones::g_marker == nullptr) {
		GpuZones::g_context = this;
		GpuZones::g_marker  = &OpRingThunk;
		GpuZones::g_op_ring = true;
		if (m_graphics.op_markers_enabled) {
			vk::BufferCreateInfo buffer_info {};
			buffer_info.size  = 16;
			buffer_info.usage = vk::BufferUsageFlagBits::eTransferDst;
			VmaAllocationCreateInfo allocate {};
			allocate.usage         = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
			allocate.flags         = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
			allocate.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
			const VkBufferCreateInfo raw_info = buffer_info;
			VkBuffer                 raw      = nullptr;
			VmaAllocation            memory   = nullptr; // kept until the process ends (debug only)
			VmaAllocationInfo        mapped {};
			RequireVulkanSuccess(static_cast<vk::Result>(vmaCreateBuffer(m_graphics.allocator, &raw_info, &allocate,
			                                                             &raw, &memory, &mapped)),
			                     "create op marker buffer");
			std::memset(mapped.pMappedData, 0, 16);
			GpuZones::g_op_markers       = static_cast<const volatile uint32_t*>(mapped.pMappedData);
			GpuZones::g_op_marker_buffer = raw;
			std::printf("GPU op markers: on\n");
		}
		std::printf("GPU op ring: on (host-side record of each draw, dispatch and copy)\n");
	}
	m_submit_thread = std::jthread([this](std::stop_token stop) { SubmitThread(stop); });
}

void CommandScheduler::SubmitThread(std::stop_token stop) {
	KYTY_PROFILER_THREAD("GpuQueueSubmit");
	StartThreadSampler("submit");
	ReserveCoreForCurrentThread(KYTY_GETENV("KYTY_SUBMIT_CORE"), "submit");
	if (m_stream != nullptr) {
		m_stream->Consume(stop);
		return;
	}
	for (;;) {
		SubmitJob job;
		{
			std::unique_lock lock(m_submit_mutex);
			// A stop request still drains the queued jobs: their ticks may already be waited on.
			if (!m_submit_available.wait(lock, stop, [this] { return !m_submit_jobs.empty(); })) {
				return;
			}
			job = m_submit_jobs.front();
			m_submit_jobs.pop_front();
		}
		QueueSubmit(job);
	}
}

void CommandScheduler::StopSubmitThread() {
	if (m_submit_thread.joinable()) {
		m_submit_thread.request_stop();
		m_submit_thread.join();
	}
	std::lock_guard lock(m_submit_mutex);
	EXIT_IF(!m_submit_jobs.empty());
}

// KYTY_ASYNC_QUEUE=1: dispatches selected by RenderExecutor::DispatchDirect (renderCompute.cpp) run
// on graphics.async_queue, so a small dispatch (UFC 6's cloth solver: one workgroup) overlaps the
// graphics work recorded after it instead of leaving the GPU mostly idle in line with it.
// - Recording: one open buffer at a time. Around such a dispatch the open graphics buffer is
//   submitted as a part (the tick stays open), the dispatch records into a buffer from the async
//   pool, which is submitted as a part too, and graphics recording goes on in a new buffer.
// - Order (SubmitToQueues): each queue has its own timeline. An async buffer waits for every
//   graphics buffer submitted before it, so it sees all earlier work as before. Graphics buffers
//   do not wait for it until a join: from then on each waits for every async buffer submitted
//   before the join. A tick's last buffer is followed by an empty submit on graphics.join_queue
//   that waits for both timelines and signals the tick, so "tick done" still means everything
//   recorded up to it is done, on both queues: every CPU wait, deferred operation, readback and
//   resource reuse keyed by ticks stays correct without change.
// - Joins (JoinAsync): graphics work that touches a buffer range an outstanding async dispatch
//   writes (or writes one it reads): descriptor bindings (CommitBindings) and every copy, fill,
//   vertex, index and indirect-argument buffer the command hooks see (ObserveThunk); any command
//   the hooks cannot decode; programs reading memory by address (DMA, bindless); and every guest
//   WAIT_REG_MEM (the guest's own cross-queue synchronization, kept as a backstop).
// - KYTY_HAIR_QUEUE: the guest itself runs that work beside the drawing, so only a WAIT_REG_MEM for
//   a label its ring wrote afterwards joins (JoinAsyncForLabel), and programs of the graphics ring
//   that read by address do not: the guest keeps them apart. The bindings and commands above still
//   join, and so does a layout change or a write of an image the async dispatch samples.
void CommandScheduler::EnableAsyncQueue() {
	const bool dry = HairQueueMode() == HairQueue::Dry;
	if (m_graphics.async_queue == nullptr && !dry) {
		return;
	}
	// The observer lives in the recording hooks, and parts go through the command stream.
	if (!m_async_submit || m_stream == nullptr || !CommandRecordingDeferred()) {
		std::printf("async queue: off (needs async submit and deferred recording)\n");
		return;
	}
	EXIT_IF(CurrentTick() != 1 || g_async_observer != nullptr);
	if (dry) {
		g_async_scheduler = this;
		g_async_observer  = &ObserveThunk;
		m_async_dry       = true;
		std::printf("hair queue: dry run, everything stays on one queue\n");
		return;
	}
	for (auto* semaphore: {&m_gfx_semaphore, &m_async_semaphore}) {
		vk::SemaphoreTypeCreateInfo type_info {};
		type_info.semaphoreType = vk::SemaphoreType::eTimeline;
		vk::SemaphoreCreateInfo create_info {};
		create_info.pNext = &type_info;
		RequireVulkanSuccess(m_graphics.device.createSemaphore(&create_info, nullptr, semaphore),
		                     "create async queue timeline");
	}
	m_async_pool = std::make_unique<CommandPool>(m_graphics, m_master, m_graphics.async_family);
	g_async_scheduler = this;
	g_async_observer  = &ObserveThunk;
	m_async_queue    = true;
	std::printf("async queue: on (family %u)%s\n", m_graphics.async_family,
	            HairQueueMode() == HairQueue::On     ? ", hair queue"
	            : HairQueueMode() == HairQueue::Join ? ", hair queue, the drawing always waits"
	                                                 : "");
}

bool CommandScheduler::AsyncQueueEnabled() const noexcept {
	if (!m_async_queue && !m_async_dry) {
		return false;
	}
	// KYTY_ASYNC_QUEUE_OFF_FILE: in-run A/B (cloud-21b).
	static FileSwitch off(KYTY_GETENV("KYTY_ASYNC_QUEUE_OFF_FILE"), "async-queue");
	static const bool ab = AbSelected("asyncqueue");
	return !off.Exists() && !(ab && AbFeatureOff());
}

void CommandScheduler::BeginAsyncSlice() {
	EXIT_IF(!(m_async_queue || m_async_dry) || m_async_slice || (m_command_async && !m_async_held));
	m_async_thread = std::this_thread::get_id();
	if (m_async_dry) {
		m_async_slice = true;
		return;
	}
	if (m_async_held) {
		// The slice before it, in the same buffer: what separate submissions get from their
		// semaphores is one full barrier here (compute and indirect arguments, all this queue runs).
		m_async_held           = false;
		m_command.m_async_held = false;
		m_async_slice          = true;
		vk::MemoryBarrier barrier {};
		barrier.srcAccessMask = vk::AccessFlagBits::eMemoryWrite;
		barrier.dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
		m_command.m_buffer.pipelineBarrier(
		    vk::PipelineStageFlagBits::eComputeShader,
		    vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eDrawIndirect, {}, 1,
		    &barrier, 0, nullptr, 0, nullptr);
		return;
	}
	SubmitOpen({}, true);
	m_async_slice = true;
	BeginCommand();
}

void CommandScheduler::CloseAsyncBundle() {
	if (!m_async_held) {
		return;
	}
	m_async_held           = false;
	m_command.m_async_held = false;
	SubmitOpen({}, true);
	BeginCommand();
}

void CommandScheduler::AsyncSpans::Add(VkBuffer buffer, uint64_t begin, uint64_t end) {
	if (begin >= end) {
		return;
	}
	// Without overlaps the ends are sorted too: the first span that reaches `begin`.
	const auto first = std::ranges::lower_bound(spans, std::pair {buffer, begin}, {},
	                                            [](const Span& span) { return std::pair {span.buffer, span.end}; });
	auto       last  = first;
	for (; last != spans.end() && last->buffer == buffer && last->begin <= end; ++last) {
		begin = std::min(begin, last->begin);
		end   = std::max(end, last->end);
	}
	if (first == last) {
		spans.insert(first, {buffer, begin, end});
		return;
	}
	*first = {buffer, begin, end};
	spans.erase(first + 1, last);
}

bool CommandScheduler::AsyncSpans::Hits(VkBuffer buffer, uint64_t begin, uint64_t end) const noexcept {
	// The first span that ends behind `begin` is the only candidate.
	const auto found = std::ranges::upper_bound(spans, std::pair {buffer, begin}, {},
	                                            [](const Span& span) { return std::pair {span.buffer, span.end}; });
	return found != spans.end() && found->buffer == buffer && found->begin < end;
}

void CommandScheduler::CountAsyncSlice() {
	if (!m_async_counted) {
		m_async_recorded++;
		m_async_parts++;
		m_async_counted = !m_async_dry;
	}
	m_async_slices++;
	m_async_any.store(true, std::memory_order_relaxed);
	for (const auto& range: m_async_open_ranges) {
		(range.written ? m_async_written : m_async_read).Add(range.buffer, range.begin, range.end);
	}
	m_async_open_ranges.clear();
	for (const auto image: m_async_open_images) {
		if (std::ranges::find(m_async_images, image) == m_async_images.end()) {
			m_async_images.push_back(image);
		}
	}
	m_async_open_images.clear();
	// ponytail: an insert moves what lies behind it; past this many the graphics queue simply waits.
	if (m_async_written.spans.size() + m_async_read.spans.size() > 1024) {
		JoinAsync("range-cap");
	}
	// A join while the bundle was open already covers this buffer: nothing to check against.
	if (m_async_recorded == m_gfx_wait_async) {
		m_async_written.spans.clear();
		m_async_read.spans.clear();
		m_async_images.clear();
		m_async_any.store(false, std::memory_order_relaxed);
	}
}

void CommandScheduler::EndAsyncSlice() {
	EXIT_IF(!m_async_slice);
	m_async_slice = false;
	if (m_async_dry) {
		CountAsyncSlice();
		// As after a new buffer: what the next draws use is bound, and so checked, again.
		m_command.InvalidateGraphicsState();
	} else {
		static const bool bundle = [] {
			const char* text = KYTY_GETENV("KYTY_HAIR_BUNDLE");
			return HairQueueMode() != HairQueue::Off && (text == nullptr || text[0] != '0');
		}();
		// Not if something inside the slice submitted: then the open buffer is another one.
		if (bundle && m_command_async) {
			CountAsyncSlice();
			m_async_held           = true;
			m_command.m_async_held = true;
		} else {
			SubmitOpen({}, true);
			BeginCommand();
		}
	}
	// Before any label of the ring: what the guest submits after seeing one carries this count.
	s_async_stamp.store(m_async_recorded, std::memory_order_release);
	PrintAsyncStats();
}

void CommandScheduler::AsyncBindBuffer(VkBuffer buffer, uint64_t offset, uint64_t size,
                                       bool written) {
	EXIT_IF(!RecordingAsync() && !(m_async_dry && m_async_slice));
	if (buffer != VK_NULL_HANDLE) {
		const uint64_t end = size == VK_WHOLE_SIZE ? UINT64_MAX : offset + size;
		m_async_open_ranges.push_back({buffer, offset, end, written});
	}
}

bool CommandScheduler::AsyncOverlaps(VkBuffer buffer, uint64_t offset, uint64_t size,
                                     bool write) const noexcept {
	if (!AsyncOutstanding() || buffer == VK_NULL_HANDLE) {
		return false;
	}
	const uint64_t end = size == VK_WHOLE_SIZE ? UINT64_MAX : offset + size;
	return m_async_written.Hits(buffer, offset, end) || (write && m_async_read.Hits(buffer, offset, end));
}

void CommandScheduler::AsyncCheck(VkBuffer buffer, uint64_t offset, uint64_t size, bool write,
                                  const char* reason) {
	if (AsyncOverlaps(buffer, offset, size, write)) {
		if (DrainStats::ZoneOrderEnabled()) [[unlikely]] {
			const uint64_t end = size == VK_WHOLE_SIZE ? UINT64_MAX : offset + size;
			for (const auto* list: {&m_async_written, &m_async_read}) {
				for (const auto& span: list->spans) {
					if (span.buffer == buffer && span.begin < end && offset < span.end) {
						std::printf("hair-range %s %s 0x%" PRIx64 "+0x%" PRIx64 " slices %s 0x%" PRIx64 "+0x%" PRIx64 "\n",
						            reason, write ? "writes" : "reads", offset, size,
						            list == &m_async_written ? "wrote" : "read", span.begin, span.end - span.begin);
					}
				}
			}
		}
		JoinAsync(reason);
	}
}

void CommandScheduler::AsyncCheckImage(VkImage image, bool changes) {
	if (RecordingAsync() && changes) [[unlikely]] {
		// The dispatch's images got their layout before the slice (PrepareAsyncImages).
		EXIT("async queue: an image changes inside an async buffer\n");
	}
	if (changes && AsyncOutstanding() && std::ranges::find(m_async_images, image) != m_async_images.end()) {
		JoinAsync("image");
	}
}

void CommandScheduler::NoteGuestLabel(uint64_t address, uint64_t size, uint64_t value) {
	auto* self = g_async_scheduler;
	if (self == nullptr || HairQueueMode() == HairQueue::Off) [[likely]] {
		return;
	}
	if (self->m_async_thread != std::thread::id {} && self->m_async_thread != std::this_thread::get_id()) {
		self->m_join_request.store(true, std::memory_order_relaxed);
		return;
	}
	if (DrainStats::t_async_compute) {
		self->m_ring_signalled = self->m_async_recorded;
	}
	if (size == 0) { // An interrupt.
		return;
	}
	auto& labels = self->m_guest_labels;
	// Entries that reach into the written bytes are gone; no label is longer than 8.
	labels.erase(labels.lower_bound(address < 7 ? 0 : address - 7), labels.lower_bound(address + size));
	// ponytail: past this many the labels are forgotten; a wait for one then joins.
	if (labels.size() > 4096) {
		labels.clear();
	}
	labels[address] = {size, value, DrainStats::t_async_compute ? self->m_async_recorded : 0};
}

void CommandScheduler::JoinAsyncHandedOver(uint64_t stamp) {
	if (AsyncOutstanding() && std::min(stamp, m_ring_signalled) > m_gfx_wait_async) {
		JoinAsync("handed-over");
	}
}

void CommandScheduler::JoinAsyncForLabel(uint64_t address, uint64_t size, uint64_t value,
                                         bool satisfied) {
	if (!satisfied) {
		// Only the write still to come counts: the CP notes its own, the CPU's stays unknown.
		if (m_async_thread == std::thread::id {} || m_async_thread == std::this_thread::get_id()) {
			m_guest_labels.erase(address);
		}
		return;
	}
	if (!AsyncOutstanding()) {
		return;
	}
	// KYTY_HAIR_JOIN_SATISFIED=1: every satisfied wait joins. Closes the known gap (the guest CPU rewrites a
	// label with the value the CP last wrote, so the wait looks like the CP's) at the price of most of
	// the overlap. For a live check if hair flickers only with KYTY_HAIR_QUEUE=1.
	static const bool join_satisfied = KYTY_GETENV("KYTY_HAIR_JOIN_SATISFIED") != nullptr;
	if (join_satisfied) [[unlikely]] {
		JoinAsync("label-satisfied");
		return;
	}
	const auto     found = m_guest_labels.find(address);
	const uint64_t mask  = size >= 8 ? UINT64_MAX : (uint64_t {1} << (size * 8u)) - 1u;
	if (DrainStats::ZoneOrderEnabled()) [[unlikely]] {
		std::printf("hair-label wait 0x%" PRIx64 "+%" PRIu64 " value=0x%" PRIx64 " noted=%d size=%" PRIu64 " value=0x%" PRIx64
		            " before=%" PRIu64 " joined=%" PRIu64 "\n", address, size, value, found != m_guest_labels.end() ? 1 : 0,
		            found != m_guest_labels.end() ? found->second.size : 0,
		            found != m_guest_labels.end() ? found->second.value : 0,
		            found != m_guest_labels.end() ? found->second.async_before : 0, m_gfx_wait_async);
	}
	if (std::this_thread::get_id() != m_async_thread || found == m_guest_labels.end() ||
	    found->second.size < size || (found->second.value & mask) != (value & mask)) {
		JoinAsync("label-unknown");
	} else if (found->second.async_before > m_gfx_wait_async) {
		JoinAsync("label");
	}
}

void CommandScheduler::JoinAsync(const char* reason) {
	// An async buffer follows the earlier ones on its own queue anyway.
	if (!AsyncOutstanding()) {
		return;
	}
	if (DrainStats::ZoneOrderEnabled()) [[unlikely]] {
		// With the zones' order: how much drawing ran beside the async work before this wait.
		std::printf("hair-join %s slices=%" PRIu64 " ring=%d shader=%016" PRIx64 " @%" PRIu64 "\n", reason,
		            m_async_recorded - m_gfx_wait_async, DrainStats::t_async_compute ? 1 : 0,
		            DrainStats::t_binding_shader, DrainStats::g_zone_order.load(std::memory_order_relaxed));
	}
	m_gfx_wait_async = m_async_recorded;
	m_async_images.clear();
	m_async_written.spans.clear();
	m_async_read.spans.clear();
	m_async_any.store(false, std::memory_order_relaxed);
	auto it = std::find_if(m_async_joins.begin(), m_async_joins.end(),
	                       [&](const auto& entry) { return std::strcmp(entry.first, reason) == 0; });
	if (it == m_async_joins.end()) {
		m_async_joins.emplace_back(reason, 1);
	} else {
		it->second++;
	}
}

void CommandScheduler::NoteAsyncRefusal(const char* reason, uint64_t shader) {
	auto it = std::find_if(m_async_refusals.begin(), m_async_refusals.end(), [&](const auto& entry) {
		return entry.first.second == shader && std::strcmp(entry.first.first, reason) == 0;
	});
	if (it == m_async_refusals.end()) {
		m_async_refusals.push_back({{reason, shader}, 1});
	} else {
		it->second++;
	}
	PrintAsyncStats();
}

// Every 5 s (recording thread): async buffers, refusals by reason and shader, joins by reason,
// commands in an async buffer that should not be there.
void CommandScheduler::PrintAsyncStats() {
	const auto now = std::chrono::steady_clock::now();
	if (now - m_async_print < std::chrono::seconds(5)) {
		return;
	}
	m_async_print = now;
	std::string line = "async-queue: parts=" + std::to_string(m_async_parts) + " slices=" + std::to_string(m_async_slices) + " joins";
	for (const auto& [reason, count]: m_async_joins) {
		line += " " + std::string(reason) + "=" + std::to_string(count);
	}
	line += " refused";
	for (const auto& [key, count]: m_async_refusals) {
		char text[96];
		std::snprintf(text, sizeof(text), " %s:%08x=%" PRIu64, key.first,
		              static_cast<uint32_t>(key.second >> 32u), count);
		line += text;
	}
	line += " unexpected=" + std::to_string(m_async_unexpected.load(std::memory_order_relaxed));
	std::printf("%s\n", line.c_str());
	std::fflush(stdout);
	m_async_parts  = 0;
	m_async_slices = 0;
	m_async_joins.clear();
	m_async_refusals.clear();
}

void CommandScheduler::ObserveThunk(VkCommandBuffer buffer, AsyncUse use, VkBuffer target,
                                    VkDeviceSize offset, VkDeviceSize size) {
	auto* self = g_async_scheduler;
	if (self == nullptr) {
		return;
	}
	if (buffer == self->m_async_buffer.load(std::memory_order_relaxed)) {
		// Only the dispatch's own bindings are expected here (the async queue would run anything
		// else unordered with the graphics queue). Counted and kept: the buffer is of the async
		// family, so it cannot move to the graphics queue.
		// Read: indirect arguments. Image: a sampled image's descriptor; an image that changes ends the run in AsyncCheckImage.
		if (use != AsyncUse::Bind && use != AsyncUse::Image && use != AsyncUse::Read &&
		    self->m_async_unexpected.fetch_add(1, std::memory_order_relaxed) < 8) {
			std::printf("async-queue: unexpected command (use %d) in an async buffer\n",
			            static_cast<int>(use));
			std::fflush(stdout);
		}
		return;
	}
	if (use == AsyncUse::Image || !self->m_async_any.load(std::memory_order_relaxed)) {
		return;
	}
	if (std::this_thread::get_id() != self->m_async_thread) {
		// Another thread recording into the graphics buffer: the next graphics submit joins.
		self->m_join_request.store(true, std::memory_order_relaxed);
		return;
	}
	switch (use) {
		case AsyncUse::Read: self->AsyncCheck(target, offset, size, false, "command-read"); break;
		case AsyncUse::Write: self->AsyncCheck(target, offset, size, true, "command-write"); break;
		case AsyncUse::Bind: self->AsyncCheck(target, offset, size, true, "helper-binding"); break;
		default:
			if (DrainStats::ZoneOrderEnabled()) [[unlikely]] {
				std::printf("hair-other %s\n", t_async_command);
			}
			self->JoinAsync("other-command");
			break;
	}
}

// Submit thread, under graphics.queue_mutex (see EnableAsyncQueue).
void CommandScheduler::SubmitToQueues(SubmitJob& job, vk::Result& result) {
	auto submit = job.submit;
	if (job.async) {
		submit.AddWait(m_gfx_semaphore, m_gfx_value);
		// And for the async work before it: one queue starts its submissions in order but does not
		// finish one before the next, and no barrier orders two slices.
		if (m_async_value != 0) {
			submit.AddWait(m_async_semaphore, m_async_value);
		}
		submit.AddSignal(m_async_semaphore, ++m_async_value);
	} else {
		if (job.async_wait != 0) {
			submit.AddWait(m_async_semaphore, job.async_wait);
		}
		submit.AddSignal(m_gfx_semaphore, ++m_gfx_value);
	}
	// KYTY_HAIR_QUEUE: a tick whose last buffer already follows all async work needs no join; it
	// signals the tick itself, after the last tick the join queue signals (a timeline only grows).
	// "join" always follows; every other tick takes the join queue there, to prove that path too.
	const bool ends_tick = !job.async && !job.part && HairQueueMode() != HairQueue::Off &&
	                       job.async_wait >= m_async_value &&
	                       !(HairQueueMode() == HairQueue::Join && (job.tick & 1u) != 0);
	if (ends_tick) {
		if (m_join_tick != 0) {
			submit.AddWait(m_master.Handle(), m_join_tick);
			m_join_tick = 0;
		}
		submit.AddSignal(m_master.Handle(), job.tick);
	}
	result = SubmitBatch(job.async ? m_graphics.async_queue : m_graphics.queue, submit, &job.buffer);
	if (result != vk::Result::eSuccess || job.part || ends_tick) {
		return;
	}
	m_join_tick = job.tick;
	SubmitInfo join;
	join.AddWait(m_gfx_semaphore, m_gfx_value);
	join.AddWait(m_async_semaphore, m_async_value);
	join.AddSignal(m_master.Handle(), job.tick);
	result = SubmitBatch(m_graphics.join_queue, join, nullptr);
}

void CommandScheduler::BeginNext() {
	CheckActive();
	BeginCommand();
}

} // namespace Libs::Graphics
