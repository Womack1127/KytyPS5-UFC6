// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_FORK_WORKER_GATE_H
#define GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_FORK_WORKER_GATE_H

#include "common/stallPoint.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <immintrin.h>

namespace Libs::Graphics {

// Between the GPU thread and one fork worker (DrawForker): who may touch the shared caches.
// The GPU thread changes them only while the worker is finished, was never started, or is held.
//
// It must not simply wait for the worker: the worker can itself be waiting for a lock the GPU
// thread holds, or (a fault on guest memory) for a command only the GPU thread runs, for the GPU,
// or for a callback of a finished submission that needs one of those. The worker marks each such
// wait (Common::StallPoint). The GPU thread then goes on without it, and the worker, back from its
// wait, stands still until the GPU thread lets it go on, which it does only between two draws.
class ForkWorkerGate final: public Common::StallPoint {
public:
	enum class Outcome : uint8_t {
		Finished, // The job is done; its result can be read.
		Revoked,  // The worker had not started the job, and will not.
		Left,     // The worker waits for something: it is held until Reclaim.
		Lost,     // The worker neither finished nor said that it waits, for LostAfter.
	};
	// Joining: the results are wanted, so a waiting worker gets some time.
	enum class Wait : uint8_t { Stop, Join };

	using Clock = std::chrono::steady_clock;
	static constexpr auto LeaveAfter = std::chrono::milliseconds(5);  // Join: a worker that waits.
	static constexpr auto StopAfter  = std::chrono::milliseconds(50); // Join: asks for an early end.
	static constexpr auto LostAfter  = std::chrono::milliseconds(3000);

	// --- The GPU thread -------------------------------------------------------------------------

	[[nodiscard]] bool Idle() const noexcept { return m_job.load(std::memory_order_acquire) == JobIdle; }

	void Post() noexcept {
		m_job.store(JobPosted, std::memory_order_release);
		m_job.notify_all();
	}

	// `stop`: the flag the worker looks at between its draws. `hurry`: joining, whether something
	// else needs the GPU thread now (then a waiting worker gets no time).
	template <class Hurry>
	[[nodiscard]] Outcome WaitForWorker(Wait mode, std::atomic<bool>& stop, Hurry&& hurry) {
		Clock::time_point last {};
		Clock::duration   waited {};
		for (uint32_t spins = 1;; spins++) {
			const auto job = m_job.load(std::memory_order_acquire);
			if (job == JobDone) {
				m_job.store(JobIdle, std::memory_order_release);
				return Outcome::Finished;
			}
			if (job == JobPosted) {
				auto expected = job;
				if (m_job.compare_exchange_strong(expected, JobIdle, std::memory_order_acq_rel)) {
					return Outcome::Revoked;
				}
				continue;
			}
			if (m_hold.load(std::memory_order_acquire) != Free &&
			    (mode == Wait::Stop || waited >= LeaveAfter || hurry()) && Hold()) {
				return Outcome::Left;
			}
			_mm_pause();
			if ((spins & 0x3ffu) != 0) {
				continue;
			}
			// Counts what this thread saw pass, at most a little at a time: a computer that slept,
			// or a debugger's break, is no stuck worker.
			const auto now = Clock::now();
			if (last != Clock::time_point {}) {
				waited += std::min<Clock::duration>(now - last, std::chrono::milliseconds(50));
			}
			last = now;
			if (waited >= StopAfter) {
				stop.store(true, std::memory_order_release);
			}
			if (waited >= LostAfter) {
				return Outcome::Lost;
			}
		}
	}

	// After Left or Lost, where the GPU thread changes nothing the worker reads: lets a worker that
	// is back from its wait go on, and waits for its end. Finished: its job is over. Left: it still
	// (or again) waits.
	[[nodiscard]] Outcome Reclaim(std::atomic<bool>& stop) {
		if (m_job.load(std::memory_order_acquire) == JobDone) {
			m_job.store(JobIdle, std::memory_order_release);
			return Outcome::Finished;
		}
		if (m_hold.load(std::memory_order_acquire) != Back) {
			return Outcome::Left;
		}
		m_hold.store(Free, std::memory_order_release);
		m_hold.notify_all();
		return WaitForWorker(Wait::Stop, stop, [] { return true; });
	}

	// Where the worker is waiting or waited last, for a message.
	[[nodiscard]] const char* Where() const noexcept { return m_where.load(std::memory_order_acquire); }

	void Quit() noexcept {
		m_quit.store(true, std::memory_order_release);
		m_hold.store(Free, std::memory_order_release);
		m_hold.notify_all();
		m_job.store(JobQuit, std::memory_order_release);
		m_job.notify_all();
	}

	// --- The worker -----------------------------------------------------------------------------

	// Waits for a job; false: quit. Spins for `spin` first.
	[[nodiscard]] bool TakeJob(Clock::duration spin) noexcept {
		for (;;) {
			const auto deadline = Clock::now() + spin;
			for (uint32_t i = 1; m_job.load(std::memory_order_acquire) != JobPosted &&
			                     !m_quit.load(std::memory_order_acquire);
			     i++) {
				_mm_pause();
				if ((i & 63u) == 0 && Clock::now() >= deadline) {
					break;
				}
			}
			for (auto job = m_job.load(std::memory_order_acquire); job != JobPosted;
			     job      = m_job.load(std::memory_order_acquire)) {
				if (m_quit.load(std::memory_order_acquire)) {
					return false;
				}
				m_job.wait(job, std::memory_order_acquire);
			}
			auto expected = static_cast<uint32_t>(JobPosted);
			if (m_job.compare_exchange_strong(expected, JobRunning, std::memory_order_acq_rel)) {
				m_passed = false;
				return true;
			}
		}
	}
	void FinishJob() noexcept { m_job.store(JobDone, std::memory_order_release); }

	// Whether the GPU thread went on without this job: nothing the worker looked up still holds.
	[[nodiscard]] bool Passed() const noexcept { return m_passed; }

	void Enter(const char* where) noexcept override {
		if (m_depth++ != 0) {
			return;
		}
		m_where.store(where, std::memory_order_relaxed);
		m_hold.store(Waiting, std::memory_order_release);
	}
	[[nodiscard]] bool Leave() noexcept override {
		if (--m_depth != 0) {
			return true;
		}
		auto expected = static_cast<uint32_t>(Waiting);
		if (m_hold.compare_exchange_strong(expected, Free, std::memory_order_acq_rel)) {
			return true;
		}
		m_passed = true;
		if (m_note != nullptr && *m_note == nullptr) {
			*m_note = "left behind";
		}
		return false;
	}
	// Where to note, too, that the GPU thread went on (ForkLane::bail).
	void SetNote(const char** note) noexcept { m_note = note; }
	void Resume() noexcept override {
		uint32_t expected = Held;
		if (!m_hold.compare_exchange_strong(expected, Back, std::memory_order_acq_rel)) {
			return; // Quit.
		}
		while (m_hold.load(std::memory_order_acquire) == Back) {
			m_hold.wait(Back, std::memory_order_acquire);
		}
	}

private:
	enum Job : uint32_t { JobIdle, JobPosted, JobRunning, JobDone, JobQuit };
	// Free: the worker runs. Waiting: it waits, and may go on by itself. Held: as Waiting, but the
	// GPU thread went on. Back: held, and its wait is over.
	enum HoldState : uint32_t { Free, Waiting, Held, Back };

	// The GPU thread: false when the worker went on just now.
	[[nodiscard]] bool Hold() noexcept {
		auto state = static_cast<uint32_t>(Waiting);
		return m_hold.compare_exchange_strong(state, Held, std::memory_order_acq_rel) || state == Held ||
		       state == Back;
	}

	std::atomic<uint32_t>    m_job {JobIdle};
	std::atomic<uint32_t>    m_hold {Free};
	std::atomic<const char*> m_where {nullptr};
	std::atomic<bool>        m_quit {false};
	// The worker's.
	uint32_t     m_depth  = 0;
	bool         m_passed = false;
	const char** m_note   = nullptr;
};

} // namespace Libs::Graphics

#endif // GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_FORK_WORKER_GATE_H
