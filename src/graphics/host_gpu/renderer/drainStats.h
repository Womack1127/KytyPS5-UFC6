// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAINSTATS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAINSTATS_H_

#include "graphics/host_gpu/renderer/gtWhere.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <type_traits>
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif

// Opt-in accounting of host waits on the GPU (--drain-stats). Wait sites record their kind and
// duration under the calling thread's innermost reason scope and the PM4 packet it is executing.
// When disabled, a wait site costs one relaxed load.
namespace Libs::Graphics::DrainStats {

enum class Reason : uint8_t {
	Unattributed,
	GuestReadFault,
	GuestWriteFault,
	GpuThreadReadFault,
	GpuThreadWriteFault,
	KernelInvalidate,
	DccClear,
	Predicate,
	GdsReadback,
	Unmap,
	TexturePendingDownload,
	FreeImage,
	TextureGc,
	BufferGc,
	UploadRingWrap,
	StreamRingWrap,
	DownloadRingWrap,
	FaultBuffer,
	PresentFrame,
	EagerReadback,
	Count,
};

enum class Kind : uint8_t {
	FullDrain,     // Submits the open command buffer and waits for it.
	TickWait,      // Blocks on an already submitted tick.
	PriorityWait,  // Blocks until publication callbacks up to a tick have run.
	BlockedPoll,   // Thread_Gpu idles because every queue is suspended.
	Readback,      // A buffer download was recorded; the value is its size in bytes.
	ReadbackClean, // ReadMemory found nothing to download.
	DccMetaWrite,  // A GPU write covered known DCC metadata; the value is its size in bytes.
	DccCheck,      // A DCC lookup read GPU-written metadata; the value is slices it cleared.
	DccGpuCheck,   // A DCC lookup checked GPU-written metadata on the GPU; the value is slices.
	Submit,        // vkQueueSubmit, including the wait for the queue lock; the value is ns.
	QueueLockWait, // Time a submit waited for the queue lock (held by present or another submit).
	IndirectArgsCpu, // An indirect draw read CPU-clean args; the value counts mesh-emulated draws.
	IndirectArgsGpu, // An indirect draw read GPU-written args; the value counts mesh-emulated draws.
	GpuBusy,       // GPU execution time (union of command-buffer intervals), in ns.
	GpuGap,        // GPU time between command buffers with none executing, in ns.
	OcclusionQuery,     // A ZPASS_DONE occlusion-counter dump.
	OcclusionPredicate, // SET_PREDICATION on occlusion results.
	GpuTimestamp,       // A GPU timestamp write (RELEASE_MEM/EOP or COPY_DATA of the clock).
	ShaderCompile,      // Shader lookup that took at least 1 ms (a new permutation), in ns.
	PipelineCreate,     // Pipeline lookup that took at least 1 ms (a new pipeline), in ns.
	Lookahead,          // A pipeline look-ahead walk, including the shaders it translated, in ns.
	GpuThreadIdle,      // Thread_Gpu waiting for a submission or command, in ns.
	StaleRead,          // A guest read answered with previous bytes (relaxed readback).
	Count,
};

// GPU work zones (KYTY_GPU_ZONES=1 with --drain-stats). The render scheduler timestamps each
// change of zone in its recording buffer and charges the interval up to the next timestamp to
// the zone that opened it. Work recorded without a mark joins the zone before it.
enum class Zone : uint8_t {
	Unmarked,           // From the start of a command buffer to its first mark.
	GameDraw,           // A guest draw, keyed by its pixel shader hash (vertex shader without one).
	GameDrawPredicated, // A GameDraw under SET_PREDICATION, e.g. behind an occlusion query.
	GameDispatch,       // A guest compute dispatch, keyed by its shader hash.
	MeshArgs,           // The mesh indirect-arguments pre-pass.
	Tiler,              // Tiling and detiling compute for texture uploads and downloads.
	DccClear,           // DCC fast-clear resolves.
	FaultBuffer,        // The GPU page-fault buffer scan.
	Blit,               // Blit-helper draws (format conversions and scaled copies).
	ImageCopy,          // Image copies and clears recorded by images and the texture cache.
	BufferCopy,         // Buffer cache and stream-buffer copies, uploads, and downloads.
	GameDispatchAsync,  // A GameDispatch from an asynchronous compute queue (ACB).
	Count,
};

struct ZoneSample {
	Zone     zone;
	uint64_t key;
	uint64_t pixels; // Render area of the interval's first draw, or 0.
	uint64_t ns;
};

// BufferCopy zone keys: 1=download, 2=upload total, 4=fill.
// Split upload sub-keys (0x20..0x23 single SynchronizeBuffer, 0x30..0x33 batch FlushUploadBatch)
// are also folded into key 2 in DrainStats so key 2 stays the exact upload total.
constexpr uint64_t BufferCopyUploadTotalKey   = 2;
constexpr uint64_t BufferCopyUploadSingleBase = 0x20;
constexpr uint64_t BufferCopyUploadBatchBase  = 0x30;

[[nodiscard]] inline uint64_t BufferCopyUploadKey(bool batch, uint64_t bytes) noexcept {
	const uint64_t size_class = bytes <= 4096u           ? 0u
	                            : bytes <= 65536u        ? 1u
	                            : bytes <= 1024u * 1024u ? 2u
	                                                     : 3u;
	return (batch ? BufferCopyUploadBatchBase : BufferCopyUploadSingleBase) | size_class;
}

[[nodiscard]] inline bool IsBufferCopyUploadSubKey(uint64_t key) noexcept {
	return (key >= BufferCopyUploadSingleBase && key < BufferCopyUploadSingleBase + 4u) ||
	       (key >= BufferCopyUploadBatchBase && key < BufferCopyUploadBatchBase + 4u);
}

[[nodiscard]] inline const char* BufferCopyUploadSubKeyName(uint64_t key) noexcept {
	switch (key) {
		case BufferCopyUploadSingleBase + 0u: return "single <=4K";
		case BufferCopyUploadSingleBase + 1u: return "single <=64K";
		case BufferCopyUploadSingleBase + 2u: return "single <=1M";
		case BufferCopyUploadSingleBase + 3u: return "single >1M";
		case BufferCopyUploadBatchBase + 0u: return "batch <=4K";
		case BufferCopyUploadBatchBase + 1u: return "batch <=64K";
		case BufferCopyUploadBatchBase + 2u: return "batch <=1M";
		case BufferCopyUploadBatchBase + 3u: return "batch >1M";
		default: return nullptr;
	}
}

// PM4 packets are indexed by opcode; IT_NOP packets carrying a Kyty custom code use 256 + code.
constexpr uint32_t Pm4OpCount = 256 + 64;
constexpr uint32_t NoPm4Op    = Pm4OpCount;

inline std::atomic_bool         g_enabled {false};
inline thread_local Reason      t_reason = Reason::Unattributed;
inline thread_local uint32_t    t_pm4_op = NoPm4Op;
// The compute shader whose bindings are being prepared (diagnostics: gpu-write-blame).
inline thread_local uint64_t    t_binding_shader = 0;
// An end-of-pipe label write is faulting (diagnostics: gpu-write-blame names only these).
inline thread_local bool        t_eop_label_write = false;
// The PM4 packet being executed carries the predication bit.
inline thread_local bool        t_predicated = false;
// Set while an asynchronous compute queue's command processor runs (GPU zones tell its
// dispatches apart: they share the graphics queue here, unlike on the PS5).
inline thread_local bool        t_async_compute = false;
// Guest instruction that raised the page fault being handled on this thread.
inline thread_local uint64_t    t_fault_pc = 0;

[[nodiscard]] inline bool Enabled() noexcept {
	return g_enabled.load(std::memory_order_relaxed);
}

// Draw and dispatch packets Thread_Gpu processed since the last new frame (timeline "tl count"
// lines: whether heavy frames have more calls or more expensive ones).
inline std::atomic<uint64_t> g_frame_draws {0};
inline std::atomic<uint64_t> g_frame_dispatches {0};
// Per command buffer as well (gpu-trace tags: what the buffer held).
inline std::atomic<uint64_t> g_buffer_draws {0};
inline std::atomic<uint64_t> g_buffer_dispatches {0};
inline std::atomic<uint64_t> g_buffer_upload_bytes {0};
// The last BufferShaderSlots distinct game shaders recorded into the open command buffer (top bit:
// dispatch), for gpu-trace tags. Only Thread_Gpu records game calls.
constexpr uint32_t                                       BufferShaderSlots = 6;
inline std::array<std::atomic<uint64_t>, BufferShaderSlots> g_buffer_shaders {};
inline std::atomic<uint32_t>                             g_buffer_shader_next {0};
inline void NoteBufferShader(uint64_t hash, bool dispatch) noexcept {
	if (!Enabled() || hash == 0) {
		return;
	}
	const uint64_t tagged = (hash & ~(uint64_t {1} << 63u)) | (dispatch ? uint64_t {1} << 63u : 0);
	for (const auto& s: g_buffer_shaders) {
		if (s.load(std::memory_order_relaxed) == tagged) {
			return;
		}
	}
	g_buffer_shaders[g_buffer_shader_next.fetch_add(1, std::memory_order_relaxed) % BufferShaderSlots].store(
	    tagged, std::memory_order_relaxed);
}
inline void NoteCallPacket(bool dispatch) noexcept {
	if (Enabled()) {
		(dispatch ? g_frame_dispatches : g_frame_draws).fetch_add(1, std::memory_order_relaxed);
		(dispatch ? g_buffer_dispatches : g_buffer_draws).fetch_add(1, std::memory_order_relaxed);
	}
}
// Per new frame as well ("tl frx" lines): ns Submit spent joining the upload helper, ns and count of
// BDA synchronization passes, bytes uploaded into buffers (heavy frames with the same call count).
inline std::atomic<uint64_t> g_frame_join_ns {0};
inline std::atomic<uint64_t> g_frame_bda_ns {0};
inline std::atomic<uint64_t> g_frame_bda_passes {0};
inline std::atomic<uint64_t> g_frame_upload_bytes {0};

// KYTY_FRAME_LOG=1 (with --drain-stats): one "fl" line per game frame from Thread_Gpu, one "fg" line
// with the GPU time of that frame's command buffers, one "fp" line per new frame shown, and with
// KYTY_GPU_ZONES=1 one "fz" line with the frame's most expensive shaders. lab/pgo/frame_report.py reads them.
[[nodiscard]] bool     FrameLogEnabled() noexcept;
[[nodiscard]] uint64_t FrameLogFrame() noexcept; // The frame Thread_Gpu is recording.
void                   FrameLogEnd() noexcept;   // Thread_Gpu reached the end of a frame.
void                   FrameLogGpu(uint64_t frame, uint64_t start_ns, uint64_t end_ns, uint64_t busy_ns) noexcept;
struct ZoneSample;
void                   FrameLogZones(uint64_t frame, const ZoneSample* samples, size_t count) noexcept;
// KYTY_DEBUG_CP_SPLIT_STATS=1 (with the timeline): TSC ticks Thread_Gpu spent per frame in draw,
// dispatch and other PM4 handlers and between handlers ("tl cpx" lines; CP split slice S0).
[[nodiscard]] inline bool CpSplitStatsEnabled() noexcept {
	static const bool enabled = std::getenv("KYTY_DEBUG_CP_SPLIT_STATS") != nullptr;
	return enabled;
}
inline std::atomic<uint64_t> g_cpx_draw {0};
inline std::atomic<uint64_t> g_cpx_dispatch {0};
inline std::atomic<uint64_t> g_cpx_other {0};
inline std::atomic<uint64_t> g_cpx_between {0};
inline void NoteFrameUpload(uint64_t bytes) noexcept {
	if (Enabled()) {
		g_frame_upload_bytes.fetch_add(bytes, std::memory_order_relaxed);
		g_buffer_upload_bytes.fetch_add(bytes, std::memory_order_relaxed);
	}
}

// KYTY_DEBUG_BARRIER_SOURCES=1 (with --drain-stats): host pipeline barriers, render pass begins and
// timestamp writes per frame by the code path that records them, with the src->dst stage masks
// they use. On NVIDIA a barrier with shader stages on either side drains the pipe (an Nsight trace
// of a fight: SMs idle 36 % of the frame at ~700 drains a frame); the lines say which paths those
// are. Off, a call site costs one static bool check.
[[nodiscard]] inline bool BarrierSourcesEnabled() noexcept {
	static const bool enabled = std::getenv("KYTY_DEBUG_BARRIER_SOURCES") != nullptr;
	return enabled;
}
// `source` is a string literal naming the path; masks are VkPipelineStageFlags2 bits (the legacy
// VkPipelineStageFlags bits have the same values), 0 for render pass begins.
void NoteBarrierSlow(const char* source, uint64_t src_stages, uint64_t dst_stages) noexcept;
// KYTY_NSIGHT_LABELS=1: the render scheduler's hook that ends the open Nsight label and opens
// "barrier <source>" (CommandScheduler::BarrierLabelThunk), so a barrier's wait is not counted
// as the previous draw's or dispatch's time. Called before the barrier is recorded.
inline void (*g_barrier_label)(const char* source) noexcept = nullptr;
template <typename T>
[[nodiscard]] constexpr uint64_t StageBits(T stages) noexcept {
	if constexpr (std::is_enum_v<T> || std::is_integral_v<T>) {
		return static_cast<uint64_t>(stages);
	} else {
		return static_cast<uint64_t>(static_cast<typename T::MaskType>(stages)); // vk::Flags
	}
}
template <typename Src, typename Dst>
inline void NoteBarrier(const char* source, Src src_stages, Dst dst_stages) noexcept {
	if (g_barrier_label != nullptr) [[unlikely]] {
		g_barrier_label(source);
	}
	if (BarrierSourcesEnabled()) [[unlikely]] {
		NoteBarrierSlow(source, StageBits(src_stages), StageBits(dst_stages));
	}
}
inline void NoteBarrier(const char* source) noexcept {
	if (g_barrier_label != nullptr) [[unlikely]] {
		g_barrier_label(source);
	}
	if (BarrierSourcesEnabled()) [[unlikely]] {
		NoteBarrierSlow(source, 0, 0);
	}
}
// A pipelineBarrier2: the union of its barriers' stage masks.
template <typename Dependency>
inline void NoteBarrier2(const char* source, const Dependency& dependency) noexcept {
	if (g_barrier_label != nullptr) [[unlikely]] {
		g_barrier_label(source);
	}
	if (!BarrierSourcesEnabled()) [[likely]] {
		return;
	}
	uint64_t   src = 0;
	uint64_t   dst = 0;
	const auto add = [&](const auto* barriers, uint32_t count) {
		for (uint32_t i = 0; i < count; i++) {
			src |= StageBits(barriers[i].srcStageMask);
			dst |= StageBits(barriers[i].dstStageMask);
		}
	};
	add(dependency.pMemoryBarriers, dependency.memoryBarrierCount);
	add(dependency.pBufferMemoryBarriers, dependency.bufferMemoryBarrierCount);
	add(dependency.pImageMemoryBarriers, dependency.imageMemoryBarrierCount);
	NoteBarrierSlow(source, src, dst);
}

// KYTY_DEBUG_GPU_TIMELINE=<start s>:<seconds> (with --drain-stats): during that window after the
// first call, "tl" lines in stdout give each command buffer's handover time on the GPU thread and
// its GPU start and end timestamps, and each GPU-thread idle period (waiting for the game), all in
// ns, so a log reader can align the two clocks.
[[nodiscard]] bool     TimelineActive() noexcept;
[[nodiscard]] uint64_t TimelineNow() noexcept;
// A blocking wait for the GPU (full drain, tick or priority wait) on the timeline: "tl wait"
// <begin ns> <end ns> <kind> <reason> <PM4 packet>.
// The packet, drain reason and thread this thread works for (diagnostic lines).
[[nodiscard]] std::string CurrentContext();
void                   TimelineWait(Kind kind, Reason reason, uint32_t pm4_op,
                                    std::chrono::steady_clock::time_point begin,
                                    std::chrono::steady_clock::time_point end) noexcept;

// KYTY_DEBUG_QUEUE_SYNC=1 (in the KYTY_DEBUG_GPU_TIMELINE window): "tl qs" lines name the guest
// queue (0 graphics, 1 + n asynchronous compute queue n) of each CP label or memory write,
// WAIT_REG_MEM, ACQUIRE_MEM, submission slice and CP wait for the GPU, with the queue's draws and
// dispatches so far; a CP read fault names the queue whose command last wrote the bytes.
// A log reader counts the waits between the queues per frame: could the
// asynchronous queues run on a Vulkan queue of their own (the title in Pro mode, 2026-10-31)?
[[nodiscard]] bool     QueueSyncEnabled() noexcept;
[[nodiscard]] bool     QueueSyncActive() noexcept;
// The guest queue Thread_Gpu processes (see above).
[[nodiscard]] uint32_t CurrentGuestQueue() noexcept;
// KYTY_DEBUG_ZONE_ORDER=1: number of the last GPU zone mark, and whether a queue event followed it.
inline std::atomic<uint64_t> g_zone_order {0};
inline std::atomic<bool>     g_zone_order_break {false};
[[nodiscard]] inline bool    ZoneOrderEnabled() noexcept {
	static const bool enabled = std::getenv("KYTY_DEBUG_ZONE_ORDER") != nullptr;
	return enabled;
}
// Prints "tl qs <what> <ns> <queue> <draws> <dispatches> <text>".
void                   QueueSyncLine(const char* what, const std::string& text) noexcept;
// Thread_Gpu finished a draw or dispatch packet of the current queue.
void                   NoteQueueCall(bool dispatch) noexcept;
// A command of the current queue writes [vaddr, vaddr + size) (buffer cache).
void                   NoteQueueWrite(uint64_t vaddr, uint64_t size) noexcept;
// Thread_Gpu faults reading vaddr: prints the command that last wrote it.
void                   NoteQueueReadFault(uint64_t vaddr) noexcept;

// Starts the periodic reporter. Records are ignored until this is called.
void Start(uint32_t interval_seconds);
void Stop();

void Record(Kind kind, Reason reason, uint32_t pm4_op, uint64_t value) noexcept;
// The same for a time that ended at `end_ns` on the steady clock (a caller that has just read it).
void RecordUntil(Kind kind, Reason reason, uint32_t pm4_op, uint64_t value, uint64_t end_ns) noexcept;
// The graphics thread begins a wait: a frame that ends meanwhile counts it up to there ("hitch:" line). Returns what CloseWait
// wants when it is over, before the time is recorded. NoOpenWait: nothing was noted (another thread).
inline constexpr uint64_t NoOpenWait = ~uint64_t {0};
[[nodiscard]] uint64_t    OpenWait(Kind kind, Reason reason, uint64_t start_ns) noexcept;
void                      CloseWait(uint64_t outer) noexcept;
// The graphics thread waited for the upload helper since `start_ns`, until now.
void NoteUploadWait(uint64_t start_ns) noexcept;
// Queue events (submits, acquires, presents) into a ring; a slow GPU wait prints those inside it.
void TraceQueue(const char* what, uint64_t a = 0, uint64_t b = 0) noexcept;
// One main-queue command buffer's GPU run, on the steady clock (ns). Slow waits print, shortly
// after they end, the GPU runs around them: was the GPU busy with our work or idle?
// Tags: the buffer's tick, the packet and drain reason that closed it (op | reason << 16), and the
// draws, dispatches and upload bytes recorded into it.
void TraceGpuRun(uint64_t start_ns, uint64_t end_ns, uint64_t tick = 0, uint32_t cause = 0,
                 uint32_t draws = 0, uint32_t dispatches = 0, uint64_t upload_bytes = 0,
                 const uint64_t* shaders = nullptr) noexcept;
void CountFrame(bool new_frame) noexcept;
// Number of new game frames presented so far (incremented in CountFrame).
[[nodiscard]] uint64_t FrameCount() noexcept;
// The game window gained or lost keyboard focus (alt-tab); each interval reports the time without it.
void NoteWindowFocus(bool focused) noexcept;
// A GPU-memory fault stalled the faulting thread for `ns`, until `end_ns` (steady clock); keyed by the faulting instruction.
void RecordFaultSite(uint64_t pc, uint64_t address, bool write, uint64_t ns, uint64_t end_ns) noexcept;
// A recorded GPU command writes [vaddr, vaddr+size). Read fault sites report the newest such
// writer of their address and how many frames ago it was recorded.
void RecordGpuWrite(uint64_t vaddr, uint64_t size) noexcept;
// GPU time of one command buffer's zone intervals.
void RecordZones(const ZoneSample* samples, size_t count) noexcept;
// KYTY_GPU_ZONES_SAMPLE: one completed sampled frame's zone intervals, its own GPU busy time, and
// the mean GPU busy time of its non-sampled neighbour frames (0 if none).
void RecordSampledZoneFrame(const ZoneSample* samples, size_t count, uint64_t frame_gpu_ns,
                            uint64_t neighbour_gpu_ns) noexcept;

inline void Record(Kind kind, uint64_t value) noexcept {
	if (Enabled()) {
		Record(kind, t_reason, t_pm4_op, value);
	}
}

[[nodiscard]] inline Reason CurrentReason() noexcept {
	return t_reason;
}

[[nodiscard]] inline uint32_t Pm4Op(uint32_t opcode, uint32_t custom) noexcept {
	return opcode == 0x10u && custom < 64u ? 256u + custom : (opcode & 0xffu);
}

inline void SetPm4Op(uint32_t op) noexcept {
	t_pm4_op = op;
}

[[nodiscard]] inline uint64_t SteadyTime(std::chrono::steady_clock::time_point time) noexcept {
	return static_cast<uint64_t>(
	    std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count());
}

class ReasonScope final {
public:
	explicit ReasonScope(Reason reason) noexcept: m_previous(t_reason) { t_reason = reason; }
	~ReasonScope() { t_reason = m_previous; }
	ReasonScope(const ReasonScope&)            = delete;
	ReasonScope& operator=(const ReasonScope&) = delete;

private:
	Reason m_previous;
};

class Pm4OpScope final {
public:
	explicit Pm4OpScope(uint32_t op) noexcept: m_previous(t_pm4_op) { t_pm4_op = op; }
	~Pm4OpScope() { t_pm4_op = m_previous; }
	Pm4OpScope(const Pm4OpScope&)            = delete;
	Pm4OpScope& operator=(const Pm4OpScope&) = delete;

private:
	uint32_t m_previous;
};

// Times a lookup that is usually a cache hit and records it only when it took at least 1 ms,
// i.e. it compiled something. Costs one relaxed load when drain stats are off. It runs for every
// draw, so it reads the CPU's counter; the system clock (10 times dearer) only converts a slow one.
class SlowLookupTimer final {
public:
	explicit SlowLookupTimer(Kind kind) noexcept: m_kind(kind), m_enabled(Enabled()) {
		if (m_enabled) {
			(void)ClockBase();
			m_start = __rdtsc();
		}
	}
	~SlowLookupTimer() {
		if (m_enabled) {
			// No CPU counts fewer than 500,000 in a millisecond.
			if (const uint64_t ticks = __rdtsc() - m_start; ticks >= 500000) [[unlikely]] {
				RecordSlow(ticks);
			}
		}
	}
	SlowLookupTimer(const SlowLookupTimer&)            = delete;
	SlowLookupTimer& operator=(const SlowLookupTimer&) = delete;

private:
	struct Base {
		uint64_t                              ticks = __rdtsc();
		std::chrono::steady_clock::time_point time  = std::chrono::steady_clock::now();
	};
	static const Base& ClockBase() {
		static const Base base;
		return base;
	}
	// The counter's rate comes from the time since the first timer, which a slow lookup is part of.
	void RecordSlow(uint64_t ticks) const {
		const auto& base    = ClockBase();
		const auto  now     = std::chrono::steady_clock::now();
		const auto  elapsed = std::chrono::duration<double, std::nano>(now - base.time);
		const auto  ns      = static_cast<double>(ticks) * elapsed.count() / static_cast<double>(__rdtsc() - base.ticks);
		if (ns >= 1000000.0) {
			RecordUntil(m_kind, t_reason, t_pm4_op, static_cast<uint64_t>(ns), SteadyTime(now));
		}
	}

	uint64_t m_start = 0;
	Kind     m_kind;
	bool     m_enabled;
};

// KYTY_GT_WHERE: where the GPU thread is in a timed wait. Two kinds of these timers are around work, not a wait.
[[nodiscard]] constexpr GtWhere::Kind WaitPlace(Kind kind) noexcept {
	return kind == Kind::GpuThreadIdle || kind == Kind::BlockedPoll ? GtWhere::Idle
	       : kind == Kind::Lookahead                                ? GtWhere::LookUp
	       : kind == Kind::Submit                                   ? GtWhere::Commands
	                                                                : GtWhere::Card;
}

// Times one blocking wait. Construct it only on the path that actually blocks.
class WaitTimer final {
public:
	explicit WaitTimer(Kind kind) noexcept: m_place(WaitPlace(kind)), m_kind(kind), m_enabled(Enabled()) {
		if (m_enabled) {
			m_start = std::chrono::steady_clock::now();
			m_outer = OpenWait(m_kind, t_reason, SteadyTime(m_start));
		}
	}
	~WaitTimer() {
		if (m_enabled) {
			const auto end     = std::chrono::steady_clock::now();
			const auto elapsed = end - m_start;
			if (m_outer != NoOpenWait) {
				CloseWait(m_outer);
			}
			RecordUntil(m_kind, t_reason, t_pm4_op,
			            static_cast<uint64_t>(
			                std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count()),
			            SteadyTime(end));
			if (m_kind == Kind::FullDrain || m_kind == Kind::TickWait ||
			    m_kind == Kind::PriorityWait) {
				TimelineWait(m_kind, t_reason, t_pm4_op, m_start, end);
			}
		}
	}
	WaitTimer(const WaitTimer&)            = delete;
	WaitTimer& operator=(const WaitTimer&) = delete;

private:
	GtWhere::Scope                        m_place;
	std::chrono::steady_clock::time_point m_start {};
	uint64_t                              m_outer = NoOpenWait;
	Kind                                  m_kind;
	bool                                  m_enabled;
};

} // namespace Libs::Graphics::DrainStats

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAINSTATS_H_
