// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FORKJOIN_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FORKJOIN_H_

#include "common/slotVector.h"
#include "common/stallPoint.h"
#include "graphics/host_gpu/renderer/forkDrawCounts.h"
#include "graphics/host_gpu/renderer/gtStops.h"
#include "graphics/host_gpu/renderer/oldTables.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

// KYTY_FORK_DRAWS=1 (off by default): in a run of draws with nothing between them but register
// writes, a worker thread prepares and records the second part while the GPU thread does the
// first (DrawForker, graphics/guest_gpu/command_processor/drawForker.h). The worker only reads
// the caches: at any path that would change shared state it stops ("bails") before that draw,
// and the GPU thread does the rest itself. This header is the part the renderer's paths see.
namespace Libs::Graphics {

// KYTY_FORK_WORKERS: the most fork workers (each has a lane of its own).
inline constexpr uint32_t ForkLanes = 2;

struct ForkLane {
	// Which worker's lane (0-based): picks the lane's command buffer, stream ring and memos.
	uint32_t index = 0;
	// Why the lane's current draw cannot be done on the worker (the first reason), or null.
	const char* bail = nullptr;
	// Cached buffers and images the worker's draws used: the GPU thread ages them at the join
	// (BufferCache::TouchBufferById, TextureCache::MarkImagesAccessed).
	std::vector<const void*>    touched_buffers; // const Buffer*
	std::vector<Common::SlotId> touched_images;
	// RenderContext::MarkMipStatsCounter bits, ORed into the context at the join.
	std::array<uint64_t, 4> mip_counters {};
	std::array<uint64_t, 4> mip_clamped {};
	// A draw used addresses shader-side (RenderContext::PrepareBda): the GPU thread notes it.
	bool used_bda = false;
	// How many draws they were, for the counts of draws the card got: the join adds or drops them.
	ForkDrawCounts draw_counts;
	// Tables they used while newer bytes were on the card: compared behind the join, or forgotten.
	OldTables::Lane old_tables;
	// Tables they read, for KYTY_GT_WHERE: looked at behind the join, or forgotten.
	GtStops::Worker gt_tables;
};

// Set on the fork worker thread while it runs draws; null on every other thread.
inline thread_local ForkLane* t_fork = nullptr;
// KYTY_FORK_DRAWS=1: the GPU thread waits while the worker runs, and the worker does whatever a
// draw needs, as the GPU thread would (stage FJ-1: only what cannot work on another thread bails).
// KYTY_FORK_DRAWS=2: the worker only reads shared state (FJ-2). Set once, before the worker starts.
inline bool g_fork_read_only = false;
// Set once by the DrawForker when KYTY_FORK_DRAWS is on: with it off no guard reads a thread-local.
inline bool g_fork_on = false;

[[nodiscard]] inline bool ForkWorker() noexcept {
	return g_fork_on && t_fork != nullptr;
}

// On the worker in read-only mode: shared state may be read, never written.
[[nodiscard]] inline bool ForkReadOnly() noexcept {
	return g_fork_read_only && t_fork != nullptr;
}

// A guard in front of a path that cannot run on the worker at all (it reads guest memory at its
// address, submits, or needs the GPU thread's identity): on the worker it notes `why` and returns
// true; the caller then leaves without touching anything, and the draw is dropped at the next
// checkpoint. False on every other thread.
[[nodiscard]] inline bool ForkBailHard(const char* why) noexcept {
	if (!g_fork_on || t_fork == nullptr) [[likely]] {
		return false;
	}
	if (t_fork->bail == nullptr) {
		t_fork->bail = why;
	}
	return true;
}

// The same in front of a path that changes shared state: only in read-only mode.
[[nodiscard]] inline bool ForkBail(const char* why) noexcept {
	return g_fork_read_only && t_fork != nullptr && ForkBailHard(why);
}

// What a guard throws on the read-only worker: the draw is given up where it is (DrawForker::RunJob
// catches it and rolls the draw's commands back), and the GPU thread does it and the rest of the run.
struct ForkBailSignal {
	const char* why;
};

// The GPU thread asks the worker to stop at its next draw or checkpoint (or at a lock it waits for).
// How it waits for that, and what happens when the worker is itself waiting: ForkWorkerGate.
inline std::atomic<bool> g_fork_stop {false};
// The GPU thread gave a worker up (ForkWorkerGate::Outcome::Lost): what it does now reads caches in use.
inline std::atomic<bool> g_fork_abandoned {false};

// KYTY_FORK_DRAWS=3: set on the GPU thread while the worker runs draws beside it (a "window").
// Called before the GPU thread changes shared state: stops the worker and drops what it did.
inline thread_local void (*t_fork_quiesce)(const char* why) = nullptr;

// Guards passed on this thread: a draw of the GPU thread that passed none changed nothing.
inline thread_local uint64_t    t_fork_guard_hits = 0;
inline thread_local const char* t_fork_last_note  = nullptr;
// The first guard passed since DrawForker::MaybeFork looked last (it resets this).
inline thread_local const char* t_fork_first_note = nullptr;

// KYTY_GT_WHERE: the guard at which a window was thrown away last (0: none), and whether the look-up behind that guard had to search.
inline thread_local uint64_t t_fork_dropped_at = 0;
inline thread_local bool     t_fork_searched   = false;
// TextureCache::FindImage: the small memory of look-ups did not have it. Where the guard in front of that look-up has thrown a window away, it did so for
// a real search ("search" in the log's "gt-fork2: " line) and not for a look-up that changes nothing ("look-up").
inline void ForkSearches() noexcept {
	if (t_fork_dropped_at != 0 && t_fork_dropped_at == t_fork_guard_hits) [[unlikely]] {
		t_fork_searched = true;
	}
}

// On the read-only worker, behind anything that can wait (a lock, a read of guest memory): leaves the
// draw when the GPU thread went on meanwhile (ForkWorkerGate). Buffers and images looked up before
// may be gone then.
inline void ForkCheckpoint() {
	if (g_fork_read_only && t_fork != nullptr) [[unlikely]] {
		if (t_fork->bail == nullptr && g_fork_abandoned.load(std::memory_order_acquire)) {
			t_fork->bail = "given up";
		}
		if (t_fork->bail != nullptr) {
			throw ForkBailSignal {t_fork->bail};
		}
	}
}

// The GPU thread's half of a guard: what the worker saw is about to change.
inline void ForkNote(const char* why) {
	if (!g_fork_on) [[likely]] {
		return;
	}
	t_fork_guard_hits++;
	t_fork_last_note = why;
	if (t_fork_first_note == nullptr) {
		t_fork_first_note = why;
	}
	if (t_fork_quiesce != nullptr) [[unlikely]] {
		t_fork_quiesce(why);
	}
}

// A guard in front of a path that changes shared state: the read-only worker leaves the draw here,
// and the GPU thread stops the worker first.
inline void ForkGuard(const char* why) {
	if (g_fork_read_only && t_fork != nullptr) [[unlikely]] {
		if (t_fork->bail == nullptr) {
			t_fork->bail = why;
		}
		throw ForkBailSignal {why};
	}
	ForkNote(why);
}

// Threads waiting for the render lock (the presenter): the GPU thread holds that lock for a whole
// window, so it opens none while somebody waits (the lock is not fair).
inline std::atomic<uint32_t> g_render_lock_waiters {0};
struct RenderLockWaiter {
	RenderLockWaiter() noexcept { g_render_lock_waiters.fetch_add(1, std::memory_order_acq_rel); }
	~RenderLockWaiter() { g_render_lock_waiters.fetch_sub(1, std::memory_order_acq_rel); }
};

// A lock the GPU thread may hold while it waits for the worker to stop: the worker does not wait
// for it past a stop request.
template <class Mutex>
class ForkAwareLock {
public:
	explicit ForkAwareLock(Mutex& mutex): m_mutex(mutex) {
		if (g_fork_read_only && t_fork != nullptr) [[unlikely]] {
			while (!m_mutex.TryLock()) {
				if (g_fork_stop.load(std::memory_order_acquire)) {
					t_fork->bail = "stopped at a lock";
					throw ForkBailSignal {t_fork->bail};
				}
			}
			m_point = std::exchange(Common::t_stall_point, nullptr); // As StallPause.
		} else {
			m_mutex.Lock();
		}
	}
	~ForkAwareLock() {
		m_mutex.Unlock();
		if (m_point != nullptr) [[unlikely]] {
			Common::t_stall_point = m_point;
		}
	}
	ForkAwareLock(const ForkAwareLock&)            = delete;
	ForkAwareLock& operator=(const ForkAwareLock&) = delete;

private:
	Mutex&              m_mutex;
	Common::StallPoint* m_point = nullptr;
};

// The worker takes a spin lock the GPU thread may hold while it stops the worker: it gives the
// draw up instead of waiting past a stop request. The caller adopts the lock.
template <class SpinLock>
inline void ForkWorkerLock(SpinLock& lock) {
	while (!lock.try_lock()) {
		if (g_fork_stop.load(std::memory_order_acquire)) {
			t_fork->bail = "stopped at a lock";
			throw ForkBailSignal {t_fork->bail};
		}
	}
}

[[nodiscard]] inline bool ForkBailed() noexcept {
	return g_fork_on && t_fork != nullptr && t_fork->bail != nullptr;
}

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FORKJOIN_H_
