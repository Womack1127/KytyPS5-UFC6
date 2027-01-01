// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef KYTY_COMMON_STALLPOINT_H_
#define KYTY_COMMON_STALLPOINT_H_

#include <utility>

namespace Common {

// For a thread that others may have to wait for (KYTY_FORK_DRAWS: the fork worker): it says when it
// is itself waiting for something it cannot name the end of (a contended lock, a fault on guest
// memory), so that nobody waits for it meanwhile. See ForkWorkerGate for the other side.
class StallPoint {
public:
	// Before the wait. `where` must outlive the program (a literal).
	virtual void Enter(const char* where) noexcept = 0;
	// After it. False: another thread went on meanwhile and may be changing what this one reads.
	// The caller gives back what it got from the wait, calls Resume, and tries again.
	[[nodiscard]] virtual bool Leave() noexcept = 0;
	// Returns once this thread may go on.
	virtual void Resume() noexcept = 0;

protected:
	~StallPoint() = default;
};

// Null on every thread that nobody waits for: read only on slow paths.
inline thread_local StallPoint* t_stall_point = nullptr;

// Around a wait that takes nothing (a fault handler).
class StallScope {
public:
	explicit StallScope(const char* where) noexcept: m_point(t_stall_point) {
		if (m_point != nullptr) [[unlikely]] {
			m_point->Enter(where);
		}
	}
	~StallScope() {
		if (m_point != nullptr && !m_point->Leave()) [[unlikely]] {
			m_point->Resume();
		}
	}
	StallScope(const StallScope&)            = delete;
	StallScope& operator=(const StallScope&) = delete;

private:
	StallPoint* m_point;
};

// While this thread holds a lock that others wait for: it must not be held up then, so its waits are
// not marked (whoever waits for it waits for the lock's end, too).
class StallPause {
public:
	StallPause() noexcept: m_point(std::exchange(t_stall_point, nullptr)) {}
	~StallPause() { t_stall_point = m_point; }
	StallPause(const StallPause&)            = delete;
	StallPause& operator=(const StallPause&) = delete;

private:
	StallPoint* m_point;
};

// Takes a lock another thread holds. `lock` waits for it, `unlock` gives it back.
template <class Lock, class Unlock>
void LockContended(const char* where, Lock&& lock, Unlock&& unlock) {
	for (;;) {
		auto* const point = t_stall_point;
		if (point == nullptr) [[likely]] {
			lock();
			return;
		}
		point->Enter(where);
		lock();
		if (point->Leave()) {
			return;
		}
		// Never held while this thread is held up itself: the other thread may need it.
		unlock();
		point->Resume();
	}
}

} // namespace Common

#endif // KYTY_COMMON_STALLPOINT_H_
