// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/host_gpu/renderer/gtWhere.h"

#include "common/common.h"
#include "common/debugCounters.h"
#include "common/hostStats.h"
#include "common/switches.h"
#include "common/threads.h"
#include "graphics/guest_gpu/command_processor/forkGains.h"
#include "graphics/host_gpu/renderer/crowd.h"
#include "graphics/host_gpu/renderer/frameCensus.h"
#include "graphics/host_gpu/renderer/gtStops.h"
#include "graphics/host_gpu/renderer/gtThreads.h"
#include "graphics/host_gpu/renderer/gtTime.h"
#include "graphics/host_gpu/renderer/threadSampler.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <utility>
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
#include <windows.h>
#elif defined(__linux__)
#include <ctime>
#include <pthread.h>
#endif
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace Libs::Graphics::GtWhere {

static uint32_t Level() noexcept {
	static const uint32_t level = [] {
		const char* text = KYTY_GETENV("KYTY_GT_WHERE");
		return text == nullptr ? 0u : text[0] == '1' ? 1u : text[0] == '2' ? 2u : 0u;
	}();
	return level;
}
bool On() noexcept { return Level() != 0; }
bool Exact() noexcept { return Level() == 2; }
// KYTY_GT_FRAME=0: no frame is taken apart (frameCensus.h).
static bool Frames() noexcept {
	const char* text = KYTY_GETENV("KYTY_GT_FRAME");
	return text == nullptr || text[0] != '0';
}

namespace {

uint64_t NowNs() {
	return static_cast<uint64_t>(
	    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// The CPU time of the thread that made this, for another thread to read. -1: not known.
class CpuTime {
public:
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
	CpuTime(): m_thread(OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentThreadId())) {}
	~CpuTime() {
		if (m_thread != nullptr) {
			CloseHandle(m_thread);
		}
	}
	[[nodiscard]] int64_t Ns() const {
		FILETIME created {}, ended {}, kernel {}, user {};
		if (m_thread == nullptr || GetThreadTimes(m_thread, &created, &ended, &kernel, &user) == 0) {
			return -1;
		}
		const auto units = [](const FILETIME& t) { return (int64_t {t.dwHighDateTime} << 32) | t.dwLowDateTime; };
		return (units(kernel) + units(user)) * 100;
	}

private:
	HANDLE m_thread;
#elif defined(__linux__)
	CpuTime(): m_known(pthread_getcpuclockid(pthread_self(), &m_clock) == 0) {}
	[[nodiscard]] int64_t Ns() const {
		timespec t {};
		return m_known && clock_gettime(m_clock, &t) == 0 ? int64_t {t.tv_sec} * 1'000'000'000 + t.tv_nsec : -1;
	}

private:
	clockid_t m_clock {};
	bool      m_known;
#else
	[[nodiscard]] int64_t Ns() const { return -1; }
#endif
};

struct SystemClock {
	void                   Sleep(uint64_t ns) { Common::Thread::SleepNano(ns); }
	[[nodiscard]] uint64_t Now() const { return NowNs(); }
	void                   SpinUntil(uint64_t at) {
        while (NowNs() < at) {
            for (uint32_t i = 0; i < 16; i++) {
#if defined(__x86_64__) || defined(_M_X64)
                _mm_pause();
#endif
            }
            std::this_thread::yield(); // A core that somebody else wants is theirs.
        }
	}
};

struct Lookout {
	CpuTime           cpu; // (Of the GPU thread, which makes this.)
	std::atomic<bool> stop {false};
	std::thread       thread;

	struct Totals {
		uint64_t ns, draws, dispatches, frames;
		int64_t  cpu;

		std::array<uint64_t, Counters> counts;
	};
	Totals from = Now();

	[[nodiscard]] Totals Now() const {
		using Common::DebugCounters::Counter;
		using Common::DebugCounters::Get;
		Totals totals {NowNs(), Get(Counter::Draws), Get(Counter::Dispatches), g_game_frames.load(std::memory_order_relaxed), cpu.Ns(), {}};
		for (size_t i = 0; i < totals.counts.size(); i++) {
			totals.counts[i] = g_counts.n[i].load(std::memory_order_relaxed);
		}
		return totals;
	}
	// Below normal, like the threads that build pipelines: where all cores are busy the game goes first. It cannot get the GPU
	// thread's core on a PC with 6 cores or more: ReserveCoreForCurrentThread (threadSampler.cpp) ran before Attach, and took
	// that core out of the process's default set. On a smaller one it can, and then yields (SystemClock::SpinUntil).
	static void StepBack() {
#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
	}
	void Run() {
		StepBack();
		Moments         moments(NowNs());
		SystemClock     clock;
		Interval        interval;
		GtStops::Report stops;
		ForkGains::Report forks;
		GtTime::Report     times;
		GtThreads::Report  threads;
		Common::CpuSpeed   speed;
		std::string        names;
		times.Begin(GtTime::g_frames, GtTime::g_generated.load(std::memory_order_relaxed));
		(void)threads.Line(Common::ReadThreadTimes(), 0, 0, names);
		const bool        frames = Frames();
		bool              asked  = false; // For a frame to take apart, in these 30 seconds.
		while (!stop.load(std::memory_order_acquire)) {
			moments.Round(clock, [&] { interval.Count(Look()); });
			const auto every  = g_line_every_ns.load(std::memory_order_relaxed);
			const auto passed = NowNs() - from.ns;
			if (frames && !asked && passed >= every / 2u) {
				asked            = true;
				const auto now   = Now();
				const auto usual = (now.draws - from.draws) / std::max<uint64_t>(now.frames - from.frames, 1u);
				(void)FrameCensus::g_census.Want(usual - usual / 10u);
			}
			if (asked && passed >= every / 6u * 5u) {
				FrameCensus::g_census.TakeAny();
			}
			if (passed < every) {
				continue;
			}
			// One that is under way now is in the next lines. (Nothing is asked for then.)
			std::string frame;
			if (frames) {
				FrameCensus::g_census.Cancel();
				FrameCensus::g_census.Take([&frame](const FrameCensus::Frame& taken) { frame = FrameCensus::Lines(taken, Crowd::IsCrowd); });
				asked = false;
			}
			const auto to       = Now();
			interval.wall_ns    = to.ns - from.ns;
			interval.cpu_ns     = to.cpu >= 0 && from.cpu >= 0 ? to.cpu - from.cpu : -1;
			interval.draws      = to.draws - from.draws;
			interval.dispatches = to.dispatches - from.dispatches;
			interval.frames     = to.frames - from.frames;
			for (size_t i = 0; i < to.counts.size(); i++) {
				interval.counts[i] = to.counts[i] - from.counts[i];
			}
			const bool fight = interval.frames != 0 && interval.draws / interval.frames >= GtTime::FightDraws;
			const auto time  = times.Line(GtTime::g_frames, static_cast<double>(interval.wall_ns) / 1e9, fight, GtTime::g_generated.load(std::memory_order_relaxed)) +
			                  threads.Line(Common::ReadThreadTimes(), interval.wall_ns, speed.Percent(), names);
			// Alone in the file's buffer, so that they go out as one write. None without a frame: a frozen game's last lines are
			// what the launcher's problem form shows, and a loading screen says nothing about fights.
			const auto text = interval.Line() + interval.CacheLine() + interval.BufferLine() + interval.DrawLine() + stops.Line(g_gt_stops) +
			                  forks.Lines(g_fork_gains, {.seconds = static_cast<double>(interval.wall_ns) / 1e9, .frames = interval.frames, .draws = interval.draws}) + time + frame;
			if (interval.frames != 0) {
				std::fflush(stdout);
				std::fwrite(names.data(), 1, names.size(), stdout); // (In front: the lines of a block stand directly behind one another.)
				std::fwrite(text.data(), 1, text.size(), stdout);
				std::fflush(stdout);
				names.clear();
			}
			interval = {};
			from     = to;
		}
	}
};
Lookout* g_lookout = nullptr; // (Left alone when the game ends without Detach: a thread that runs cannot be destroyed.)

} // namespace

void Attach() {
	if (!On() || g_lookout != nullptr) {
		return;
	}
	g_gt_stops.Start(Exact(), static_cast<uint32_t>(NowNs() >> 10u));
	t_on              = true;
	GtTime::g_on.store(true, std::memory_order_relaxed);
	g_lookout         = new Lookout();
	g_lookout->thread = std::thread([lookout = g_lookout] { lookout->Run(); });
	std::printf("gt-where: on, a line every 30 seconds (KYTY_GT_WHERE)\n");
	std::fflush(stdout);
}

void Detach() {
	if (g_lookout == nullptr) {
		return;
	}
	t_on = false;
	g_gt_stops.Stop();
	g_lookout->stop.store(true, std::memory_order_release);
	g_lookout->thread.join();
	delete std::exchange(g_lookout, nullptr);
	FrameCensus::g_census.Reset();
	GtTime::g_on.store(false, std::memory_order_relaxed);
}

} // namespace Libs::Graphics::GtWhere
