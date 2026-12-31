// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/hitStats.h"
#include "graphics/host_gpu/renderer/passCensus.h"
#include "graphics/host_gpu/renderer/renderContext.h"

#include "common/assert.h"
#include "common/debugCounters.h"
#include "common/latencyMeter.h"
#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/stallPoint.h"
#include "common/switches.h"
#include "graphics/frameCapture.h"
#include "graphics/frameReplay.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/renderer/frameCensus.h"
#include "graphics/host_gpu/renderer/threadSampler.h"
#include "graphics/presentation/videoOut.h"
#include "libs/errno.h"

#include <algorithm>
#include <cstring>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace Libs::Graphics {

RenderContext::RenderContext(GraphicContext& graphics)
    : m_graphics(graphics), m_render_executor(*this), m_command_scheduler(*this, graphics),
      m_descriptor_heap(graphics, m_command_scheduler.GetMasterSemaphore()),
      m_pipeline_cache(graphics), m_sampler_cache(graphics),
      m_buffer_cache(graphics, m_command_scheduler, m_page_manager, m_texture_cache),
      m_texture_cache(graphics, m_command_scheduler, m_page_manager, m_buffer_cache),
      m_bindless_table(graphics, m_command_scheduler) {
	EXIT_NOT_IMPLEMENTED(!Common::Thread::IsMainThread());
	if (Config::AsyncSubmitEnabled()) {
		// vkQueueSubmit was about 40% of Thread_Gpu in Astro Bot; a queue thread takes it over.
		m_command_scheduler.EnableAsyncSubmit();
		// KYTY_ASYNC_QUEUE=1 (when the device has the queues for it, see VulkanCreateDevice).
		m_command_scheduler.EnableAsyncQueue();
	}
	DescriptorHeap::WatchClassicSets();
	m_texture_cache.on_bindless_unregister = [this](ImageId id) {
		m_bindless_table.OnImageUnregistered(id);
	};
	m_pipeline_cache.OnContextReady();
	FrameCapture::Install(this);
	FrameReplay::Install(this);
}

RenderContext::~RenderContext() {
	FrameReplay::Install(nullptr);
	FrameCapture::Install(nullptr);
	ShutdownGpu();
	m_command_scheduler.Shutdown();
}

void RenderContext::InitializeGpu(VideoOut::VideoOutDriver* video_out) {
	EXIT_IF(m_gpu != nullptr);
	m_video_out = video_out;
	m_gpu       = std::make_unique<GuestGpu>(*this);
}

void RenderContext::ShutdownGpu() {
	if (m_gpu != nullptr) {
		m_gpu->Shutdown();
		m_gpu.reset();
	}
	if (m_video_out != nullptr) {
		if (m_command_scheduler.Active()) {
			m_command_scheduler.Finish();
		}
		m_command_scheduler.DrainPriorityOperations();
		m_video_out = nullptr;
	}
}

GuestGpu& RenderContext::GetGpu() const {
	EXIT_IF(m_gpu == nullptr);
	return *m_gpu;
}

VideoOut::VideoOutDriver& RenderContext::GetVideoOut() const {
	EXIT_IF(m_video_out == nullptr);
	return *m_video_out;
}

// The context whose m_mapped_ranges_mutex the thread holds (PrepareBda). A fault on the way asks
// IsMapped again, and taking a shared lock twice waits forever once a writer waits in between.
static thread_local const RenderContext* t_reads_mapped_ranges = nullptr;

bool RenderContext::HandleFault(PageFaultAccess access, uint64_t fault_vaddr) noexcept {
	// KYTY_FORK_DRAWS: a fault can need the GPU thread, the GPU, and callbacks behind both, so the
	// GPU thread must not wait for its fork worker while that one is in here.
	const Common::StallScope stall("game memory (a page fault)");
	// The host reports the faulting byte, not the instruction's access width. Both caches
	// resolve its page; guessing a width can cross the end of a valid guest mapping.
	constexpr uint64_t fault_size = 1;
	if (!IsMapped(fault_vaddr, fault_size)) {
		return false;
	}
	GuestGpu::DrainSplitBackendIfCpThread();
	const bool gpu_thread = GuestGpu::IsGpuThread();
	if (FrameCapture::IsActive()) [[unlikely]] {
		// The capture's own write watcher: lifted, the write goes on (another watcher faults again).
		if (access == PageFaultAccess::Write && FrameCapture::OnWriteFault(fault_vaddr)) {
			return true;
		}
		if (!gpu_thread && m_buffer_cache.IsPageGpuDirtyHint(fault_vaddr)) {
			FrameCapture::OnGpuReadback(fault_vaddr, access == PageFaultAccess::Write);
		}
	}
	struct SiteTimer {
		bool                                  enabled;
		bool                                  write;
		uint64_t                              address;
		std::chrono::steady_clock::time_point start;
		~SiteTimer() {
			if (enabled) {
				const auto end     = std::chrono::steady_clock::now();
				const auto elapsed = end - start;
				DrainStats::RecordFaultSite(
				    DrainStats::t_fault_pc, address, write,
				    static_cast<uint64_t>(
				        std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()),
				    DrainStats::SteadyTime(end));
			}
		}
	} site_timer {DrainStats::Enabled(), access == PageFaultAccess::Write, fault_vaddr,
	              DrainStats::Enabled() ? std::chrono::steady_clock::now()
	                                    : std::chrono::steady_clock::time_point {}};
	if (access == PageFaultAccess::Write) {
		DrainStats::ReasonScope reason(gpu_thread ? DrainStats::Reason::GpuThreadWriteFault
		                                          : DrainStats::Reason::GuestWriteFault);
		RecordUpload(UploadSource::Fault, fault_vaddr, 0x1000);
		m_buffer_cache.InvalidateMemory(fault_vaddr, fault_size);
		m_buffer_cache.ExpandWriteFault(fault_vaddr);
		m_texture_cache.InvalidateMemory(fault_vaddr, fault_size);
		if (gpu_thread) {
			// The command stream writes this (WRITE_DATA, fills): later draws must see it.
			AdvanceBdaEpoch();
		}
	} else {
		DrainStats::ReasonScope reason(gpu_thread ? DrainStats::Reason::GpuThreadReadFault
		                                          : DrainStats::Reason::GuestReadFault);
		if (gpu_thread) {
			DrainStats::NoteQueueReadFault(fault_vaddr);
			m_buffer_cache.NoteReadSiteFault(fault_vaddr);
		}
		m_buffer_cache.ReadMemory(fault_vaddr, fault_size);
	}
	return true;
}

bool RenderContext::InvalidateMemory(uint64_t vaddr, uint64_t size) {
	if (!IsMapped(vaddr, size)) {
		return false;
	}
	if (FrameCapture::IsArmedOrActive()) [[unlikely]] {
		FrameCapture::OnHostWrite(vaddr, size);
	}
	DrainStats::ReasonScope reason(DrainStats::Reason::KernelInvalidate);
	RecordUpload(UploadSource::Kernel, vaddr, size);
	m_buffer_cache.InvalidateMemory(vaddr, size);
	m_texture_cache.InvalidateMemory(vaddr, size);
	AdvanceBdaEpoch();
	return true;
}

bool RenderContext::IsMapped(uint64_t vaddr, uint64_t size) const noexcept {
	if (!GuestRange {vaddr, size}.Valid()) {
		return false;
	}
	if (t_reads_mapped_ranges == this) [[unlikely]] {
		return m_mapped_ranges.Contains(vaddr, size);
	}
	std::shared_lock lock(m_mapped_ranges_mutex);
	return m_mapped_ranges.Contains(vaddr, size);
}

void RenderContext::MapMemory(uint64_t vaddr, uint64_t size) {
	{
		std::lock_guard lock(m_mapped_ranges_mutex);
		m_mapped_ranges.Add(vaddr, size);
		m_buffer_cache.PublishBdaHints(vaddr, size);
		AdvanceBdaEpoch();
	}
	if (FrameCapture::IsArmedOrActive()) [[unlikely]] {
		FrameCapture::OnMap(vaddr, size);
	}
}

// KYTY_UNMAP_SKIP_DRAIN=1: an unmap of memory no buffer or image owns skips the GPU drain
// (upstream e6fce45d). Off by default until a measurement backs it.
static bool UnmapSkipDrainEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_UNMAP_SKIP_DRAIN");
		return text != nullptr && std::strcmp(text, "1") == 0;
	}();
	return enabled;
}

// guest_gpu/graphicsRun.cpp: labels waiting to be written at GPU completion (KYTY_EOP_LABEL_AT_GPU).
bool EopLabelsPending() noexcept;
bool EopLabelsPendingIn(uint64_t address, uint64_t size);

void RenderContext::UnmapMemory(uint64_t vaddr, uint64_t size) {
	if (!GuestRange {vaddr, size}.Valid()) {
		return;
	}
	{
		// Memory the GPU never mapped holds no cache entries: HandleFault and
		// InvalidateMemory gate on the same set. Skip the full GPU drain for it.
		std::shared_lock lock(m_mapped_ranges_mutex);
		if (!m_mapped_ranges.Intersects(vaddr, size)) {
			return;
		}
	}
	if (FrameCapture::IsArmedOrActive()) [[unlikely]] {
		FrameCapture::OnUnmap(vaddr, size);
	}
	if (CommandScheduler::InDeferredOperation()) {
		EXIT("unsupported memory unmap from an asynchronous GPU completion, "
		     "addr=0x%016" PRIx64 " size=0x%016" PRIx64 "\n",
		     vaddr, size);
	}
	const auto unmap = [this, vaddr, size] {
		DrainStats::ReasonScope reason(DrainStats::Reason::Unmap);
		// Check cache ownership on the GPU thread. Guest-memory callbacks can still
		// access a range with no cached data, so they must finish before it is unmapped.
		bool drain = m_command_scheduler.Active() &&
		             (!UnmapSkipDrainEnabled() || m_buffer_cache.IsRegionRegistered(vaddr, size) ||
		              m_texture_cache.IsRegionRegistered(vaddr, size) ||
		              m_command_scheduler.HasPendingPriorityOperations());
		// KYTY_UNMAP_DRAIN_NEEDED=1 (with KYTY_UNMAP_SKIP_DRAIN=1): cached memory drains only when
		// the GPU wrote it or still has to publish it: GPU-written buffer bytes or a download in
		// flight, images the GPU writes (targets, storage) or downloads, or pending priority
		// operations (as KytyPS5-GTA). Queued GPU work reads only host copies, and the buffers and
		// images freed here are destroyed two ticks later (DeleteBuffer, DeleteImage), after that
		// work. ~40 drains a second at 3-5 ms cost the title fights 3-5 ms a frame (2026-12-04).
		// KYTY_DEBUG_AB=unmapdrain alternates with the rule above.
		// =2: pending priority operations drain only for labels. The others that write guest memory
		// are downloads, which the buffer and image checks find by address; the rest are flips and
		// interrupts. The upload helper may still be reading the range, so a skipped drain joins it.
		// =3: waits only for work that still writes guest bytes of this range. A buffer download in
		// flight: its own tick. GPU-written buffer bytes: InvalidateMemory downloads them and waits
		// for that. GPU-written images are dropped without a download, and stay alive for queued work
		// as any replaced image does (DeleteImage). A label or an image download here: full drain.
		static const int needed_rule = [] {
			const char* text = KYTY_GETENV("KYTY_UNMAP_DRAIN_NEEDED");
			return text == nullptr ? 0 : std::strcmp(text, "1") == 0 ? 1 : std::strcmp(text, "2") == 0 ? 2
			       : std::strcmp(text, "3") == 0 ? 3 : 0;
		}();
		static const bool ab = AbSelected("unmapdrain");
		const bool rule_on = needed_rule != 0 && UnmapSkipDrainEnabled() && !(ab && AbFeatureOff());
		if (drain && rule_on && needed_rule == 3) {
			const bool image_download = m_texture_cache.HasPendingDownload(
			    Common::AlignDown(vaddr, TRACKER_PAGE_SIZE),
			    Common::AlignUp(vaddr + size, TRACKER_PAGE_SIZE) - Common::AlignDown(vaddr, TRACKER_PAGE_SIZE));
			const bool label = EopLabelsPendingIn(vaddr, size);
			drain            = image_download || label;
			const auto tick  = drain ? 0 : m_buffer_cache.InFlightTick(vaddr, size);
			const bool gpu   = !drain && m_buffer_cache.IsRegionGpuModified(vaddr, size);
			const bool image = !drain && !m_texture_cache.OnlyCpuWrittenImages(vaddr, size);
			if (image) {
				// A target of the open pass may go: end it, as the drain's submission did.
				m_command_scheduler.EndRendering();
			}
			if (tick != 0) {
				m_command_scheduler.Wait(tick);
				m_command_scheduler.WaitPriorityOperations(tick);
			}
			// One line every 2000 cached unmaps. A range can count as download and as gpu-written.
			static std::array<uint64_t, 6> counts {}; // GPU thread, and the teardown after it.
			counts[0]++;
			counts[1] += image_download ? 1 : 0;
			counts[2] += label ? 1 : 0;
			counts[3] += tick != 0 ? 1 : 0;
			counts[4] += gpu ? 1 : 0;
			counts[5] += image ? 1 : 0;
			if (counts[0] % 2000 == 0) {
				std::printf("unmap-wait: %" PRIu64 " cached unmaps: drained image-download=%" PRIu64 " label=%" PRIu64
				            ", waited download=%" PRIu64 ", gpu-written bytes=%" PRIu64
				            ", gpu-written images dropped=%" PRIu64 "\n",
				            counts[0], counts[1], counts[2], counts[3], counts[4], counts[5]);
				std::fflush(stdout);
			}
		} else if (drain && rule_on) {
			const bool buffers = m_buffer_cache.UnmapNeedsDrain(vaddr, size);
			const bool images  = !buffers && !m_texture_cache.OnlyCpuWrittenImages(vaddr, size);
			const bool pending = !buffers && !images &&
			                     (needed_rule == 2 ? EopLabelsPending()
			                                       : m_command_scheduler.HasPendingPriorityOperations());
			drain              = buffers || images || pending;
			// One line every 2000 cached unmaps: why they drained.
			static std::atomic<uint64_t> counts[4] {};
			counts[buffers ? 0 : images ? 1 : pending ? 2 : 3].fetch_add(1, std::memory_order_relaxed);
			if (const auto n = counts[0] + counts[1] + counts[2] + counts[3]; n % 2000 == 0) {
				std::printf("unmap-drain: %llu cached unmaps: drained buffers=%llu images=%llu priority=%llu, "
				            "skipped=%llu\n",
				            static_cast<unsigned long long>(n), static_cast<unsigned long long>(counts[0].load()),
				            static_cast<unsigned long long>(counts[1].load()),
				            static_cast<unsigned long long>(counts[2].load()),
				            static_cast<unsigned long long>(counts[3].load()));
				std::fflush(stdout);
			}
		}
		if (drain) {
			const auto tick = m_command_scheduler.CurrentTick();
			m_command_scheduler.Finish();
			m_command_scheduler.WaitPriorityOperations(tick);
		} else if (needed_rule >= 2) {
			JoinAsyncUploads();
		}
		m_buffer_cache.InvalidateMemory(vaddr, size);
		m_texture_cache.UnmapMemory(vaddr, size);
		std::lock_guard lock(m_mapped_ranges_mutex);
		m_mapped_ranges.Subtract(vaddr, size);
		AdvanceBdaEpoch();
	};
	// Shutdown still owns the GPU while queued rendering drains, but its command lane no
	// longer accepts external work. Use the guest GPU's state for the teardown route.
	if (m_gpu == nullptr || m_gpu->IsStopping()) {
		unmap();
		return;
	}
	m_gpu->SendCommandSync(unmap);
}

void RenderContext::DebugUnmapTest() {
	static const uint32_t per_frame = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_UNMAP_TEST");
		return text == nullptr ? 0u : static_cast<uint32_t>(std::strtoul(text, nullptr, 10));
	}();
	if (per_frame == 0) [[likely]] {
		return;
	}
	constexpr uint64_t Block = 64ull * 1024ull;
	static uint64_t    random = 1, tested = 0, changed = 0, gpu_written = 0, ns = 0;
	static uint32_t    frames = 0;
	std::vector<std::pair<uint64_t, uint64_t>> ranges;
	uint64_t                                   blocks = 0;
	{
		std::shared_lock lock(m_mapped_ranges_mutex);
		m_mapped_ranges.ForEach([&](uint64_t begin, uint64_t end) {
			begin = Common::AlignUp(begin, Block);
			end   = Common::AlignDown(end, Block);
			if (begin < end) {
				ranges.emplace_back(begin, end);
				blocks += (end - begin) / Block;
			}
		});
	}
	std::vector<uint8_t> before(Block);
	for (uint32_t done = 0, tries = 0; blocks != 0 && done < per_frame && tries < 4096; tries++) {
		random        = random * 6364136223846793005ull + 1442695040888963407ull;
		uint64_t pick = (random >> 20u) % blocks;
		uint64_t address = 0;
		for (const auto& [begin, end]: ranges) {
			const auto count = (end - begin) / Block;
			if (pick < count) {
				address = begin + pick * Block;
				break;
			}
			pick -= count;
		}
		const bool gpu = m_buffer_cache.UnmapNeedsDrain(address, Block) ||
		                 !m_texture_cache.OnlyCpuWrittenImages(address, Block);
		// Three of four tests take blocks the GPU wrote: the others never had to wait.
		if (!(gpu || ((random >> 60u) < 4u && m_buffer_cache.IsRegionRegistered(address, Block)))) {
			continue;
		}
		done++;
		tested++;
		gpu_written += gpu ? 1 : 0;
		const auto start = std::chrono::steady_clock::now();
		UnmapMemory(address, Block);
		ns += static_cast<uint64_t>(
		    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
		// What the caller frees must not be written any more: drain, and look again.
		std::memcpy(before.data(), reinterpret_cast<const void*>(address), Block);
		const auto tick = m_command_scheduler.CurrentTick();
		m_command_scheduler.Finish();
		m_command_scheduler.WaitPriorityOperations(tick);
		if (std::memcmp(before.data(), reinterpret_cast<const void*>(address), Block) != 0) {
			changed++;
			std::printf("unmap-test: bytes at 0x%016" PRIx64 " changed after the unmap\n", address);
		}
		MapMemory(address, Block);
	}
	if (++frames % 30 == 0) {
		std::printf("unmap-test: %u frames, %" PRIu64 " unmaps (%" PRIu64 " GPU-written), %" PRIu64
		            " changed afterwards, %.1f us each\n",
		            frames, tested, gpu_written, changed, static_cast<double>(ns) / 1e3 / static_cast<double>(std::max<uint64_t>(tested, 1)));
		std::fflush(stdout);
	}
}

// KYTY_DEBUG_BDA_EPOCH=0 synchronizes before every draw that reads memory through addresses;
// KYTY_DEBUG_AB=bdaepoch alternates.
static bool BdaEpochEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_BDA_EPOCH");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	static const bool ab = AbSelected("bdaepoch");
	return enabled && !(ab && AbFeatureOff());
}

void RenderContext::EnsureForkResources(uint32_t lanes) {
	for (uint32_t lane = 0; lane < lanes && lane < ForkLanes; lane++) {
		if (m_fork_executor[lane] == nullptr) {
			m_fork_executor[lane] = std::make_unique<RenderExecutor>(*this);
		}
		if (m_fork_descriptor_heap[lane] == nullptr) {
			m_fork_descriptor_heap[lane] = std::make_unique<DescriptorHeap>(
			    m_graphics, m_command_scheduler.GetMasterSemaphore());
		}
	}
	m_buffer_cache.EnsureForkStream(lanes);
}

uint64_t RenderContext::CurrentBdaEpoch() const noexcept {
	return BdaEpochEnabled() ? m_bda_epoch.load(std::memory_order_acquire) : 0;
}

// KYTY_DEBUG_AB=cpwrite alternates.
void RenderContext::AdvanceBdaEpochForGpuWrite() noexcept {
	static const bool ab = AbSelected("cpwrite");
	if (!(ab && AbFeatureOff())) {
		AdvanceBdaEpoch();
	}
}

// Draws reading memory through addresses must see the CPU writes made before their submission,
// so the first such draw of each epoch uploads every CPU-dirty page. Meanwhile guest threads keep
// writing later frames' data (Astro Bot's Sky Garden faults about 150k pages/s): uploading and
// re-protecting those pages before every such draw only brings the next fault sooner, since no
// draw of this submission may read them. Everything that can make newer CPU writes visible to
// later draws starts an epoch: a submission starting or resuming, packets that read guest memory
// (waits, conditions, predication), new page-table entries (buffer registration), GPU mappings,
// kernel invalidations and the GPU thread's own writes.
void RenderContext::PrepareBda() {
	if (ForkReadOnly()) [[unlikely]] {
		// The read-only fork worker: only when nothing is to synchronize.
		if (m_bda_epoch.load(std::memory_order_acquire) != m_bda_synced_epoch || !BdaEpochEnabled()) {
			ForkGuard("address sync");
		}
		t_fork->used_bda = true;
		return;
	}
	RecordUpload(UploadSource::BdaPass, 0, 0);
	m_fault_process_pending = true;
	const auto epoch        = m_bda_epoch.load(std::memory_order_acquire);
	if (epoch == m_bda_synced_epoch && BdaEpochEnabled()) {
		return;
	}
	ForkNote("address sync");
	const GtWhere::Part place(GtWhere::Addresses); // KYTY_GT_WHERE
	// An epoch started during the synchronization below leaves the next call synchronizing.
	m_bda_synced_epoch = epoch;
	RecordUpload(UploadSource::BdaSync, 0, 0);
	g_bda_pass_serial.fetch_add(1, std::memory_order_relaxed);
	const bool stats = BufferCache::BdaStatsEnabled() || DrainStats::Enabled();
	const auto start = stats ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point {};
	std::shared_lock lock(m_mapped_ranges_mutex);
	struct ReaderScope {
		explicit ReaderScope(const RenderContext* context) { t_reads_mapped_ranges = context; }
		~ReaderScope() { t_reads_mapped_ranges = nullptr; }
	} const reader(this);
	const auto       mode = Config::GetBdaSyncMode();
	if (mode == Config::BdaSyncMode::Legacy ||
	    !m_buffer_cache.SynchronizeBdaSelective(m_mapped_ranges)) {
		m_buffer_cache.SynchronizeBdaLegacy(m_mapped_ranges);
	}
	if (mode == Config::BdaSyncMode::SelectiveChecked) {
		EXIT_IF(!m_buffer_cache.CheckBdaHintInvariant(m_mapped_ranges));
	}
	if (stats) {
		const auto ns = static_cast<uint64_t>(
		    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start)
		        .count());
		if (BufferCache::BdaStatsEnabled()) {
			m_buffer_cache.NoteBdaPass(ns);
		}
		DrainStats::g_frame_bda_ns.fetch_add(ns, std::memory_order_relaxed);
		DrainStats::g_frame_bda_passes.fetch_add(1, std::memory_order_relaxed);
	}
}

// KYTY_DEBUG_MIP_STATS=1 prints, every 300 reports (every 30 during a relief), whether draws
// marked a counter since the last report and how many counters report no samples.
static bool MipStatsDebugEnabled() {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_MIP_STATS") != nullptr;
	return enabled;
}

// Whether GET_LOD_STATS reports clamped samples (see RenderContext::ReportMipStats).
static bool ClampReportEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_MIP_STATS_CLAMP");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

// The last NoteStreamingThrash, in steady_clock ticks; 0: none yet.
static std::atomic<int64_t> g_streaming_thrash_time {0};

void NoteStreamingThrash() noexcept {
	g_streaming_thrash_time.store(std::chrono::steady_clock::now().time_since_epoch().count(),
	                              std::memory_order_relaxed);
}

void RenderContext::ReportMipStats(void* dst, uint32_t size, bool reset) {
	// A report is a 64-byte header, whose first dword marks it complete, then a 64-bit value per
	// counter, as Astro Bot's texture streamer reads them: the finest mip sampled in bits 56-59
	// (15: none) and in bits 0-23 the samples the minimum LOD clamped (see the loop below; the
	// streamer shows them as "MipClamp"). The streamer moves a texture's detail to the mip
	// reported, and lets textures that report no samples drop to coarser mips.
	//
	// Every counter reports mip 0: draws only tell which textures they bind, not the mips they
	// sample, and reporting no samples for counters that no draw marked kept Astro Bot reloading
	// textures throughout play (a texture at full detail no longer carries its counter, so the
	// counter looks unused). But when every texture claims full detail, the streamer can
	// overflow its memory and reload the same textures in turn forever (Astro Bot at times never
	// left the warp to a level). So when the game is seen thrashing (NoteStreamingThrash), for
	// ReliefTime counters that no draw marked in the last InUseReports reports report no
	// samples, and their textures drop out of the way. The reloads that this causes in turn are
	// no new thrash: the next relief waits for a thrash noted a Cooldown after this one.
	constexpr uint32_t HeaderSize   = 64;
	constexpr uint64_t SampledMip0  = 0;
	constexpr uint64_t NotSampled   = uint64_t {0xf} << 56u;
	constexpr uint64_t InUseReports = 300;
	constexpr std::chrono::steady_clock::duration ReliefTime = std::chrono::seconds(15);
	constexpr std::chrono::steady_clock::duration Cooldown   = std::chrono::seconds(20);

	m_mip_stats_reports++;
	bool marked_any = false;
	for (uint32_t id = 0; id < m_mip_stats_last_marked.size(); id++) {
		if (((m_mip_stats_counters[id / 64u] >> (id % 64u)) & 1u) != 0) {
			m_mip_stats_last_marked[id] = m_mip_stats_reports;
			marked_any                  = true;
		}
	}
	if (marked_any) {
		m_mip_stats_last_marked_any = m_mip_stats_reports;
	}
	const auto clamped = m_mip_stats_clamped;
	const auto bound   = m_mip_stats_counters;
	if (reset) {
		m_mip_stats_counters = {};
		m_mip_stats_clamped  = {};
	}
	const auto in_use = [&](uint64_t last_marked) {
		return last_marked != 0 && m_mip_stats_reports - last_marked <= InUseReports;
	};
	const auto now         = std::chrono::steady_clock::now().time_since_epoch().count();
	const auto thrash_time = g_streaming_thrash_time.load(std::memory_order_relaxed);
	if (m_mip_stats_relief_end == 0 && thrash_time != 0 && thrash_time > m_mip_stats_rearm_time) {
		m_mip_stats_relief_end = now + ReliefTime.count();
	}
	if (m_mip_stats_relief_end != 0 && now >= m_mip_stats_relief_end) {
		m_mip_stats_relief_end = 0;
		m_mip_stats_rearm_time = now + Cooldown.count();
	}
	const bool relief = m_mip_stats_relief_end != 0;
	// Until draws mark some counter, nothing is known to be unused.
	const bool counting = relief && in_use(m_mip_stats_last_marked_any);

	std::memset(dst, 0, size);
	if (size < sizeof(uint32_t)) {
		return;
	}
	*static_cast<uint32_t*>(dst) = 1;
	const auto counters =
	    std::min<uint32_t>(size > HeaderSize ? (size - HeaderSize) / 8u : 0u,
	                       static_cast<uint32_t>(m_mip_stats_last_marked.size()));
	auto*    values = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(dst) + HeaderSize);
	uint32_t unused = 0;
	// KYTY_EXP_MIP_STATS=none (experiment): every counter reports no samples; =marked: only counters
	// marked in the last InUseReports reports report mip 0 (relief permanently on); =mip<n>: every
	// counter reports mip n as its finest sampled mip.
	static const char* experiment = KYTY_GETENV("KYTY_EXP_MIP_STATS");
	const bool         exp_none   = experiment != nullptr && std::strcmp(experiment, "none") == 0;
	const bool         exp_marked = experiment != nullptr && std::strcmp(experiment, "marked") == 0;
	static const uint64_t exp_mip =
	    experiment != nullptr && std::strncmp(experiment, "mip", 3) == 0
	        ? std::min<uint64_t>(std::strtoull(experiment + 3, nullptr, 10), 14u)
	        : 0u;
	// The default, as upstream PR 1631 reports them: a counter that a draw or dispatch bound since
	// the last reset reports mip 0 with a nonzero sample count, every other counter reports no
	// samples. The streamer then loads what is drawn (it queues a texture only with a nonzero
	// count, see below) and lets the rest drop to coarser mips, so its pool no longer overflows.
	// KYTY_MIP_STATS_MODE=legacy: the reports above (every counter mip 0, relief on thrash).
	static const bool legacy = [] {
		const char* text = KYTY_GETENV("KYTY_MIP_STATS_MODE");
		return text != nullptr && std::strcmp(text, "legacy") == 0;
	}();
	if (!legacy && experiment == nullptr) {
		for (uint32_t id = 0; id < counters; id++) {
			const bool sampled = ((bound[id / 64u] >> (id % 64u)) & 1u) != 0;
			values[id]         = sampled ? SampledMip0 | 1u : NotSampled;
			unused += sampled ? 0u : 1u;
		}
	}
	for (uint32_t id = 0; (legacy || experiment != nullptr) && id < counters; id++) {
		const bool sampled = exp_none     ? false
		                     : exp_marked ? in_use(m_mip_stats_last_marked[id])
		                                  : !counting || in_use(m_mip_stats_last_marked[id]);
		values[id]         = sampled ? SampledMip0 | (exp_mip << 56u) : NotSampled;
		// Bits 0-23 count the samples the descriptor's minimum LOD clamped. Astro Bot's streamer
		// queues a texture whose minimum LOD it raised (the mips it has not loaded) for loading only
		// when its counter reports clamped samples. Draws do not tell the LOD they sample, so a draw
		// through a raised minimum LOD counts as one clamped sample (KYTY_MIP_STATS_CLAMP=0: none).
		if (sampled && ClampReportEnabled() && ((clamped[id / 64u] >> (id % 64u)) & 1u) != 0) {
			values[id] |= 1u;
		}
		unused += sampled ? 0u : 1u;
	}
	const bool print = m_mip_stats_reports % 300 == 0 || (counting && m_mip_stats_reports % 30 == 0);
	if (MipStatsDebugEnabled() && print) {
		std::printf("mip-stats: report %llu marked=%d relief=%d unused=%u of %u\n",
		            static_cast<unsigned long long>(m_mip_stats_reports), marked_any ? 1 : 0,
		            relief ? 1 : 0, unused, counters);
		std::fflush(stdout);
	}
}

void RenderContext::TickFrame() {
	m_flip_since_fault_scan = true;
	g_game_frames.fetch_add(1, std::memory_order_relaxed);
	if (FrameCensus::g_census.Busy()) [[unlikely]] {
		FrameCensus::g_census.Flip(Common::DebugCounters::Get(Common::DebugCounters::Counter::Draws),
		                           Common::DebugCounters::Get(Common::DebugCounters::Counter::Dispatches));
	}
	PassCensus::NoteFlip();
	HitStats::Flip();
	DebugUnmapTest();
	FramePassesFlip();
	FlightRecorderFlip();
	DrawMemoFlip();
	m_texture_cache.TickFrame();
	m_buffer_cache.TickFrame();
}

void RenderContext::RunGarbageCollector(bool on_flip) {
	static const bool scan_on_flip = [] {
		const char* text = KYTY_GETENV("KYTY_FAULT_SCAN_ON_FLIP");
		return text == nullptr || text[0] != '0';
	}();
	// KYTY_FAULT_SCAN_GPU_FLIP=1: "on a flip" also means one the guest put in its command buffers
	// (CommandProcessor::Flip). on_flip is only set for flips submitted by the CPU; UFC 6 makes none,
	// so its missing pages were never collected.
	static const bool gpu_flips = [] {
		const char* text = KYTY_GETENV("KYTY_FAULT_SCAN_GPU_FLIP");
		return text != nullptr && text[0] == '1';
	}();
	if (gpu_flips) {
		on_flip = m_flip_since_fault_scan;
	}
	static const bool ab = AbSelected("faultflip");
	const bool        coalesce = scan_on_flip && !(ab && AbFeatureOff());
	if (m_fault_process_pending && (!coalesce || on_flip)) {
		m_fault_process_pending = false;
		m_flip_since_fault_scan = false;
		m_buffer_cache.ProcessFaultBuffer();
	} else {
		m_command_scheduler.PopPendingOperations(false);
	}
	m_texture_cache.ProcessDownloadImages();
	m_texture_cache.RunGarbageCollector();
	m_buffer_cache.RunGarbageCollector();
}

void RenderContext::AddInterruptEq(LibKernel::EventQueue::KernelEqueue eq, int event_id) {
	Common::LockGuard lock(m_interrupt_mutex);

	auto it = std::find_if(
	    m_interrupt_eqs.begin(), m_interrupt_eqs.end(),
	    [eq, event_id](const auto& entry) { return entry.eq == eq && entry.event_id == event_id; });
	if (it != m_interrupt_eqs.end()) {
		return;
	}

	m_interrupt_eqs.push_back({eq, event_id});
}

void RenderContext::DeleteInterruptEq(LibKernel::EventQueue::KernelEqueue eq, int event_id) {
	Common::LockGuard lock(m_interrupt_mutex);

	auto it = std::find_if(
	    m_interrupt_eqs.begin(), m_interrupt_eqs.end(),
	    [eq, event_id](const auto& entry) { return entry.eq == eq && entry.event_id == event_id; });
	if (it == m_interrupt_eqs.end()) {
		return;
	}

	m_interrupt_eqs.erase(it);
}

void RenderContext::TriggerInterrupt(int event_id, uint32_t context_id) {
	KYTY_PROFILER_BLOCK("TriggerInterrupt");
	if (event_id == 0 && Common::Latency::Enabled()) { // The graphics queue's.
		Common::Latency::g_game.NoteInterrupt(Common::Latency::NowNs());
	}
	std::vector<InterruptEqRegistration> registrations;
	{
		Common::LockGuard lock(m_interrupt_mutex);
		for (const auto& registration: m_interrupt_eqs) {
			if (registration.event_id == event_id) {
				registrations.push_back(registration);
			}
		}
	}

	for (const auto& registration: registrations) {
		const auto result = LibKernel::EventQueue::KernelTriggerEvent(
		    registration.eq, static_cast<uintptr_t>(registration.event_id),
		    LibKernel::EventQueue::KERNEL_EVFILT_GRAPHICS,
		    reinterpret_cast<void*>(static_cast<uintptr_t>(context_id)));
		if (result == LibKernel::KERNEL_ERROR_EBADF || result == LibKernel::KERNEL_ERROR_ENOENT) {
			DeleteInterruptEq(registration.eq, registration.event_id);
			continue;
		}
		EXIT_NOT_IMPLEMENTED(result != OK);
	}
}

} // namespace Libs::Graphics
