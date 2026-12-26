// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Event flags and semaphores: who a set or a signal releases, and that it is not lost.
#include "common/logging/log.h"
#include "common/threads.h"
#include "kernel/eventFlag.h"
#include "kernel/pthread.h"
#include "kernel/semaphore.h"
#include "libs/errno.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

// What these two files need from the rest of the kernel.
namespace {
thread_local int g_priority = 700;
}
namespace Libs::LibKernel {
void KernelDispatchPendingSignalForCurrentThread() {}
int  PthreadGetCurrentPriorityForKernel() {
	return g_priority;
}
int KYTY_SYSV_ABI KernelClockGettime(int /*clock_id*/, KernelTimespec* /*tp*/) {
	return OK;
}
} // namespace Libs::LibKernel
namespace Libs::Posix {
int* GetErrorAddr() {
	static thread_local int error = 0;
	return &error;
}
} // namespace Libs::Posix

namespace {

using namespace Libs::LibKernel;
using namespace std::chrono_literals;

constexpr uint32_t AND       = 0x01;
constexpr uint32_t OR        = 0x02;
constexpr uint32_t CLEAR_ALL = 0x10;
constexpr uint32_t CLEAR_PAT = 0x20;
constexpr uint32_t PRIORITY  = 0x02;
constexpr uint32_t SINGLE    = 0x10;
constexpr uint32_t MULTI     = 0x20;

void Check(bool value, const char* text) {
	if (!value) {
		std::fprintf(stderr, "KernelWaitTests: failed: %s\n", text);
		std::abort();
	}
}

EventFlag::KernelEventFlag Flag(uint32_t attr, uint64_t bits) {
	EventFlag::KernelEventFlag flag = nullptr;
	Check(EventFlag::KernelCreateEventFlag(&flag, "test", attr, bits, nullptr) == OK, "create a flag");
	return flag;
}

// A single-waiter flag refuses others while one waits.
void WaitUntilQueued(EventFlag::KernelEventFlag flag) {
	while (EventFlag::KernelPollEventFlag(flag, 1, OR, nullptr) != KERNEL_ERROR_EPERM) {
		std::this_thread::yield();
	}
}

void TestSetThenClearReleasesTheWaiter() {
	for (int i = 0; i < 200; i++) {
		auto*       flag   = Flag(SINGLE, 0);
		uint64_t    result = 0;
		int         ret    = OK;
		std::thread waiter([&] {
			KernelUseconds timeout = 2000000;
			ret                    = EventFlag::KernelWaitEventFlag(flag, 1, AND, &result, &timeout);
		});
		WaitUntilQueued(flag);
		EventFlag::KernelSetEventFlag(flag, 1);
		EventFlag::KernelClearEventFlag(flag, 0);
		waiter.join();
		Check(ret == OK && result == 1, "a set releases its waiter although a clear follows at once");
		EventFlag::KernelDeleteEventFlag(flag);
	}
}

void TestOneSetReleasesEveryWaiterItSatisfies() {
	auto*                    flag = Flag(MULTI, 0);
	std::atomic<int>         ok {0};
	std::vector<std::thread> waiters;
	for (int i = 0; i < 8; i++) {
		waiters.emplace_back([&] { ok += EventFlag::KernelWaitEventFlag(flag, 4, OR, nullptr, nullptr) == OK; });
	}
	std::this_thread::sleep_for(100ms);
	EventFlag::KernelSetEventFlag(flag, 4);
	EventFlag::KernelClearEventFlag(flag, 0);
	for (auto& waiter: waiters) {
		waiter.join();
	}
	Check(ok == 8, "one set releases all eight waiters");
	EventFlag::KernelDeleteEventFlag(flag);
}

void TestClearingWaitTakesTheBitsFirst() {
	auto*       flag         = Flag(MULTI, 0);
	uint64_t    first_result = 0, second_result = 1;
	int         first = OK, second = OK;
	std::thread first_waiter([&] {
		KernelUseconds timeout = 2000000;
		first = EventFlag::KernelWaitEventFlag(flag, 1, OR | CLEAR_ALL, &first_result, &timeout);
	});
	std::this_thread::sleep_for(50ms);
	std::thread second_waiter([&] {
		KernelUseconds timeout = 200000;
		second = EventFlag::KernelWaitEventFlag(flag, 2, OR, &second_result, &timeout);
	});
	std::this_thread::sleep_for(50ms);
	EventFlag::KernelSetEventFlag(flag, 3);
	first_waiter.join();
	second_waiter.join();
	Check(first == OK && first_result == 3, "the first waiter takes the bits it saw");
	Check(second == KERNEL_ERROR_ETIMEDOUT && second_result == 0, "the second finds them cleared");
	EventFlag::KernelDeleteEventFlag(flag);
}

void TestPriorityOrder() {
	auto*                    flag = Flag(MULTI | PRIORITY, 0);
	std::mutex               mutex;
	std::vector<int>         order;
	std::vector<std::thread> waiters;
	for (int priority: {700, 256, 767}) {
		waiters.emplace_back([&, priority] {
			g_priority = priority;
			EventFlag::KernelWaitEventFlag(flag, 1, OR | CLEAR_PAT, nullptr, nullptr);
			std::lock_guard lock(mutex);
			order.push_back(priority);
		});
		std::this_thread::sleep_for(50ms);
	}
	for (int i = 0; i < 3; i++) {
		EventFlag::KernelSetEventFlag(flag, 1);
		std::this_thread::sleep_for(50ms);
	}
	for (auto& waiter: waiters) {
		waiter.join();
	}
	Check(order == std::vector<int>({256, 700, 767}), "the highest priority (lowest number) goes first");
	EventFlag::KernelDeleteEventFlag(flag);
}

void TestCancelDeleteAndTimeout() {
	auto*       flag   = Flag(SINGLE, 0);
	uint64_t    result = 1;
	int         ret    = OK, count = 0;
	std::thread canceled([&] { ret = EventFlag::KernelWaitEventFlag(flag, 1, AND, &result, nullptr); });
	WaitUntilQueued(flag);
	Check(EventFlag::KernelCancelEventFlag(flag, 8, &count) == OK && count == 1, "cancel counts one waiter");
	canceled.join();
	Check(ret == KERNEL_ERROR_ECANCELED, "a canceled wait says so");
	Check(EventFlag::KernelPollEventFlag(flag, 8, AND, &result) == OK && result == 8, "cancel sets the pattern");

	std::thread deleted([&] { ret = EventFlag::KernelWaitEventFlag(flag, 1, AND, &result, nullptr); });
	WaitUntilQueued(flag);
	EventFlag::KernelDeleteEventFlag(flag);
	deleted.join();
	Check(ret == KERNEL_ERROR_EACCES, "deleting a flag releases its waiter");

	flag                   = Flag(SINGLE, 4);
	KernelUseconds timeout = 30000;
	const auto     start   = std::chrono::steady_clock::now();
	Check(EventFlag::KernelWaitEventFlag(flag, 1, OR, &result, &timeout) == KERNEL_ERROR_ETIMEDOUT &&
	          result == 4 && timeout == 0,
	      "a wait times out with the bits as they are");
	Check(std::chrono::steady_clock::now() - start >= 29ms, "and not before its time");
	for (uint32_t mode: {0x00u, 0x03u, 0x31u}) {
		Check(EventFlag::KernelWaitEventFlag(flag, 1, mode, nullptr, nullptr) == KERNEL_ERROR_EINVAL,
		      "an invalid mode is refused");
	}
	EventFlag::KernelDeleteEventFlag(flag);
}

void TestSemaphore() {
	Semaphore::KernelSema jobs = nullptr, done = nullptr;
	Check(Semaphore::KernelCreateSema(&jobs, "jobs", 1, 0, 100000, nullptr) == OK, "create a semaphore");
	Check(Semaphore::KernelCreateSema(&done, "done", 1, 0, 100000, nullptr) == OK, "create a semaphore");
	std::atomic<int>         taken {0};
	std::atomic<bool>        stop {false};
	std::vector<std::thread> workers;
	for (int i = 0; i < 12; i++) {
		workers.emplace_back([&] {
			for (;;) {
				Check(Semaphore::KernelWaitSema(jobs, 1, nullptr) == OK, "wait for a job");
				if (stop) {
					return;
				}
				taken++;
				Semaphore::KernelSignalSema(done, 1);
			}
		});
	}
	constexpr int Jobs = 5000;
	for (int i = 0; i < Jobs; i += 5) {
		Semaphore::KernelSignalSema(jobs, i % 2 != 0 ? 5 : 2);
		if (i % 2 == 0) {
			Semaphore::KernelSignalSema(jobs, 3);
		}
	}
	for (int i = 0; i < Jobs; i++) {
		KernelUseconds timeout = 5000000;
		Check(Semaphore::KernelWaitSema(done, 1, &timeout) == OK, "every job is done");
	}
	Check(taken == Jobs, "and done once");

	// A waiter that needs more than one count takes them together; a later small one may pass it.
	std::atomic<int> big {0};
	std::thread      waiter([&] { big = Semaphore::KernelWaitSema(done, 3, nullptr) == OK ? 1 : 2; });
	std::this_thread::sleep_for(50ms);
	Semaphore::KernelSignalSema(done, 2);
	std::this_thread::sleep_for(50ms);
	Check(big == 0, "two counts do not release a waiter that needs three");
	Semaphore::KernelSignalSema(done, 1);
	waiter.join();
	Check(big == 1, "three do");
	Check(Semaphore::KernelPollSema(done, 1) == KERNEL_ERROR_EBUSY, "nothing is left");

	KernelUseconds timeout = 20000;
	Check(Semaphore::KernelWaitSema(done, 1, &timeout) == KERNEL_ERROR_ETIMEDOUT, "a wait times out");

	int         count = 0, ret = OK;
	std::thread canceled([&] { ret = Semaphore::KernelWaitSema(done, 1, nullptr); });
	std::this_thread::sleep_for(50ms);
	Check(Semaphore::KernelCancelSema(done, -1, &count) == OK && count == 1, "cancel counts one waiter");
	canceled.join();
	Check(ret == KERNEL_ERROR_ECANCELED, "a canceled wait says so");

	stop = true;
	Semaphore::KernelSignalSema(jobs, 12);
	for (auto& worker: workers) {
		worker.join();
	}
	Semaphore::KernelDeleteSema(jobs);
	Semaphore::KernelDeleteSema(done);
}

} // namespace

int main() {
	Common::InitializeThreads();
	TestSetThenClearReleasesTheWaiter();
	TestOneSetReleasesEveryWaiterItSatisfies();
	TestClearingWaitTakesTheBitsFirst();
	TestPriorityOrder();
	TestCancelDeleteAndTimeout();
	TestSemaphore();
	std::printf("KernelWaitTests: passed\n");
	return 0;
}
