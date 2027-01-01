// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "common/closing.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace Common::Closing {

namespace {

constexpr int64_t SETTLED_MS = 700;

std::atomic<int64_t>         g_last_write {0}; // steady_clock ms; 0: none yet
std::atomic<bool>            g_active {false};
std::atomic<std::thread::id> g_closer {};

int64_t NowMs() noexcept {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
	    .count();
}

} // namespace

void NoteWrite() noexcept {
	g_last_write.store(NowMs(), std::memory_order_relaxed);
}

bool WritesSettled() noexcept {
	const auto last = g_last_write.load(std::memory_order_relaxed);
	return last == 0 || NowMs() - last >= SETTLED_MS;
}

void Begin() {
	g_closer.store(std::this_thread::get_id(), std::memory_order_relaxed);
	if (g_active.exchange(true, std::memory_order_acq_rel)) {
		return;
	}
	std::thread([] {
		std::this_thread::sleep_for(std::chrono::seconds(5));
		std::_Exit(0);
	}).detach();
}

void StopThread() noexcept {
	if (!g_active.load(std::memory_order_acquire)) {
		return;
	}
	if (g_closer.load(std::memory_order_relaxed) == std::this_thread::get_id()) {
		std::fflush(nullptr);
		std::_Exit(0);
	}
	for (;;) {
		std::this_thread::sleep_for(std::chrono::hours(1));
	}
}

} // namespace Common::Closing
