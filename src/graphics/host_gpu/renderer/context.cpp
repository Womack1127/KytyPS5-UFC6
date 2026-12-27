// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/forkJoin.h"
#include "common/assert.h"
#include "common/common.h"
#include "common/profiler.h"
#include "common/threads.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/portability.h"
#include "graphics/host_gpu/renderer/passCensus.h"
#include "graphics/host_gpu/renderer/colorRenderTarget.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/depthRenderTarget.h"
#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/renderer/image/imageView.h"
#include "graphics/host_gpu/renderer/pipeline/shaderResourceBarrier.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <utility>
#include <vector>

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
extern "C" char __ImageBase;
extern "C" __declspec(dllimport) unsigned short __stdcall RtlCaptureStackBackTrace(unsigned long, unsigned long,
                                                                                    void**, unsigned long*);
#endif

namespace Libs::Graphics {

// renderCompute.cpp, KYTY_THREADCOUNT_BATCH (cloud-21b): records the deferred chained dispatches.
void FlushDeferredThreadCountDispatches(const CommandBuffer& buffer);

// KYTY_DEBUG_CHAIN_BREAKERS=1: counts the call stacks that end a compute chain with the
// "compute-chain flush" barrier (each such chain also began with a "dispatch write-hazard" one).
// Every 20000 flushes prints the 12 most common as image offsets, 4 frames from Handle() up
// (resolve: llvm-symbolizer --obj=kyty_emulator.exe with 0x140000000 + offset). Nsight 2026-12-05:
// the front end waits for idle 36% of a fight frame, ~157 chains a frame.
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
__declspec(noinline) static void NoteChainBreaker() {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_CHAIN_BREAKERS") != nullptr;
	if (!enabled) [[likely]] {
		return;
	}
	using Key = std::array<uintptr_t, 4>;
	struct Entry {
		Key      key;
		uint64_t count;
	};
	static std::mutex         mutex;
	static std::vector<Entry> entries;
	static uint64_t           total = 0;
	void*                     frames[4] {};
	RtlCaptureStackBackTrace(1, 4, frames, nullptr);
	Key key {};
	for (int i = 0; i < 4; i++) {
		key[i] = frames[i] != nullptr ? reinterpret_cast<uintptr_t>(frames[i]) -
		                                    reinterpret_cast<uintptr_t>(&__ImageBase)
		                              : 0;
	}
	std::lock_guard lock(mutex);
	auto found = std::find_if(entries.begin(), entries.end(), [&](const Entry& e) { return e.key == key; });
	if (found == entries.end()) {
		entries.push_back({key, 1});
	} else {
		found->count++;
	}
	if (++total % 20000 != 0) {
		return;
	}
	auto top = entries;
	std::sort(top.begin(), top.end(), [](const Entry& a, const Entry& b) { return a.count > b.count; });
	std::printf("chain-breakers: %llu flushes, %zu stacks\n", static_cast<unsigned long long>(total),
	            top.size());
	for (size_t i = 0; i < top.size() && i < 12; i++) {
		std::printf("  chain-breaker %6.2f%% 0x%llx 0x%llx 0x%llx 0x%llx\n", 100.0 * top[i].count / total,
		            static_cast<unsigned long long>(top[i].key[0]), static_cast<unsigned long long>(top[i].key[1]),
		            static_cast<unsigned long long>(top[i].key[2]), static_cast<unsigned long long>(top[i].key[3]));
	}
	std::fflush(stdout);
}
#else
static void NoteChainBreaker() {}
#endif

CommandBuffer::CommandBuffer(CommandScheduler& scheduler)
    : m_context(scheduler.Context()), m_graphics(scheduler.Graphics()) {}

bool CommandBuffer::IsInvalid() const {
	return m_buffer == nullptr;
}

void CommandBuffer::LeaveAsyncBundle() const {
	if (m_async_held) [[unlikely]] {
		m_context.GetCommandScheduler().CloseAsyncBundle();
	}
}

vk::CommandBuffer CommandBuffer::Handle() const {
	EXIT_IF(IsInvalid());
	// The fork worker's buffer has nothing pending (CommandScheduler::PrepareForkCommand).
	if (ForkReadOnly()) [[unlikely]] {
		return m_buffer;
	}
	LeaveAsyncBundle();
	FlushDeferredThreadCountDispatches(*this);
	if (m_compute_access_pending) [[unlikely]] {
		m_compute_access_pending = false;
		NoteChainBreaker();
		DrainStats::NoteBarrier("compute-chain flush", vk::PipelineStageFlagBits::eComputeShader,
		                        vk::PipelineStageFlagBits::eAllCommands);
		ShaderAccessBarrier(m_buffer, vk::PipelineStageFlagBits::eComputeShader);
		ResetChainDeps();
	}
	// Whatever is recorded now may write indirect arguments (see IndirectArgsVisible).
	m_indirect_visible = false;
	m_work_unordered   = true;
	return m_buffer;
}

void CommandBuffer::FlushChain() const {
	const bool unordered = m_work_unordered;
	(void)Handle();
	m_work_unordered = unordered;
}

vk::CommandBuffer CommandBuffer::ChainHandle() const {
	EXIT_IF(IsInvalid() || m_rendering);
	LeaveAsyncBundle();
	return m_buffer;
}

vk::CommandBuffer CommandBuffer::HandleForFullBarrier() const {
	EXIT_IF(IsInvalid());
	LeaveAsyncBundle();
	FlushDeferredThreadCountDispatches(*this);
	m_compute_access_pending = false;
	m_indirect_visible       = false;
	ResetChainDeps();
	NoteEarlierWorkOrdered(); // The caller's barrier waits for everything before it.
	// Conservatively force re-binding descriptor buffers + offsets after any full barrier /
	// helper pass synchronization point.
	m_graphics_state.db_bound_cmd = VK_NULL_HANDLE;
	return m_buffer;
}

bool CommandBuffer::ChainDepsEnabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_CHAIN_DEPS");
		return text == nullptr || text[0] != '0';
	}();
	static const bool ab = AbSelected("chaindeps");
	return enabled && Portability::Allow(Portability::Switch::ChainDeps) &&
	       !(ab && AbFeatureOff());
}

bool CommandBuffer::DeferGuestFlush() const {
	// ponytail: linear range scans, capped at 256 ranges; an interval set if chains grow longer.
	constexpr size_t MaxRanges = 256;
	const char*      blocker   = !m_compute_access_pending ? "no-chain"
	                             : !ChainDepsEnabled()     ? "off"
	                             : !m_dep_fenced           ? "not-fenced"
	                             : m_dep_unplaced          ? "unplaced"
	                             : m_dep_before.size() + m_dep_current.size() > MaxRanges ? "ranges"
	                                                                                      : nullptr;
	// KYTY_DEBUG_CHAIN_DEPS_STATS=1: every 5 s, guest CS flushes deferred and why the others were not.
	static const bool stats = KYTY_GETENV("KYTY_DEBUG_CHAIN_DEPS_STATS") != nullptr;
	if (stats) [[unlikely]] {
		static uint64_t counts[6] {};
		static auto     start = std::chrono::steady_clock::now();
		static constexpr const char* Names[6] = {"deferred", "no-chain", "off", "not-fenced", "unplaced", "ranges"};
		size_t index = 0;
		for (size_t i = 1; i < 6 && blocker != nullptr; i++) {
			if (std::strcmp(blocker, Names[i]) == 0) {
				index = i;
			}
		}
		counts[index]++;
		if (std::chrono::steady_clock::now() - start >= std::chrono::seconds(5)) {
			std::printf("chain-flush 5 s:");
			for (size_t i = 0; i < 6; i++) {
				std::printf(" %s=%llu", Names[i], static_cast<unsigned long long>(counts[i]));
				counts[i] = 0;
			}
			std::printf("\n");
			std::fflush(stdout);
			start = std::chrono::steady_clock::now();
		}
	}
	if (blocker != nullptr) {
		return false;
	}
	m_dep_before.insert(m_dep_before.end(), m_dep_current.begin(), m_dep_current.end());
	m_dep_current.clear();
	m_dep_deferred = true;
	return true;
}

bool CommandBuffer::ChainDepsConflict(std::span<const ChainRange> next) const noexcept {
	return std::any_of(next.begin(), next.end(), [&](const ChainRange& n) {
		return std::any_of(m_dep_before.begin(), m_dep_before.end(), [&](const ChainRange& b) {
			return (n.write || b.write) && b.begin < n.end && n.begin < b.end;
		});
	});
}

void CommandBuffer::NoteChainAccesses(std::span<const ChainRange> next, bool unplaced) const {
	if (!m_compute_access_pending) {
		ResetChainDeps(); // A new chain (the previous one's barrier is recorded).
	}
	// Past what DeferGuestFlush accepts the chain is not deferred anyway: stop growing.
	if (m_dep_current.size() + next.size() > 256) {
		m_dep_unplaced = true;
		return;
	}
	m_dep_current.insert(m_dep_current.end(), next.begin(), next.end());
	m_dep_unplaced = m_dep_unplaced || unplaced;
}

void CommandBuffer::Begin() {
	EXIT_IF(m_rendering || m_pending_shader_writes || IsInvalid());
	m_compute_access_pending = false;
	ResetChainDeps();
	FlushChain();
	auto buffer = m_buffer;

	vk::CommandBufferBeginInfo begin_info {};
	begin_info.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;

	auto result = buffer.begin(&begin_info);

	EXIT_NOT_IMPLEMENTED(result != vk::Result::eSuccess);
	// A new command buffer starts without any pipeline or dynamic state.
	InvalidateGraphicsState();
}

void CommandBuffer::End() const {
	EndRendering();
	FlushChain();
	auto buffer = m_buffer;

	auto result = buffer.end();

	EXIT_NOT_IMPLEMENTED(result != vk::Result::eSuccess);
}

void CommandBuffer::SetDebugInfo(uint32_t op, uint64_t submit_id, uint32_t arg0, uint32_t arg1,
                                 uint32_t arg2, uint32_t arg3, uint64_t arg4) {
	m_debug_op        = op;
	m_debug_submit_id = submit_id;
	m_debug_arg0      = arg0;
	m_debug_arg1      = arg1;
	m_debug_arg2      = arg2;
	m_debug_arg3      = arg3;
	m_debug_arg4      = arg4;
}

void CommandBuffer::BeginRendering(const RenderState& state) const {
	if (m_rendering && m_render_state == state) {
		return;
	}
	// The fork worker only continues the pass that was open at the fork.
	if (ForkBail("new pass")) [[unlikely]] {
		return;
	}
	ForkNote("new pass");
	EXIT_IF(state.width == 0 || state.height == 0 || state.num_layers == 0 ||
	        state.num_color_attachments > RENDER_COLOR_ATTACHMENTS_MAX);
	PassCensus::NoteEnd(PassCensus::EndReason::NewTargets);
	EndRendering();

	std::array<vk::RenderingAttachmentInfo, RENDER_COLOR_ATTACHMENTS_MAX> colors {};
	for (uint32_t i = 0; i < state.num_color_attachments; i++) {
		const auto& attachment = state.color_attachments[i];
		colors[i].imageView    = attachment.image_view;
		colors[i].imageLayout  = attachment.image_layout;
		colors[i].loadOp =
		    attachment.is_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad;
		colors[i].storeOp                 = vk::AttachmentStoreOp::eStore;
		colors[i].clearValue.color.uint32 = attachment.clear_value;
	}

	const auto&                 depth_stencil = state.depth_stencil_attachment;
	vk::RenderingAttachmentInfo depth {};
	depth.imageView   = depth_stencil.image_view;
	depth.imageLayout = depth_stencil.image_layout;
	depth.loadOp =
	    depth_stencil.depth_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad;
	depth.storeOp                       = vk::AttachmentStoreOp::eStore;
	depth.clearValue.depthStencil.depth = std::bit_cast<float>(depth_stencil.clear_value[0]);

	vk::RenderingAttachmentInfo stencil {};
	stencil.imageView   = depth_stencil.image_view;
	stencil.imageLayout = depth_stencil.image_layout;
	stencil.loadOp =
	    depth_stencil.stencil_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad;
	stencil.storeOp                         = vk::AttachmentStoreOp::eStore;
	stencil.clearValue.depthStencil.stencil = depth_stencil.clear_value[1];

	vk::RenderingInfo rendering {};
	rendering.renderArea.extent    = {state.width, state.height};
	rendering.layerCount           = state.num_layers;
	rendering.colorAttachmentCount = state.num_color_attachments;
	rendering.pColorAttachments    = colors.data();
	rendering.pDepthAttachment     = depth_stencil.has_depth ? &depth : nullptr;
	rendering.pStencilAttachment   = depth_stencil.has_stencil ? &stencil : nullptr;
	Handle().beginRendering(rendering);
	DrainStats::NoteBarrier("begin-rendering game");
	if (g_render_debug_counters.counting.load(std::memory_order_relaxed)) [[unlikely]] {
		g_render_debug_counters.render_begins.fetch_add(1, std::memory_order_relaxed);
	}
	m_render_state = state;
	if (GlobalBarrierLiteLevel() >= 2) {
		// Upstream 70668fbd9: the open pass holds the cleared contents, so a later clear of the same
		// targets begins a new pass instead of matching this one (no flush event ends it any more).
		for (auto& color: m_render_state.color_attachments) {
			color.is_clear = false;
		}
		m_render_state.depth_stencil_attachment.depth_clear   = false;
		m_render_state.depth_stencil_attachment.stencil_clear = false;
	}
	m_rendering = true;
}

void CommandBuffer::EndRendering(std::source_location from) const {
	if (ForkReadOnly()) [[unlikely]] {
		(void)ForkBail("pass end");
		return;
	}
	if (m_rendering) {
		ForkNote("pass end");
		PassCensus::NoteEnd(PassCensus::EndReason::Other, from); // no-op when the caller gave a reason
		Handle().endRendering();
		if (g_render_debug_counters.counting.load(std::memory_order_relaxed)) [[unlikely]] {
			g_render_debug_counters.render_ends.fetch_add(1, std::memory_order_relaxed);
		}
		m_rendering    = false;
		m_render_state = {};
	}
	if (m_pending_shader_writes) {
		DrainStats::NoteBarrier("draw shader-writes", m_pending_shader_writes,
		                        vk::PipelineStageFlagBits::eComputeShader |
		                            vk::PipelineStageFlagBits::eAllGraphics |
		                            vk::PipelineStageFlagBits::eTransfer);
		ShaderWriteBarrier(Handle(), std::exchange(m_pending_shader_writes, {}));
		if (g_render_debug_counters.counting.load(std::memory_order_relaxed)) [[unlikely]] {
			g_render_debug_counters.image_barriers.fetch_add(1, std::memory_order_relaxed);
		}
	}
}

} // namespace Libs::Graphics
