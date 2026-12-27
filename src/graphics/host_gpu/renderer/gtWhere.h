// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTWHERE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTWHERE_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

// KYTY_GT_WHERE=1: where the time of the GPU thread (Thread_Gpu) goes. That thread stores one byte, the kind of work it is
// in, and another thread looks at the byte at random moments and counts: no clock, no lock and no call on the GPU thread. Every
// 30 seconds with a frame in them the log gets a line that starts with "gt-where: ". Without the switch the byte is never written and no thread is
// started. (KYTY_GT_WHERE=2: the same, and "gt-stops:" looks at each table of each frame, see gtStops.h. Slower.)
//
// The line, for these 30 seconds; all shares in percent:
//   first=  "what a first stage could take": regs + tests + find, of the looks that were not in a wait. That is the work that
//           a thread in front of this one could do without the caches: reading packets and registers, the tests that look at
//           registers only, and finding the programs with their resource tables.
//   wait=   idle + card + upload + join + cap + other, of all looks.
//   cpu=    the thread's own CPU time, of the time that passed. Where wait + cpu is less than 100, the rest is time in which the
//           thread had work but no core (Windows gave it to another thread), or stood at a lock that is not named below.
//   regs= .. fork=, idle= .. other=   each kind (below), of all looks.
//   draws= disp=   for each frame: draws (with those of the draw workers) and compute steps. Tells fights from menus.
//   looks=  how often the other thread looked.
// A thread without a core stands still between two looks, so a line with much of that (cpu well under 100 - wait) is worth
// little: ufc6/lab/tools/gtwhere.py refuses it.
namespace Libs::Graphics::GtWhere {

enum Kind : uint8_t {
	Registers, // regs: the packet loop, registers and their tables, taking what the look-ahead prepared. Whatever has no mark.
	Tests,     // tests: a draw behind the cache's tests and in front of the program look-up. Only registers are looked at (and
	           //   the indices, for a restart value of the game's own).
	LookUp,    // find: the programs of a draw or compute step, with the tables that name their resources.
	Start,     // start: a draw or compute step up to its render lock, and what it asks the caches first (clears, copies, resolves).
	Caches,    // cache: targets, textures, buffers, views, the pipeline.
	Record,    // record: descriptors, state and the commands themselves.
	Events,    // events: flushes, labels, WRITE_DATA, waits of the game, flips, clean-up, commands of other threads.
	Fork,      // fork: handing draws to the draw workers and taking them back (not the wait for them).
	// Waits:
	Idle,    // idle: nothing to do, or the game has to come first.
	Card,    // card: for the graphics card.
	Uploads, // upload: until the helper threads have copied (with the copies this thread makes meanwhile).
	Workers, // join: for the draw workers.
	Cap,     // cap: the frame cap, and a screen that takes frames slower than they come.
	Stream,  // other: until the recording thread has caught up, or its ring has room;
	Compile, //   for a pipeline that another thread builds;
	Lock,    //   for the render lock while the present thread has it, and for the program cache's lock.
	Kinds
};
constexpr uint32_t FirstWait = Idle;

struct alignas(128) Place {
	std::atomic<uint8_t> kind {Events};
};
inline Place g_place; // Alone on its cache line.

// Set on the GPU thread by Attach, for good. Every store below asks this first, or a flag that is only set where this is.
inline constinit thread_local bool t_on = false;

inline void Set(Kind kind) noexcept { g_place.kind.store(kind, std::memory_order_relaxed); }

// Where nothing else is at hand that says whether to store.
inline void Mark(Kind kind) noexcept {
	if (t_on) [[unlikely]] {
		Set(kind);
	}
}

// The GPU thread is here until the end of the scope, then where it was before. Nothing on other threads.
class Scope final {
public:
	explicit Scope(Kind kind) noexcept: m_on(t_on) {
		if (m_on) [[unlikely]] {
			m_before = static_cast<Kind>(g_place.kind.load(std::memory_order_relaxed));
			Set(kind);
		}
	}
	~Scope() {
		if (m_on) [[unlikely]] {
			Set(m_before);
		}
	}
	Scope(const Scope&)            = delete;
	Scope& operator=(const Scope&) = delete;

private:
	Kind m_before = Events;
	bool m_on;
};

// Common::LockGuard for a lock that other threads can hold for long. Where the GPU thread finds it taken, that is a wait.
template <class M>
class LockGuard final {
public:
	explicit LockGuard(M& mutex): m_mutex(mutex) { Take(mutex); }
	~LockGuard() { m_mutex.Unlock(); }
	LockGuard(const LockGuard&)            = delete;
	LockGuard& operator=(const LockGuard&) = delete;

private:
	// (A call, as mutex.Lock() is: the code around it stays what it was.)
	[[gnu::noinline]] static void Take(M& mutex) {
		if (!t_on) {
			mutex.Lock();
		} else if (!mutex.TryLock()) {
			const Scope place(Lock);
			mutex.Lock();
		}
	}
	M& m_mutex;
};

// The present thread, while it has the render lock. A draw or compute step that is in Start then stands at that lock (what it
// does in front of the lock is short): the looking thread counts it as Lock, so that the draw path has no store for it.
inline std::atomic<bool> g_render_lock_taken {false};
class RenderLockTaken final {
public:
	RenderLockTaken() noexcept { g_render_lock_taken.store(true, std::memory_order_relaxed); }
	~RenderLockTaken() { g_render_lock_taken.store(false, std::memory_order_relaxed); }
	RenderLockTaken(const RenderLockTaken&)            = delete;
	RenderLockTaken& operator=(const RenderLockTaken&) = delete;
};

[[nodiscard]] inline Kind Look() noexcept {
	const auto kind = static_cast<Kind>(g_place.kind.load(std::memory_order_relaxed));
	return kind == Start && g_render_lock_taken.load(std::memory_order_relaxed) ? Lock : kind;
}

// The moments to look at. A wait of 5 to 15 ms by the system's timer, then one look at a random point of the next half
// millisecond. The second half is for a timer that wakes threads on a grid (Windows' high-resolution one: 0.5 ms): the looks
// would all fall on it, and work that keeps step with it (a frame of exactly 20 ms) would be seen always or never.
// (On a grid of 1 ms, the second half of each would stay unseen in a frame of exactly so many ms. The looker sleeps with the
// engine's high-resolution timer, Common::Thread::SleepNano, not with that.)
// About 2,900 looks in 30 seconds: a share of 30% then has a standard deviation of sqrt(0.3 * 0.7 / 2900) = 0.85 points.
// Clock: Sleep(ns), Now() in ns, SpinUntil(ns).
class Moments {
public:
	static constexpr uint64_t WaitFromNs = 5'000'000, WaitToNs = 15'000'000, SpreadNs = 500'000;

	explicit Moments(uint64_t seed) noexcept: m_state(seed) {}

	template <class Clock, class F>
	void Round(Clock& clock, F&& look) {
		clock.Sleep(WaitFromNs + Random(WaitToNs - WaitFromNs));
		const auto start = clock.Now();
		clock.SpinUntil(start + Random(SpreadNs));
		look();
	}

private:
	[[nodiscard]] uint64_t Random(uint64_t below) noexcept { // splitmix64
		auto z = m_state += 0x9e3779b97f4a7c15ull;
		z      = (z ^ (z >> 30u)) * 0xbf58476d1ce4e5b9ull;
		z      = (z ^ (z >> 27u)) * 0x94d049bb133111ebull;
		return (z ^ (z >> 31u)) % below;
	}
	uint64_t m_state;
};

// What was counted in one interval, and its log line.
struct Interval {
	std::array<uint64_t, Kinds> looks {};
	uint64_t                    wall_ns = 0;
	int64_t                     cpu_ns  = -1; // -1: this system does not say.
	uint64_t                    draws = 0, dispatches = 0, frames = 0;

	void Count(Kind kind) noexcept { looks[kind]++; }
	[[nodiscard]] uint64_t Sum(uint32_t from, uint32_t to) const noexcept {
		uint64_t sum = 0;
		for (uint32_t kind = from; kind < to; kind++) {
			sum += looks[kind];
		}
		return sum;
	}
	[[nodiscard]] double Percent(uint64_t n, uint64_t of) const noexcept {
		return of != 0 ? 100.0 * static_cast<double>(n) / static_cast<double>(of) : 0.0;
	}
	// What a first stage could take: of the looks that were not in a wait.
	[[nodiscard]] double First() const noexcept {
		return Percent(looks[Registers] + looks[Tests] + looks[LookUp], Sum(0, FirstWait));
	}
	[[nodiscard]] double Wait() const noexcept { return Percent(Sum(FirstWait, Kinds), Sum(0, Kinds)); }

	[[nodiscard]] std::string Line() const {
		static constexpr std::array<const char*, Stream + 1u> Names {" | regs", " tests", " find", " start", " cache", " record", " events",
		                                                              " fork", " | idle", " card", " upload", " join", " cap", " other"};
		std::string line = "gt-where: first=" + Number(First(), 99.95) + " wait=" + Number(Wait(), 99.95) +
		                   " cpu=" + (cpu_ns >= 0 && wall_ns != 0 ? Number(100.0 * static_cast<double>(cpu_ns) / static_cast<double>(wall_ns)) : "?");
		for (uint32_t kind = 0; kind < Names.size(); kind++) {
			const auto n = kind == Stream ? Sum(Stream, Kinds) : looks[kind];
			line += Names[kind];
			line += "=" + Number(Percent(n, Sum(0, Kinds)));
		}
		const auto frame = static_cast<double>(std::max<uint64_t>(frames, 1));
		const auto fps   = wall_ns != 0 ? static_cast<double>(frames) * 1e9 / static_cast<double>(wall_ns) : 0.0;
		return line + " | draws=" + Number(static_cast<double>(draws) / frame, 0.0) + " disp=" + Number(static_cast<double>(dispatches) / frame, 0.0) +
		       " fps=" + Number(fps) + " looks=" + std::to_string(Sum(0, Kinds)) + "\n";
	}

private:
	// One digit behind the point below `point_below`, none from there on.
	static std::string Number(double value, double point_below = 9.95) {
		char text[32];
		std::snprintf(text, sizeof(text), value < point_below ? "%.1f" : "%.0f", value);
		return text;
	}
};

inline std::atomic<uint64_t> g_line_every_ns {30'000'000'000}; // (Tests do not wait that long.)
// Whether KYTY_GT_WHERE is on; whether it is 2.
[[nodiscard]] bool On() noexcept;
[[nodiscard]] bool Exact() noexcept;
// GPU thread, at its start and end: with the switch on, starts and stops the looking thread.
void Attach();
void Detach();

} // namespace Libs::Graphics::GtWhere

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTWHERE_H_
