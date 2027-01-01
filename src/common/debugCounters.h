// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef KYTY_COMMON_DEBUG_COUNTERS_H_
#define KYTY_COMMON_DEBUG_COUNTERS_H_

#include <atomic>
#include <cstdint>

namespace Common::DebugCounters {

// Monotonic event counters and gauges for the performance panel. Updates are relaxed atomics,
// cheap enough for hot paths and safe in signal handlers. Rates come from the reader comparing
// two snapshots.
enum class Counter {
	// GPU work.
	Draws,
	DrawInstances,
	IndirectDraws,
	Dispatches,
	QueueSubmits,
	GpuWaits,     // CPU blocked on a GPU timeline semaphore.
	GpuWaitNs,
	GpuFaults,    // Guest writes to GPU-tracked memory.
	ShadersCompiled,
	ShaderCompileNs,
	PipelinesCreated,
	PipelineCreateNs,
	// Caches.
	TextureUploadBytes,
	TextureDownloadBytes,
	TextureEvictions,
	BufferUploadBytes,
	BufferDownloadBytes,
	BufferEvictions,
	// Presentation.
	FlipsRequested,
	FlipsRejected, // Guest flip queue was full.
	LateVblanks,   // The present thread fell behind the vblank rate.
	SwapchainRecreations,
	DroppedPresents,
	// Emulator.
	GuestThreadsCreated,
	GuestThreadsExited,
	EmulatedInstructions, // Host CPU lacked an instruction the guest used.
	UnresolvedImportCalls,
	GuestFileReadBytes,
	GuestFileWriteBytes,
	AudioUnderruns,
	Vblanks, // Emulated vblanks the present thread gave the game (1.3.5 diagnostics: 60 a second when on time).
	Count
};

enum class Gauge {
	TextureCacheBytes,
	TextureImages,
	BufferCacheBytes,
	Count
};

namespace Detail {
// One cache line each: several threads count at the same time, Thread_Gpu twice per draw.
struct alignas(64) Slot {
	std::atomic<uint64_t> value {};
};
inline Slot g_counters[static_cast<int>(Counter::Count)] {};
inline Slot g_gauges[static_cast<int>(Gauge::Count)] {};
} // namespace Detail

inline void Add(Counter counter, uint64_t value = 1) noexcept {
	Detail::g_counters[static_cast<int>(counter)].value.fetch_add(value, std::memory_order_relaxed);
}

inline void Adjust(Gauge gauge, int64_t delta) noexcept {
	Detail::g_gauges[static_cast<int>(gauge)].value.fetch_add(static_cast<uint64_t>(delta),
	                                                    std::memory_order_relaxed);
}

[[nodiscard]] inline uint64_t Get(Counter counter) noexcept {
	return Detail::g_counters[static_cast<int>(counter)].value.load(std::memory_order_relaxed);
}

[[nodiscard]] inline uint64_t Get(Gauge gauge) noexcept {
	return Detail::g_gauges[static_cast<int>(gauge)].value.load(std::memory_order_relaxed);
}

} // namespace Common::DebugCounters

#endif /* KYTY_COMMON_DEBUG_COUNTERS_H_ */
