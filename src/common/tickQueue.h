// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef KYTY_COMMON_TICK_QUEUE_H_
#define KYTY_COMMON_TICK_QUEUE_H_

#include <atomic>
#include <cstdint>
#include <queue>
#include <utility>

namespace Common {

// A queue of operations that wait for a GPU tick (`Operation::tick`), changed and read under its owner's
// lock. Only FrontTick needs no lock: "is there anything to run?" is asked for every draw, and mostly there
// is not.
template <class Operation>
class TickQueue {
public:
	static constexpr uint64_t Nothing = UINT64_MAX;

	void push(Operation&& operation) {
		m_queue.push(std::move(operation));
		Publish();
	}
	void pop() {
		m_queue.pop();
		Publish();
	}
	[[nodiscard]] bool       empty() const { return m_queue.empty(); }
	[[nodiscard]] Operation& front() { return m_queue.front(); }

	// The tick of the front operation, or Nothing. A thread sees at least its own pushes and those it knows
	// of otherwise; one that is being pushed right now may be missed, as by a lock taken a moment earlier.
	[[nodiscard]] uint64_t FrontTick() const noexcept { return m_front.load(std::memory_order_acquire); }

private:
	void Publish() { m_front.store(m_queue.empty() ? Nothing : m_queue.front().tick, std::memory_order_release); }

	std::queue<Operation> m_queue;
	std::atomic<uint64_t> m_front {Nothing};
};

} // namespace Common

#endif // KYTY_COMMON_TICK_QUEUE_H_
