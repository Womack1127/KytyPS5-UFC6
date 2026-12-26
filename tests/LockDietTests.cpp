// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The three places where the graphics thread no longer takes a lock for every draw, dispatch or written buffer (see
// hotPathLocks.h): PopPendingOperations, HudCountDraw, and the DCC question in ObtainBuffer. The functions are the
// engine's own, cut out of its files (lockDietSources.cmake); around them stands only what they call. Each part runs with
// KYTY_LOCKED_HOT_PATH as off and as on. What has to happen between two steps of a function is done from the calls it
// makes, by another thread that is waited for, so nothing here depends on how threads happen to run.
#include "common/assert.h"
#include "common/tickQueue.h"
#include "common/uniqueFunction.h"
#include "graphics/host_gpu/rangeSet.h"
#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/renderer/forkJoin.h"
#include "graphics/host_gpu/renderer/hitStats.h"
#include "graphics/host_gpu/renderer/hotPathLocks.h"
#include "graphics/host_gpu/renderer/hudDrawCounts.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

// The clock the engine's functions read: it stands until a test moves it.
static std::atomic<int64_t> g_clock_ns {1};
namespace std::chrono {
struct LockDietClock {
	using duration                  = nanoseconds;
	using rep                       = duration::rep;
	using period                    = duration::period;
	using time_point                = chrono::time_point<LockDietClock>;
	static constexpr bool is_steady = true;
	static time_point     now() noexcept { return time_point(duration(g_clock_ns.load())); }
};
} // namespace std::chrono
#define steady_clock LockDietClock

static bool g_locked_hot_path = false;
#define LockedHotPath() g_locked_hot_path

namespace {

void Check(bool condition, const char* text) {
	if (!condition) {
		std::fprintf(stderr, "LockDietTests (%s): %s\n", g_locked_hot_path ? "locks as before" : "without the locks", text);
		std::fflush(stderr);
		std::_Exit(1);
	}
}

// Something another thread does while this one stands at a certain point; once.
struct Between {
	std::function<void()> action;
	void                  Run() {
        if (action) {
            auto run = std::exchange(action, nullptr);
            std::thread(run).join();
        }
	}
};

// Counts who takes it. `before`: between the decision to lock and the lock.
struct CountingMutex {
	void lock() {
		before.Run();
		mutex.lock();
		taken++;
	}
	bool try_lock() { return mutex.try_lock() && (taken++, true); }
	void unlock() {
		mutex.unlock();
		after.Run();
	}
	std::mutex            mutex;
	std::atomic<uint64_t> taken {0};
	Between               before;
	Between               after;
};

} // namespace

namespace Libs::Graphics {

static bool AbSelected(const char*) { return false; }
static bool AbFeatureOff() { return false; }

// ---- PopPendingOperations ---------------------------------------------------------------------------------------------

struct MasterModel {
	std::atomic<uint64_t> current {1};
	std::atomic<uint64_t> gpu {0};   // What the card has finished...
	std::atomic<uint64_t> known {0}; // ...and what the scheduler knows of it.
	Between               at_question;

	bool IsFree(uint64_t tick) {
		const bool free = known.load(std::memory_order_acquire) >= tick;
		at_question.Run(); // Behind the question: the answer is old now.
		return free;
	}
	void Refresh() { known.store(gpu.load(std::memory_order_acquire), std::memory_order_release); }
};

class CommandScheduler {
public:
	void     PopPendingOperations(bool wait_for_priority = true);
	void     DeferOperation(Common::UniqueFunction<void>&& operation);
	void     DeferPriorityOperation(Common::UniqueFunction<void>&& operation);
	void     QueueOperation(Common::UniqueFunction<void>&& operation, bool priority);
	void     CheckActive() const {}
	uint64_t CurrentTick() {
		const auto tick = m_master.current.load();
		if (tick_log != nullptr) {
			(*tick_log)[logged++] = tick; // QueueOperation asks under its lock: the queue's order.
		}
		return tick;
	}
	void     WaitPriorityOperations(uint64_t tick) {
        waited_for = tick;
        std::scoped_lock lock(m_operation_mutex.mutex);
        while (!m_priority_operations.empty() && m_priority_operations.front().tick <= tick) {
            m_priority_operations.pop();
        }
	}
	void RunOperation(Common::UniqueFunction<void>&& operation) { operation(); }

	enum class OperationState { Open, Draining, Closed };
	struct PendingOperation {
		Common::UniqueFunction<void> callback;
		uint64_t                     tick = 0;
	};
	MasterModel                           m_master;
	Common::TickQueue<PendingOperation>   m_pending_operations;
	Common::TickQueue<PendingOperation>   m_priority_operations;
	CountingMutex                         m_operation_mutex;
	std::condition_variable_any           m_operation_available;
	bool                                  m_priority_active      = false;
	uint64_t                              m_priority_active_tick = 0;
	OperationState                        m_operation_state      = OperationState::Open;
	std::chrono::steady_clock::time_point m_last_pending_refresh {};
	uint32_t                              m_pending_calls = 0;
	uint64_t                              waited_for      = 0;
	std::vector<std::atomic<uint64_t>>*   tick_log        = nullptr;
	size_t                                logged          = 0;
};
static thread_local CommandScheduler* g_deferred_callback_scheduler = nullptr;

#include "pending_operations.inc"

// ---- HudCountDraw -----------------------------------------------------------------------------------------------------

// As HudStats' two numbers; a new count is noted.
struct Published {
	std::atomic<uint64_t> value {0};
	std::atomic<uint64_t> sum {0};
	std::atomic<uint32_t> times {0};
	void                  store(uint64_t v, std::memory_order) {
        value = v;
        sum += v;
        times++;
	}
};
static struct {
	Published render_size;
	Published draws_per_second;
} g_hud;

#include "hud_count.inc"

// ---- The DCC question -------------------------------------------------------------------------------------------------

struct OwnedLock {
	void lock() {
		mutex.lock();
		owner = std::this_thread::get_id();
	}
	void unlock() {
		owner = std::thread::id {};
		mutex.unlock();
	}
	bool HeldByCurrentThread() const { return owner == std::this_thread::get_id(); }

	CountingMutex                mutex;
	std::atomic<std::thread::id> owner {};
};

struct GuestRangeModel {
	uint64_t           address = 0;
	uint64_t           size    = 0;
	[[nodiscard]] bool Valid() const { return address != 0 && size != 0; }
};

class TextureCache {
public:
#include "dcc_generation.inc"
	bool IsKnownDccMetadata(uint64_t address, uint64_t size);
	void OnBufferGpuWrite(uint64_t, uint64_t) {}
	// An image lookup that names its metadata range.
	void AddMetadata(GuestRangeModel range) {
		std::scoped_lock lock {m_lock};
#include "dcc_add.inc"
	}
	OwnedLock m_lock;
#include "dcc_members.inc"
};

#include "dcc_known.inc"

struct MarkSkipVerifyModel {
	void ReportDiff(uint64_t, uint64_t, const char*, uint32_t) {}
	void NoteChecked() {}
} static g_gpu_mark_skip_verify;
static bool ReadbackAgeEnabled() { return false; }

class BufferCache {
public:
#include "range_entry.inc"
	static constexpr size_t                             GpuRangeCacheSlots = 8; // Few: ranges keep pushing each other out.
	std::array<GpuRangeCacheEntry, GpuRangeCacheSlots> m_gpu_range_cache {};
	uint64_t                                            m_gpu_ranges_subtract_gen = 1;
	uint64_t                                            m_hot_pages_gen           = 1;
	uint64_t                                            m_gpu_dirty_generation    = 0;
	RangeSet                                            m_gpu_modified_ranges;
	std::map<uint64_t, uint64_t>                        m_hot_pages;
	std::vector<uint64_t>                               m_eager_pending;
	void*                                               m_readback_queue = nullptr;
	TextureCache                                        m_texture_cache;

	void NoteGpuWrite(uint64_t, uint64_t) {}
	void QueueEagerReadback(uint64_t vaddr, uint64_t) { m_eager_pending.push_back(vaddr); }

	// ObtainBuffer for a buffer the card writes, from where it marks the range.
	void Obtain(uint64_t vaddr, uint64_t size, bool gpu_mark_skip, bool gpu_mark_verify) {
		if (size != 0) {
#include "written_buffer.inc"
	}
};

// What the block reports to --drain-stats.
namespace DrainStats {
static uint64_t g_dcc_writes = 0;
static uint64_t g_recorded   = 0;
void            NoteQueueWrite(uint64_t, uint64_t) noexcept {}
void            RecordGpuWrite(uint64_t, uint64_t) noexcept { g_recorded++; }
void            Record(Kind kind, Reason, uint32_t, uint64_t) noexcept { g_dcc_writes += kind == Kind::DccMetaWrite ? 1u : 0u; }
} // namespace DrainStats

} // namespace Libs::Graphics

using namespace Libs::Graphics;

namespace {

// ---- PopPendingOperations ---------------------------------------------------------------------------------------------

// So that the next call looks at the card.
void LetTimePass() { g_clock_ns += 1'000'000; }

// One thread, random steps: every call runs exactly what is due, oldest first, whatever else is queued. Without the
// locks there is one for each operation that runs or may not run yet, and none for a call that finds nothing.
void PendingOperationsInOrder() {
	CommandScheduler                             scheduler;
	auto&                                        master = scheduler.m_master;
	std::vector<std::pair<uint32_t, uint64_t>>   queued; // Id and tick, oldest first.
	size_t                                       done = 0;
	std::vector<uint32_t>                        ran;
	std::mt19937                                 random(1);
	uint64_t                                     idle = 0;
	uint32_t                                     id   = 0;
	const auto defer = [&] {
		queued.emplace_back(id, scheduler.CurrentTick());
		scheduler.DeferOperation([&ran, n = id] { ran.push_back(n); });
		id++;
	};
	for (uint32_t i = 0; i < 60000; i++) {
		switch (random() % 6u) {
			case 0: master.current++; break;
			case 1: master.gpu = std::min(master.gpu + random() % 3u, master.current - 1u); break;
			case 2: defer(); break;
			case 3:
				if (random() % 8u == 0) { // An operation that queues another one.
					queued.emplace_back(id, scheduler.CurrentTick());
					scheduler.DeferOperation([&, n = id] {
						ran.push_back(n);
						defer();
					});
					id++;
					break;
				}
				[[fallthrough]];
			default: {
				// The priority thread is still at a tick: that one and later ones wait, or are waited for.
				const uint64_t busy = random() % 4u == 0 ? master.known + random() % 2u : 0;
				const bool     wait = random() % 5u == 0;
				scheduler.m_priority_active      = busy != 0 && !wait;
				scheduler.m_priority_active_tick = scheduler.m_priority_active ? busy : 0;
				LetTimePass();
				const auto locks  = scheduler.m_operation_mutex.taken.load();
				const auto before = ran.size();
				scheduler.PopPendingOperations(wait);
				const uint64_t known = master.known;
				const uint64_t limit = scheduler.m_priority_active ? std::min(known, busy - 1u) : known;
				while (done < queued.size() && queued[done].second <= limit) {
					Check(done < ran.size() && ran[done] == queued[done].first, "a due operation did not run, or not in turn");
					done++;
				}
				Check(ran.size() == done, "an operation ran before it was due, or twice");
				Check(!wait || ran.size() == before || scheduler.waited_for == queued[done - 1u].second,
				      "an operation did not wait for its tick's priority operations");
				const uint64_t taken   = scheduler.m_operation_mutex.taken - locks;
				const bool     blocked = done < queued.size() && queued[done].second <= known;
				if (ran.size() == before && !blocked) {
					Check(taken == (g_locked_hot_path ? 1u : 0u), "a call that finds nothing takes a wrong number of locks");
					idle++;
				}
			}
		}
	}
	Check(idle > 1000 && done > 1000, "the steps did not cover both cases");
	master.gpu = master.current++;
	for (uint32_t i = 0; i < 16; i++) {
		LetTimePass();
		scheduler.PopPendingOperations();
	}
	master.gpu = master.current++;
	for (uint32_t i = 0; i < 16; i++) {
		LetTimePass();
		scheduler.PopPendingOperations();
	}
	Check(ran.size() == queued.size(), "an operation never ran");
	Check(scheduler.m_pending_operations.empty(), "the queue is not empty");
}

// Another thread queues an operation that is already due: just behind the look at an empty queue, before the lock, or
// behind it. This call may miss it, the next one must not.
void PendingOperationsMissedOnce() {
	enum { BehindTheLook, BeforeTheLock, BehindTheLock };
	for (const auto where: {BehindTheLook, BeforeTheLock, BehindTheLock}) {
		CommandScheduler scheduler;
		auto&            mutex   = scheduler.m_operation_mutex;
		uint32_t         ran     = 0;
		uint32_t         all     = 1;
		const auto       queue   = [&] { scheduler.DeferOperation([&ran] { ran++; }); };
		scheduler.m_master.gpu   = 5;
		scheduler.m_master.known = 5;
		if (where != BehindTheLook) {
			queue(); // Something to take the lock for.
			all++;
		}
		// With the locks as before, the look at the queue is behind the lock.
		auto& moment  = where == BeforeTheLock                              ? mutex.before
		                : where == BehindTheLook && !g_locked_hot_path ? scheduler.m_master.at_question
		                                                               : mutex.after;
		moment.action = queue;
		scheduler.PopPendingOperations(false);
		Check(!moment.action, "the other thread's moment did not come");
		Check(where == BehindTheLook ? ran == 0 : ran == all, "a call runs something else than what it finds");
		scheduler.PopPendingOperations(false);
		Check(ran == all, "an operation that is due was missed twice, or ran twice");
		scheduler.PopPendingOperations(false);
		Check(ran == all, "an operation ran twice");
	}
}

// The card's tick or the queue changes between the look and the lock: what the lock shows counts. Here another thread
// (Thread_Gpu beside Thread_Render, KYTY_CMD_SPLIT) runs the due operation first; the one behind it is not due.
void PendingOperationsLookAgain() {
	CommandScheduler scheduler;
	auto&            master = scheduler.m_master;
	uint32_t         first  = 0;
	uint32_t         second = 0;
	master.known            = 1;
	master.gpu              = 1;
	scheduler.DeferOperation([&first] { first++; });
	master.current = 2;
	scheduler.DeferOperation([&second] { second++; });
	scheduler.m_operation_mutex.before.action = [&] { scheduler.PopPendingOperations(false); };
	scheduler.PopPendingOperations(false);
	Check(first == 1 && second == 0, "an operation ran before it was due, or twice");
	// And with nothing left behind the lock.
	master.known = 2;
	master.gpu   = 2;
	scheduler.m_operation_mutex.before.action = [&] { scheduler.PopPendingOperations(false); };
	scheduler.PopPendingOperations(false);
	Check(first == 1 && second == 1, "an operation was lost or ran twice");
}

// Three threads queue, one is the card, one runs: each operation once, in tick order, not before its tick.
void PendingOperationsWithThreads() {
	constexpr uint32_t                 Threads = 3;
	constexpr uint32_t                 Each    = 8000;
	CommandScheduler                   scheduler;
	auto&                              master = scheduler.m_master;
	std::vector<std::atomic<uint64_t>> ticks(Threads * Each); // Of the operations as they were queued.
	std::vector<uint32_t>              ran(Threads * Each);
	std::array<uint32_t, Threads>      next {};
	std::atomic<uint32_t>              pushing {Threads};
	std::atomic<uint32_t>              count {0};
	std::vector<std::thread>           threads;
	scheduler.tick_log = &ticks;
	for (uint32_t t = 0; t < Threads; t++) {
		threads.emplace_back([&, t] {
			for (uint32_t i = 0; i < Each; i++) {
				scheduler.DeferOperation([&, t, i] {
					const uint32_t n = count++;
					Check(ran[t * Each + i]++ == 0, "an operation ran twice");
					Check(next[t]++ == i, "a thread's operations changed places");
					Check(ticks[n].load() <= master.known.load(), "an operation ran before its tick");
					Check(n == 0 || ticks[n - 1u].load() <= ticks[n].load(), "the ticks are out of order");
				});
			}
			pushing--;
		});
	}
	threads.emplace_back([&] {
		while (count.load() != Threads * Each) {
			master.gpu.store(master.current.fetch_add(1), std::memory_order_release);
			std::this_thread::yield();
		}
	});
	while (count.load() != Threads * Each) {
		LetTimePass();
		scheduler.PopPendingOperations(false);
		if (pushing.load() == 0) {
			// From here on every operation is queued: a tick later none may be left behind.
			const auto tick = master.current.load();
			while (master.gpu.load() < tick && count.load() != Threads * Each) {
				std::this_thread::yield();
			}
			for (uint32_t i = 0; i < 16; i++) {
				LetTimePass();
				scheduler.PopPendingOperations(false);
			}
			Check(count.load() == Threads * Each, "an operation that is due stays behind");
		}
	}
	for (auto& thread: threads) {
		thread.join();
	}
}

// ---- HudCountDraw -----------------------------------------------------------------------------------------------------

ForkLane g_lanes[ForkLanes];

// `lane` 0: the graphics thread.
void CountAs(uint32_t lane, uint32_t width, uint32_t height) {
	t_fork = lane == 0 ? nullptr : &g_lanes[lane - 1u];
	HudCountDraw(static_cast<float>(width), -static_cast<float>(height)); // (Viewports are often upside down.)
	t_fork = nullptr;
}

constexpr std::array<std::array<uint32_t, 2>, 6> Sizes {
    {{1920, 1080}, {2560, 1440}, {1280, 720}, {4096, 4096}, {320, 180}, {3840, 2160}}};

// Leaves nothing counted and the second just begun.
void StartSecond() {
	for (uint32_t i = 0; i < 64; i++) {
		g_clock_ns += 1'000'000'000;
		CountAs(0, 64, 64);
		if (i >= 32 && g_hud.draws_per_second.times.load() != 0) {
			// The next look at the clock is 16 draws away now; `i` draws are published.
			const auto times = g_hud.draws_per_second.times.load();
			CountAs(0, 64, 64);
			for (uint32_t k = 0; k < 16 && g_hud.draws_per_second.times.load() == times; k++) {
				g_clock_ns += 1'000'000'000;
				CountAs(0, 64, 64);
			}
			Check(g_hud.draws_per_second.times.load() > times, "a second never ends");
			return;
		}
	}
	Check(false, "the draw count never comes out");
}

// The draws of three lanes: the number that comes out is every draw since the last time, the size the one drawn most
// (the smallest of several). It comes with the first draw a second later; without the common lock with one of the graphics
// thread's next 16.
void HudCountsEverySecond() {
	StartSecond();
	std::mt19937 random(3);
	uint32_t     latest = 0;
	for (uint32_t round = 0; round < 400; round++) {
		const auto                   times = g_hud.draws_per_second.times.load();
		uint64_t                     draws = 0;
		std::map<uint64_t, uint64_t> sizes;
		const auto                   draw = [&](uint32_t lane, uint32_t kinds) {
            const auto [w, h] = Sizes[random() % kinds];
            CountAs(lane, w, h);
            draws++;
            if (w != h && w >= 640) {
                sizes[uint64_t {w} << 32u | h]++;
            }
		};
		for (uint32_t i = random() % 50u; i != 0; i--) {
			draw(random() % 3u, 6);
		}
		Check(g_hud.draws_per_second.times.load() == times, "a second ended early");
		g_clock_ns += 1'000'000'000;
		if (!g_locked_hot_path) {
			for (uint32_t i = 0; i < 40; i++) {
				draw(1u + i % 2u, 6);
			}
			Check(g_hud.draws_per_second.times.load() == times, "a worker ended the second");
		}
		uint32_t late = 0;
		while (g_hud.draws_per_second.times.load() == times) {
			Check(late < (g_locked_hot_path ? 1u : 16u), "the numbers come later than 16 draws of the graphics thread");
			draw(0, 4);
			late++;
		}
		latest         = std::max(latest, late);
		const auto top = std::max_element(sizes.begin(), sizes.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
		Check(g_hud.draws_per_second.value.load() == draws, "the draw count is wrong");
		Check(g_hud.render_size.value.load() == (top != sizes.end() ? top->first : 0), "the render size is wrong");
	}
	Check(latest == (g_locked_hot_path ? 1u : 16u), "the 16 draws are not reached");
}

// Two real workers count while the graphics thread does and ends seconds, and the display reads.
void HudCountsWithThreads() {
	constexpr uint32_t Draws = 30000;
	StartSecond();
	const auto               before = g_hud.draws_per_second.sum.load();
	std::atomic<uint32_t>    ready {0};
	std::atomic<bool>        stop {false};
	std::vector<std::thread> threads;
	for (uint32_t worker = 1; worker <= 2; worker++) {
		threads.emplace_back([&, worker] {
			ready++;
			while (ready.load() != 3) {
				std::this_thread::yield();
			}
			for (uint32_t i = 0; i < Draws; i++) {
				CountAs(worker, Sizes[i % 3u][0], Sizes[i % 3u][1]);
			}
		});
	}
	std::thread display([&] {
		while (!stop.load()) {
			const auto size  = g_hud.render_size.value.load();
			bool       known = size == 0;
			for (const auto& [w, h]: Sizes) {
				known |= size == (uint64_t {w} << 32u | h);
			}
			Check(known, "the display shows a size nobody drew");
			std::this_thread::yield();
		}
	});
	ready++;
	while (ready.load() != 3) {
		std::this_thread::yield();
	}
	uint32_t own = 0;
	// A second at a time, and none begins before the last one came out: each number is then a count of one second.
	const auto second = [&](uint32_t draws) {
		const auto times = g_hud.draws_per_second.times.load();
		for (uint32_t k = 0; k < draws; k++, own++) {
			CountAs(0, 1920, 1080);
		}
		g_clock_ns += 1'000'000'000;
		while (g_hud.draws_per_second.times.load() == times) {
			CountAs(0, 1920, 1080);
			own++;
		}
	};
	while (own < Draws) {
		second(60);
	}
	threads[0].join();
	threads[1].join();
	second(0); // What is left. (The locked count ended with a worker's draw perhaps: once more.)
	second(0);
	stop = true;
	display.join();
	Check(g_hud.draws_per_second.sum.load() - before == uint64_t {2} * Draws + own, "draws were lost or counted twice");
}

// Who takes which lock: the graphics thread none for a draw, a worker its own, the end of a second each worker's.
void HudLocks() {
	static std::atomic<uint32_t> taken {0};
	struct Counted {
		void lock() { taken++; }
		void unlock() {}
	};
	HudDrawCounts<2, Counted> counts;
	counts.Count(0, 7);
	Check(taken == 0, "the graphics thread takes a lock for a draw");
	counts.Count(1, 7);
	Check(taken == 1, "a worker counts without its lock");
	counts.Count(2, 7);
	Check(taken == 2, "a worker counts without its lock");
	Check(counts.Take().draws == 3 && taken == 4, "a worker's counts are read without its lock");
}

// ---- The DCC question -------------------------------------------------------------------------------------------------

constexpr uint64_t Page = 0x1000;

// Asks as ObtainBuffer does; whether the write counted as one of DCC metadata.
bool WritesDcc(BufferCache& cache, uint64_t vaddr, uint64_t size, bool skip = true, bool verify = false) {
	const auto dcc      = DrainStats::g_dcc_writes;
	const auto recorded = DrainStats::g_recorded;
	cache.Obtain(vaddr, size, skip, verify);
	Check(DrainStats::g_recorded == recorded + 1, "a write is missing in the fault history");
	return DrainStats::g_dcc_writes != dcc;
}

// Random lookups of more ranges than slots, while metadata ranges come and buffers' ranges are taken back: always what
// the texture cache would say.
void DccAnswersStayRight() {
	BufferCache  cache;
	std::mt19937 random(11);
	uint32_t     yes = 0;
	uint32_t     no  = 0;
	uint32_t     kept = 0;
	for (uint32_t i = 0; i < 40000; i++) {
		if (random() % 400u == 0) {
			cache.m_texture_cache.AddMetadata({Page * (100u + random() % 80u * 50u), Page * (random() % 3u)}); // (Size 0: none.)
		}
		if (random() % 50u == 0) {
			cache.m_gpu_ranges_subtract_gen++;
		}
		const uint64_t vaddr = Page * (100u + random() % 40u * 100u) + (random() % 2u) * 0x10u;
		const uint64_t size  = Page * (1u + random() % 3u);
		const bool     truth = cache.m_texture_cache.m_dcc_metadata_seen.Intersects(vaddr, size);
		const uint32_t mode  = random() % 8u;
		for (uint32_t again = 0; again < 2; again++) {
			const auto locks = cache.m_texture_cache.m_lock.mutex.taken.load();
			Check(WritesDcc(cache, vaddr, size, mode != 0, mode == 1) == truth, "a kept answer is wrong");
			const auto taken = cache.m_texture_cache.m_lock.mutex.taken.load() - locks;
			if (g_locked_hot_path || mode == 0) {
				Check(taken == 1, "the texture cache is not asked every time");
			} else if (again == 1) {
				Check(taken == 0, "the same question is asked twice");
				kept++;
			}
		}
		(truth ? yes : no)++;
	}
	Check(yes > 2000 && no > 2000 && (g_locked_hot_path || kept > 10000), "the steps did not cover all cases");
}

// Two ranges in turn in one slot, one of them metadata.
void DccAnswersPerRange() {
	BufferCache cache;
	cache.m_texture_cache.AddMetadata({Page * 128u, Page});
	const auto slot = [](uint64_t vaddr, uint64_t size) {
		return ((vaddr >> 4u) ^ (vaddr >> 16u) ^ (size >> 4u) ^ size) % BufferCache::GpuRangeCacheSlots;
	};
	Check(slot(Page * 128u, Page) == slot(Page * 256u, Page) && slot(Page * 128u, Page) == slot(Page * 128u, Page * 2u),
	      "the ranges do not share a slot");
	for (uint32_t i = 0; i < 4; i++) {
		Check(WritesDcc(cache, Page * 128u, Page), "the metadata range takes the other one's answer");
		Check(!WritesDcc(cache, Page * 256u, Page), "another range takes the metadata range's answer");
		Check(!WritesDcc(cache, Page * 256u, Page * 2u), "the same address with another size takes the wrong answer");
	}
}

// Another thread names a metadata range while the question is being answered: before the texture cache looks, or just
// after. This answer may be the old one; the next must know.
void DccAnswersAfterAnAdd() {
	for (const bool after: {false, true}) {
		BufferCache cache;
		auto&       mutex  = cache.m_texture_cache.m_lock.mutex;
		auto&       moment = after ? mutex.after : mutex.before;
		moment.action      = [&] { cache.m_texture_cache.AddMetadata({Page * 16u, Page}); };
		const bool first   = WritesDcc(cache, Page * 16u, Page);
		Check(first == !after, "the answer does not fit the moment");
		Check(WritesDcc(cache, Page * 16u, Page), "a metadata range that came during the question stays unknown");
		Check(WritesDcc(cache, Page * 16u, Page), "a yes is forgotten");
	}
	// The same range again and one inside it change nothing, so the kept answers stay.
	BufferCache cache;
	cache.m_texture_cache.AddMetadata({Page * 16u, Page * 4u});
	Check(WritesDcc(cache, Page * 16u, Page), "a metadata range is not known");
	cache.m_texture_cache.AddMetadata({Page * 17u, Page});
	const auto locks = cache.m_texture_cache.m_lock.mutex.taken.load();
	Check(WritesDcc(cache, Page * 16u, Page), "a metadata range is not known");
	Check(cache.m_texture_cache.m_lock.mutex.taken.load() - locks == (g_locked_hot_path ? 1u : 0u),
	      "an answer that still holds is asked for again");
}

// Another thread keeps naming metadata ranges: an answer is never older than the last range this thread knew of.
void DccAnswersWithThreads() {
	constexpr uint32_t    Ranges = 1500;
	BufferCache           cache;
	std::atomic<uint32_t> named {0};
	std::thread           images([&] {
        for (uint32_t i = 0; i < Ranges; i++) {
            cache.m_texture_cache.AddMetadata({Page * (100u + i * 2u), Page});
            named.store(i + 1u, std::memory_order_release);
        }
    });
	for (uint32_t i = 0; i < Ranges;) {
		const auto known = named.load(std::memory_order_acquire);
		const bool dcc   = WritesDcc(cache, Page * (100u + i * 2u), Page);
		Check(dcc || known <= i, "a metadata range this thread knows of is not known");
		i += dcc ? 1u : 0u; // The same slot is asked until the range is there.
	}
	images.join();
}

} // namespace

int main() {
	Check(!LockedHotPathValue(nullptr) && !LockedHotPathValue("0") && !LockedHotPathValue("") && !LockedHotPathValue("10") &&
	          LockedHotPathValue("1"),
	      "KYTY_LOCKED_HOT_PATH is read wrongly");
	g_fork_on             = true;
	g_lanes[1].index      = 1;
	DrainStats::g_enabled = true;
	for (const bool locked: {false, true}) {
		g_locked_hot_path = locked;
		PendingOperationsInOrder();
		PendingOperationsMissedOnce();
		PendingOperationsLookAgain();
		PendingOperationsWithThreads();
		HudCountsEverySecond();
		HudCountsWithThreads();
		DccAnswersStayRight();
		DccAnswersPerRange();
		DccAnswersAfterAnAdd();
		DccAnswersWithThreads();
	}
	HudLocks();
	std::printf("LockDietTests: ok\n");
	return 0;
}
