// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Multi-thread rendering's handshake (ForkWorkerGate): the GPU thread stops its worker before it changes
// what both read, and must not wait forever for a worker that is itself waiting - for a lock the GPU thread
// holds, or for a command only the GPU thread runs. Both once froze the game ("fork-draws: the worker does
// not come back").
#include "graphics/guest_gpu/command_processor/forkWorkerGate.h"
#include "graphics/host_gpu/regionManager.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <random>
#include <semaphore>
#include <thread>

using Libs::Graphics::ForkWorkerGate;
using Outcome = ForkWorkerGate::Outcome;
using Wait    = ForkWorkerGate::Wait;
using namespace std::chrono_literals;

#define CHECK(condition)                                                                          \
	do {                                                                                            \
		if (!(condition)) {                                                                           \
			std::fprintf(stderr, "FAILED: %s (%s:%d)\n", #condition, __FILE__, __LINE__);                \
			std::_Exit(1);                                                                               \
		}                                                                                             \
	} while (false)

namespace {

// A worker thread that runs `job` each time the gate posts one.
struct Worker {
	explicit Worker(std::function<void()> work): job(std::move(work)), thread([this] {
		while (gate.TakeJob(100us)) {
			Common::t_stall_point = &gate;
			job();
			Common::t_stall_point = nullptr;
			gate.FinishJob();
		}
	}) {}
	~Worker() {
		gate.Quit();
		thread.join();
	}
	ForkWorkerGate        gate;
	std::atomic<bool>     stop {false};
	std::function<void()> job;
	std::thread           thread;

	Outcome Stop() {
		stop = true;
		return gate.WaitForWorker(Wait::Stop, stop, [] { return false; });
	}
	Outcome Join(bool hurry = false) {
		return gate.WaitForWorker(Wait::Join, stop, [hurry] { return hurry; });
	}
	// Between two draws of the GPU thread, until the worker is back.
	void Reclaim() {
		const auto end = std::chrono::steady_clock::now() + 10s;
		while (gate.Reclaim(stop) != Outcome::Finished) {
			CHECK(std::chrono::steady_clock::now() < end);
			std::this_thread::yield();
		}
		CHECK(gate.Idle());
	}
};

template <class Condition>
void Until(Condition condition) {
	const auto end = std::chrono::steady_clock::now() + 10s;
	while (!condition()) {
		CHECK(std::chrono::steady_clock::now() < end);
		std::this_thread::yield();
	}
}

void Finishes() {
	uint64_t          done = 0; // The worker's while it runs, this thread's afterwards.
	std::atomic<bool> started {false};
	Worker            worker([&] {
		started = true;
		done++;
	});
	for (uint64_t i = 0; i < 20000; i++) {
		const auto before = done;
		started           = false;
		worker.gate.Post();
		const bool wait = i % 2u == 0;
		if (wait) {
			Until([&] { return started.load(); });
		}
		// A job not started yet is taken back, never waited for.
		const auto outcome = worker.Join();
		CHECK(outcome == Outcome::Finished || (outcome == Outcome::Revoked && !wait));
		CHECK(done == before + (outcome == Outcome::Finished ? 1u : 0u));
		CHECK(worker.gate.Idle());
	}
	CHECK(done >= 10000);
}

// The GPU thread stops the worker inside a cache lock the worker wants.
template <class Lock>
void HoldsTheLock(Lock& lock, const std::function<void()>& worker_takes) {
	std::atomic<bool> started {false};
	std::atomic<bool> through {false};
	Worker            worker([&] {
		started = true;
		worker_takes();
		through = true;
	});
	for (uint32_t i = 0; i < 200; i++) {
		started = through = false;
		worker.stop = false;
		lock.lock();
		worker.gate.Post();
		Until([&] { return started.load(); });
		const auto begin = std::chrono::steady_clock::now();
		CHECK(worker.Stop() == Outcome::Left);
		CHECK(std::chrono::steady_clock::now() - begin < 2s);
		// The GPU thread is alone now, and the lock is its own again whenever it wants it.
		lock.unlock();
		for (uint32_t again = 0; again < 20; again++) {
			lock.lock();
			lock.unlock();
			CHECK(!through);
			std::this_thread::yield();
		}
		CHECK(!worker.gate.Idle());
		worker.Reclaim();
		CHECK(through);
		CHECK(worker.gate.Passed());
	}
}

// A fault on the worker needs a command of the GPU thread, and then more (a callback of the submission).
void NeedsACommand() {
	std::binary_semaphore command {0};
	std::binary_semaphore callback {0};
	std::atomic<bool>     waiting {false};
	Worker                worker([&] {
		const Common::StallScope stall("a fault");
		waiting = true;
		command.acquire();
		callback.acquire();
	});
	for (const bool join: {false, true}) {
		waiting     = false;
		worker.stop = false;
		worker.gate.Post();
		Until([&] { return waiting.load(); });
		// Joining with a command pending: gives the worker up at once. Without one: after a moment.
		CHECK((join ? worker.Join(true) : worker.Stop()) == Outcome::Left);
		command.release(); // The GPU thread between two packets.
		CHECK(worker.gate.Reclaim(worker.stop) == Outcome::Left);
		callback.release();
		worker.Reclaim();
	}
	waiting = worker.stop = false;
	worker.gate.Post();
	Until([&] { return waiting.load(); });
	CHECK(worker.Join() == Outcome::Left);
	command.release();
	callback.release();
	worker.Reclaim();
	// A short wait does not cost the worker its job.
	std::thread helper;
	waiting = worker.stop = false;
	worker.gate.Post();
	Until([&] { return waiting.load(); });
	command.release();
	callback.release();
	CHECK(worker.Join() == Outcome::Finished);
}

// With a lock in its hands the worker is never held up: the GPU thread waits for the lock's end, then has it.
void HoldsALockItself() {
	Libs::Graphics::TrackingSpinLock outer;
	Libs::Graphics::TrackingSpinLock inner;
	std::atomic<bool>                started {false};
	Worker                           worker([&] {
		const std::scoped_lock   guard(outer);
		const Common::StallPause no_stall;
		started = true;
		const std::scoped_lock second(inner);
	});
	for (uint32_t i = 0; i < 100; i++) {
		started     = false;
		worker.stop = false;
		inner.lock();
		worker.gate.Post();
		Until([&] { return started.load(); });
		std::this_thread::sleep_for(200us);
		inner.unlock();
		CHECK(worker.Stop() == Outcome::Finished);
		const std::scoped_lock mine(outer);
	}
}

// Stuck without a word: given up after a while, not waited for forever; it still ends in order later.
void Lost() {
	std::binary_semaphore never {0};
	std::atomic<bool>     started {false};
	Worker                worker([&] {
		started = true;
		never.acquire();
	});
	worker.gate.Post();
	Until([&] { return started.load(); });
	const auto begin = std::chrono::steady_clock::now();
	CHECK(worker.Join() == Outcome::Lost);
	CHECK(worker.stop);
	CHECK(std::chrono::steady_clock::now() - begin < 60s);
	CHECK(worker.gate.Reclaim(worker.stop) == Outcome::Left);
	never.release();
	worker.Reclaim();
}

// Random jobs, locks and stops: the worker never reads what the GPU thread is changing. The shared data has no
// lock of its own, so the thread sanitizer sees every overlap, too.
void Random() {
	Libs::Graphics::TrackingSpinLock lock;
	std::array<uint64_t, 64>         shared {};
	std::atomic<uint64_t>            commands {0}; // Waiting for the GPU thread.
	std::atomic<uint64_t>            answered {0};
	Worker*                          self = nullptr;
	Worker                           worker([&] {
		std::minstd_rand random(static_cast<uint32_t>(answered.load() + commands.load() + 1u));
		for (uint32_t draw = 0; draw < 20 && !self->stop && !self->gate.Passed(); draw++) {
			const auto kind = random() % 16u;
			if (kind < 6) {
				const std::scoped_lock guard(lock);
			} else if (kind == 6) {
				const Common::StallScope stall("a command");
				const auto               ticket = commands.fetch_add(1) + 1u;
				while (answered.load() < ticket) {
					std::this_thread::yield();
				}
			}
			if (self->gate.Passed()) {
				break;
			}
			const auto value = shared[0];
			for (const auto entry: shared) {
				CHECK(entry == value);
			}
		}
	});
	self = &worker;
	std::minstd_rand random(7);
	uint64_t         value = 0;
	uint32_t         left  = 0;
	bool             away  = false;
	const auto       end   = std::chrono::steady_clock::now() + 4s;
	while (std::chrono::steady_clock::now() < end) {
		answered.store(commands.load()); // Between two packets.
		if (away) {
			away = worker.gate.Reclaim(worker.stop) != Outcome::Finished;
		}
		if (!away) {
			worker.stop = false;
			worker.gate.Post();
			if (random() % 4u != 0) {
				std::this_thread::yield();
			}
		}
		const bool join = random() % 4u == 0;
		// A draw that changes shared state, often inside the lock.
		const bool locked = !join && random() % 2u == 0;
		if (locked) {
			lock.lock();
		}
		if (!away) {
			const auto outcome = join ? worker.gate.WaitForWorker(Wait::Join, worker.stop,
			                                                      [&] { return answered.load() != commands.load(); })
			                          : worker.Stop();
			CHECK(outcome != Outcome::Lost);
			away = outcome == Outcome::Left;
			left += away ? 1u : 0u;
		}
		value++;
		for (auto& entry: shared) {
			entry = value;
		}
		if (locked) {
			lock.unlock();
		}
	}
	while (away) {
		answered.store(commands.load());
		away = worker.gate.Reclaim(worker.stop) != Outcome::Finished;
	}
	CHECK(value > 100);
	std::printf("random: %llu changes, worker left waiting %u times\n", static_cast<unsigned long long>(value), left);
}

// The worker is let go when the emulator ends, wherever it stands.
void QuitWhileHeld() {
	Libs::Graphics::TrackingSpinLock lock;
	std::atomic<bool>                started {false};
	auto                             worker = std::make_unique<Worker>([&] {
		started = true;
		const std::scoped_lock guard(lock);
	});
	lock.lock();
	worker->gate.Post();
	Until([&] { return started.load(); });
	CHECK(worker->Stop() == Outcome::Left);
	lock.unlock();
	std::this_thread::sleep_for(5ms);
	worker.reset();
}

} // namespace

int main() {
	Finishes();
	std::puts("jobs: ok");
	{
		Libs::Graphics::TrackingSpinLock lock;
		HoldsTheLock(lock, [&] { const std::scoped_lock guard(lock); });
		std::mutex mutex;
		HoldsTheLock(mutex, [&] {
			std::unique_lock guard(mutex, std::try_to_lock);
			if (!guard.owns_lock()) {
				Common::LockContended("a lock", [&] { guard.lock(); }, [&] { guard.unlock(); });
			}
		});
	}
	std::puts("a lock the GPU thread holds: ok");
	HoldsALockItself();
	std::puts("a lock the worker holds: ok");
	NeedsACommand();
	std::puts("a command of the GPU thread: ok");
	Random();
	QuitWhileHeld();
	std::puts("quit: ok");
	Lost();
	std::puts("a lost worker: ok");
	std::puts("fork worker tests passed");
	return 0;
}
