// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/frameCapture.h"

#include "common/switches.h"
#include "graphics/frameCaptureFormat.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/host_gpu/pageManager.h"
#include "graphics/host_gpu/rangeSet.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "kernel/memory.h"

#include <xxhash.h>

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Libs::VideoOut {
void SnapshotBufferSetsForCapture(std::vector<Graphics::ReplayFormat::VideoOutBufferSetDesc>& out);
} // namespace Libs::VideoOut

namespace Libs::LibKernel::Memory {
void QueryGpuVisibleBackedRangesForCapture(uint64_t vaddr, uint64_t size,
                                           std::vector<std::pair<uint64_t, uint64_t>>& out);
} // namespace Libs::LibKernel::Memory

namespace Libs::Graphics::FrameCapture {

std::atomic<uint32_t> g_state {static_cast<uint32_t>(State::Idle)};

namespace {

using namespace ReplayFormat;

constexpr uint32_t kDefaultFrames = 600;

std::atomic<RenderContext*> g_context {nullptr};
std::atomic<bool>           g_flip_packet {false};
std::atomic<uint32_t>       g_frames {0};
std::atomic<uint32_t>       g_target_frames {kDefaultFrames};
std::atomic<uint64_t>       g_gpu_progress {0};

// Event order and file output (g_mutex), then the watch state (g_watch_mutex): always in that order.
// A page is watched while it is in g_watched and not in g_dirty.
std::mutex                   g_mutex;
std::mutex                   g_watch_mutex;
RangeSet                     g_watched;
std::unordered_set<uint64_t> g_dirty;
uint64_t                     g_watched_bytes = 0;

std::mutex g_eop_mutex;
std::FILE* g_eop_file = nullptr;

std::filesystem::path                                  g_dir;
std::FILE*                                             g_pages_dat  = nullptr;
std::FILE*                                             g_pages_idx  = nullptr;
std::FILE*                                             g_events     = nullptr;
uint64_t                                               g_pages_off  = 0;
uint32_t                                               g_next_page  = 1;
uint64_t                                               g_zero_pages = 0;
uint64_t                                               g_next_seq   = 1;
uint64_t                                               g_cost_ns    = 0;
uint64_t                                               g_snap_ns    = 0;
std::unordered_map<PageHash, uint32_t, PageHashHasher> g_dedupe;
std::vector<MemoryRangeDesc>                           g_ranges;
std::vector<VideoOutBufferSetDesc>                     g_video_out;

uint64_t NowNs() noexcept {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
	                                 std::chrono::steady_clock::now().time_since_epoch())
	                                 .count());
}

struct CostScope {
	uint64_t start = NowNs();
	~CostScope() { g_cost_ns += NowNs() - start; }
};

PageManager& Pages() {
	return g_context.load(std::memory_order_acquire)->GetPageManager();
}

bool IsZeroPage(const uint8_t* page) noexcept {
	const auto* words = reinterpret_cast<const uint64_t*>(page);
	uint64_t    acc   = 0;
	for (size_t i = 0; i < kPageSize / sizeof(uint64_t); i++) {
		acc |= words[i];
	}
	return acc == 0;
}

uint32_t StorePage(const uint8_t* page) {
	if (IsZeroPage(page)) {
		g_zero_pages++;
		return kZeroPageId;
	}
	const PageHash hash {XXH64(page, kPageSize, 0x25a1c0de12345678ull),
	                     XXH64(page, kPageSize, 0x9e3779b97f4a7c15ull)};
	if (const auto it = g_dedupe.find(hash); it != g_dedupe.end()) {
		return it->second;
	}
	const uint32_t id = g_next_page++;
	PageIndexEntry entry {};
	entry.page_id = id;
	entry.offset  = g_pages_off;
	entry.hash_lo = hash.lo;
	entry.hash_hi = hash.hi;
	std::fwrite(page, 1, kPageSize, g_pages_dat);
	std::fwrite(&entry, sizeof(entry), 1, g_pages_idx);
	g_pages_off += kPageSize;
	g_dedupe.emplace(hash, id);
	return id;
}

void WriteEvent(EventType type, const void* payload, uint32_t bytes) {
	EventHeader header {};
	header.seq           = g_next_seq++;
	header.type          = static_cast<uint32_t>(type);
	header.payload_bytes = bytes;
	header.gpu_progress  = g_gpu_progress.load(std::memory_order_acquire);
	std::fwrite(&header, sizeof(header), 1, g_events);
	if (bytes != 0) {
		std::fwrite(payload, 1, bytes, g_events);
	}
}

// Calls func(first_page, bytes) for each run of consecutive pages in [begin, end) that pred accepts.
template <typename Pred, typename Func>
void ForEachRun(uint64_t begin, uint64_t end, Pred&& pred, Func&& func) {
	uint64_t run = 0;
	uint64_t len = 0;
	for (uint64_t page = begin; page < end; page += kPageSize) {
		if (pred(page)) {
			if (len == 0) {
				run = page;
			}
			len += kPageSize;
		} else if (len != 0) {
			func(run, len);
			len = 0;
		}
	}
	if (len != 0) {
		func(run, len);
	}
}

std::pair<uint64_t, uint64_t> PageSpan(uint64_t vaddr, uint64_t size) {
	return {vaddr & ~uint64_t {kPageSize - 1}, (vaddr + size + kPageSize - 1) & ~uint64_t {kPageSize - 1}};
}

// Only backed Direct/Flexible/Pooled ranges mapped with PROT_GPU_READ|PROT_GPU_WRITE can be watched.
// RenderContext::m_mapped_ranges also contains Stack, Code, Runtime, PRT apertures and CPU-only Flexible
// heaps; write-protecting any guest thread or fiber stack kills the process immediately.
bool IsGpuVisibleBackedRange(const MemoryRangeDesc& r) noexcept {
	constexpr int32_t kGpuProt = 0x10 | 0x20; // PROT_GPU_READ | PROT_GPU_WRITE
	const auto        kind     = static_cast<MemoryRangeKind>(r.kind);
	return r.size != 0 && (r.protection & kGpuProt) != 0 &&
	       (kind == MemoryRangeKind::Direct || kind == MemoryRangeKind::Flexible ||
	        kind == MemoryRangeKind::Pooled);
}

// Under g_mutex: re-watches every dirty page, then stores its bytes. Watching first means a write that
// lands after the read faults and is stored again at the next event.
void FlushDirty() {
	std::vector<uint64_t> pages;
	{
		std::scoped_lock lock(g_watch_mutex);
		if (g_dirty.empty()) {
			return;
		}
		pages.assign(g_dirty.begin(), g_dirty.end());
		g_dirty.clear();
		std::sort(pages.begin(), pages.end());
		for (size_t i = 0; i < pages.size();) {
			size_t j = i + 1;
			while (j < pages.size() && pages[j] == pages[j - 1] + kPageSize) {
				j++;
			}
			Pages().UpdatePageWatchers<true>(pages[i], (j - i) * kPageSize);
			i = j;
		}
	}
	std::vector<CpuWritePageEntry> entries;
	entries.reserve(pages.size());
	alignas(64) uint8_t buf[kPageSize];
	for (const uint64_t page: pages) {
		if (!LibKernel::Memory::TryReadBacking(page, buf, kPageSize)) {
			continue;
		}
		entries.push_back({page, StorePage(buf), 0});
	}
	if (!entries.empty()) {
		WriteEvent(EventType::CpuWritePages, entries.data(),
		           static_cast<uint32_t>(entries.size() * sizeof(CpuWritePageEntry)));
	}
}

std::FILE* OpenOut(const char* name) {
	return std::fopen((g_dir / name).string().c_str(), "wb");
}

void Stop(const char* reason);

// Under g_mutex, at a frame boundary.
void Begin() {
	const uint64_t start = NowNs();
	const char*    root  = KYTY_GETENV("KYTY_FRAME_CAPTURE");
	auto*          ctx   = g_context.load(std::memory_order_acquire);
	if (root == nullptr || *root == '\0' || ctx == nullptr) {
		g_state.store(static_cast<uint32_t>(State::Idle), std::memory_order_release);
		return;
	}
	// The GPU thread starts no submission until Begin returns: the snapshot, the GPU-dirty download and
	// the list of queued work (the first events) then all see one state, and nothing races them.
	struct Hold {
		GuestGpu& gpu;
		~Hold() { gpu.ReleaseCaptureHold(); }
	} hold {ctx->GetGpu()};
	const bool held = ctx->GetGpu().HoldForCapture(2000);
	std::printf("frame-capture: GPU submissions %s (%.0f ms)\n",
	            held ? "held" : "NOT held, one still ran after 2 s", static_cast<double>(NowNs() - start) / 1e6);
	char        stamp[32] = {};
	std::time_t now       = std::time(nullptr);
	std::tm     local {};
#if defined(_WIN32)
	localtime_s(&local, &now);
#else
	localtime_r(&now, &local);
#endif
	std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &local);
	g_dir = std::filesystem::path(root) / stamp;
	std::error_code ec;
	std::filesystem::create_directories(g_dir, ec);
	g_pages_dat         = OpenOut("pages.dat");
	g_pages_idx         = OpenOut("pages.idx");
	g_events            = OpenOut("events.bin");
	std::FILE* snapshot = OpenOut("snapshot.bin");
	{
		std::scoped_lock lock(g_eop_mutex);
		g_eop_file = OpenOut("eop.bin");
	}
	if (ec || g_pages_dat == nullptr || g_pages_idx == nullptr || g_events == nullptr ||
	    snapshot == nullptr || g_eop_file == nullptr) {
		std::printf("frame-capture: cannot write into %s\n", g_dir.string().c_str());
		std::fflush(stdout);
		if (snapshot != nullptr) {
			std::fclose(snapshot);
		}
		Stop("open failed");
		return;
	}
	if (const char* n = KYTY_GETENV("KYTY_FRAME_CAPTURE_FRAMES"); n != nullptr && *n != '\0') {
		const auto parsed = std::strtoul(n, nullptr, 10);
		g_target_frames.store(parsed > 0 && parsed <= 100000 ? static_cast<uint32_t>(parsed) : kDefaultFrames);
	}
	g_frames.store(0);
	g_gpu_progress.store(0);
	g_pages_off = 0;
	g_next_page = 1;
	g_zero_pages = 0;
	g_next_seq   = 1;
	g_cost_ns    = 0;
	g_dedupe.clear();
	g_ranges.clear();
	g_video_out.clear();

	LibKernel::Memory::SnapshotMappedRangesForCapture(g_ranges);
	VideoOut::SnapshotBufferSetsForCapture(g_video_out);

	RangeSet mapped_gpu;
	ctx->ForEachMappedRange([&](uint64_t begin, uint64_t end) {
		if (end > begin) {
			mapped_gpu.Add(begin, end - begin);
		}
	});

	RangeSet watched_ranges;
	uint64_t skipped_bytes = 0;
	for (const auto& r: g_ranges) {
		if (!IsGpuVisibleBackedRange(r)) {
			skipped_bytes += r.size;
			continue;
		}
		mapped_gpu.ForEachInRange(r.start, r.size, [&](uint64_t begin, uint64_t end) {
			const auto [first, last] = PageSpan(begin, end - begin);
			if (last > first) {
				watched_ranges.Add(first, last - first);
			}
		});
	}

	alignas(64) uint8_t buf[kPageSize];
	const uint64_t      self_stack_page = reinterpret_cast<uintptr_t>(&buf) & ~uint64_t {kPageSize - 1};
	if (watched_ranges.Contains(self_stack_page, kPageSize)) {
		std::printf("frame-capture: aborting, calling thread stack 0x%016" PRIx64 " overlaps watched range\n",
		            self_stack_page);
		std::fflush(stdout);
		std::fclose(snapshot);
		Stop("stack overlap");
		return;
	}

	std::vector<std::pair<uint64_t, uint64_t>> snap_ranges;
	{
		std::scoped_lock lock(g_watch_mutex);
		g_watched.Clear();
		g_dirty.clear();
		g_watched_bytes = 0;
		watched_ranges.ForEach([&](uint64_t begin, uint64_t end) {
			g_watched.Add(begin, end - begin);
			snap_ranges.emplace_back(begin, end);
		});
		// Faults on watched pages must find the capture active from the first watcher on.
		g_state.store(static_cast<uint32_t>(State::Active), std::memory_order_release);
		for (const auto& [begin, end]: snap_ranges) {
			Pages().UpdatePageWatchers<true>(begin, end - begin);
			g_watched_bytes += end - begin;
		}
	}

	// No GPU-dirty download here: forcing one over every GPU-written page (653 MiB) rebuilt textures the GPU
	// had composed (fighter shorts, hair, mat, ads) from stale guest bytes in the live game, for good (12-07).
	// Pages written while this runs are dirty and get stored again at the first event.
	for (const auto& [begin, end]: snap_ranges) {
		for (uint64_t page = begin; page < end; page += kPageSize) {
			if (!LibKernel::Memory::TryReadBacking(page, buf, kPageSize)) {
				continue;
			}
			if (const uint32_t id = StorePage(buf); id != kZeroPageId) {
				const SnapshotPageRef ref {page, id, 0};
				std::fwrite(&ref, sizeof(ref), 1, snapshot);
			}
		}
	}
	std::fclose(snapshot);
	// Work queued before the capture runs after the snapshot: record what is left of it as the first
	// events, and count GPU progress (EOP writes) from here, both with no submission running.
	uint32_t pending_count = 0;
	uint32_t partial_count = 0;
	ctx->GetGpu().CollectPendingForCapture([&](const std::vector<GuestGpu::PendingSubmission>& pending) {
		    {
			    std::scoped_lock lock(g_eop_mutex);
			    std::fclose(g_eop_file);
			    g_eop_file = OpenOut("eop.bin");
			    g_gpu_progress.store(0);
		    }
		    for (const auto& p: pending) {
			    pending_count++;
			    partial_count += p.started ? 1 : 0;
			    if (p.commands.empty() && p.constants.empty()) {
				    continue;
			    }
			    if (p.graphics) {
				    const SubmitGraphicsPayload payload {reinterpret_cast<uint64_t>(p.commands.data()),
				                                         static_cast<uint32_t>(p.commands.size()),
				                                         static_cast<uint32_t>(p.constants.size()),
				                                         reinterpret_cast<uint64_t>(p.constants.data())};
				    WriteEvent(EventType::SubmitGraphics, &payload, sizeof(payload));
			    } else {
				    const SubmitComputePayload payload {p.queue, static_cast<uint32_t>(p.commands.size()),
				                                        reinterpret_cast<uint64_t>(p.commands.data())};
				    WriteEvent(EventType::SubmitCompute, &payload, sizeof(payload));
			    }
		    }
	    });
	std::printf("frame-capture: recorded %u queued submissions (%u half run)\n", pending_count,
	            partial_count);
	g_snap_ns = NowNs() - start;
	g_cost_ns += g_snap_ns;
	std::printf("frame-capture: started, %u frames -> %s (watched %.1f MiB GPU-visible, skipped %.1f MiB "
	            "non-GPU/private, snapshot %u unique pages, %.0f ms)\n",
	            g_target_frames.load(), g_dir.string().c_str(),
	            static_cast<double>(g_watched_bytes) / (1024.0 * 1024.0),
	            static_cast<double>(skipped_bytes) / (1024.0 * 1024.0), g_next_page - 1,
	            static_cast<double>(g_snap_ns) / 1e6);
	std::fflush(stdout);
}

// Under g_mutex: lifts every remaining watcher, closes the files and writes the manifest.
void Stop(const char* reason) {
	{
		std::scoped_lock lock(g_watch_mutex);
		g_watched.ForEach([](uint64_t begin, uint64_t end) {
			ForEachRun(
			    begin, end, [](uint64_t page) { return !g_dirty.contains(page); },
			    [](uint64_t run, uint64_t bytes) { Pages().UpdatePageWatchers<false>(run, bytes); });
		});
		g_watched.Clear();
		g_dirty.clear();
	}
	g_state.store(static_cast<uint32_t>(State::Done), std::memory_order_release);
	uint64_t eop_count = 0;
	{
		std::scoped_lock lock(g_eop_mutex);
		if (g_eop_file != nullptr) {
			eop_count = static_cast<uint64_t>(std::ftell(g_eop_file)) / sizeof(EopRecord);
			std::fclose(g_eop_file);
			g_eop_file = nullptr;
		}
	}
	for (std::FILE** file: {&g_pages_dat, &g_pages_idx, &g_events}) {
		if (*file != nullptr) {
			std::fclose(*file);
			*file = nullptr;
		}
	}
	CaptureManifestHeader header {};
	header.frame_count           = g_frames.load();
	header.range_count           = static_cast<uint32_t>(g_ranges.size());
	header.video_out_set_count   = static_cast<uint32_t>(g_video_out.size());
	header.unique_page_count     = g_next_page - 1;
	header.zero_pages_skipped    = g_zero_pages;
	header.event_count           = g_next_seq - 1;
	header.eop_count             = eop_count;
	header.watched_bytes         = g_watched_bytes;
	header.snapshot_ns           = g_snap_ns;
	header.total_capture_cost_ns = g_cost_ns;
	std::error_code ec;
	for (const char* name: {"pages.dat", "pages.idx", "snapshot.bin", "events.bin", "eop.bin"}) {
		const auto bytes = std::filesystem::file_size(g_dir / name, ec);
		header.total_disk_bytes += ec ? 0 : bytes;
	}
	if (std::FILE* manifest = OpenOut("manifest.bin"); manifest != nullptr) {
		std::fwrite(&header, sizeof(header), 1, manifest);
		std::fwrite(g_ranges.data(), sizeof(MemoryRangeDesc), g_ranges.size(), manifest);
		std::fwrite(g_video_out.data(), sizeof(VideoOutBufferSetDesc), g_video_out.size(), manifest);
		std::fclose(manifest);
	}
	const auto frames = header.frame_count;
	std::printf("frame-capture: %s after %u frames: %" PRIu64 " events, %" PRIu64 " eop writes, %u unique pages "
	            "(%" PRIu64 " zero skipped), %.1f MiB on disk, cost %.0f ms snapshot + %.2f ms/frame\n",
	            reason, frames, header.event_count, eop_count, header.unique_page_count, g_zero_pages,
	            static_cast<double>(header.total_disk_bytes) / (1024.0 * 1024.0),
	            static_cast<double>(g_snap_ns) / 1e6,
	            frames != 0 ? static_cast<double>(g_cost_ns - g_snap_ns) / 1e6 / frames : 0.0);
	std::fflush(stdout);
	g_dedupe.clear();
}

// Under g_mutex.
void EndFrame(FlipPayload flip) {
	FlushDirty();
	flip.frame_index = g_frames.load();
	WriteEvent(EventType::Flip, &flip, sizeof(flip));
	if (g_frames.fetch_add(1) + 1 >= g_target_frames.load()) {
		Stop("finished");
	}
}

} // namespace

bool IsConfigured() noexcept {
	const char* dir = KYTY_GETENV("KYTY_FRAME_CAPTURE");
	return dir != nullptr && *dir != '\0';
}

std::string MenuStatusText() {
	switch (static_cast<State>(g_state.load(std::memory_order_acquire))) {
		case State::Armed: return "Armed";
		case State::Active: return std::to_string(g_frames.load()) + "/" + std::to_string(g_target_frames.load());
		case State::Done: return "Done";
		case State::Idle: break;
	}
	return "Enter";
}

void ArmFromMenu() noexcept {
	auto idle = static_cast<uint32_t>(State::Idle);
	auto done = static_cast<uint32_t>(State::Done);
	if (IsConfigured() && g_context.load() != nullptr &&
	    (g_state.compare_exchange_strong(idle, static_cast<uint32_t>(State::Armed)) ||
	     g_state.compare_exchange_strong(done, static_cast<uint32_t>(State::Armed)))) {
		g_flip_packet.store(false);
		std::printf("frame-capture: armed, starts at the next frame\n");
		std::fflush(stdout);
	}
}

void Install(RenderContext* context) noexcept {
	g_context.store(context, std::memory_order_release);
}

void NoteFlipPacket() noexcept {
	if (IsArmedOrActive()) {
		g_flip_packet.store(true, std::memory_order_release);
	}
}

void OnGraphicsSubmit(uint64_t draw_addr, uint32_t draw_dw, uint64_t const_addr, uint32_t const_dw) {
	std::scoped_lock lock(g_mutex);
	const bool ends_frame = g_flip_packet.exchange(false);
	if (IsActive()) {
		CostScope cost;
		FlushDirty();
		const SubmitGraphicsPayload payload {draw_addr, draw_dw, const_dw, const_addr};
		WriteEvent(EventType::SubmitGraphics, &payload, sizeof(payload));
		if (ends_frame) {
			EndFrame({0, 0, 0, 0, 0, static_cast<uint32_t>(FlipSource::GpuPacket), 0});
		}
	} else if (ends_frame && g_state.load() == static_cast<uint32_t>(State::Armed)) {
		// This submission ends the previous frame; the capture starts with it (enqueued after this).
		Begin();
		if (IsActive()) {
			const SubmitGraphicsPayload payload {draw_addr, draw_dw, const_dw, const_addr};
			WriteEvent(EventType::SubmitGraphics, &payload, sizeof(payload));
		}
	}
}

void OnComputeSubmit(uint32_t queue, uint64_t addr, uint32_t dw) {
	std::scoped_lock lock(g_mutex);
	if (IsActive()) {
		CostScope cost;
		FlushDirty();
		const SubmitComputePayload payload {queue, dw, addr};
		WriteEvent(EventType::SubmitCompute, &payload, sizeof(payload));
	}
}

void OnCpuFlip(int handle, int index, int flip_mode, int64_t flip_arg) {
	std::scoped_lock lock(g_mutex);
	if (IsActive()) {
		CostScope cost;
		EndFrame({handle, index, flip_mode, 0, flip_arg, static_cast<uint32_t>(FlipSource::Cpu), 0});
	} else if (g_state.load() == static_cast<uint32_t>(State::Armed)) {
		Begin();
	}
}

bool OnWriteFault(uint64_t vaddr) {
	std::scoped_lock lock(g_watch_mutex);
	const uint64_t   page = vaddr & ~uint64_t {kPageSize - 1};
	if (!IsActive() || !g_watched.Contains(page, kPageSize) || !g_dirty.insert(page).second) {
		return false;
	}
	Pages().UpdatePageWatchers<false>(page, kPageSize);
	return true;
}

void OnGpuReadback(uint64_t vaddr, bool is_write) {
	std::scoped_lock lock(g_mutex);
	if (IsActive()) {
		CostScope                cost;
		const GpuReadbackPayload payload {vaddr & ~uint64_t {kPageSize - 1}, kPageSize, is_write ? 1u : 0u, 0};
		FlushDirty();
		WriteEvent(EventType::GpuReadback, &payload, sizeof(payload));
	}
}

// Before a host write the page protection would refuse (a file read into guest memory).
void OnHostWrite(uint64_t vaddr, uint64_t size) {
	std::scoped_lock lock(g_watch_mutex);
	if (!IsActive() || size == 0) {
		return;
	}
	const auto [first, last] = PageSpan(vaddr, size);
	ForEachRun(
	    first, last,
	    [](uint64_t page) { return g_watched.Contains(page, kPageSize) && g_dirty.insert(page).second; },
	    [](uint64_t run, uint64_t bytes) { Pages().UpdatePageWatchers<false>(run, bytes); });
}

// New GPU-visible memory: its pages start dirty (unwatched), so the next event stores their bytes.
void OnMap(uint64_t vaddr, uint64_t size) {
	std::scoped_lock lock(g_mutex);
	if (!IsActive() || size == 0) {
		return;
	}
	std::vector<std::pair<uint64_t, uint64_t>> subranges;
	LibKernel::Memory::QueryGpuVisibleBackedRangesForCapture(vaddr, size, subranges);
	if (subranges.empty()) {
		return;
	}
	for (const auto& [b, e]: subranges) {
		const auto [first, last] = PageSpan(b, e - b);
		if (last <= first) {
			continue;
		}
		{
			std::scoped_lock watch_lock(g_watch_mutex);
			for (uint64_t page = first; page < last; page += kPageSize) {
				if (!g_watched.Contains(page, kPageSize)) {
					g_dirty.insert(page);
				}
			}
			g_watched.Add(first, last - first);
		}
		const MapPayload payload {first, last - first};
		WriteEvent(EventType::MapAdd, &payload, sizeof(payload));
	}
}

// Before GPU-visible memory goes away: its watchers must be lifted while it is still mapped.
void OnUnmap(uint64_t vaddr, uint64_t size) {
	std::scoped_lock lock(g_mutex);
	if (!IsActive() || size == 0) {
		return;
	}
	const auto [first, last] = PageSpan(vaddr, size);
	if (last <= first) {
		return;
	}
	bool had_watched = false;
	{
		std::scoped_lock watch_lock(g_watch_mutex);
		had_watched = g_watched.Intersects(first, last - first);
		if (had_watched) {
			ForEachRun(
			    first, last,
			    [](uint64_t page) { return g_watched.Contains(page, kPageSize) && g_dirty.erase(page) == 0; },
			    [](uint64_t run, uint64_t bytes) { Pages().UpdatePageWatchers<false>(run, bytes); });
			g_watched.Subtract(first, last - first);
		}
	}
	if (had_watched) {
		const MapPayload payload {first, last - first};
		WriteEvent(EventType::MapRemove, &payload, sizeof(payload));
	}
}

void NoteEopWrite(uint64_t address, uint64_t size, uint64_t value) noexcept {
	std::scoped_lock lock(g_eop_mutex);
	if (g_eop_file != nullptr) {
		const EopRecord record {address, size, value};
		std::fwrite(&record, sizeof(record), 1, g_eop_file);
		g_gpu_progress.fetch_add(1, std::memory_order_release);
	}
}

} // namespace Libs::Graphics::FrameCapture
