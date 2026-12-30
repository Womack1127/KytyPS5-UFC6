// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/image/tiler.h"

#include "common/alignment.h"
#include "common/assert.h"
#include "common/switches.h"
#include "gpu_tiler_shaders/gpu_tiler_demote_d16_spv.h"
#include "graphics/host_gpu/cardMemory.h"
#include "graphics/host_gpu/handleRegistry.h"
#include "graphics/host_gpu/portability.h"
#include "gpu_tiler_shaders/gpu_tiler_depth_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_promote_d16_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_prt_3d_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_prt_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_render_target_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_standard256_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_standard4_3d_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_standard4_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_standard64_3d_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_standard64_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_standard256_direct_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_standard4_direct_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_standard64_direct_spv.h"
#include "gpu_tiler_shaders/gpu_tiler_color_transform_spv.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/cache/streamBuffer.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/gpuZones.h"
#include "graphics/host_gpu/renderer/image/image.h"
#include "graphics/host_gpu/renderer/image/imageView.h"
#include "graphics/host_gpu/renderer/threadSampler.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace Libs::Graphics {
// renderDraw.cpp (KYTY_DEBUG_DEVICE_FAULT): copy-engine and emulator operations in the fault ring.
[[nodiscard]] bool DrawResourcesEnabled();
void NoteGpuOp(const char* what, uint64_t key, uint64_t handle0, uint64_t offset0, uint64_t size0,
               uint64_t handle1, uint64_t offset1, uint64_t size1);
} // namespace Libs::Graphics


namespace Libs::Graphics {

namespace {
constexpr auto kTilerBufferStages = vk::PipelineStageFlagBits::eDrawIndirect |
                                    vk::PipelineStageFlagBits::eAllGraphics |
                                    vk::PipelineStageFlagBits::eComputeShader |
                                    vk::PipelineStageFlagBits::eTransfer;
constexpr auto kTilerExactWriteStages = vk::PipelineStageFlagBits::eVertexShader |
                                        vk::PipelineStageFlagBits::eTessellationControlShader |
                                        vk::PipelineStageFlagBits::eTessellationEvaluationShader |
                                        vk::PipelineStageFlagBits::eGeometryShader |
                                        vk::PipelineStageFlagBits::eFragmentShader |
                                        vk::PipelineStageFlagBits::eComputeShader |
                                        vk::PipelineStageFlagBits::eTransfer;
constexpr auto kTilerExactBufferStages = kTilerExactWriteStages |
                                         vk::PipelineStageFlagBits::eVertexInput |
                                         vk::PipelineStageFlagBits::eDrawIndirect;

bool TilerBarrierExactOn() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_BUFFER_BARRIER_EXACT");
		return text != nullptr && text[0] == '1';
	}();
	return enabled;
}

vk::PipelineStageFlags ActiveTilerBufferStages(bool write_only_src = false) {
	if (!TilerBarrierExactOn()) {
		return kTilerBufferStages;
	}
	thread_local uint64_t                              barriers = 0;
	thread_local std::chrono::steady_clock::time_point next_print {};
	barriers++;
	const auto now = std::chrono::steady_clock::now();
	if (next_print == std::chrono::steady_clock::time_point {}) {
		next_print = now + std::chrono::seconds(5);
	} else if (now >= next_print) {
		next_print = now + std::chrono::seconds(5);
		std::printf("tiler-barrier-exact: barriers=%" PRIu64 "\n", barriers);
		std::fflush(stdout);
	}
	return write_only_src ? vk::PipelineStageFlags {kTilerExactWriteStages}
	                      : vk::PipelineStageFlags {kTilerExactBufferStages};
}

bool TilerBarrierNarrowOn() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_TILER_BARRIER_NARROW");
		return text != nullptr && text[0] == '1';
	}();
	if (!enabled || !Portability::Allow(Portability::Switch::TilerBarrierNarrow)) {
		return false;
	}
	static FileSwitch off(KYTY_GETENV("KYTY_TILER_BARRIER_NARROW_OFF_FILE"), "tiler-barrier");
	return !off.Exists();
}

// KYTY_DETILE_NO_CLEAR=1 (cloud-36): when detiling into a fresh scratch buffer and every tile has
// bytes_per_element >= 4 (no sub-dword RMW), skip the pre-detile vkCmdFillBuffer(0), its
// eTransfer->eComputeShader barrier, and the scratch buffer's pre-barrier.
bool DetileNoClearOn() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DETILE_NO_CLEAR");
		return text != nullptr && text[0] == '1';
	}();
	return enabled;
}

thread_local bool t_detile_skip_clear = false;

void NoteDetileNoClear(bool skipped, uint64_t bytes) {
	thread_local uint64_t                              skipped_count = 0;
	thread_local uint64_t                              kept_count    = 0;
	thread_local uint64_t                              saved_bytes   = 0;
	thread_local std::chrono::steady_clock::time_point next_print {};
	if (skipped) {
		skipped_count++;
		saved_bytes += bytes;
	} else {
		kept_count++;
	}
	const auto now = std::chrono::steady_clock::now();
	if (next_print == std::chrono::steady_clock::time_point {}) {
		next_print = now + std::chrono::seconds(5);
		return;
	}
	if (now >= next_print) {
		next_print = now + std::chrono::seconds(5);
		std::printf("detile-no-clear: skipped=%" PRIu64 " kept=%" PRIu64 " saved_kb=%" PRIu64 "\n",
		            skipped_count, kept_count, saved_bytes / 1024u);
		std::fflush(stdout);
	}
}
} // namespace

// Scratch buffers live through their scheduler tick. Creating and freeing one per upload made VMA
// ask the driver for the memory budget (a kernel call) every few uploads: on Astro Bot's Sky
// Garden, whose render targets written through buffers are re-uploaded several times a frame,
// that was about 1% of the render thread. Buffers the GPU is done with wait here for reuse.
// At 4K (a 3840x2160 RGBA16F target is 64 MiB) 256 MiB of idle buffers no longer held a frame's
// set, and freeing and recreating them cost about 3% of the render thread in Sky Garden.
// KYTY_SCRATCH_IDLE_MB sets the limit (default 1024). With KYTY_CARD_GIVE_BACK they are also freed while
// the card is short of room (see GiveBackIdle).
struct TileManager::ScratchPool {
	static constexpr uint64_t Granularity = 64ull * 1024;
	const uint64_t            MaxIdleBytes = [] {
		const char* text = KYTY_GETENV("KYTY_SCRATCH_IDLE_MB");
		const auto  mb   = text != nullptr ? std::strtoull(text, nullptr, 10) : 1024ull;
		return mb * 1024 * 1024;
	}();

	explicit ScratchPool(VmaAllocator allocator): allocator(allocator) {}
	~ScratchPool() {
		for (const auto& scratch: idle) {
			HandleRegistry::Unregister(reinterpret_cast<uint64_t>(static_cast<VkBuffer>(scratch.buffer)));
			CardMemory::DestroyBuffer(allocator, scratch.buffer, scratch.allocation);
		}
		CardMemory::NoteIdleScratch(0);
	}
	KYTY_CLASS_NO_COPY(ScratchPool);

	// The smallest idle buffer holding size bytes, unless it is more than twice as large. Of equal ones the one that
	// waits longest; with KYTY_CARD_GIVE_BACK the one that came back last, or a few uses in a frame would go round
	// among all of one size and none would ever be old.
	bool Take(uint64_t size, Scratch& out) {
		const bool       give_back = GiveBack::Enabled();
		std::scoped_lock lock {mutex};
		auto             best = idle.end();
		for (auto it = idle.begin(); it != idle.end(); ++it) {
			if (it->capacity >= size && it->capacity <= std::max(size * 2, Granularity) &&
			    (best == idle.end() || it->capacity < best->capacity ||
			     (give_back && it->capacity == best->capacity))) {
				best = it;
			}
		}
		const auto frame = give_back ? g_game_frames.load(std::memory_order_relaxed) : 0;
		if (best == idle.end()) {
			if (give_back) {
				const auto made = Common::AlignUp(size, Granularity); // (The caller makes one of this size.)
				need.Take(frame, made);
				out_bytes += made;
			}
			return false;
		}
		if (give_back) {
			out_bytes += best->capacity;
			if (best->taken != frame) {
				need.Take(frame, best->capacity);
			}
		}
		out       = *best;
		out.taken = frame;
		idle_bytes -= best->capacity;
		idle.erase(best);
		CardMemory::NoteIdleScratch(idle_bytes);
		return true;
	}

	// Past the limit, the buffers idle longest are freed.
	void Return(const Scratch& scratch) {
		std::vector<Scratch> evicted;
		{
			std::scoped_lock lock {mutex};
			idle.push_back(scratch);
			if (GiveBack::Enabled()) {
				idle.back().returned = g_game_frames.load(std::memory_order_relaxed);
				out_bytes -= std::min(out_bytes, scratch.capacity); // (KYTY_DEBUG_AB=scratch makes some past the pool.)
			}
			idle_bytes += scratch.capacity;
			while (idle_bytes > MaxIdleBytes) {
				evicted.push_back(idle.front());
				idle_bytes -= idle.front().capacity;
				idle.erase(idle.begin());
			}
			CardMemory::NoteIdleScratch(idle_bytes);
		}
		for (const auto& old: evicted) {
			HandleRegistry::Unregister(reinterpret_cast<uint64_t>(static_cast<VkBuffer>(old.buffer)));
			CardMemory::DestroyBuffer(allocator, old.buffer, old.allocation);
		}
	}

	// Up to order.most of the buffers idle longest, if they wait for order.age frames, and only while the pool, with what
	// is handed out, stays above what one frame needed lately. (Buffers the card still uses at that moment are
	// part of it: they come back.) Return appends, so the front has waited longest. The lock is held for the list
	// alone, as in Return.
	CardMemory::Freed GiveBackIdle(const GiveBack::Order& order, uint64_t frame) {
		std::array<Scratch, GiveBack::Most> old {};
		uint32_t                            count = 0;
		{
			std::scoped_lock lock {mutex};
			const auto       stays = need.Bytes(frame);
			while (count < std::min<uint32_t>(order.most, GiveBack::Most) && !idle.empty() &&
			       GiveBack::Old(idle.front().returned, frame, order.age) &&
			       idle_bytes + out_bytes - idle.front().capacity >= stays) {
				old[count++] = idle.front();
				idle_bytes -= idle.front().capacity;
				idle.erase(idle.begin());
			}
			CardMemory::NoteIdleScratch(idle_bytes);
		}
		return Destroy(std::span(old).first(count));
	}

	// Every idle buffer, for a request that found no memory.
	CardMemory::Freed Empty() {
		std::vector<Scratch> all;
		{
			std::scoped_lock lock {mutex};
			all.swap(idle);
			idle_bytes = 0;
			CardMemory::NoteIdleScratch(0);
		}
		return Destroy(all);
	}

	CardMemory::Freed Destroy(std::span<const Scratch> buffers) const {
		CardMemory::Freed freed;
		for (const auto& scratch: buffers) {
			HandleRegistry::Unregister(reinterpret_cast<uint64_t>(static_cast<VkBuffer>(scratch.buffer)));
			CardMemory::DestroyBuffer(allocator, scratch.buffer, scratch.allocation);
			freed.entries++;
			freed.bytes += static_cast<int64_t>(scratch.capacity);
		}
		return freed;
	}

	// With KYTY_CARD_GIVE_BACK: the pools that exist, for EmptyAll. No other lock is taken behind this one.
	static inline std::mutex                              pools_mutex;
	static inline std::vector<std::weak_ptr<ScratchPool>> pools;

	static CardMemory::Freed EmptyAll() {
		std::vector<std::shared_ptr<ScratchPool>> alive;
		{
			std::scoped_lock lock {pools_mutex};
			for (const auto& pool: pools) {
				if (auto shared = pool.lock(); shared != nullptr) {
					alive.push_back(std::move(shared));
				}
			}
		}
		CardMemory::Freed freed;
		for (const auto& pool: alive) {
			const auto of_pool = pool->Empty();
			freed.entries += of_pool.entries;
			freed.bytes += of_pool.bytes;
		}
		return freed;
	}
	static std::shared_ptr<ScratchPool> Make(VmaAllocator allocator) {
		auto pool = std::make_shared<ScratchPool>(allocator);
		if (GiveBack::Enabled()) {
			std::scoped_lock lock {pools_mutex};
			std::erase_if(pools, [](const auto& gone) { return gone.expired(); });
			pools.push_back(pool);
			CardMemory::SetEmptyIdle(&EmptyAll);
		}
		return pool;
	}

	VmaAllocator         allocator;
	std::mutex           mutex;
	std::vector<Scratch> idle;
	uint64_t             idle_bytes = 0;
	uint64_t             out_bytes  = 0; // handed out, with KYTY_CARD_GIVE_BACK
	GiveBack::RecentNeed need;
};

CardMemory::Freed TileManager::GiveBackIdle(const GiveBack::Order& order, uint64_t frame) {
	return m_scratch_pool->GiveBackIdle(order, frame);
}

TileManager::TileManager(GraphicContext& graphics, CommandScheduler& scheduler,
                         StreamBuffer& stream_buffer)
    : m_graphics(graphics), m_scheduler(scheduler), m_stream_buffer(stream_buffer),
      m_scratch_pool(ScratchPool::Make(graphics.allocator)) {
	static_assert(FamilyCount == 9);
	static_assert(sizeof(Push) == 60);
	std::array<vk::DescriptorSetLayoutBinding, 3> bindings {};
	for (uint32_t index = 0; index < 2; index++) {
		bindings[index] = {index, vk::DescriptorType::eStorageBuffer, 1,
		                   vk::ShaderStageFlagBits::eCompute, nullptr};
	}
	bindings[2] = {2, vk::DescriptorType::eUniformBuffer, 1, vk::ShaderStageFlagBits::eCompute,
	               nullptr};

	vk::DescriptorSetLayoutCreateInfo descriptor_info {};
	descriptor_info.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	descriptor_info.bindingCount = static_cast<uint32_t>(bindings.size());
	descriptor_info.pBindings    = bindings.data();
	RequireVulkanSuccess(m_graphics.device.createDescriptorSetLayout(&descriptor_info, nullptr,
	                                                                 &m_descriptor_layout),
	                     "create TileManager descriptor layout");

	const vk::PushConstantRange  push_range {vk::ShaderStageFlagBits::eCompute, 0, sizeof(Push)};
	vk::PipelineLayoutCreateInfo layout_info {};
	layout_info.setLayoutCount         = 1;
	layout_info.pSetLayouts            = &m_descriptor_layout;
	layout_info.pushConstantRangeCount = 1;
	layout_info.pPushConstantRanges    = &push_range;
	RequireVulkanSuccess(
	    m_graphics.device.createPipelineLayout(&layout_info, nullptr, &m_pipeline_layout),
	    "create TileManager pipeline layout");

	auto direct_bindings = bindings;
	direct_bindings[1].descriptorType = vk::DescriptorType::eStorageImage;
	descriptor_info.pBindings         = direct_bindings.data();
	RequireVulkanSuccess(m_graphics.device.createDescriptorSetLayout(
	                         &descriptor_info, nullptr, &m_direct_descriptor_layout),
	                     "create TileManager direct descriptor layout");
	layout_info.pSetLayouts = &m_direct_descriptor_layout;
	RequireVulkanSuccess(
	    m_graphics.device.createPipelineLayout(&layout_info, nullptr, &m_direct_pipeline_layout),
	    "create TileManager direct pipeline layout");
}

TileManager::~TileManager() {
	for (auto pipeline: m_pipelines) {
		if (pipeline != nullptr) {
			m_graphics.device.destroyPipeline(pipeline, nullptr);
		}
	}
	if (m_d16_to_d24 != nullptr) {
		m_graphics.device.destroyPipeline(m_d16_to_d24, nullptr);
	}
	if (m_d16_to_d32 != nullptr) {
		m_graphics.device.destroyPipeline(m_d16_to_d32, nullptr);
	}
	if (m_d24_to_d16 != nullptr) {
		m_graphics.device.destroyPipeline(m_d24_to_d16, nullptr);
	}
	if (m_d32_to_d16 != nullptr) {
		m_graphics.device.destroyPipeline(m_d32_to_d16, nullptr);
	}
	if (m_color_transform != nullptr) {
		m_graphics.device.destroyPipeline(m_color_transform, nullptr);
	}
	for (auto pipeline: m_direct_pipelines) {
		if (pipeline != nullptr) {
			m_graphics.device.destroyPipeline(pipeline, nullptr);
		}
	}
	if (m_direct_pipeline_layout != nullptr) {
		m_graphics.device.destroyPipelineLayout(m_direct_pipeline_layout, nullptr);
	}
	if (m_direct_descriptor_layout != nullptr) {
		m_graphics.device.destroyDescriptorSetLayout(m_direct_descriptor_layout, nullptr);
	}
	if (m_pipeline_layout != nullptr) {
		m_graphics.device.destroyPipelineLayout(m_pipeline_layout, nullptr);
	}
	if (m_descriptor_layout != nullptr) {
		m_graphics.device.destroyDescriptorSetLayout(m_descriptor_layout, nullptr);
	}
}

// KYTY_DEBUG_AB=scratch creates and frees a buffer per use in every other window.
static bool ScratchPoolEnabled() {
	static const bool ab = AbSelected("scratch");
	return !(ab && AbFeatureOff());
}

TileManager::Scratch TileManager::AllocateScratch(uint64_t size) {
	EXIT_IF(size == 0);
	Scratch scratch {};
	if (ScratchPoolEnabled() && m_scratch_pool->Take(size, scratch)) {
		scratch.size = size;
		return scratch;
	}
	vk::BufferCreateInfo create {};
	create.size  = Common::AlignUp(size, ScratchPool::Granularity);
	create.usage = vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferSrc |
	               vk::BufferUsageFlagBits::eTransferDst;

	VmaAllocationCreateInfo allocate {};
	allocate.usage       = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
	VkBuffer      buffer = VK_NULL_HANDLE;
	VmaAllocation memory = nullptr;
	const auto    raw    = static_cast<VkBufferCreateInfo>(create);
	RequireVulkanSuccess(static_cast<vk::Result>(CardMemory::TryTwice(CardMemory::Group::Scratch, m_graphics.allocator, [&] {
		                     return CardMemory::CreateBuffer(CardMemory::Group::Scratch, m_graphics.allocator, &raw, &allocate,
		                                                     &buffer, &memory, nullptr);
	                     })),
	                     "allocate TileManager scratch buffer");
	HandleRegistry::Register(reinterpret_cast<uint64_t>(buffer), HandleRegistry::Kind::Buffer,
	                         "TileManager scratch");
	return {buffer, memory, size, create.size, GiveBack::Enabled() ? g_game_frames.load(std::memory_order_relaxed) : 0};
}

// A scratch buffer is released when it is handed out, before the commands that use it are
// recorded. Recording them can wrap the stream or staging ring, which submits and waits for the
// current tick (CommandScheduler::Wait), so the tick the release was deferred under can complete
// while the copy or dispatch that reads the buffer is still to be recorded into the next one; the
// buffer then went back to the pool (and was reused) or was destroyed before the record thread
// replayed those commands ("deferred-call: stale buffer source ... vkCmdCopyBufferToImage").
// The release is therefore deferred twice: once the GPU passed the hand-out tick, it waits for
// the tick then being recorded, which holds every use recorded after a wrap.
// Per thread: TextureCache uploads and downloads run on the GPU thread, priority operations on
// their own thread.
thread_local uint32_t                           TileManager::t_scratch_scope_depth = 0;
thread_local std::vector<TileManager::Scratch>* TileManager::t_scratch_held        = nullptr;

TileManager::ScratchScope::ScratchScope(TileManager& tiler): m_tiler(tiler) {
	if (t_scratch_scope_depth++ == 0) {
		static thread_local std::vector<Scratch> held;
		held.clear();
		t_scratch_held = &held;
	}
}

TileManager::ScratchScope::~ScratchScope() {
	if (--t_scratch_scope_depth != 0) {
		return;
	}
	auto* held     = t_scratch_held;
	t_scratch_held = nullptr;
	if (held == nullptr || held->empty()) {
		return;
	}
	// Every use is recorded now: one deferral under the current tick suffices.
	auto& scheduler = m_tiler.m_scheduler;
	if (!ScratchPoolEnabled()) {
		auto allocator = m_tiler.m_graphics.allocator;
		scheduler.DeferOperation([allocator, scratches = *held] {
			for (const auto& scratch: scratches) {
				HandleRegistry::Unregister(
				    reinterpret_cast<uint64_t>(static_cast<VkBuffer>(scratch.buffer)));
				CardMemory::DestroyBuffer(allocator, scratch.buffer, scratch.allocation);
			}
		});
	} else {
		scheduler.DeferOperation([pool = m_tiler.m_scratch_pool, scratches = *held] {
			for (const auto& scratch: scratches) {
				pool->Return(scratch);
			}
		});
	}
	held->clear();
}

void TileManager::DeferRelease(Scratch scratch) {
	if (t_scratch_scope_depth != 0 && t_scratch_held != nullptr) {
		t_scratch_held->push_back(scratch);
		return;
	}
	auto* scheduler = &m_scheduler;
	if (!ScratchPoolEnabled()) {
		auto allocator = m_graphics.allocator;
		m_scheduler.DeferOperation([scheduler, allocator, scratch] {
			scheduler->DeferOperation([allocator, scratch] {
				HandleRegistry::Unregister(
				    reinterpret_cast<uint64_t>(static_cast<VkBuffer>(scratch.buffer)));
				CardMemory::DestroyBuffer(allocator, scratch.buffer, scratch.allocation);
			});
		});
		return;
	}
	m_scheduler.DeferOperation([scheduler, pool = m_scratch_pool, scratch] {
		scheduler->DeferOperation([pool, scratch] { pool->Return(scratch); });
	});
}

void TileManager::Prepare(bool tile, uint64_t tiled_capacity, uint64_t linear_capacity,
                          std::span<const GpuTileInfo> infos, uint64_t source_base,
                          uint64_t target_base, std::vector<Dispatch>& dispatches,
                          ColorTransform transform) {
	EXIT_IF(infos.empty() || tiled_capacity == 0 || linear_capacity == 0);
	const auto& limits = m_graphics.GetPhysicalDeviceProperties().limits;
	EXIT_NOT_IMPLEMENTED(tiled_capacity > UINT32_MAX || linear_capacity > UINT32_MAX);

	const auto checked_multiply = [](uint64_t left, uint64_t right, uint64_t& result) {
		return (left == 0 || right <= UINT64_MAX / left) && (result = left * right, true);
	};
	const auto checked_add = [](uint64_t left, uint64_t right, uint64_t& result) {
		return right <= UINT64_MAX - left && (result = left + right, true);
	};
	const auto valid_range = [](uint64_t offset, uint64_t size, uint64_t capacity) {
		return size != 0 && offset <= capacity && size <= capacity - offset;
	};

	dispatches.clear();
	dispatches.reserve(infos.size());
	for (const auto& info: infos) {
		EXIT_IF((transform == ColorTransform::SwapBgra16 && info.bytes_per_element != 8u) ||
		        (transform == ColorTransform::Reverse10_11_11 && info.bytes_per_element != 4u));
		TileBlockLayout block {};
		const uint32_t  tiled_width  = info.tiled_width != 0 ? info.tiled_width : info.pitch;
		const uint32_t  tiled_height = info.tiled_height != 0 ? info.tiled_height : info.height;
		const uint64_t  groups_x     = (static_cast<uint64_t>(info.width) + 7u) / 8u;
		const uint64_t  groups_y     = (static_cast<uint64_t>(info.height) + 7u) / 8u;
		EXIT_NOT_IMPLEMENTED(
		    !TileGetBlockLayout(info.family, info.bytes_per_element, block) || info.width == 0 ||
		    info.height == 0 || info.depth == 0 || info.pitch < info.width ||
		    groups_x > limits.maxComputeWorkGroupCount[0] ||
		    groups_y > limits.maxComputeWorkGroupCount[1] ||
		    info.depth > limits.maxComputeWorkGroupCount[2] ||
		    (!info.tail && (tiled_width < info.width || tiled_height < info.height)) ||
		    !valid_range(info.linear_offset, info.linear_size, linear_capacity) ||
		    !valid_range(info.tiled_offset, info.tiled_size, tiled_capacity) ||
		    (block.block_depth == 1 && info.depth != 1));

		uint64_t pitch_bytes = 0;
		EXIT_NOT_IMPLEMENTED(!checked_multiply(info.pitch, info.bytes_per_element, pitch_bytes) ||
		                     pitch_bytes > UINT32_MAX);
		uint64_t slice_bytes   = info.linear_slice_stride;
		uint64_t minimum_slice = 0;
		EXIT_NOT_IMPLEMENTED(!checked_multiply(pitch_bytes, info.height, minimum_slice));
		if (slice_bytes == 0) {
			slice_bytes = minimum_slice;
		}
		uint64_t linear_used = 0;
		uint64_t bytes       = 0;
		EXIT_NOT_IMPLEMENTED((info.depth > 1 && slice_bytes < minimum_slice) ||
		                     !checked_multiply(info.depth - 1u, slice_bytes, bytes) ||
		                     !checked_add(linear_used, bytes, linear_used) ||
		                     !checked_multiply(info.height - 1u, pitch_bytes, bytes) ||
		                     !checked_add(linear_used, bytes, linear_used) ||
		                     !checked_multiply(info.width, info.bytes_per_element, bytes) ||
		                     !checked_add(linear_used, bytes, linear_used) ||
		                     linear_used > info.linear_size || slice_bytes > UINT32_MAX);

		const uint64_t columns =
		    (static_cast<uint64_t>(tiled_width) + block.block_width - 1u) / block.block_width;
		const uint64_t rows =
		    (static_cast<uint64_t>(tiled_height) + block.block_height - 1u) / block.block_height;
		uint64_t blocks_per_slice = 0;
		EXIT_NOT_IMPLEMENTED(!checked_multiply(columns, rows, blocks_per_slice) ||
		                     columns > UINT32_MAX || blocks_per_slice > UINT32_MAX);
		if (info.tail) {
			EXIT_NOT_IMPLEMENTED(
			    info.family == TileBlockFamily::Standard256B || info.depth > block.block_depth ||
			    info.tail_x >= block.block_width || info.width > block.block_width - info.tail_x ||
			    info.tail_y >= block.block_height ||
			    info.height > block.block_height - info.tail_y ||
			    info.tiled_size < block.block_size);
		} else {
			const uint64_t slices =
			    (static_cast<uint64_t>(info.depth) + block.block_depth - 1u) / block.block_depth;
			uint64_t tiled_used = 0;
			EXIT_NOT_IMPLEMENTED(!checked_multiply(blocks_per_slice, slices, tiled_used) ||
			                     !checked_multiply(tiled_used, block.block_size, tiled_used) ||
			                     tiled_used > info.tiled_size);
		}

		const uint32_t alignment = std::min(info.bytes_per_element, 4u);
		EXIT_NOT_IMPLEMENTED(((info.linear_offset | info.tiled_offset | pitch_bytes | slice_bytes) &
		                      (alignment - 1u)) != 0);
		const uint64_t src = source_base + (tile ? info.linear_offset : info.tiled_offset);
		const uint64_t dst = target_base + (tile ? info.tiled_offset : info.linear_offset);
		EXIT_NOT_IMPLEMENTED(src > UINT32_MAX || dst > UINT32_MAX);

		const uint32_t family_index  = static_cast<uint32_t>(info.family);
		const uint32_t element_index = std::countr_zero(info.bytes_per_element);
		EXIT_NOT_IMPLEMENTED(family_index >= FamilyCount || element_index >= BytesPerElementCount);
		Dispatch dispatch {};
		dispatch.pipeline_slot =
		    ((tile ? FamilyCount : 0u) + family_index) * BytesPerElementCount + element_index;
		dispatch.push.src_base         = static_cast<uint32_t>(src);
		dispatch.push.dst_base         = static_cast<uint32_t>(dst);
		dispatch.push.width            = info.width;
		dispatch.push.height           = info.height;
		dispatch.push.depth            = info.depth;
		dispatch.push.surface_z        = info.surface_z;
		dispatch.push.pitch_bytes      = static_cast<uint32_t>(pitch_bytes);
		dispatch.push.slice_bytes      = static_cast<uint32_t>(slice_bytes);
		dispatch.push.blocks_per_row   = static_cast<uint32_t>(columns);
		dispatch.push.blocks_per_slice = static_cast<uint32_t>(blocks_per_slice);
		dispatch.push.tail_x           = info.tail_x;
		dispatch.push.tail_y           = info.tail_y;
		dispatch.push.tail             = info.tail;
		dispatch.push.color_transform  = static_cast<uint32_t>(transform);
		dispatches.push_back(dispatch);
	}

	const uint64_t uniform_alignment =
	    std::max<uint64_t>(limits.minUniformBufferOffsetAlignment, 1);
	const uint64_t stride = Common::AlignUp<uint64_t>(sizeof(Push), uniform_alignment);
	EXIT_NOT_IMPLEMENTED(dispatches.size() > UINT64_MAX / stride);
	const uint64_t bytes  = dispatches.size() * stride;
	auto [mapped, offset] = m_stream_buffer.Map(bytes, uniform_alignment);
	EXIT_IF(mapped == nullptr);
	for (size_t index = 0; index < dispatches.size(); index++) {
		std::memcpy(mapped + index * stride, &dispatches[index].push, sizeof(Push));
		dispatches[index].params_offset = offset + index * stride;
	}
	m_stream_buffer.Commit();
}

vk::Pipeline TileManager::GetPipeline(uint32_t slot) {
	EXIT_IF(slot >= m_pipelines.size());
	if (m_pipelines[slot] != nullptr) {
		return m_pipelines[slot];
	}
	struct Shader {
		const uint32_t* code;
		size_t          words;
	};
	static constexpr std::array<Shader, FamilyCount> shaders {{
	    {GPU_TILER_STANDARD256_SPV, std::size(GPU_TILER_STANDARD256_SPV)},
	    {GPU_TILER_STANDARD4_SPV, std::size(GPU_TILER_STANDARD4_SPV)},
	    {GPU_TILER_STANDARD4_3D_SPV, std::size(GPU_TILER_STANDARD4_3D_SPV)},
	    {GPU_TILER_STANDARD64_SPV, std::size(GPU_TILER_STANDARD64_SPV)},
	    {GPU_TILER_STANDARD64_3D_SPV, std::size(GPU_TILER_STANDARD64_3D_SPV)},
	    {GPU_TILER_PRT_SPV, std::size(GPU_TILER_PRT_SPV)},
	    {GPU_TILER_PRT_3D_SPV, std::size(GPU_TILER_PRT_3D_SPV)},
	    {GPU_TILER_RENDER_TARGET_SPV, std::size(GPU_TILER_RENDER_TARGET_SPV)},
	    {GPU_TILER_DEPTH_SPV, std::size(GPU_TILER_DEPTH_SPV)},
	}};
	const uint32_t                                   element_index = slot % BytesPerElementCount;
	const uint32_t                   direction_index = slot / (FamilyCount * BytesPerElementCount);
	const uint32_t                   family_index    = (slot / BytesPerElementCount) % FamilyCount;
	const uint32_t                   values[] {1u << element_index, direction_index};
	const vk::SpecializationMapEntry entries[] {{0, 0, 4}, {1, 4, 4}};
	const vk::SpecializationInfo     specialization {2, entries, sizeof(values), values};
	const auto module =
	    CompileSPV({shaders[family_index].code, shaders[family_index].words}, m_graphics.device);
	vk::PipelineShaderStageCreateInfo stage {};
	stage.stage               = vk::ShaderStageFlagBits::eCompute;
	stage.module              = module;
	stage.pName               = "main";
	stage.pSpecializationInfo = &specialization;
	vk::ComputePipelineCreateInfo create {};
	create.stage  = stage;
	create.layout = m_pipeline_layout;
	const auto result =
	    m_graphics.device.createComputePipelines(nullptr, 1, &create, nullptr, &m_pipelines[slot]);
	m_graphics.device.destroyShaderModule(module, nullptr);
	RequireVulkanSuccess(result, "create TileManager pipeline");
	return m_pipelines[slot];
}

void TileManager::Record(vk::Buffer source, uint64_t source_offset,
                         uint64_t source_capacity, vk::Buffer target, uint64_t target_offset,
                         uint64_t target_capacity, std::span<Dispatch> dispatches,
                         bool clear_target) {
	if (source == nullptr || target == nullptr) {
		static std::atomic<uint64_t> s_null {0};
		if (s_null.fetch_add(1, std::memory_order_relaxed) < 64) {
			std::printf("bad-copy: tiler with a null buffer (source %s, target %s) key=%016llx, skipped\n",
			            source == nullptr ? "null" : "set", target == nullptr ? "null" : "set",
			            static_cast<unsigned long long>(GpuZones::t_key));
			std::fflush(stdout);
		}
		return;
	}
	const auto&    limits = m_graphics.GetPhysicalDeviceProperties().limits;
	const uint64_t descriptor_alignment =
	    std::max<uint64_t>(limits.minStorageBufferOffsetAlignment, 4);
	const uint64_t source_descriptor_offset = Common::AlignDown(source_offset, descriptor_alignment);
	const uint64_t target_descriptor_offset = Common::AlignDown(target_offset, descriptor_alignment);
	const uint64_t source_base              = source_offset - source_descriptor_offset;
	const uint64_t target_base              = target_offset - target_descriptor_offset;
	const uint64_t source_range             = Common::AlignUp(source_base + source_capacity, 4);
	const uint64_t target_range             = Common::AlignUp(target_base + target_capacity, 4);
	EXIT_NOT_IMPLEMENTED(source_range > limits.maxStorageBufferRange ||
	                     target_range > limits.maxStorageBufferRange || target_offset % 4 != 0 ||
	                     target_capacity % 4 != 0);

	m_scheduler.EndRendering();
	auto                    command = m_scheduler.Current().Handle();
	GpuZones::Mark(command, DrainStats::Zone::Tiler);
	if (DrawResourcesEnabled()) [[unlikely]] {
		NoteGpuOp("tiler", GpuZones::t_key, reinterpret_cast<uint64_t>(static_cast<VkBuffer>(source)), source_offset, source_capacity,
		          reinterpret_cast<uint64_t>(static_cast<VkBuffer>(target)), target_offset, target_capacity);
	}
	vk::BufferMemoryBarrier barriers[3] {};
	barriers[0].srcAccessMask = vk::AccessFlagBits::eMemoryWrite | vk::AccessFlagBits::eHostWrite;
	barriers[0].dstAccessMask = vk::AccessFlagBits::eShaderRead;
	barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[0].buffer              = source;
	barriers[0].offset              = source_offset;
	barriers[0].size                = source_capacity;
	barriers[1]                     = barriers[0];
	barriers[1].dstAccessMask =
	    clear_target ? vk::AccessFlagBits::eTransferWrite
	                 : vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite;
	barriers[1].buffer        = target;
	barriers[1].offset        = target_offset;
	barriers[1].size          = target_capacity;
	barriers[2]               = barriers[0];
	barriers[2].srcAccessMask = vk::AccessFlagBits::eHostWrite;
	barriers[2].dstAccessMask = vk::AccessFlagBits::eUniformRead;
	barriers[2].buffer        = m_stream_buffer.Handle();
	barriers[2].offset        = dispatches.front().params_offset;
	barriers[2].size =
	    dispatches.back().params_offset - dispatches.front().params_offset + sizeof(Push);
	const bool skip_clear = clear_target && t_detile_skip_clear;
	const bool do_clear   = clear_target && !skip_clear;
	const bool narrow     = TilerBarrierNarrowOn();
	if (narrow) {
		barriers[0].srcAccessMask = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite;
		barriers[1].srcAccessMask = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite;
		const auto dst_stages = do_clear
		                            ? (vk::PipelineStageFlagBits::eComputeShader |
		                               vk::PipelineStageFlagBits::eTransfer)
		                            : vk::PipelineStageFlags {vk::PipelineStageFlagBits::eComputeShader};
		const auto src_stages    = ActiveTilerBufferStages(skip_clear);
		const uint32_t bar_count = skip_clear ? 1u : 2u;
		DrainStats::NoteBarrier("tiler", src_stages, dst_stages);
		command.pipelineBarrier(src_stages, dst_stages, {}, 0, nullptr, bar_count, barriers, 0,
		                        nullptr);
	} else {
		const auto dst_stages = do_clear
		                            ? (vk::PipelineStageFlagBits::eComputeShader |
		                               vk::PipelineStageFlagBits::eTransfer)
		                            : vk::PipelineStageFlags {vk::PipelineStageFlagBits::eComputeShader};
		DrainStats::NoteBarrier("tiler", vk::PipelineStageFlagBits::eAllCommands | vk::PipelineStageFlagBits::eHost,
		                        dst_stages);
		command.pipelineBarrier(
		    vk::PipelineStageFlagBits::eAllCommands | vk::PipelineStageFlagBits::eHost,
		    dst_stages, {}, 0, nullptr, 3, barriers, 0, nullptr);
	}
	if (do_clear) {
		command.fillBuffer(target, target_offset, target_capacity, 0);
		barriers[1].srcAccessMask = vk::AccessFlagBits::eTransferWrite;
		barriers[1].dstAccessMask =
		    vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite;
		DrainStats::NoteBarrier("tiler", vk::PipelineStageFlagBits::eTransfer,
		                        vk::PipelineStageFlagBits::eComputeShader);
		command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
		                        vk::PipelineStageFlagBits::eComputeShader, {}, 0, nullptr, 1,
		                        &barriers[1], 0, nullptr);
	}

	const vk::DescriptorBufferInfo source_info {source, source_descriptor_offset, source_range};
	const vk::DescriptorBufferInfo target_info {target, target_descriptor_offset, target_range};
	for (auto& dispatch: dispatches) {
		const vk::DescriptorBufferInfo        params_info {m_stream_buffer.Handle(),
		                                                   dispatch.params_offset, sizeof(Push)};
		const vk::DescriptorBufferInfo        infos[] {source_info, target_info, params_info};
		std::array<vk::WriteDescriptorSet, 3> writes {};
		for (uint32_t index = 0; index < writes.size(); index++) {
			writes[index].dstBinding      = index;
			writes[index].descriptorCount = 1;
			writes[index].descriptorType  = index == 2 ? vk::DescriptorType::eUniformBuffer
			                                           : vk::DescriptorType::eStorageBuffer;
			writes[index].pBufferInfo     = &infos[index];
		}
		command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, m_pipeline_layout, 0,
		                             static_cast<uint32_t>(writes.size()), writes.data());
		command.bindPipeline(vk::PipelineBindPoint::eCompute, GetPipeline(dispatch.pipeline_slot));
		command.dispatch((dispatch.push.width + 7u) / 8u, (dispatch.push.height + 7u) / 8u,
		                 dispatch.push.depth);
	}

	barriers[1].srcAccessMask = vk::AccessFlagBits::eShaderWrite;
	if (narrow) {
		const auto post_dst_stages =
		    clear_target ? vk::PipelineStageFlags {vk::PipelineStageFlagBits::eTransfer |
		                                           vk::PipelineStageFlagBits::eComputeShader}
		                 : ActiveTilerBufferStages();
		barriers[1].dstAccessMask = LaterAccessOr(
		    LaterSite::Tiler, clear_target ? (vk::AccessFlagBits::eTransferRead | vk::AccessFlagBits::eShaderRead)
		                                   : (vk::AccessFlagBits::eTransferRead | vk::AccessFlagBits::eShaderRead |
		                                      vk::AccessFlagBits::eUniformRead | vk::AccessFlagBits::eVertexAttributeRead |
		                                      vk::AccessFlagBits::eIndexRead | vk::AccessFlagBits::eIndirectCommandRead));
		command.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, post_dst_stages, {}, 0,
		                        nullptr, 1, &barriers[1], 0, nullptr);
		DrainStats::NoteBarrier("tiler", vk::PipelineStageFlagBits::eComputeShader, post_dst_stages);
	} else {
		barriers[1].dstAccessMask =
		    LaterAccessOr(LaterSite::Tiler, vk::AccessFlagBits::eTransferRead | vk::AccessFlagBits::eMemoryRead);
		command.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader,
		                        vk::PipelineStageFlagBits::eAllCommands, {}, 0, nullptr, 1,
		                        &barriers[1], 0, nullptr);
		DrainStats::NoteBarrier("tiler", vk::PipelineStageFlagBits::eComputeShader,
		                        vk::PipelineStageFlagBits::eAllCommands);
	}
}

vk::Pipeline TileManager::GetDirectPipeline(uint32_t family_slot, uint32_t element_index) {
	const uint32_t slot = family_slot * BytesPerElementCount + element_index;
	EXIT_IF(family_slot >= 3 || element_index >= BytesPerElementCount);
	if (m_direct_pipelines[slot] != nullptr) {
		return m_direct_pipelines[slot];
	}
	struct Shader {
		const uint32_t* code;
		size_t          words;
	};
	static constexpr std::array<Shader, 3> shaders {{
	    {GPU_TILER_STANDARD256_DIRECT_SPV, std::size(GPU_TILER_STANDARD256_DIRECT_SPV)},
	    {GPU_TILER_STANDARD4_DIRECT_SPV, std::size(GPU_TILER_STANDARD4_DIRECT_SPV)},
	    {GPU_TILER_STANDARD64_DIRECT_SPV, std::size(GPU_TILER_STANDARD64_DIRECT_SPV)},
	}};
	const uint32_t                   value = 1u << element_index;
	const vk::SpecializationMapEntry entry {0, 0, 4};
	const vk::SpecializationInfo     specialization {1, &entry, sizeof(value), &value};
	const auto module = CompileSPV({shaders[family_slot].code, shaders[family_slot].words},
	                               m_graphics.device);
	vk::PipelineShaderStageCreateInfo stage {};
	stage.stage               = vk::ShaderStageFlagBits::eCompute;
	stage.module              = module;
	stage.pName               = "main";
	stage.pSpecializationInfo = &specialization;
	vk::ComputePipelineCreateInfo create {};
	create.stage  = stage;
	create.layout = m_direct_pipeline_layout;
	const auto result = m_graphics.device.createComputePipelines(nullptr, 1, &create, nullptr,
	                                                             &m_direct_pipelines[slot]);
	m_graphics.device.destroyShaderModule(module, nullptr);
	RequireVulkanSuccess(result, "create TileManager direct pipeline");
	return m_direct_pipelines[slot];
}

bool TileManager::DetileDirectEnabled() noexcept {
	static const bool enabled = [] {
		const char* value = KYTY_GETENV("KYTY_DETILE_DIRECT");
		return value != nullptr && value[0] == '1';
	}();
	// KYTY_DEBUG_AB=detiledirect: the copy path again in the ab=off windows.
	static const bool ab = AbSelected("detiledirect");
	return enabled && !(ab && AbFeatureOff());
}

bool TileManager::DetileToImage(Image& image, vk::Buffer tiled, uint64_t tiled_offset,
                                uint64_t tiled_capacity, const GpuTileInfo& info,
                                ColorTransform transform) {
	if (!DetileDirectEnabled() || tiled == nullptr || image.backing.image == nullptr) {
		return false;
	}
	const uint32_t family_slot = info.family == TileBlockFamily::Standard256B   ? 0u
	                             : info.family == TileBlockFamily::Standard4KB  ? 1u
	                             : info.family == TileBlockFamily::Standard64KB ? 2u
	                                                                           : 3u;
	const auto&    image_info  = image.info;
	if (family_slot == 3u || info.depth != 1 || !std::has_single_bit(info.bytes_per_element) ||
	    info.bytes_per_element > 16u || info.width != image_info.extent.width ||
	    info.height != image_info.extent.height || image_info.IsVolume() || image_info.IsBlock() ||
	    image_info.IsDepth() || image_info.resources.levels != 1 ||
	    image_info.resources.layers != 1 || image_info.samples != 1 ||
	    image.backing.samples != 1 ||
	    !(image.backing.usage & vk::ImageUsageFlagBits::eStorage)) {
		return false;
	}
	static constexpr std::array<vk::Format, BytesPerElementCount> raw_formats {
	    vk::Format::eR8Uint, vk::Format::eR16Uint, vk::Format::eR32Uint, vk::Format::eR32G32Uint,
	    vk::Format::eR32G32B32A32Uint};
	const uint32_t element_index = std::countr_zero(info.bytes_per_element);
	// FindView exits on an incompatible format: a host format of another texel size takes the copy.
	if (!ImageViewOps::FormatsCompatible(image.backing.format, raw_formats[element_index])) {
		return false;
	}
	ImageViewInfo  view_info {};
	view_info.format = raw_formats[element_index];
	view_info.usage  = vk::ImageUsageFlagBits::eStorage;
	const auto view  = image.FindView(view_info);
	if (!view) {
		return false;
	}
	const auto&    limits = m_graphics.GetPhysicalDeviceProperties().limits;
	const uint64_t descriptor_alignment =
	    std::max<uint64_t>(limits.minStorageBufferOffsetAlignment, 4);
	const uint64_t source_descriptor_offset = Common::AlignDown(tiled_offset, descriptor_alignment);
	const uint64_t source_base              = tiled_offset - source_descriptor_offset;
	const uint64_t source_range             = Common::AlignUp(source_base + tiled_capacity, 4);
	if (source_range > limits.maxStorageBufferRange) {
		return false;
	}
	// The stream parameters first: Map may submit the current tick when the ring wraps.
	std::vector<Dispatch> dispatches;
	Prepare(false, tiled_capacity, info.linear_offset + info.linear_size, {&info, 1}, source_base, 0,
	        dispatches, transform);
	EXIT_IF(dispatches.size() != 1);
	const auto& dispatch = dispatches.front();

	m_scheduler.EndRendering();
	auto command = m_scheduler.Current().Handle();
	GpuZones::Mark(command, DrainStats::Zone::Tiler);
	vk::BufferMemoryBarrier barriers[2] {};
	barriers[0].srcAccessMask       = vk::AccessFlagBits::eMemoryWrite | vk::AccessFlagBits::eHostWrite;
	barriers[0].dstAccessMask       = vk::AccessFlagBits::eShaderRead;
	barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[0].buffer              = tiled;
	barriers[0].offset              = tiled_offset;
	barriers[0].size                = tiled_capacity;
	barriers[1]                     = barriers[0];
	barriers[1].srcAccessMask       = vk::AccessFlagBits::eHostWrite;
	barriers[1].dstAccessMask       = vk::AccessFlagBits::eUniformRead;
	barriers[1].buffer              = m_stream_buffer.Handle();
	barriers[1].offset              = dispatch.params_offset;
	barriers[1].size                = sizeof(Push);
	if (TilerBarrierNarrowOn()) {
		barriers[0].srcAccessMask = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite;
		// DetileToImage only reads the tiled source buffer (RAW): only buffer-writing stages matter.
		const auto src_stages = ActiveTilerBufferStages(true);
		DrainStats::NoteBarrier("tiler direct", src_stages,
		                        vk::PipelineStageFlagBits::eComputeShader);
		command.pipelineBarrier(src_stages, vk::PipelineStageFlagBits::eComputeShader, {}, 0,
		                        nullptr, 1, barriers, 0, nullptr);
	} else {
		DrainStats::NoteBarrier("tiler direct", vk::PipelineStageFlagBits::eAllCommands | vk::PipelineStageFlagBits::eHost,
		                        vk::PipelineStageFlagBits::eComputeShader);
		command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands | vk::PipelineStageFlagBits::eHost,
		                        vk::PipelineStageFlagBits::eComputeShader, {}, 0, nullptr, 2, barriers, 0,
		                        nullptr);
	}
	// As the dirty refresh writes images (TextureCache::RefreshTracked).
	image.Transit(vk::ImageLayout::eGeneral,
	              vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite, {}, command,
	              false);

	const vk::DescriptorBufferInfo source_info {tiled, source_descriptor_offset, source_range};
	const vk::DescriptorImageInfo  target_info {nullptr, view, vk::ImageLayout::eGeneral};
	const vk::DescriptorBufferInfo params_info {m_stream_buffer.Handle(), dispatch.params_offset,
	                                            sizeof(Push)};
	std::array<vk::WriteDescriptorSet, 3> writes {};
	for (uint32_t index = 0; index < writes.size(); index++) {
		writes[index].dstBinding      = index;
		writes[index].descriptorCount = 1;
	}
	writes[0].descriptorType = vk::DescriptorType::eStorageBuffer;
	writes[0].pBufferInfo    = &source_info;
	writes[1].descriptorType = vk::DescriptorType::eStorageImage;
	writes[1].pImageInfo     = &target_info;
	writes[2].descriptorType = vk::DescriptorType::eUniformBuffer;
	writes[2].pBufferInfo    = &params_info;
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, m_direct_pipeline_layout, 0,
	                             static_cast<uint32_t>(writes.size()), writes.data());
	command.bindPipeline(vk::PipelineBindPoint::eCompute, GetDirectPipeline(family_slot, element_index));
	command.dispatch((dispatch.push.width + 7u) / 8u, (dispatch.push.height + 7u) / 8u, 1u);
	// As Image::Upload leaves it.
	image.Transit(vk::ImageLayout::eGeneral,
	              vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eTransferRead, {}, command);
	image.NoteDirectUpload();
	static std::atomic<uint32_t> noted {0};
	if (noted.fetch_add(1, std::memory_order_relaxed) < 8u) {
		std::printf("detile-direct: guest=0x%016" PRIx64 " %ux%u element=%u family=%u\n",
		            image_info.data.address, info.width, info.height, info.bytes_per_element,
		            family_slot);
	}
	return true;
}

TileManager::Result TileManager::Detile(vk::Buffer tiled, uint64_t tiled_offset,
                                        uint64_t tiled_capacity, uint64_t linear_capacity,
                                        std::span<const GpuTileInfo> infos,
                                        ColorTransform transform) {
	const auto&    limits = m_graphics.GetPhysicalDeviceProperties().limits;
	const uint64_t descriptor_alignment =
	    std::max<uint64_t>(limits.minStorageBufferOffsetAlignment, 4);
	const uint64_t        source_base = tiled_offset & (descriptor_alignment - 1);
	std::vector<Dispatch> dispatches;
	Prepare(false, tiled_capacity, linear_capacity, infos, source_base, 0, dispatches, transform);
	auto scratch = AllocateScratch(Common::AlignUp(linear_capacity, 4));
	DeferRelease(scratch);
	bool no_clear = DetileNoClearOn() && !infos.empty();
	if (no_clear) {
		for (const auto& info: infos) {
			if (info.bytes_per_element < 4u) {
				no_clear = false;
				break;
			}
		}
	}
	if (DetileNoClearOn()) {
		NoteDetileNoClear(no_clear, scratch.size);
	}
	struct SkipClearScope {
		bool prev;
		explicit SkipClearScope(bool enable): prev(t_detile_skip_clear) {
			t_detile_skip_clear = enable;
		}
		~SkipClearScope() { t_detile_skip_clear = prev; }
	} skip_clear_scope(no_clear);
	Record(tiled, tiled_offset, tiled_capacity, scratch.buffer, 0, scratch.size, dispatches,
	       true);
	return {scratch.buffer, 0, linear_capacity, scratch.capacity};
}

void TileManager::Tile(vk::Buffer linear, uint64_t linear_offset, uint64_t linear_capacity,
                       vk::Buffer tiled, uint64_t tiled_offset, uint64_t tiled_capacity,
                       std::span<const GpuTileInfo> infos) {
	const auto&    limits = m_graphics.GetPhysicalDeviceProperties().limits;
	const uint64_t descriptor_alignment =
	    std::max<uint64_t>(limits.minStorageBufferOffsetAlignment, 4);
	const uint64_t        source_base = linear_offset & (descriptor_alignment - 1);
	const uint64_t        target_base = tiled_offset & (descriptor_alignment - 1);
	std::vector<Dispatch> dispatches;
	Prepare(true, tiled_capacity, linear_capacity, infos, source_base, target_base, dispatches);
	Record(linear, linear_offset, linear_capacity, tiled, tiled_offset, tiled_capacity,
	       dispatches, false);
}

void TileManager::TileImage(Image& image, std::span<const vk::BufferImageCopy> regions,
                            vk::Buffer tiled, uint64_t tiled_offset, uint64_t tiled_capacity,
                            uint64_t linear_capacity, std::span<const GpuTileInfo> infos,
                            ColorTransform transform) {
	EXIT_IF(regions.empty());
	const auto&    limits = m_graphics.GetPhysicalDeviceProperties().limits;
	const uint64_t descriptor_alignment =
	    std::max<uint64_t>(limits.minStorageBufferOffsetAlignment, 4);
	const uint64_t        target_base = tiled_offset & (descriptor_alignment - 1);
	std::vector<Dispatch> dispatches;
	// Reserve all stream parameters before creating a scheduler-lived scratch dependency:
	// StreamBuffer::Map is allowed to submit the current tick when it wraps.
	Prepare(true, tiled_capacity, linear_capacity, infos, 0, target_base, dispatches, transform);
	auto linear = AllocateScratch(Common::AlignUp(linear_capacity, 4));
	DeferRelease(linear);
	image.Download(regions, linear.buffer, 0, linear.size, linear.capacity);
	Record(linear.buffer, 0, linear_capacity, tiled, tiled_offset, tiled_capacity,
	       dispatches, false);
}

TileManager::Result TileManager::GetScratchBuffer(uint64_t size) {
	auto scratch = AllocateScratch(Common::AlignUp(size, 4));
	DeferRelease(scratch);
	return {scratch.buffer, 0, scratch.size, scratch.capacity};
}

TileManager::StorageBinding TileManager::BindStorage(Result buffer, uint64_t size) const {
	const auto& limits            = m_graphics.GetPhysicalDeviceProperties().limits;
	const auto  alignment         = std::max<uint64_t>(limits.minStorageBufferOffsetAlignment, 4);
	const auto  descriptor_offset = Common::AlignDown(buffer.offset, alignment);
	const auto  base              = buffer.offset - descriptor_offset;
	EXIT_IF(buffer.buffer == nullptr || size == 0 || buffer.size < size || base > UINT32_MAX ||
	        size > UINT64_MAX - base || base + size > UINT64_MAX - 3);
	const auto range = Common::AlignUp(base + size, 4);
	EXIT_IF(range > limits.maxStorageBufferRange || range > UINT32_MAX);
	return {{buffer.buffer, descriptor_offset, range}, static_cast<uint32_t>(base)};
}

uint32_t TileManager::ConversionRows(uint64_t offset, uint64_t row_stride, uint64_t active,
                                     uint32_t remaining, uint64_t alignment, uint64_t max_range,
                                     uint32_t max_groups) noexcept {
	if (row_stride == 0 || active == 0 || remaining == 0 || alignment == 0 || max_groups == 0) {
		return 0;
	}
	const auto prefix = offset % alignment;
	if (prefix >= max_range || active > max_range - prefix) {
		return 0;
	}
	const auto descriptor_rows = 1 + (max_range - prefix - active) / row_stride;
	return static_cast<uint32_t>(std::min<uint64_t>({remaining, descriptor_rows, max_groups}));
}

void TileManager::ConvertD16(Result source, Result target, D16Direction direction, bool d32,
                             const D16Layout& layout) {
	vk::Pipeline* pipeline_pointer = nullptr;
	if (direction == D16Direction::Promote) {
		pipeline_pointer = d32 ? &m_d16_to_d32 : &m_d16_to_d24;
	} else {
		pipeline_pointer = d32 ? &m_d32_to_d16 : &m_d24_to_d16;
	}
	auto& pipeline = *pipeline_pointer;
	if (pipeline == nullptr) {
		const uint32_t                   value = d32 ? 1u : 0u;
		const vk::SpecializationMapEntry entry {0, 0, sizeof(value)};
		const vk::SpecializationInfo     specialization {1, &entry, sizeof(value), &value};
		const uint32_t*                  code  = nullptr;
		size_t                           words = 0;
		if (direction == D16Direction::Promote) {
			code  = GPU_TILER_PROMOTE_D16_SPV;
			words = std::size(GPU_TILER_PROMOTE_D16_SPV);
		} else {
			code  = GPU_TILER_DEMOTE_D16_SPV;
			words = std::size(GPU_TILER_DEMOTE_D16_SPV);
		}
		const auto module = CompileSPV({code, words}, m_graphics.device);
		vk::PipelineShaderStageCreateInfo stage {};
		stage.stage               = vk::ShaderStageFlagBits::eCompute;
		stage.module              = module;
		stage.pName               = "main";
		stage.pSpecializationInfo = &specialization;
		vk::ComputePipelineCreateInfo create {};
		create.stage  = stage;
		create.layout = m_pipeline_layout;
		const auto result =
		    m_graphics.device.createComputePipelines(nullptr, 1, &create, nullptr, &pipeline);
		m_graphics.device.destroyShaderModule(module, nullptr);
		RequireVulkanSuccess(result, "create D16 conversion pipeline");
	}

	const uint64_t source_element =
	    direction == D16Direction::Promote ? sizeof(uint16_t) : sizeof(uint32_t);
	const uint64_t target_element =
	    direction == D16Direction::Promote ? sizeof(uint32_t) : sizeof(uint16_t);
	const uint64_t source_active = static_cast<uint64_t>(layout.width) * source_element;
	const uint64_t target_active = static_cast<uint64_t>(layout.width) * target_element;
	const auto     required      = [](uint32_t height, uint32_t layers, uint64_t row_stride,
	                                  uint64_t slice_stride, uint64_t active) {
		EXIT_IF(height == 0 || layers == 0 || row_stride < active ||
		        (height - 1) > (UINT64_MAX - active) / row_stride);
		const auto slice = static_cast<uint64_t>(height - 1) * row_stride + active;
		EXIT_IF(slice_stride < slice || (layers - 1) > (UINT64_MAX - slice) / slice_stride);
		return static_cast<uint64_t>(layers - 1) * slice_stride + slice;
	};
	EXIT_IF(layout.width == 0 || layout.source_row_stride > UINT32_MAX ||
	        layout.target_row_stride > UINT32_MAX);
	const auto source_required = required(layout.height, layout.layers, layout.source_row_stride,
	                                      layout.source_slice_stride, source_active);
	const auto target_required = required(layout.height, layout.layers, layout.target_row_stride,
	                                      layout.target_slice_stride, target_active);
	EXIT_IF(source_required > UINT64_MAX - 3 || target_required > UINT64_MAX - 3);
	const auto source_barrier_size = Common::AlignUp(source_required, 4);
	const auto target_barrier_size = Common::AlignUp(target_required, 4);
	EXIT_IF(source.size < source_barrier_size || target.size < target_barrier_size);

	m_scheduler.EndRendering();
	auto                    command = m_scheduler.Current().Handle();
	GpuZones::Mark(command, DrainStats::Zone::Tiler);
	if (DrawResourcesEnabled()) [[unlikely]] {
		NoteGpuOp("tiler-d16", GpuZones::t_key, reinterpret_cast<uint64_t>(static_cast<VkBuffer>(source.buffer)), source.offset, source.size,
		          reinterpret_cast<uint64_t>(static_cast<VkBuffer>(target.buffer)), target.offset, target.size);
	}
	vk::BufferMemoryBarrier barriers[2] {};
	barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[0].buffer              = source.buffer;
	barriers[0].offset              = source.offset;
	barriers[0].size                = source_barrier_size;
	barriers[0].srcAccessMask = vk::AccessFlagBits::eMemoryWrite | vk::AccessFlagBits::eHostWrite |
	                            vk::AccessFlagBits::eTransferWrite |
	                            vk::AccessFlagBits::eShaderWrite;
	barriers[0].dstAccessMask = vk::AccessFlagBits::eShaderRead;
	barriers[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[1].buffer              = target.buffer;
	barriers[1].offset              = target.offset;
	barriers[1].size                = target_barrier_size;
	barriers[1].srcAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite |
	                            vk::AccessFlagBits::eHostWrite |
	                            vk::AccessFlagBits::eTransferWrite |
	                            vk::AccessFlagBits::eShaderWrite;
	barriers[1].dstAccessMask = vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite;
	const bool narrow = TilerBarrierNarrowOn();
	if (narrow) {
		barriers[0].srcAccessMask = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite;
		barriers[1].srcAccessMask = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite;
		const auto src_stages = ActiveTilerBufferStages();
		DrainStats::NoteBarrier("tiler d16", src_stages,
		                        vk::PipelineStageFlagBits::eComputeShader);
		command.pipelineBarrier(src_stages, vk::PipelineStageFlagBits::eComputeShader, {}, 0,
		                        nullptr, 2, barriers, 0, nullptr);
	} else {
		DrainStats::NoteBarrier("tiler d16", vk::PipelineStageFlagBits::eAllCommands | vk::PipelineStageFlagBits::eHost,
		                        vk::PipelineStageFlagBits::eComputeShader);
		command.pipelineBarrier(
		    vk::PipelineStageFlagBits::eAllCommands | vk::PipelineStageFlagBits::eHost,
		    vk::PipelineStageFlagBits::eComputeShader, {}, 0, nullptr, 2, barriers, 0, nullptr);
	}
	command.bindPipeline(vk::PipelineBindPoint::eCompute, pipeline);
	const auto& limits              = m_graphics.GetPhysicalDeviceProperties().limits;
	const auto descriptor_alignment = std::max<uint64_t>(limits.minStorageBufferOffsetAlignment, 4);
	const auto rows_for = [&](Result buffer, uint64_t relative, uint64_t stride, uint64_t active,
	                          uint32_t remaining) {
		EXIT_IF(relative > buffer.size || buffer.offset > UINT64_MAX - relative);
		const auto offset = buffer.offset + relative;
		return ConversionRows(offset, stride, active, remaining, descriptor_alignment,
		                      limits.maxStorageBufferRange, limits.maxComputeWorkGroupCount[1]);
	};
	const auto groups_x = (static_cast<uint64_t>(layout.width) + 63u) / 64u;
	EXIT_IF(groups_x == 0 || groups_x > limits.maxComputeWorkGroupCount[0]);
	for (uint32_t layer = 0; layer < layout.layers; layer++) {
		for (uint32_t row = 0; row < layout.height;) {
			const auto source_relative =
			    layout.source_slice_stride * layer + layout.source_row_stride * row;
			const auto target_relative =
			    layout.target_slice_stride * layer + layout.target_row_stride * row;
			const auto remaining = layout.height - row;
			const auto rows = std::min(rows_for(source, source_relative, layout.source_row_stride,
			                                    source_active, remaining),
			                           rows_for(target, target_relative, layout.target_row_stride,
			                                    target_active, remaining));
			EXIT_IF(rows == 0);
			const auto source_span =
			    static_cast<uint64_t>(rows - 1) * layout.source_row_stride + source_active;
			const auto target_span =
			    static_cast<uint64_t>(rows - 1) * layout.target_row_stride + target_active;
			const auto source_binding = BindStorage(
			    {source.buffer, source.offset + source_relative, source.size - source_relative},
			    source_span);
			const auto target_binding = BindStorage(
			    {target.buffer, target.offset + target_relative, target.size - target_relative},
			    target_span);
			const vk::DescriptorBufferInfo infos[] {
			    source_binding.info,
			    target_binding.info,
			};
			std::array<vk::WriteDescriptorSet, 2> writes {};
			for (uint32_t index = 0; index < writes.size(); index++) {
				writes[index].dstBinding      = index;
				writes[index].descriptorCount = 1;
				writes[index].descriptorType  = vk::DescriptorType::eStorageBuffer;
				writes[index].pBufferInfo     = &infos[index];
			}
			command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, m_pipeline_layout, 0,
			                             static_cast<uint32_t>(writes.size()), writes.data());
			Push push {};
			push.src_base    = source_binding.base;
			push.dst_base    = target_binding.base;
			push.width       = layout.width;
			push.height      = rows;
			push.pitch_bytes = static_cast<uint32_t>(layout.source_row_stride);
			push.slice_bytes = static_cast<uint32_t>(layout.target_row_stride);
			command.pushConstants(m_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0,
			                      sizeof(push), &push);
			command.dispatch(static_cast<uint32_t>(groups_x), rows, 1);
			row += rows;
		}
	}
	barriers[1].srcAccessMask = vk::AccessFlagBits::eShaderWrite;
	if (narrow) {
		barriers[1].dstAccessMask = LaterAccessOr(
		    LaterSite::Tiler,
		    vk::AccessFlagBits::eTransferRead | vk::AccessFlagBits::eShaderRead |
		        vk::AccessFlagBits::eUniformRead | vk::AccessFlagBits::eVertexAttributeRead |
		        vk::AccessFlagBits::eIndexRead | vk::AccessFlagBits::eIndirectCommandRead);
		const auto dst_stages = ActiveTilerBufferStages();
		command.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, dst_stages, {}, 0,
		                        nullptr, 1, &barriers[1], 0, nullptr);
		DrainStats::NoteBarrier("tiler d16", vk::PipelineStageFlagBits::eComputeShader, dst_stages);
	} else {
		barriers[1].dstAccessMask =
		    LaterAccessOr(LaterSite::Tiler, vk::AccessFlagBits::eTransferRead | vk::AccessFlagBits::eMemoryRead);
		command.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader,
		                        vk::PipelineStageFlagBits::eAllCommands, {}, 0, nullptr, 1,
		                        &barriers[1], 0, nullptr);
		DrainStats::NoteBarrier("tiler d16", vk::PipelineStageFlagBits::eComputeShader,
		                        vk::PipelineStageFlagBits::eAllCommands);
	}
}

void TileManager::TransformColor(Result input, Result output, ColorTransform transform,
                                 bool to_host) {
	uint32_t element_bytes = 0;
	switch (transform) {
		case ColorTransform::SwapBgra16: element_bytes = 8; break;
		case ColorTransform::Reverse10_11_11: element_bytes = 4; break;
		default: EXIT("invalid color transform\n");
	}
	EXIT_IF(input.size == 0 || input.size % element_bytes != 0 ||
	        input.size / element_bytes > UINT32_MAX ||
	        output.size < input.size);
	const auto pixels = static_cast<uint32_t>(input.size / element_bytes);
	if (m_color_transform == nullptr) {
		const auto module = CompileSPV(GPU_TILER_COLOR_TRANSFORM_SPV, m_graphics.device);
		vk::PipelineShaderStageCreateInfo stage {};
		stage.stage  = vk::ShaderStageFlagBits::eCompute;
		stage.module = module;
		stage.pName  = "main";
		vk::ComputePipelineCreateInfo create {};
		create.stage  = stage;
		create.layout = m_pipeline_layout;
		const auto result =
		    m_graphics.device.createComputePipelines(nullptr, 1, &create, nullptr, &m_color_transform);
		m_graphics.device.destroyShaderModule(module, nullptr);
		RequireVulkanSuccess(result, "create color transform pipeline");
	}
	const auto input_binding  = BindStorage(input, input.size);
	const auto output_binding = BindStorage(output, input.size);

	const vk::DescriptorBufferInfo infos[] {
	    input_binding.info,
	    output_binding.info,
	};
	std::array<vk::WriteDescriptorSet, 2> writes {};
	for (uint32_t index = 0; index < writes.size(); index++) {
		writes[index].dstBinding      = index;
		writes[index].descriptorCount = 1;
		writes[index].descriptorType  = vk::DescriptorType::eStorageBuffer;
		writes[index].pBufferInfo     = &infos[index];
	}
	vk::BufferMemoryBarrier barriers[2] {};
	for (uint32_t index = 0; index < 2; index++) {
		barriers[index].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barriers[index].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barriers[index].buffer              = infos[index].buffer;
		barriers[index].offset              = infos[index].offset;
		barriers[index].size                = infos[index].range;
	}
	barriers[0].srcAccessMask = vk::AccessFlagBits::eMemoryWrite | vk::AccessFlagBits::eHostWrite |
	                            vk::AccessFlagBits::eShaderWrite;
	barriers[0].dstAccessMask = vk::AccessFlagBits::eShaderRead;
	barriers[1].srcAccessMask = vk::AccessFlagBits::eMemoryRead;
	barriers[1].dstAccessMask = vk::AccessFlagBits::eShaderWrite;
	m_scheduler.EndRendering();
	auto command = m_scheduler.Current().Handle();
	GpuZones::Mark(command, DrainStats::Zone::Tiler);
	if (DrawResourcesEnabled()) [[unlikely]] {
		NoteGpuOp("tiler-TransformColor", GpuZones::t_key, reinterpret_cast<uint64_t>(static_cast<VkBuffer>(infos[0].buffer)), infos[0].offset, infos[0].range,
		          reinterpret_cast<uint64_t>(static_cast<VkBuffer>(infos[1].buffer)), infos[1].offset, infos[1].range);
	}
	if (TilerBarrierNarrowOn()) {
		barriers[0].srcAccessMask = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite;
		barriers[1].srcAccessMask = vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite;
		const auto src_stages = ActiveTilerBufferStages();
		DrainStats::NoteBarrier("tiler color-transform", src_stages,
		                        vk::PipelineStageFlagBits::eComputeShader);
		command.pipelineBarrier(src_stages, vk::PipelineStageFlagBits::eComputeShader, {}, 0,
		                        nullptr, 2, barriers, 0, nullptr);
	} else {
		DrainStats::NoteBarrier("tiler color-transform",
		                        vk::PipelineStageFlagBits::eAllCommands | vk::PipelineStageFlagBits::eHost,
		                        vk::PipelineStageFlagBits::eComputeShader);
		command.pipelineBarrier(
		    vk::PipelineStageFlagBits::eAllCommands | vk::PipelineStageFlagBits::eHost,
		    vk::PipelineStageFlagBits::eComputeShader, {}, 0, nullptr, 2, barriers, 0, nullptr);
	}
	command.bindPipeline(vk::PipelineBindPoint::eCompute, m_color_transform);
	command.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, m_pipeline_layout, 0,
	                             static_cast<uint32_t>(writes.size()), writes.data());
	Push push {};
	push.src_base        = input_binding.base;
	push.dst_base        = output_binding.base;
	push.width           = pixels;
	push.color_transform = static_cast<uint32_t>(transform);
	push.to_host         = to_host;
	command.pushConstants(m_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(push),
	                      &push);
	command.dispatch((pixels + 63u) / 64u, 1, 1);
	barriers[1].srcAccessMask = vk::AccessFlagBits::eShaderWrite;
	barriers[1].dstAccessMask = vk::AccessFlagBits::eTransferRead;
	DrainStats::NoteBarrier("tiler color-transform", vk::PipelineStageFlagBits::eComputeShader,
	                        vk::PipelineStageFlagBits::eTransfer);
	command.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader,
	                        vk::PipelineStageFlagBits::eTransfer, {}, 0, nullptr, 1, &barriers[1],
	                        0, nullptr);
}

TileManager::Result TileManager::TransformColor(Result input, ColorTransform transform,
                                                bool to_host) {
	auto output = AllocateScratch(input.size);
	DeferRelease(output);
	Result result {output.buffer, 0, output.size, output.capacity};
	TransformColor(input, result, transform, to_host);
	return result;
}

} // namespace Libs::Graphics
