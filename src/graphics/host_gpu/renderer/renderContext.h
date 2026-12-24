// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_RENDERCONTEXT_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_RENDERCONTEXT_H_

#include "common/abi.h"
#include "common/assert.h"
#include "common/common.h"
#include "common/threads.h"
#include "graphics/host_gpu/pageManager.h"
#include "graphics/host_gpu/rangeSet.h"
#include "graphics/host_gpu/renderer/cache/bufferCache.h"
#include "graphics/host_gpu/renderer/cache/samplerCache.h"
#include "graphics/host_gpu/renderer/cache/textureCache.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/forkJoin.h"
#include "graphics/host_gpu/renderer/pipeline/bindlessTable.h"
#include "graphics/host_gpu/renderer/pipeline/descriptorHeap.h"
#include "graphics/host_gpu/renderer/pipeline/pipelineCache.h"
#include "kernel/eventQueue.h"

#include <array>
#include <atomic>
#include <memory>
#include <shared_mutex>
#include <vector>

namespace Libs::VideoOut {
class VideoOutDriver;
}

namespace Libs::Graphics {

class GuestGpu;

// The game re-read the same large file several times in a row: a texture streamer asked to keep
// more than it can fit (see RenderContext::ReportMipStats).
void NoteStreamingThrash() noexcept;

inline thread_local RenderExecutor* t_fork_executor = nullptr;

class RenderContext {
public:
	explicit RenderContext(GraphicContext& graphics);
	~RenderContext();
	KYTY_CLASS_NO_COPY(RenderContext);

	[[nodiscard]] GraphicContext&           GetGraphics() const noexcept { return m_graphics; }
	void                                    InitializeGpu(VideoOut::VideoOutDriver* video_out);
	void                                    ShutdownGpu();
	[[nodiscard]] GuestGpu&                 GetGpu() const;
	[[nodiscard]] VideoOut::VideoOutDriver& GetVideoOut() const;

	Common::Mutex&      GetMutex() { return m_mutex; }
	CommandScheduler&   GetCommandScheduler() { return m_command_scheduler; }
	PipelineCache&      GetPipelineCache() { return m_pipeline_cache; }
	// The fork lane has its own heap (pools and sets are not shared between threads).
	DescriptorHeap&     GetDescriptorHeap() {
		return g_fork_on && t_fork_executor != nullptr
		           ? *m_fork_descriptor_heap[t_fork_executor == m_fork_executor[0].get() ? 0u : 1u]
		           : m_descriptor_heap;
	}
	// GPU thread, before the first fork: creates the fork lane's heap.
	void                EnsureForkResources(uint32_t lanes = 1);
	SamplerCache&       GetSamplerCache() { return m_sampler_cache; }
	BufferCache&        GetBufferCache() { return m_buffer_cache; }
	PageManager&        GetPageManager() { return m_page_manager; }
	// func(begin, end) for each GPU-visible range (KYTY_FRAME_CAPTURE).
	template <typename Func>
	void ForEachMappedRange(Func&& func) const {
		std::shared_lock lock(m_mapped_ranges_mutex);
		m_mapped_ranges.ForEach(func);
	}
	TextureCache&       GetTextureCache() { return m_texture_cache; }
	BindlessTable&      GetBindlessTable() { return m_bindless_table; }
	// The executor this thread's draws go to: the fork lane's while t_fork_executor is set
	// (KYTY_FORK_DRAWS, see forkJoin.h), else the GPU thread's.
	RenderExecutor&     GetRenderExecutor() {
		return g_fork_on && t_fork_executor != nullptr ? *t_fork_executor : m_render_executor;
	}
	RenderExecutor&     GetForkExecutor(uint32_t lane = 0) { return *m_fork_executor[lane]; }

	[[nodiscard]] bool HandleFault(PageFaultAccess access, uint64_t fault_vaddr) noexcept;
	[[nodiscard]] bool InvalidateMemory(uint64_t vaddr, uint64_t size);
	[[nodiscard]] bool IsMapped(uint64_t vaddr, uint64_t size) const noexcept;
	void               MapMemory(uint64_t vaddr, uint64_t size);
	void               UnmapMemory(uint64_t vaddr, uint64_t size);
	// KYTY_DEBUG_UNMAP_TEST=<n>: frees and maps n cached blocks a frame, for replays (which hold no
	// unmaps), and reports guest bytes that change after the unmap returned. GPU thread.
	void               DebugUnmapTest();
	void               PrepareBda();
	// Starts a new epoch for PrepareBda (see there): the next draw that reads memory through
	// addresses uploads every CPU write made so far.
	void AdvanceBdaEpoch() noexcept { m_bda_epoch.fetch_add(1, std::memory_order_release); }
	// The current epoch, or 0 while epochs are off (KYTY_DEBUG_BDA_EPOCH=0 and its A/B).
	[[nodiscard]] uint64_t CurrentBdaEpoch() const noexcept;
	// The GPU thread wrote guest memory itself: a page that is not write-protected takes the
	// write without a fault, so the write starts an epoch.
	void AdvanceBdaEpochForGpuWrite() noexcept;
	// Counts a draw's sampled texture in its mip statistics counter (the descriptor's
	// MIP_STATS_CNT_ID) for the next GET_LOD_STATS report (Thread_Gpu only). `clamped`: the
	// descriptor raises the minimum LOD (MIN_LOD), so the draw's samples may be clamped.
	void MarkMipStatsCounter(uint32_t id, bool clamped) noexcept {
		const auto bit = uint64_t {1} << (id % 64u);
		if (g_fork_on && t_fork != nullptr) [[unlikely]] {
			// The fork worker's marks reach the context at the join (OrMipStats).
			t_fork->mip_counters[(id / 64u) & 3u] |= bit;
			if (clamped) {
				t_fork->mip_clamped[(id / 64u) & 3u] |= bit;
			}
			return;
		}
		m_mip_stats_counters[(id / 64u) & 3u] |= bit;
		if (clamped) {
			m_mip_stats_clamped[(id / 64u) & 3u] |= bit;
		}
	}
	// Writes a GET_LOD_STATS report of `size` bytes to `dst` (see there), then starts counting
	// anew if `reset`.
	void OrMipStats(uint32_t word, uint64_t counters, uint64_t clamped) noexcept {
		m_mip_stats_counters[word & 3u] |= counters;
		m_mip_stats_clamped[word & 3u] |= clamped;
	}
	void ReportMipStats(void* dst, uint32_t size, bool reset);
	void TickFrame();
	void RunGarbageCollector(bool on_flip = false);

	void AddInterruptEq(LibKernel::EventQueue::KernelEqueue eq, int event_id);
	void DeleteInterruptEq(LibKernel::EventQueue::KernelEqueue eq, int event_id);
	void TriggerInterrupt(int event_id, uint32_t context_id);

private:
	struct InterruptEqRegistration {
		LibKernel::EventQueue::KernelEqueue eq       = LibKernel::EventQueue::KERNEL_EQUEUE_INVALID;
		int                                 event_id = 0;
	};

	GraphicContext&           m_graphics;
	Common::Mutex             m_mutex;
	RenderExecutor            m_render_executor;
	CommandScheduler          m_command_scheduler;
	DescriptorHeap            m_descriptor_heap;
	PipelineCache             m_pipeline_cache;
	SamplerCache              m_sampler_cache;
	PageManager               m_page_manager;
	BufferCache               m_buffer_cache;
	TextureCache              m_texture_cache;
	BindlessTable             m_bindless_table;
	mutable std::shared_mutex m_mapped_ranges_mutex;
	RangeSet                  m_mapped_ranges;
	std::unique_ptr<GuestGpu> m_gpu;
	VideoOut::VideoOutDriver* m_video_out = nullptr;
	bool                      m_fault_process_pending = false;

public:
	// KYTY_FORK_DRAWS: a draw of the fork worker used addresses shader-side (see PrepareBda).
	void NoteForkUsedBda() noexcept { m_fault_process_pending = true; }

private:
	bool                      m_flip_since_fault_scan = false;
	// PrepareBda's current epoch and the epoch of its last synchronization (Thread_Gpu only).
	std::atomic<uint64_t>     m_bda_epoch {1};
	uint64_t                  m_bda_synced_epoch = 0;
	// Mip statistics (Thread_Gpu only): the counters sampled since the last report, one bit each,
	// the reports made, the last report in which each counter, and any, was sampled, and when the
	// current relief from a streaming thrash ends (0: none) and the next may start (steady_clock
	// ticks).
	std::array<uint64_t, 4>   m_mip_stats_counters {};
	// The counters sampled through a descriptor with a raised minimum LOD since the last reset.
	std::array<uint64_t, 4>   m_mip_stats_clamped {};
	uint64_t                  m_mip_stats_reports         = 0;
	uint64_t                  m_mip_stats_last_marked_any = 0;
	std::array<uint64_t, 256> m_mip_stats_last_marked {};
	int64_t                   m_mip_stats_relief_end = 0;
	int64_t                   m_mip_stats_rearm_time = 0;

	Common::Mutex                        m_interrupt_mutex;
	std::vector<InterruptEqRegistration> m_interrupt_eqs;
	// KYTY_FORK_DRAWS (EnsureForkResources). Last: nothing else moves with the switch off.
	std::array<std::unique_ptr<RenderExecutor>, ForkLanes> m_fork_executor;
	std::array<std::unique_ptr<DescriptorHeap>, ForkLanes> m_fork_descriptor_heap;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_RENDERCONTEXT_H_
