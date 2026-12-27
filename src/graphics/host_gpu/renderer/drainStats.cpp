// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/renderer/hitchLine.h"
#include "graphics/host_gpu/renderer/threadSampler.h"

#include "common/debugCounters.h"
#include "common/logging/log.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "kernel/pthread.h"
#include "loader/gamePatch.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fmt/format.h>
#include <immintrin.h>
#include <map>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace Libs::Graphics {
bool AbFeatureOff() noexcept; // debug.h
extern std::atomic<uint32_t> g_debug_submission_queue; // graphicsRun.cpp
} // namespace Libs::Graphics

namespace Libs::Graphics::DrainStats {

namespace {

constexpr size_t KindCount   = static_cast<size_t>(Kind::Count);
constexpr size_t ReasonCount = static_cast<size_t>(Reason::Count);
constexpr size_t OpCount     = Pm4OpCount + 1;
constexpr size_t CellCount   = KindCount * ReasonCount * OpCount;

struct Cell {
	std::atomic<uint64_t> count {0};
	std::atomic<uint64_t> value {0};
};

constexpr size_t FrameBuckets = 101;

struct Snapshot {
	std::array<uint64_t, FrameBuckets> frame_ms {};
	std::vector<uint64_t> count = std::vector<uint64_t>(CellCount);
	std::vector<uint64_t> value = std::vector<uint64_t>(CellCount);
	uint64_t              frames   = 0;
	uint64_t              presents = 0;
};

Cell                  g_cells[CellCount];
// Everything recorded since the last new game frame, by kind, for the hitch report.
Cell                  g_frame_cells[KindCount];
// The longest single wait of the frame (time kinds), for the hitch report: its length, kind/reason/op
// and the guest pc of the fault that caused it (if one did). Racy by design: debug output.
std::atomic<uint64_t> g_frame_worst_ns {0};
std::atomic<uint64_t> g_frame_worst_tag {0};
std::atomic<uint64_t> g_frames {0};
std::atomic<uint64_t> g_presents {0};
// Time between new game frames: one bucket per millisecond, the last collects the rest.
std::array<std::atomic<uint64_t>, FrameBuckets> g_frame_ms {};

struct FaultSite {
	std::string thread;
	uint64_t    count        = 0;
	uint64_t    ns           = 0;
	uint64_t    last_address = 0;
	bool        write        = false;
	// Read faults: the newest recorded GPU writer of the faulting address.
	uint64_t    written      = 0; // Faults whose writer is still in the history.
	uint64_t    frame_age    = 0; // Sum of frames between the write and the fault.
	uint32_t    writer_op    = NoPm4Op;
	uint64_t    writer_begin = 0; // Range of the newest writer seen.
	uint64_t    writer_size  = 0;
};

// Per-interval fault sites, keyed by faulting instruction and access. Faults that stall are
// rare (a few per frame), so a mutex is cheap here.
std::mutex                              g_site_mutex;
std::unordered_map<uint64_t, FaultSite> g_sites;

struct GpuWrite {
	uint64_t begin = 0;
	uint64_t end   = 0;
	uint64_t frame = 0;
	uint32_t op    = NoPm4Op;
};

// Recent GPU write ranges, newest last. Only read faults search it.
constexpr size_t      WriteHistory = 16384;
std::mutex            g_write_mutex;
std::vector<GpuWrite> g_writes(WriteHistory);
size_t                g_write_next = 0;

struct ZoneCell {
	uint64_t count  = 0;
	uint64_t ns     = 0;
	uint64_t pixels = 0; // Summed render area of the intervals that report one.
};

// Per-interval zone time, keyed by zone and key. One command buffer's samples arrive together.
struct SampledZoneTotals {
	uint64_t sampled_frames   = 0;
	uint64_t frame_gpu_ns     = 0;
	uint64_t neighbour_gpu_ns = 0;
	uint64_t neighbour_frames = 0;
};
std::mutex                                    g_zone_mutex;
std::map<std::pair<Zone, uint64_t>, ZoneCell> g_zones;
SampledZoneTotals                             g_zone_sample_totals {};

// KYTY_DEBUG_BARRIER_SOURCES: per interval, keyed by source and src/dst stage masks.
// ponytail: one mutex for every recording thread (~50k notes a second); per-thread tables if it
// ever shows up in a profile.
std::mutex                                                           g_barrier_mutex;
std::map<std::tuple<std::string_view, uint64_t, uint64_t>, uint64_t> g_barriers;

std::mutex                  g_reporter_mutex;
std::condition_variable_any g_reporter_wake;
std::jthread                g_reporter;
// Only an explicit Stop() prints the session total; static destruction may follow Log shutdown.
std::atomic_bool            g_final_report {false};

constexpr size_t Index(Kind kind, Reason reason, uint32_t op) {
	return (static_cast<size_t>(kind) * ReasonCount + static_cast<size_t>(reason)) * OpCount +
	       std::min<size_t>(op, NoPm4Op);
}

const char* KindName(Kind kind) {
	switch (kind) {
		case Kind::FullDrain: return "full-drain";
		case Kind::TickWait: return "tick-wait";
		case Kind::PriorityWait: return "priority-wait";
		case Kind::BlockedPoll: return "blocked-poll";
		case Kind::Readback: return "readback";
		case Kind::ReadbackClean: return "readback-clean";
		case Kind::DccMetaWrite: return "dcc-meta-write";
		case Kind::DccCheck: return "dcc-check";
		case Kind::DccGpuCheck: return "dcc-gpu-check";
		case Kind::Submit: return "submit";
		case Kind::QueueLockWait: return "queue-lock-wait";
		case Kind::IndirectArgsCpu: return "indirect-cpu";
		case Kind::IndirectArgsGpu: return "indirect-gpu";
		case Kind::GpuBusy: return "gpu-busy";
		case Kind::GpuGap: return "gpu-gap";
		case Kind::OcclusionQuery: return "occlusion-query";
		case Kind::OcclusionPredicate: return "occlusion-pred";
		case Kind::GpuTimestamp: return "gpu-timestamp";
		case Kind::ShaderCompile: return "shader-compile";
		case Kind::PipelineCreate: return "pipeline-create";
		case Kind::Lookahead: return "lookahead";
		case Kind::GpuThreadIdle: return "gpu-thread-idle";
		case Kind::StaleRead: return "stale-read";
		case Kind::Count: break;
	}
	return "?";
}

const char* ReasonName(Reason reason) {
	switch (reason) {
		case Reason::Unattributed: return "unattributed";
		case Reason::GuestReadFault: return "guest-read-fault";
		case Reason::GuestWriteFault: return "guest-write-fault";
		case Reason::GpuThreadReadFault: return "gpu-thread-read-fault";
		case Reason::GpuThreadWriteFault: return "gpu-thread-write-fault";
		case Reason::KernelInvalidate: return "kernel-invalidate";
		case Reason::DccClear: return "dcc-clear";
		case Reason::Predicate: return "predicate";
		case Reason::GdsReadback: return "gds-readback";
		case Reason::Unmap: return "unmap";
		case Reason::TexturePendingDownload: return "texture-pending-download";
		case Reason::FreeImage: return "free-image";
		case Reason::TextureGc: return "texture-gc";
		case Reason::BufferGc: return "buffer-gc";
		case Reason::UploadRingWrap: return "upload-ring-wrap";
		case Reason::StreamRingWrap: return "stream-ring-wrap";
		case Reason::DownloadRingWrap: return "download-ring-wrap";
		case Reason::FaultBuffer: return "fault-buffer";
		case Reason::PresentFrame: return "present-frame";
		case Reason::EagerReadback: return "eager-readback";
		case Reason::Count: break;
	}
	return "?";
}

const char* ZoneName(Zone zone) {
	switch (zone) {
		case Zone::Unmarked: return "unmarked";
		case Zone::GameDraw: return "game-draw";
		case Zone::GameDrawPredicated: return "game-draw-pred";
		case Zone::GameDispatch: return "game-dispatch";
		case Zone::MeshArgs: return "mesh-args";
		case Zone::Tiler: return "tiler";
		case Zone::DccClear: return "dcc-clear";
		case Zone::FaultBuffer: return "fault-buffer";
		case Zone::Blit: return "blit";
		case Zone::ImageCopy: return "image-copy";
		case Zone::BufferCopy: return "buffer-copy";
		case Zone::GameDispatchAsync: return "game-dispatch-async";
		case Zone::Count: break;
	}
	return "?";
}

// GPU time per frame by zone, then the costliest zone keys (shader hashes for game work).
std::string ZoneSummary(uint64_t frames) {
	std::map<std::pair<Zone, uint64_t>, ZoneCell> zones;
	SampledZoneTotals                              sampled {};
	{
		std::lock_guard lock(g_zone_mutex);
		zones.swap(g_zones);
		sampled              = g_zone_sample_totals;
		g_zone_sample_totals = {};
	}
	const bool     sampled_mode = sampled.sampled_frames != 0;
	const uint64_t denom        = sampled_mode ? sampled.sampled_frames : frames;
	if (zones.empty() || denom == 0) {
		return {};
	}
	const auto per_frame = [denom](uint64_t ns) {
		return static_cast<double>(ns) / 1e6 / static_cast<double>(denom);
	};
	std::array<ZoneCell, static_cast<size_t>(Zone::Count)> totals {};
	uint64_t                                               all_ns = 0;
	for (const auto& [key, cell]: zones) {
		// Split upload sub-keys are already folded into BufferCopy key 2.
		if (key.first == Zone::BufferCopy && IsBufferCopyUploadSubKey(key.second)) {
			continue;
		}
		auto& total = totals[static_cast<size_t>(key.first)];
		total.count += cell.count;
		total.ns += cell.ns;
		all_ns += cell.ns;
	}
	std::string text;
	if (sampled_mode) {
		const double frame_ms =
		    static_cast<double>(sampled.frame_gpu_ns) / 1e6 / static_cast<double>(denom);
		text = fmt::format("  gpu-zones      {:.2f}ms/frame (samples={} frame-gpu={:.2f}ms",
		                   per_frame(all_ns), denom, frame_ms);
		if (sampled.neighbour_frames != 0) {
			const double nb_ms = static_cast<double>(sampled.neighbour_gpu_ns) / 1e6 /
			                     static_cast<double>(sampled.neighbour_frames);
			const double diff_ms = frame_ms - nb_ms;
			const double pct     = nb_ms > 0.0 ? 100.0 * diff_ms / nb_ms : 0.0;
			text += fmt::format(" neighbours={:.2f}ms overhead={:+.2f}ms/{:+.1f}%", nb_ms,
			                    diff_ms, pct);
		}
		text += "):";
	} else {
		text = fmt::format("  gpu-zones      {:.2f}ms/frame:", per_frame(all_ns));
	}
	for (size_t zone = 0; zone < totals.size(); zone++) {
		if (totals[zone].count != 0) {
			text += fmt::format(" {}={:.2f}ms/{:.0f}", ZoneName(static_cast<Zone>(zone)),
			                    per_frame(totals[zone].ns),
			                    static_cast<double>(totals[zone].count) /
			                        static_cast<double>(denom));
		}
	}
	text += '\n';
	std::vector<std::pair<std::pair<Zone, uint64_t>, ZoneCell>> rows(zones.begin(), zones.end());
	std::sort(rows.begin(), rows.end(),
	          [](const auto& a, const auto& b) { return a.second.ns > b.second.ns; });
	for (size_t i = 0; i < std::min<size_t>(rows.size(), 24); i++) {
		const auto& [key, cell] = rows[i];
		text += fmt::format("  gpu-zone       {:<14} key={:016x} {:6.3f}ms/frame n/frame={:.1f} "
		                    "avg={:.1f}us",
		                    ZoneName(key.first), key.second, per_frame(cell.ns),
		                    static_cast<double>(cell.count) / static_cast<double>(denom),
		                    static_cast<double>(cell.ns) / 1e3 / static_cast<double>(cell.count));
		// Draws: the render area per run and the cost per million pixels of it, which stay
		// comparable across the resolutions the game's dynamic scaling picks.
		if (cell.pixels != 0) {
			const auto mpx = static_cast<double>(cell.pixels) / 1e6;
			text += fmt::format(" area={:.2f}Mpx {:.1f}us/Mpx", mpx / static_cast<double>(cell.count),
			                    static_cast<double>(cell.ns) / 1e3 / mpx);
		}
		if (key.first == Zone::BufferCopy && IsBufferCopyUploadSubKey(key.second)) {
			text += fmt::format(" [{}]", BufferCopyUploadSubKeyName(key.second));
		}
		if (sampled_mode) {
			text += fmt::format(" samples={}", denom);
		}
		text += '\n';
	}
	return text;
}

std::string StageNames(uint64_t mask) {
	static constexpr std::pair<uint64_t, const char*> Names[] = {
	    {0x1, "top"},          {0x2, "indirect"},      {0x4, "vertex-input"}, {0x8, "vs"},
	    {0x10, "tcs"},         {0x20, "tes"},          {0x40, "gs"},          {0x80, "fs"},
	    {0x100, "early-z"},    {0x200, "late-z"},      {0x400, "color"},      {0x800, "cs"},
	    {0x1000, "transfer"},  {0x2000, "bottom"},     {0x4000, "host"},      {0x8000, "all-gfx"},
	    {0x10000, "all"},      {0x40000, "cond"},      {0x80000, "task"},     {0x100000, "mesh"},
	    {0x100000000, "copy"}, {0x200000000, "resolve"}, {0x400000000, "blit"},
	    {0x800000000, "clear"}, {0x1000000000, "index"}, {0x2000000000, "vertex-attr"},
	};
	if (mask == 0) {
		return "none";
	}
	std::string text;
	for (const auto& [bit, name]: Names) {
		if ((mask & bit) != 0) {
			text += text.empty() ? "" : "|";
			text += name;
			mask &= ~bit;
		}
	}
	if (mask != 0) {
		text += fmt::format("{}{:#x}", text.empty() ? "" : "|", mask);
	}
	return text;
}

// KYTY_DEBUG_BARRIER_SOURCES: host barriers, render pass begins and timestamps per frame by source,
// most first, each with its three most common src->dst stage masks.
std::string BarrierSummary(uint64_t frames) {
	std::map<std::tuple<std::string_view, uint64_t, uint64_t>, uint64_t> cells;
	{
		std::lock_guard lock(g_barrier_mutex);
		cells.swap(g_barriers);
	}
	if (cells.empty() || frames == 0) {
		return {};
	}
	struct Source {
		uint64_t count = 0;
		// Count, then src and dst stage masks.
		std::vector<std::pair<uint64_t, std::pair<uint64_t, uint64_t>>> masks;
	};
	std::map<std::string_view, Source> sources;
	uint64_t                           total = 0;
	for (const auto& [key, count]: cells) {
		auto& source = sources[std::get<0>(key)];
		source.count += count;
		source.masks.push_back({count, {std::get<1>(key), std::get<2>(key)}});
		total += count;
	}
	std::vector<std::pair<std::string_view, Source*>> rows;
	for (auto& [name, source]: sources) {
		rows.emplace_back(name, &source);
	}
	std::sort(rows.begin(), rows.end(),
	          [](const auto& a, const auto& b) { return a.second->count > b.second->count; });
	const auto per_frame = [frames](uint64_t n) {
		return static_cast<double>(n) / static_cast<double>(frames);
	};
	std::string text = fmt::format("  barrier-sources {:.1f}/frame\n", per_frame(total));
	for (const auto& [name, source]: rows) {
		text += fmt::format("  barrier        {:<34} {:7.1f}/frame n={:<8}", name,
		                    per_frame(source->count), source->count);
		auto& masks = source->masks;
		std::sort(masks.begin(), masks.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
		for (size_t i = 0; i < std::min<size_t>(masks.size(), 3); i++) {
			const auto [src, dst] = masks[i].second;
			if (src == 0 && dst == 0) {
				continue; // Render pass begins carry no stages.
			}
			text += fmt::format(" {}->{} {:.1f}", StageNames(src), StageNames(dst),
			                    per_frame(masks[i].first));
		}
		text += '\n';
	}
	return text;
}

// Percentiles of the time between new game frames, and frames that took an extra refresh.
std::string FrameTimeSummary(const Snapshot& before, const Snapshot& after) {
	std::array<uint64_t, FrameBuckets> counts {};
	uint64_t                           total = 0;
	for (size_t i = 0; i < FrameBuckets; i++) {
		counts[i] = after.frame_ms[i] - before.frame_ms[i];
		total += counts[i];
	}
	if (total == 0) {
		return {};
	}
	const auto percentile = [&](double p) {
		const auto target = static_cast<uint64_t>(p * static_cast<double>(total - 1)) + 1;
		uint64_t   seen   = 0;
		for (size_t i = 0; i < FrameBuckets; i++) {
			seen += counts[i];
			if (seen >= target) {
				return i;
			}
		}
		return FrameBuckets - 1;
	};
	uint64_t long_frames = 0;
	size_t   worst       = 0;
	double   real_ms     = 0.0;
	double   game_ms     = 0.0; // the pace patch moves the game's clock at most 33.3 ms a frame
	for (size_t i = 0; i < FrameBuckets; i++) {
		const double ms = static_cast<double>(i) + 0.5;
		real_ms += static_cast<double>(counts[i]) * ms;
		game_ms += static_cast<double>(counts[i]) * std::min(ms, 100.0 / 3.0);
		if (counts[i] != 0) {
			worst = i;
		}
		if (i >= 25) {
			long_frames += counts[i];
		}
	}
	return fmt::format("  frame-times    p50={}ms p95={}ms p99={}ms max={}ms >=25ms={} of {} ({:.1f}%) game-time<={:.0f}%\n",
	                   percentile(0.5), percentile(0.95), percentile(0.99), worst, long_frames, total,
	                   100.0 * static_cast<double>(long_frames) / static_cast<double>(total),
	                   real_ms > 0.0 ? 100.0 * game_ms / real_ms : 100.0);
}

// Steady-clock ns when the window lost focus (0 while it has it), and unfocused ns not yet reported.
std::atomic<int64_t>  g_unfocused_since {0};
std::atomic<uint64_t> g_unfocused_ns {0};

int64_t SteadyNs() {
	return std::chrono::duration_cast<std::chrono::nanoseconds>(
	           std::chrono::steady_clock::now().time_since_epoch())
	    .count();
}

// What the interval asked of the engine and what it holds, so a slow interval can be told apart:
// a heavier scene (more real draws and dispatches, not GPU timestamp segments), cache growth over
// a long session, shader or pipeline builds, or the window being out of focus (alt-tab). The wall
// clock lines it up with the GPU clock and temperature log the launcher writes beside it.
std::string WorkloadSummary(uint64_t frames) {
	namespace DC = Common::DebugCounters;
	constexpr auto     count = static_cast<size_t>(DC::Counter::Count);
	static uint64_t    previous[count] {};
	uint64_t           delta[count] {};
	for (size_t i = 0; i < count; i++) {
		const auto now = DC::Get(static_cast<DC::Counter>(i));
		delta[i]       = now - previous[i];
		previous[i]    = now;
	}
	const auto d   = [&](DC::Counter c) { return delta[static_cast<size_t>(c)]; };
	const auto per = [frames](uint64_t v) {
		return frames == 0 ? 0.0 : static_cast<double>(v) / static_cast<double>(frames);
	};
	uint64_t unfocused = g_unfocused_ns.exchange(0, std::memory_order_relaxed);
	if (int64_t since = g_unfocused_since.load(std::memory_order_relaxed); since != 0) {
		const auto now = SteadyNs();
		if (g_unfocused_since.compare_exchange_strong(since, now)) {
			unfocused += static_cast<uint64_t>(now - since);
		}
	}
	const std::time_t wall = std::time(nullptr);
	std::tm           local {};
#ifdef _WIN32
	localtime_s(&local, &wall);
#else
	localtime_r(&wall, &local);
#endif
	constexpr double MiB = 1024.0 * 1024.0;
	// 1.3.5 diagnostics (slow motion): how far the game's clock (TSC / the frequency measured at start,
	// pthread.cpp:145) moved against the real clock in this window; 100% when the calibration is right.
	static uint64_t last_tsc  = 0;
	static int64_t  last_real = 0;
	const uint64_t  tsc_now   = Libs::LibKernel::KernelReadTsc();
	const int64_t   real_now  = SteadyNs();
	const uint64_t  tsc_freq  = Libs::LibKernel::KernelGetTscFrequency();
	const double    guest_clock =
	    last_tsc != 0 && real_now > last_real && tsc_freq != 0
	        ? 100.0 * (static_cast<double>(tsc_now - last_tsc) / static_cast<double>(tsc_freq)) /
	              (static_cast<double>(real_now - last_real) / 1e9)
	        : 100.0;
	last_tsc  = tsc_now;
	last_real = real_now;
	return fmt::format(
	    "  workload       at={:02}:{:02}:{:02} draws/f={:.0f} dispatches/f={:.0f} submits/f={:.1f} "
	    "write-faults/f={:.1f} upload={:.2f}MiB/f download={:.2f}MiB/f pipelines={} ({:.0f}ms) "
	    "shaders={} late-vblanks={} texture-cache={} images {:.0f}MiB buffer-cache={:.0f}MiB "
	    "unfocused={:.1f}s vblanks={} guest-clock={:.1f}%\n",
	    local.tm_hour, local.tm_min, local.tm_sec, per(d(DC::Counter::Draws)),
	    per(d(DC::Counter::Dispatches)), per(d(DC::Counter::QueueSubmits)),
	    per(d(DC::Counter::GpuFaults)), per(d(DC::Counter::BufferUploadBytes)) / MiB,
	    per(d(DC::Counter::BufferDownloadBytes)) / MiB, d(DC::Counter::PipelinesCreated),
	    static_cast<double>(d(DC::Counter::PipelineCreateNs)) / 1e6,
	    d(DC::Counter::ShadersCompiled), d(DC::Counter::LateVblanks),
	    DC::Get(DC::Gauge::TextureImages),
	    static_cast<double>(DC::Get(DC::Gauge::TextureCacheBytes)) / MiB,
	    static_cast<double>(DC::Get(DC::Gauge::BufferCacheBytes)) / MiB,
	    static_cast<double>(unfocused) / 1e9, d(DC::Counter::Vblanks), guest_clock);
}

std::string OpName(uint32_t op) {
	if (op >= NoPm4Op) {
		return "-";
	}
	if (op >= 256) {
		switch (op - 256) {
			case 0x05: return "R_DRAW_RESET";
			case 0x06: return "R_WAIT_FLIP_DONE";
			case 0x09: return "R_DISPATCH_RESET";
			case 0x14: return "R_ACQUIRE_MEM";
			case 0x15: return "R_WRITE_DATA";
			case 0x17: return "R_FLIP";
			case 0x18: return "R_RELEASE_MEM";
			case 0x19: return "R_DMA_DATA";
			case 0x1A: return "R_CONTEXT_STATE";
			default: return fmt::format("NOP_R{:#04x}", op - 256);
		}
	}
	switch (op) {
		case 0x15: return "DISPATCH_DIRECT";
		case 0x16: return "DISPATCH_INDIRECT";
		case 0x20: return "SET_PREDICATION";
		case 0x22: return "COND_EXEC";
		case 0x24: return "DRAW_INDIRECT";
		case 0x25: return "DRAW_INDEX_INDIRECT";
		case 0x27: return "DRAW_INDEX_2";
		case 0x2C: return "DRAW_INDIRECT_MULTI";
		case 0x2D: return "DRAW_INDEX_AUTO";
		case 0x35: return "DRAW_INDEX_OFFSET_2";
		case 0x37: return "WRITE_DATA";
		case 0x38: return "DRAW_INDEX_INDIRECT_MULTI";
		case 0x3C: return "WAIT_REG_MEM";
		case 0x40: return "COPY_DATA";
		case 0x41: return "CP_DMA";
		case 0x46: return "EVENT_WRITE";
		case 0x47: return "EVENT_WRITE_EOP";
		case 0x48: return "EVENT_WRITE_EOS";
		case 0x49: return "RELEASE_MEM";
		case 0x50: return "DMA_DATA";
		case 0x58: return "ACQUIRE_MEM";
		case 0x8D: return "DISPATCH_DRAW";
		default: return fmt::format("op{:#04x}", op);
	}
}

Snapshot Take() {
	Snapshot snapshot;
	for (size_t i = 0; i < CellCount; i++) {
		snapshot.count[i] = g_cells[i].count.load(std::memory_order_relaxed);
		snapshot.value[i] = g_cells[i].value.load(std::memory_order_relaxed);
	}
	snapshot.frames   = g_frames.load(std::memory_order_relaxed);
	snapshot.presents = g_presents.load(std::memory_order_relaxed);
	for (size_t i = 0; i < FrameBuckets; i++) {
		snapshot.frame_ms[i] = g_frame_ms[i].load(std::memory_order_relaxed);
	}
	return snapshot;
}

struct Row {
	Kind     kind;
	Reason   reason;
	uint32_t op;
	uint64_t count;
	uint64_t value;
};

bool IsTimeKind(Kind kind) {
	switch (kind) {
		case Kind::FullDrain:
		case Kind::TickWait:
		case Kind::PriorityWait:
		case Kind::BlockedPoll:
		case Kind::Submit:
		case Kind::GpuBusy:
		case Kind::GpuGap:
		case Kind::QueueLockWait:
		case Kind::ShaderCompile:
		case Kind::PipelineCreate:
		case Kind::Lookahead:
		case Kind::GpuThreadIdle: return true;
		default: return false;
	}
}

void Report(const Snapshot& before, const Snapshot& after, double seconds, bool interval = true) {
	const auto frames = after.frames - before.frames;
	const auto per    = [frames](double value) { return frames == 0 ? 0.0 : value / frames; };

	std::array<uint64_t, KindCount> kind_count {};
	std::array<uint64_t, KindCount> kind_value {};
	std::vector<Row>                rows;
	for (size_t kind = 0; kind < KindCount; kind++) {
		for (size_t reason = 0; reason < ReasonCount; reason++) {
			for (uint32_t op = 0; op < OpCount; op++) {
				const auto index = Index(static_cast<Kind>(kind), static_cast<Reason>(reason), op);
				const auto count = after.count[index] - before.count[index];
				if (count == 0) {
					continue;
				}
				const auto value = after.value[index] - before.value[index];
				kind_count[kind] += count;
				kind_value[kind] += value;
				rows.push_back({static_cast<Kind>(kind), static_cast<Reason>(reason), op, count,
				                value});
			}
		}
	}

	std::string text = fmt::format(
	    "drain-stats: {:.1f}s frames={} ({:.1f}/s) presents={}", seconds, frames,
	    frames / seconds, after.presents - before.presents);
	for (const auto kind: {Kind::FullDrain, Kind::TickWait, Kind::PriorityWait, Kind::BlockedPoll,
	                       Kind::Submit, Kind::QueueLockWait, Kind::GpuBusy, Kind::GpuGap}) {
		const auto k  = static_cast<size_t>(kind);
		const auto ms = static_cast<double>(kind_value[k]) / 1e6;
		text += fmt::format(" | {} n={} {:.1f}ms ({:.2f}ms/frame)", KindName(kind), kind_count[k],
		                    ms, per(ms));
	}
	const auto rb = static_cast<size_t>(Kind::Readback);
	text += fmt::format(" | readback n={} {:.1f}MiB clean={}\n", kind_count[rb],
	                    static_cast<double>(kind_value[rb]) / (1024.0 * 1024.0),
	                    kind_count[static_cast<size_t>(Kind::ReadbackClean)]);
	text += FrameTimeSummary(before, after);
	// Zones are swapped out per interval, so the session total leaves them out.
	if (interval) {
		text += WorkloadSummary(frames);
		text += Loader::GamePatch::GameSpeedLine();
		text += ZoneSummary(frames);
		text += BarrierSummary(frames);
	}

	std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
		const bool a_time = IsTimeKind(a.kind);
		const bool b_time = IsTimeKind(b.kind);
		if (a_time != b_time) {
			return a_time;
		}
		return a_time ? a.value > b.value : a.count > b.count;
	});
	size_t printed = 0;
	for (const auto& row: rows) {
		if (printed++ == 48) {
			break;
		}
		if (IsTimeKind(row.kind)) {
			const auto ms = static_cast<double>(row.value) / 1e6;
			text += fmt::format("  {:<14} {:<26} {:<26} n={:<6} {:8.2f}ms avg={:.3f}ms\n",
			                    KindName(row.kind), ReasonName(row.reason), OpName(row.op),
			                    row.count, ms, ms / static_cast<double>(row.count));
		} else if (row.kind == Kind::OcclusionQuery || row.kind == Kind::OcclusionPredicate ||
		           row.kind == Kind::GpuTimestamp || row.kind == Kind::StaleRead) {
			text += fmt::format("  {:<14} {:<26} {:<26} n={:<6} ({:.1f}/frame)\n", KindName(row.kind),
			                    ReasonName(row.reason), OpName(row.op), row.count,
			                    per(static_cast<double>(row.count)));
		} else if (row.kind == Kind::IndirectArgsCpu || row.kind == Kind::IndirectArgsGpu) {
			text += fmt::format("  {:<14} {:<26} {:<26} n={:<6} mesh={}\n", KindName(row.kind),
			                    ReasonName(row.reason), OpName(row.op), row.count, row.value);
		} else if (row.kind == Kind::DccCheck || row.kind == Kind::DccGpuCheck) {
			text += fmt::format("  {:<14} {:<26} {:<26} n={:<6} {}={}\n", KindName(row.kind),
			                    ReasonName(row.reason), OpName(row.op), row.count,
			                    row.kind == Kind::DccCheck ? "cleared-slices" : "slices",
			                    row.value);
		} else {
			text += fmt::format("  {:<14} {:<26} {:<26} n={:<6} {:8.2f}MiB\n", KindName(row.kind),
			                    ReasonName(row.reason), OpName(row.op), row.count,
			                    static_cast<double>(row.value) / (1024.0 * 1024.0));
		}
	}
	std::unordered_map<uint64_t, FaultSite> sites;
	{
		std::lock_guard lock(g_site_mutex);
		sites.swap(g_sites);
	}
	std::vector<const FaultSite*> site_rows;
	std::vector<uint64_t>         site_keys;
	for (const auto& [key, site]: sites) {
		site_rows.push_back(&site);
		site_keys.push_back(key);
	}
	std::vector<size_t> site_order(site_rows.size());
	for (size_t i = 0; i < site_order.size(); i++) site_order[i] = i;
	std::sort(site_order.begin(), site_order.end(),
	          [&](size_t a, size_t b) { return site_rows[a]->ns > site_rows[b]->ns; });
	for (size_t i = 0; i < std::min<size_t>(site_order.size(), 8); i++) {
		const auto& site = *site_rows[site_order[i]];
		const auto  pc   = site_keys[site_order[i]] & ~(uint64_t {1} << 63u);
		const auto  ms   = static_cast<double>(site.ns) / 1e6;
		text += fmt::format("  fault-site     {:<5} pc={:#014x} thread={:<24} n={:<6} {:8.2f}ms "
		                    "avg={:.3f}ms addr={:#014x}",
		                    site.write ? "write" : "read", pc, site.thread, site.count, ms,
		                    ms / static_cast<double>(site.count), site.last_address);
		if (site.written != 0) {
			text += fmt::format(" writer={} range={:#014x}+{:#x} known={}/{} age={:.2f}frames",
			                    OpName(site.writer_op), site.writer_begin, site.writer_size,
			                    site.written, site.count,
			                    static_cast<double>(site.frame_age) /
			                        static_cast<double>(site.written));
		}
		text += '\n';
	}
	Log::WriteToConsoleAndLog(text);
}

void Run(std::stop_token stop, uint32_t interval_seconds) {
	auto previous      = Take();
	auto previous_time = std::chrono::steady_clock::now();
	const auto first   = previous;
	const auto start   = previous_time;
	while (!stop.stop_requested()) {
		{
			std::unique_lock lock(g_reporter_mutex);
			g_reporter_wake.wait_for(lock, stop, std::chrono::seconds(interval_seconds),
			                         [] { return false; });
		}
		auto current      = Take();
		auto current_time = std::chrono::steady_clock::now();
		if (stop.stop_requested()) {
			if (g_final_report.load(std::memory_order_acquire)) {
				Log::WriteToConsoleAndLog("drain-stats: session total\n");
				Report(first, current,
				       std::chrono::duration<double>(current_time - start).count(), false);
			}
			break;
		}
		Report(previous, current,
		       std::chrono::duration<double>(current_time - previous_time).count());
		previous      = std::move(current);
		previous_time = current_time;
	}
}

} // namespace

void Start(uint32_t interval_seconds) {
	if (interval_seconds == 0 || g_reporter.joinable()) {
		return;
	}
	g_enabled.store(true, std::memory_order_relaxed);
	Hitch::g_on.store(true, std::memory_order_relaxed);
	g_reporter = std::jthread(Run, interval_seconds);
}

void Stop() {
	if (g_reporter.joinable()) {
		g_final_report.store(true, std::memory_order_release);
		g_reporter.request_stop();
		g_reporter.join();
	}
	g_enabled.store(false, std::memory_order_relaxed);
	Hitch::g_on.store(false, std::memory_order_relaxed);
	StopCoreGuards();
}


namespace {
struct QueueEvent {
	std::atomic<uint64_t>    ns {0};
	std::atomic<const char*> what {nullptr};
	std::atomic<uint64_t>    a {0};
	std::atomic<uint64_t>    b {0};
	std::atomic<uint32_t>    tid {0};
};
constexpr size_t                    QueueRing = 4096;
std::array<QueueEvent, QueueRing>   g_queue_events {};
std::atomic<uint64_t>               g_queue_next {0};
uint64_t QueueNowNs() noexcept {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
	                                 std::chrono::steady_clock::now().time_since_epoch())
	                                 .count());
}

// Every queue event from `from_ns` on, oldest first: what held the GPU during a slow wait.
std::string QueueEventsSince(uint64_t wait_start_ns) {
	const uint64_t from_ns = wait_start_ns - 100'000'000;
	std::string text;
	const uint64_t next  = g_queue_next.load(std::memory_order_acquire);
	const uint64_t first = next > QueueRing ? next - QueueRing : 0;
	uint64_t       begin = next;
	while (begin > first && g_queue_events[(begin - 1) % QueueRing].ns.load(std::memory_order_relaxed) >= from_ns) {
		begin--;
	}
	for (uint64_t i = next - begin > 600 ? next - 600 : begin; i < next; i++) {
		const auto& e = g_queue_events[i % QueueRing];
		const char*    w = e.what.load(std::memory_order_relaxed);
		const uint64_t b = e.b.load();
		const auto     ms = (static_cast<double>(e.ns.load()) - static_cast<double>(wait_start_ns)) / 1e6;
		if ((b >> 63u) != 0) { // A recorded kind: a = value, b = reason << 16 | packet.
			text += fmt::format(" | {:+.1f} {} {:x} {}/{} t{}", ms, w != nullptr ? w : "?", e.a.load(),
			                    ReasonName(static_cast<Reason>((b >> 16u) & 0xffu)), OpName(b & 0xffffu), e.tid.load());
		} else {
			text += fmt::format(" | {:+.1f} {} {:x} {:x} t{}", ms, w != nullptr ? w : "?", e.a.load(), b, e.tid.load());
		}
	}
	return text;
}

std::mutex                                  g_gpu_mutex;
struct GpuRun {
	uint64_t start, end, tick, upload;
	uint32_t cause, draws, dispatches;
	std::array<uint64_t, BufferShaderSlots> shaders;
	bool operator<(const GpuRun& o) const { return start < o.start; }
};
std::array<GpuRun, 8192> g_gpu_runs {};
uint64_t                                    g_gpu_next = 0;
struct PendingWindow {
	uint64_t    start;
	uint64_t    end;
	std::string label;
};
std::vector<PendingWindow> g_gpu_windows;

void AddGpuWindow(uint64_t start, uint64_t end, std::string label) {
	std::scoped_lock lock(g_gpu_mutex);
	if (g_gpu_windows.size() < 32) {
		g_gpu_windows.push_back({start, end, std::move(label)});
	}
}

// Under g_gpu_mutex: the GPU runs overlapping [start - 100 ms, end], relative to start, and how
// much of the wait itself the GPU spent on our buffers.
std::string GpuRunsAround(const PendingWindow& w) {
	std::vector<GpuRun> runs;
	const uint64_t from  = w.start - 100'000'000;
	const uint64_t first = g_gpu_next > g_gpu_runs.size() ? g_gpu_next - g_gpu_runs.size() : 0;
	for (uint64_t i = first; i < g_gpu_next; i++) {
		const auto& r = g_gpu_runs[i % g_gpu_runs.size()];
		if (r.end >= from && r.start <= w.end) {
			runs.push_back(r);
		}
	}
	std::sort(runs.begin(), runs.end());
	uint64_t busy = 0;
	uint64_t cover = w.start;
	for (const auto& r: runs) {
		const uint64_t a = std::max(r.start, cover);
		const uint64_t b = std::min(r.end, w.end);
		if (b > a) {
			busy += b - a;
			cover = b;
		}
	}
	std::string text = fmt::format("gpu-trace {}: GPU busy on our buffers {:.1f} of {:.1f} ms; runs (ms from wait start; tick packet/reason draws dispatches upload-KiB):",
	                               w.label, static_cast<double>(busy) / 1e6,
	                               static_cast<double>(w.end - w.start) / 1e6);
	const size_t skip = runs.size() > 80 ? runs.size() - 80 : 0;
	for (size_t i = skip; i < runs.size(); i++) {
		const auto& r = runs[i];
		text += fmt::format(" [{:+.1f},{:+.1f} #{} {}/{} d{} c{} u{}]",
		                    (static_cast<double>(r.start) - static_cast<double>(w.start)) / 1e6,
		                    (static_cast<double>(r.end) - static_cast<double>(w.start)) / 1e6, r.tick,
		                    OpName(r.cause & 0xffffu), ReasonName(static_cast<Reason>((r.cause >> 16u) & 0xffu)),
		                    r.draws, r.dispatches, r.upload >> 10u);
		for (const uint64_t s: r.shaders) {
			if (s != 0) {
				text.insert(text.size() - 1, fmt::format(" {}{:x}", (s >> 63u) != 0 ? "cs" : "ps", s & ~(uint64_t {1} << 63u)));
			}
		}
	}
	return text + "\n";
}

// Any single wait of 20 ms or more, with the waiting thread and its stack (exe offsets, resolved
// offline with the PDB by lab\pgo\resolve_slow_waits.py): one bench run names every stall.
void ReportSlowWait(Kind kind, Reason reason, uint32_t pm4_op, uint64_t ns) noexcept {
	static std::atomic<uint32_t> printed {0};
	if (printed.fetch_add(1, std::memory_order_relaxed) >= 3000) {
		return;
	}
	std::string text = fmt::format("slow-wait: {}/{}/{} {:.1f}ms t={:.3f}", KindName(kind), ReasonName(reason),
	                               OpName(pm4_op), static_cast<double>(ns) / 1e6,
	                               std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
	                                   .count());
#ifdef _WIN32
	wchar_t* name = nullptr;
	if (GetThreadDescription(GetCurrentThread(), &name) >= 0 && name != nullptr) {
		std::string narrow;
		for (const wchar_t* c = name; *c != 0 && narrow.size() < 40; c++) {
			narrow += static_cast<char>(*c < 128 ? *c : '?');
		}
		text += " thread=" + narrow;
		LocalFree(name);
	}
	void*          frames[24] {};
	const auto     count = RtlCaptureStackBackTrace(2, 24, frames, nullptr);
	const auto     base  = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
	text += " stack:";
	for (unsigned i = 0; i < count; i++) {
		const auto a = reinterpret_cast<uintptr_t>(frames[i]);
		text += a >= base && a - base < 0x10000000u ? fmt::format(" +{:x}", a - base) : std::string(" ?");
	}
#endif
	if (kind == Kind::FullDrain || kind == Kind::TickWait || kind == Kind::PriorityWait) {
		Log::WriteToConsoleAndLog(text + "\n");
		text = "queue-trace (ms from wait start, from -100; what a b thread):" + QueueEventsSince(QueueNowNs() - ns);
		AddGpuWindow(QueueNowNs() - ns, QueueNowNs(),
		             fmt::format("{} {:.1f}ms t={:.3f}", KindName(kind), static_cast<double>(ns) / 1e6,
		                         std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count()));
	}
	text += "\n";
	Log::WriteToConsoleAndLog(text);
}
} // namespace

void TraceQueue(const char* what, uint64_t a, uint64_t b) noexcept {
	const uint64_t slot = g_queue_next.fetch_add(1, std::memory_order_acq_rel);
	auto& s = g_queue_events[slot % QueueRing];
	s.ns.store(QueueNowNs(), std::memory_order_relaxed);
	s.what.store(what, std::memory_order_relaxed);
	s.a.store(a, std::memory_order_relaxed);
	s.b.store(b, std::memory_order_relaxed);
#ifdef _WIN32
	s.tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
#endif
}

void TraceGpuRun(uint64_t start_ns, uint64_t end_ns, uint64_t tick, uint32_t cause, uint32_t draws,
                 uint32_t dispatches, uint64_t upload_bytes, const uint64_t* shaders) noexcept {
	std::vector<std::string> ready;
	{
		std::scoped_lock lock(g_gpu_mutex);
		auto& run = g_gpu_runs[g_gpu_next++ % g_gpu_runs.size()];
		run       = {start_ns, end_ns, tick, upload_bytes, cause, draws, dispatches, {}};
		if (shaders != nullptr) {
			std::copy_n(shaders, BufferShaderSlots, run.shaders.begin());
		}
		// A window is printed once runs past its end (+300 ms) have been read: its own are in.
		for (size_t i = 0; i < g_gpu_windows.size();) {
			if (start_ns > g_gpu_windows[i].end + 300'000'000) {
				ready.push_back(GpuRunsAround(g_gpu_windows[i]));
				g_gpu_windows.erase(g_gpu_windows.begin() + static_cast<ptrdiff_t>(i));
			} else {
				i++;
			}
		}
	}
	for (const auto& text: ready) {
		Log::WriteToConsoleAndLog(text);
	}
}

#ifdef _WIN32
extern "C" __declspec(dllimport) int __stdcall QueryThreadCycleTime(void* thread, unsigned long long* cycles);
#endif

namespace {
// What the calling thread recorded since its last "fl" line; only Thread_Gpu prints, so its own.
thread_local std::array<uint64_t, KindCount> t_frame_log_values {};
thread_local std::array<uint32_t, KindCount> t_frame_log_counts {};
std::atomic<uint64_t>                        g_frame_log_other_wait {0};
std::atomic<uint64_t>                        g_frame_log_frame {1};

// stdout is unbuffered, so a printf in the middle of a frame costs several writes. Lines wait here and
// go out together about once a second (a killed run loses the last second).
void FrameLogLine(const std::string& line) {
	static std::mutex  mutex;
	static std::string text;
	static int64_t     written = 0;
	std::string        out;
	{
		std::scoped_lock lock(mutex);
		text += line;
		const int64_t now = SteadyNs();
		if (now - written < 1'000'000'000) {
			return;
		}
		written = now;
		out.swap(text);
	}
	std::fwrite(out.data(), 1, out.size(), stdout);
}
} // namespace

bool FrameLogEnabled() noexcept {
	static const bool enabled = [] {
		const char* text = std::getenv("KYTY_FRAME_LOG");
		return text != nullptr && text[0] == '1';
	}();
	return enabled && Enabled();
}

uint64_t FrameLogFrame() noexcept {
	return g_frame_log_frame.load(std::memory_order_relaxed);
}

void FrameLogEnd() noexcept {
	if (!FrameLogEnabled()) {
		return;
	}
	unsigned long long cycles = 0;
#ifdef _WIN32
	(void)QueryThreadCycleTime(reinterpret_cast<void*>(static_cast<intptr_t>(-2)), &cycles);
#endif
	using Common::DebugCounters::Counter;
	static constexpr std::array<Counter, 5> Counters {Counter::GpuFaults, Counter::BufferUploadBytes,
	                                                  Counter::TextureUploadBytes, Counter::ShadersCompiled,
	                                                  Counter::PipelinesCreated};
	static std::array<uint64_t, 5> last {};
	std::array<uint64_t, 5>        delta {};
	for (size_t i = 0; i < Counters.size(); i++) {
		const uint64_t now = Common::DebugCounters::Get(Counters[i]);
		delta[i]           = now - last[i];
		last[i]            = now;
	}
	static unsigned long long last_cycles = 0;
	static uint64_t           last_tsc    = 0;
	static uint64_t           last_ns     = 0;
	const uint64_t            tsc         = __rdtsc();
	const uint64_t            ns          = static_cast<uint64_t>(SteadyNs());
	const auto us = [](Kind kind) { return t_frame_log_values[static_cast<size_t>(kind)] / 1000; };
	const uint64_t join = g_frame_join_ns.exchange(0, std::memory_order_relaxed);
	// frame, end time, length, cycles used / cycles passed, draws, dispatches, then us Thread_Gpu spent
	// joining uploads, in full drains, tick waits, priority waits, blocked polls, idle, compiling shaders,
	// creating pipelines and walking ahead, us other threads waited for the GPU, drains, page faults,
	// KiB uploaded to buffers and textures, shaders, pipelines.
	FrameLogLine(fmt::format(
	    "fl {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}\n", FrameLogFrame(), ns,
	    last_ns != 0 ? (ns - last_ns) / 1000 : 0, cycles - last_cycles, tsc - last_tsc,
	    g_frame_draws.exchange(0, std::memory_order_relaxed),
	    g_frame_dispatches.exchange(0, std::memory_order_relaxed), join / 1000, us(Kind::FullDrain),
	    us(Kind::TickWait), us(Kind::PriorityWait), us(Kind::BlockedPoll), us(Kind::GpuThreadIdle),
	    us(Kind::ShaderCompile), us(Kind::PipelineCreate), us(Kind::Lookahead),
	    g_frame_log_other_wait.exchange(0, std::memory_order_relaxed) / 1000,
	    t_frame_log_counts[static_cast<size_t>(Kind::FullDrain)], delta[0], delta[1] / 1024, delta[2] / 1024,
	    delta[3], delta[4]));
	t_frame_log_values.fill(0);
	t_frame_log_counts.fill(0);
	last_cycles = cycles;
	last_tsc    = tsc;
	last_ns     = ns;
	g_frame_log_frame.fetch_add(1, std::memory_order_relaxed);
}

void FrameLogGpu(uint64_t frame, uint64_t start_ns, uint64_t end_ns, uint64_t busy_ns) noexcept {
	// Buffers are read in submission order: a newer frame's buffer closes the one before it.
	static uint64_t current = 0, first = 0, last = 0, busy = 0, buffers = 0;
	if (frame > current) {
		if (buffers != 0) {
			FrameLogLine(fmt::format("fg {} {} {} {} {}\n", current, busy / 1000, (last - first) / 1000, first, buffers));
		}
		current = frame;
		first   = start_ns;
		last    = end_ns;
		busy    = 0;
		buffers = 0;
	}
	first = std::min(first, start_ns);
	last  = std::max(last, end_ns);
	busy += busy_ns;
	buffers++;
}

void FrameLogZones(uint64_t frame, const ZoneSample* samples, size_t count) noexcept {
	static uint64_t                                       current = 0;
	static std::map<std::pair<uint32_t, uint64_t>, uint64_t> sums;
	if (frame > current) {
		if (!sums.empty()) {
			std::vector<std::pair<uint64_t, std::pair<uint32_t, uint64_t>>> top;
			for (const auto& [key, ns]: sums) {
				top.push_back({ns, key});
			}
			std::sort(top.rbegin(), top.rend());
			std::string line = fmt::format("fz {}", current);
			for (size_t i = 0; i < top.size() && i < 40; i++) {
				line += fmt::format(" {}:{:016x}:{}", top[i].second.first, top[i].second.second, top[i].first / 1000);
			}
			FrameLogLine(line + "\n");
		}
		sums.clear();
		current = frame;
	}
	for (size_t i = 0; i < count; i++) {
		sums[{static_cast<uint32_t>(samples[i].zone), samples[i].key}] += samples[i].ns;
		if (samples[i].zone == Zone::BufferCopy && IsBufferCopyUploadSubKey(samples[i].key)) {
			sums[{static_cast<uint32_t>(Zone::BufferCopy), BufferCopyUploadTotalKey}] += samples[i].ns;
		}
	}
}

namespace {

// The part of the "hitch:" line that a time of the graphics thread belongs to; false: to none.
bool PartOf(Kind kind, Reason reason, Hitch::Part& part) noexcept {
	switch (kind) {
		case Kind::ShaderCompile: part = Hitch::Part::Shader; return true;
		case Kind::PipelineCreate: part = Hitch::Part::Pipeline; return true;
		case Kind::Lookahead: part = Hitch::Part::Ahead; return true;
		case Kind::BlockedPoll: part = Hitch::Part::Blocked; return true;
		case Kind::GpuThreadIdle: part = Hitch::Part::Idle; return true;
		case Kind::FullDrain:
		case Kind::TickWait:
		case Kind::PriorityWait:
			part = reason == Reason::BufferGc || reason == Reason::TextureGc ? Hitch::Part::Collector : Hitch::Part::Card;
			return true;
		default: return false; // (Another thread submits, unless --async-submit is off.)
	}
}

// A time that ended at `end_ns` (0: now), for the frame's "hitch:" line.
void NoteHitchTime(Kind kind, Reason reason, uint64_t ns, uint64_t end_ns) noexcept {
	auto&      ledger = Hitch::g_ledger;
	const auto end    = [end_ns] { return end_ns != 0 ? end_ns : static_cast<uint64_t>(SteadyNs()); };
	if (kind == Kind::GpuBusy) {
		ledger.CardBusy(ns, end());
		return;
	}
	if (!GuestGpu::IsGpuThread()) {
		// (A page fault of the game is counted whole, with its waits: RecordFaultSite.)
		if ((kind == Kind::FullDrain || kind == Kind::TickWait || kind == Kind::PriorityWait) &&
		    reason == Reason::KernelInvalidate) {
			ledger.OnGameThread(true, ns, end()); // The kernel wrote for the game, into memory the card still used.
		} else if (kind == Kind::Submit && reason == Reason::PresentFrame) {
			ledger.Present(ns);
		}
		return;
	}
	// (Every collection that waits drains once and then waits for the callbacks: that is one wait.)
	if (Hitch::Part part {}; PartOf(kind, reason, part)) {
		ledger.OnGraphicsThread(part, ns, end(), part != Hitch::Part::Collector || kind != Kind::PriorityWait);
	}
}

// Only one thread publishes its waits. (KYTY_CMD_SPLIT, off by default, has two that count as the graphics thread.)
std::atomic<bool> g_waits_claimed {false};
struct WaitClaim {
	bool mine = !g_waits_claimed.exchange(true);
	~WaitClaim() {
		if (mine) {
			Hitch::g_ledger.Close(0);
			g_waits_claimed.store(false);
		}
	}
	WaitClaim() noexcept                   = default;
	WaitClaim(const WaitClaim&)            = delete;
	WaitClaim& operator=(const WaitClaim&) = delete;
};

inline void RecordHere(Kind kind, Reason reason, uint32_t pm4_op, uint64_t value, uint64_t end_ns) noexcept {
	if (FrameLogEnabled()) [[unlikely]] {
		t_frame_log_values[static_cast<size_t>(kind)] += value;
		t_frame_log_counts[static_cast<size_t>(kind)]++;
		if ((kind == Kind::FullDrain || kind == Kind::TickWait || kind == Kind::PriorityWait) && !GuestGpu::IsGpuThread()) {
			g_frame_log_other_wait.fetch_add(value, std::memory_order_relaxed);
		}
	}
	if (value >= 20'000'000 &&
	    (kind == Kind::FullDrain || kind == Kind::TickWait || kind == Kind::PriorityWait || kind == Kind::BlockedPoll ||
	     kind == Kind::Submit || kind == Kind::QueueLockWait || kind == Kind::ShaderCompile ||
	     kind == Kind::PipelineCreate || kind == Kind::GpuThreadIdle)) [[unlikely]] {
		ReportSlowWait(kind, reason, pm4_op, value);
	}
	// Stall recorder: game-side events and every GPU wait of 1 ms or more go into the queue ring.
	const bool wait = kind == Kind::FullDrain || kind == Kind::TickWait || kind == Kind::PriorityWait ||
	                  kind == Kind::BlockedPoll;
	if ((wait && value >= 1'000'000) || kind == Kind::Readback || kind == Kind::OcclusionQuery ||
	    kind == Kind::OcclusionPredicate || kind == Kind::GpuTimestamp || kind == Kind::ShaderCompile ||
	    kind == Kind::PipelineCreate || kind == Kind::StaleRead || kind == Kind::IndirectArgsGpu ||
	    kind == Kind::DccGpuCheck) {
		TraceQueue(KindName(kind), value,
		           (uint64_t {1} << 63u) | (static_cast<uint64_t>(reason) << 16u) | (pm4_op & 0xffffu));
	}
	auto& cell = g_cells[Index(kind, reason, pm4_op)];
	cell.count.fetch_add(1, std::memory_order_relaxed);
	cell.value.fetch_add(value, std::memory_order_relaxed);
	auto& frame = g_frame_cells[static_cast<size_t>(kind)];
	frame.count.fetch_add(1, std::memory_order_relaxed);
	frame.value.fetch_add(value, std::memory_order_relaxed);
	if (IsTimeKind(kind)) {
		NoteHitchTime(kind, reason, value, end_ns);
		if ((kind == Kind::FullDrain || kind == Kind::TickWait || kind == Kind::PriorityWait ||
		     kind == Kind::BlockedPoll || kind == Kind::Submit || kind == Kind::ShaderCompile ||
		     kind == Kind::PipelineCreate) &&
		    value > g_frame_worst_ns.load(std::memory_order_relaxed)) {
			g_frame_worst_ns.store(value, std::memory_order_relaxed);
			g_frame_worst_tag.store(
			    (static_cast<uint64_t>(kind) << 48u) | (static_cast<uint64_t>(reason) << 32u) | pm4_op,
			    std::memory_order_relaxed);
		}
	}
}

} // namespace

uint64_t OpenWait(Kind kind, Reason reason, uint64_t start_ns) noexcept {
	Hitch::Part part {};
	if (!GuestGpu::IsGpuThread() || !PartOf(kind, reason, part)) {
		return NoOpenWait;
	}
	thread_local const WaitClaim claim;
	return claim.mine ? Hitch::g_ledger.Open(part, start_ns) : NoOpenWait;
}

void CloseWait(uint64_t outer) noexcept {
	Hitch::g_ledger.Close(outer);
}

void NoteUploadWait(uint64_t start_ns) noexcept {
	const auto end = static_cast<uint64_t>(SteadyNs());
	if (end - start_ns >= 100'000) {
		Hitch::g_ledger.OnGraphicsThread(Hitch::Part::Upload, end - start_ns, end);
	}
}

void Record(Kind kind, Reason reason, uint32_t pm4_op, uint64_t value) noexcept {
	RecordHere(kind, reason, pm4_op, value, 0);
}

void RecordUntil(Kind kind, Reason reason, uint32_t pm4_op, uint64_t value, uint64_t end_ns) noexcept {
	RecordHere(kind, reason, pm4_op, value, end_ns);
}

void RecordFaultSite(uint64_t pc, uint64_t address, bool write, uint64_t ns, uint64_t end_ns) noexcept {
	if (!Enabled()) {
		return;
	}
	TraceQueue(write ? "fault-write" : "fault-read", address, ns);
	if (GuestGpu::IsGpuThread()) {
		if (write) {
			Hitch::g_ledger.OnGraphicsThread(Hitch::Part::WriteFault, ns, end_ns);
		}
	} else if (LibKernel::PthreadSelfOrNull() != nullptr) { // (Not a drawing worker or another thread of ours.)
		Hitch::g_ledger.OnGameThread(write, ns, end_ns);
	}
	const auto key = (pc & ~(uint64_t {1} << 63u)) | (write ? uint64_t {1} << 63u : 0);
	GpuWrite   writer;
	if (!write) {
		std::lock_guard lock(g_write_mutex);
		for (size_t i = 1; i <= WriteHistory; i++) {
			const auto& entry = g_writes[(g_write_next + WriteHistory - i) % WriteHistory];
			if (entry.end != 0 && address >= entry.begin && address < entry.end) {
				writer = entry;
				break;
			}
		}
	}
	std::lock_guard lock(g_site_mutex);
	auto&           site = g_sites[key];
	if (writer.end != 0) {
		site.written++;
		site.frame_age += g_frames.load(std::memory_order_relaxed) - writer.frame;
		site.writer_op    = writer.op;
		site.writer_begin = writer.begin;
		site.writer_size  = writer.end - writer.begin;
	}
	if (site.count == 0) {
		char name[64] = "(host thread)";
		if (auto self = LibKernel::PthreadSelfOrNull(); self != nullptr) {
			if (LibKernel::PthreadGetname(self, name) != 0) {
				std::snprintf(name, sizeof(name), "(unnamed guest)");
			}
		}
		site.thread = name;
		site.write  = write;
	}
	site.count++;
	site.ns += ns;
	site.last_address = address;
}

void RecordGpuWrite(uint64_t vaddr, uint64_t size) noexcept {
	if (!Enabled()) {
		return;
	}
	std::lock_guard lock(g_write_mutex);
	g_writes[g_write_next] = {vaddr, vaddr + size, g_frames.load(std::memory_order_relaxed),
	                          t_pm4_op};
	g_write_next = (g_write_next + 1) % WriteHistory;
}

void NoteBarrierSlow(const char* source, uint64_t src_stages, uint64_t dst_stages) noexcept {
	if (!Enabled()) {
		return;
	}
	std::lock_guard lock(g_barrier_mutex);
	g_barriers[{source, src_stages, dst_stages}]++;
}

void RecordZones(const ZoneSample* samples, size_t count) noexcept {
	if (!Enabled() || count == 0) {
		return;
	}
	std::lock_guard lock(g_zone_mutex);
	for (size_t i = 0; i < count; i++) {
		auto& cell = g_zones[{samples[i].zone, samples[i].key}];
		cell.count++;
		cell.ns += samples[i].ns;
		cell.pixels += samples[i].pixels;
		if (samples[i].zone == Zone::BufferCopy && IsBufferCopyUploadSubKey(samples[i].key)) {
			auto& total = g_zones[{Zone::BufferCopy, BufferCopyUploadTotalKey}];
			total.count++;
			total.ns += samples[i].ns;
		}
	}
}

void RecordSampledZoneFrame(const ZoneSample* samples, size_t count, uint64_t frame_gpu_ns,
                            uint64_t neighbour_gpu_ns) noexcept {
	if (!Enabled() || count == 0) {
		return;
	}
	std::lock_guard lock(g_zone_mutex);
	for (size_t i = 0; i < count; i++) {
		auto& cell = g_zones[{samples[i].zone, samples[i].key}];
		cell.count++;
		cell.ns += samples[i].ns;
		cell.pixels += samples[i].pixels;
		if (samples[i].zone == Zone::BufferCopy && IsBufferCopyUploadSubKey(samples[i].key)) {
			auto& total = g_zones[{Zone::BufferCopy, BufferCopyUploadTotalKey}];
			total.count++;
			total.ns += samples[i].ns;
		}
	}
	g_zone_sample_totals.sampled_frames++;
	g_zone_sample_totals.frame_gpu_ns += frame_gpu_ns;
	if (neighbour_gpu_ns != 0) {
		g_zone_sample_totals.neighbour_gpu_ns += neighbour_gpu_ns;
		g_zone_sample_totals.neighbour_frames++;
	}
}

uint64_t FrameCount() noexcept {
	return g_frames.load(std::memory_order_relaxed);
}

namespace {

// A new game frame took `ms`. Frames of 50 ms or more (a hitch of three or more refreshes) print
// where their time went (hitchLine.h) and what was recorded during them; every frame then starts a
// new accumulation.
void ReportHitch(int64_t ms, uint64_t now_ns) noexcept {
	constexpr int64_t HitchMs       = 50;
	constexpr size_t  MaxHitchLines = 4000; // Short lines, so that a slow start leaves room for the fights.
	constexpr size_t  MaxDetails    = 400;
	static size_t     printed       = 0;
	static Hitch::PrintRule lines;
	auto                    hitch = Hitch::g_ledger.Take(now_ns);
	std::array<uint64_t, KindCount> counts {};
	std::array<uint64_t, KindCount> values {};
	for (size_t kind = 0; kind < KindCount; kind++) {
		counts[kind] = g_frame_cells[kind].count.exchange(0, std::memory_order_relaxed);
		values[kind] = g_frame_cells[kind].value.exchange(0, std::memory_order_relaxed);
	}
	const uint64_t worst_ns  = g_frame_worst_ns.exchange(0, std::memory_order_relaxed);
	const uint64_t worst_tag = g_frame_worst_tag.load(std::memory_order_relaxed);
	// This frame's work, to compare hitch frames with normal ones.
	using Common::DebugCounters::Counter;
	static constexpr std::array<Counter, 7> FrameCounters {Counter::Draws, Counter::Dispatches, Counter::GpuFaults,
	                                                       Counter::BufferUploadBytes, Counter::TextureUploadBytes,
	                                                       Counter::ShadersCompiled, Counter::PipelinesCreated};
	static std::array<uint64_t, 7> last {};
	std::array<uint64_t, 7>        delta {};
	for (size_t i = 0; i < FrameCounters.size(); i++) {
		const uint64_t now = Common::DebugCounters::Get(FrameCounters[i]);
		delta[i]           = now - last[i];
		last[i]            = now;
	}
	// Median of recent frames' draws, dispatches and upload bytes, for scale.
	static std::array<uint64_t, 4> typical {};
	for (size_t i = 0; i < 4; i++) {
		const uint64_t v = delta[i == 2 ? 3 : i == 3 ? 4 : i];
		typical[i]       = ms < 50 ? (typical[i] * 15 + v) / 16 : typical[i];
	}
	if (ms < HitchMs || !lines.Print(ms, MaxHitchLines)) {
		return;
	}
	hitch.number      = g_frames.load();
	hitch.ms          = static_cast<uint64_t>(ms);
	hitch.draws       = delta[0];
	hitch.usual_draws = typical[0];
	hitch.upload      = delta[3] + delta[4];
	// The line for everybody, and behind it all counts of the frame for us (the problem report leaves that one out).
	std::string text = Hitch::FormatLine(hitch).data();
	if (printed++ >= MaxDetails) {
		Log::WriteToConsoleAndLog(text + "\n");
		return;
	}
	text += fmt::format("\nhitch-detail: frame {}:", hitch.number);
	for (size_t kind = 0; kind < KindCount; kind++) {
		if (counts[kind] == 0) {
			continue;
		}
		const auto k = static_cast<Kind>(kind);
		if (IsTimeKind(k)) {
			text += fmt::format(" {} n={} {:.1f}ms", KindName(k), counts[kind],
			                    static_cast<double>(values[kind]) / 1e6);
		} else if (k == Kind::Readback) {
			text += fmt::format(" {} n={} {:.1f}MiB", KindName(k), counts[kind],
			                    static_cast<double>(values[kind]) / (1024.0 * 1024.0));
		}
	}
	text += fmt::format(" | frame draws={} (usual {}) dispatches={} (usual {}) faults={} buf-up={}KiB (usual {}) "
	                    "tex-up={}KiB (usual {}) shaders={} pipelines={}",
	                    delta[0], typical[0], delta[1], typical[1], delta[2], delta[3] / 1024, typical[2] / 1024,
	                    delta[4] / 1024, typical[3] / 1024, delta[5], delta[6]);
	if (worst_ns != 0) {
		text += fmt::format(" worst={}/{}/{} {:.1f}ms", KindName(static_cast<Kind>(worst_tag >> 48u)),
		                    ReasonName(static_cast<Reason>((worst_tag >> 32u) & 0xFFu)),
		                    OpName(static_cast<uint32_t>(worst_tag & 0xFFFFFFFFu)), static_cast<double>(worst_ns) / 1e6);
	}
	if (hitch.write_n + hitch.read_n != 0) {
		text += fmt::format(" game-faults write n={} {:.1f}ms read n={} {:.1f}ms", hitch.write_n,
		                    static_cast<double>(hitch.write_ns) / 1e6, hitch.read_n,
		                    static_cast<double>(hitch.read_ns) / 1e6);
	}
	text += fmt::format(" t={:.3f}\n", std::chrono::duration<double>(
	                                      std::chrono::steady_clock::now().time_since_epoch())
	                                      .count());
	Log::WriteToConsoleAndLog(text);
}

} // namespace

uint64_t TimelineNow() noexcept {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
	                                 std::chrono::steady_clock::now().time_since_epoch())
	                                 .count());
}

bool TimelineActive() noexcept {
	struct Window {
		uint64_t begin = 0;
		uint64_t end   = 0;
	};
	static const Window window = [] {
		const char* text = std::getenv("KYTY_DEBUG_GPU_TIMELINE");
		if (text == nullptr) {
			return Window {};
		}
		char*        rest     = nullptr;
		const double start    = std::strtod(text, &rest);
		const double duration = rest != nullptr && *rest == ':' ? std::strtod(rest + 1, nullptr) : 2.0;
		const auto   now      = TimelineNow();
		return Window {now + static_cast<uint64_t>(start * 1e9),
		               now + static_cast<uint64_t>((start + duration) * 1e9)};
	}();
	if (window.end == 0 || !Enabled()) {
		return false;
	}
	const auto now = TimelineNow();
	return now >= window.begin && now < window.end;
}

std::string CurrentContext() {
	return fmt::format("op={} reason={} thread={}", OpName(t_pm4_op), ReasonName(t_reason),
	                   GuestGpu::IsGpuThread() ? "cp" : "other");
}

void TimelineWait(Kind kind, Reason reason, uint32_t pm4_op,
                  std::chrono::steady_clock::time_point begin,
                  std::chrono::steady_clock::time_point end) noexcept {
	if (!TimelineActive()) {
		return;
	}
	const auto ns = [](std::chrono::steady_clock::time_point time) {
		return static_cast<uint64_t>(
		    std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count());
	};
	// Last token: the waiting thread (cp = Thread_Gpu; other = game or helper threads, whose waits
	// are no command-processor time).
	std::printf("tl wait %" PRIu64 " %" PRIu64 " %s %s %s %s\n", ns(begin), ns(end),
	            KindName(kind), ReasonName(reason), OpName(pm4_op).c_str(),
	            GuestGpu::IsGpuThread() ? "cp" : "other");
	if (QueueSyncEnabled() && GuestGpu::IsGpuThread()) {
		std::printf("tl qs cw %" PRIu64 " %" PRIu64 " %u %s %s %s\n", ns(begin), ns(end),
		            CurrentGuestQueue(), KindName(kind), ReasonName(reason), OpName(pm4_op).c_str());
	}
}

namespace {

// KYTY_DEBUG_QUEUE_SYNC: each guest queue's draws and dispatches (Thread_Gpu only), and the last
// written buffer ranges with the queue and shader that wrote them.
std::array<std::array<uint64_t, 2>, 64> g_queue_calls {};
struct QueueWrite {
	uint64_t begin  = 0;
	uint64_t end    = 0;
	uint64_t ns     = 0;
	uint64_t shader = 0;
	uint32_t queue  = 0;
};
constexpr size_t        QueueWriteHistory = size_t {1} << 16u;
std::mutex              g_queue_write_mutex;
std::vector<QueueWrite> g_queue_writes;
size_t                  g_queue_write_next = 0;

} // namespace

bool QueueSyncEnabled() noexcept {
	static const bool enabled = std::getenv("KYTY_DEBUG_QUEUE_SYNC") != nullptr;
	return enabled;
}

bool QueueSyncActive() noexcept {
	return QueueSyncEnabled() && TimelineActive();
}

uint32_t CurrentGuestQueue() noexcept {
	return g_debug_submission_queue.load(std::memory_order_relaxed);
}

void QueueSyncLine(const char* what, const std::string& text) noexcept {
	const auto  queue = CurrentGuestQueue();
	const auto& calls = g_queue_calls[queue % g_queue_calls.size()];
	if (ZoneOrderEnabled()) {
		g_zone_order_break.store(true, std::memory_order_relaxed);
		std::printf("tl qs %s %" PRIu64 " %u %" PRIu64 " %" PRIu64 " %s @%" PRIu64 "\n", what,
		            TimelineNow(), queue, calls[0], calls[1], text.c_str(),
		            g_zone_order.load(std::memory_order_relaxed));
		return;
	}
	std::printf("tl qs %s %" PRIu64 " %u %" PRIu64 " %" PRIu64 " %s\n", what, TimelineNow(), queue,
	            calls[0], calls[1], text.c_str());
}

void NoteQueueCall(bool dispatch) noexcept {
	g_queue_calls[CurrentGuestQueue() % g_queue_calls.size()][dispatch ? 1 : 0]++;
}

void NoteQueueWrite(uint64_t vaddr, uint64_t size) noexcept {
	if (!QueueSyncActive()) {
		return;
	}
	const uint32_t  queue = GuestGpu::IsGpuThread() ? CurrentGuestQueue() : 0xffu;
	std::lock_guard lock(g_queue_write_mutex);
	if (g_queue_writes.empty()) {
		g_queue_writes.resize(QueueWriteHistory);
	}
	g_queue_writes[g_queue_write_next] = {vaddr, vaddr + size, TimelineNow(), t_binding_shader, queue};
	g_queue_write_next = (g_queue_write_next + 1) % QueueWriteHistory;
}

void NoteQueueReadFault(uint64_t vaddr) noexcept {
	if (!QueueSyncActive()) {
		return;
	}
	QueueWrite writer {};
	int        writer_queue = -1;
	{
		std::lock_guard lock(g_queue_write_mutex);
		for (size_t i = 1; i <= g_queue_writes.size(); i++) {
			const auto& write =
			    g_queue_writes[(g_queue_write_next + QueueWriteHistory - i) % QueueWriteHistory];
			if (write.end == 0) {
				break;
			}
			if (vaddr >= write.begin && vaddr < write.end) {
				writer       = write;
				writer_queue = static_cast<int>(write.queue);
				break;
			}
		}
	}
	// Writer queue (-1: no buffer write recorded in the window), when, and its shader.
	QueueSyncLine("rf", fmt::format("{:#x} {} {} {:016x} {}", vaddr, writer_queue, writer.ns,
	                                writer.shader, OpName(t_pm4_op)));
}

void NoteWindowFocus(bool focused) noexcept {
	CoreGuardNoteWindowFocus(focused);
	if (!focused) {
		int64_t expected = 0;
		g_unfocused_since.compare_exchange_strong(expected, SteadyNs());
		return;
	}
	if (const auto since = g_unfocused_since.exchange(0); since != 0) {
		g_unfocused_ns.fetch_add(static_cast<uint64_t>(SteadyNs() - since), std::memory_order_relaxed);
	}
}

void CountFrame(bool new_frame) noexcept {
	if (new_frame) {
		CoreGuardNoteFrame();
	}
	if (!Enabled()) {
		return;
	}
	g_presents.fetch_add(1, std::memory_order_relaxed);
	TraceQueue(new_frame ? "frame" : "frame-repeat");
	if (new_frame) {
		g_frames.fetch_add(1, std::memory_order_relaxed);
		// KYTY_DEBUG_AB with KYTY_DEBUG_AB_OFF_FILE: one line a frame (time, 1 on / 0 off) for
		// run\ab-summary.ps1, without the whole timeline.
		static const bool ab_frames = std::getenv("KYTY_DEBUG_AB") != nullptr &&
		                              (std::getenv("KYTY_DEBUG_AB_OFF_FILE") != nullptr ||
		                               std::getenv("KYTY_DEBUG_AB_SECONDS") != nullptr);
		if (ab_frames) {
			std::printf("ab frame %" PRIu64 " %d\n", TimelineNow(), AbFeatureOff() ? 0 : 1);
		}
		if (TimelineActive()) {
			// With KYTY_DEBUG_AB: the features' state from this frame on (1 on, 0 off).
			static const bool ab = std::getenv("KYTY_DEBUG_AB") != nullptr;
			if (ab) {
				std::printf("tl frame %" PRIu64 " %d\n", TimelineNow(), AbFeatureOff() ? 0 : 1);
			} else {
				std::printf("tl frame %" PRIu64 "\n", TimelineNow());
			}
			std::printf("tl count %" PRIu64 " %" PRIu64 "\n",
			            g_frame_draws.exchange(0, std::memory_order_relaxed),
			            g_frame_dispatches.exchange(0, std::memory_order_relaxed));
			std::printf("tl frx %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
			            g_frame_join_ns.exchange(0, std::memory_order_relaxed),
			            g_frame_bda_ns.exchange(0, std::memory_order_relaxed),
			            g_frame_bda_passes.exchange(0, std::memory_order_relaxed),
			            g_frame_upload_bytes.exchange(0, std::memory_order_relaxed));
			if (CpSplitStatsEnabled()) {
				std::printf("tl cpx %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
				            static_cast<uint64_t>(__rdtsc()),
				            g_cpx_draw.exchange(0, std::memory_order_relaxed),
				            g_cpx_dispatch.exchange(0, std::memory_order_relaxed),
				            g_cpx_other.exchange(0, std::memory_order_relaxed),
				            g_cpx_between.exchange(0, std::memory_order_relaxed));
			}
		}
		// Presents come from one thread; time between new game frames, in whole milliseconds.
		static std::chrono::steady_clock::time_point last;
		const auto now = std::chrono::steady_clock::now();
		if (last != std::chrono::steady_clock::time_point {}) {
			const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last).count();
			g_frame_ms[static_cast<size_t>(std::clamp<int64_t>(ms, 0, FrameBuckets - 1))]
			    .fetch_add(1, std::memory_order_relaxed);
			ReportHitch(ms, SteadyTime(now));
			if (FrameLogEnabled()) [[unlikely]] {
				FrameLogLine(fmt::format("fp {} {}\n", TimelineNow(),
				                         std::chrono::duration_cast<std::chrono::microseconds>(now - last).count()));
			}
		}
		last = now;
	}
}

} // namespace Libs::Graphics::DrainStats
