// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef KYTY_COMMON_LATENCYMETER_H_
#define KYTY_COMMON_LATENCYMETER_H_

#include "common/switches.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

// An estimate of the time from the game's read of the controller to that frame's picture being handed to Windows, for
// testers: every 5 seconds a "latency:" line in the log, and a "latency-order:" line with what the game waited for.
// KYTY_LATENCY=0 turns it off. KYTY_LATENCY_OVERLAY=1 also shows it in the performance overlay.
//
// Points in time of one frame, in order:
//   read   the last controller read (scePadRead, scePadReadState) before `start`. If the thread that submits read again
//          after that and before the frame's first commands: that read, and `start` is the same moment.
//   start  the game went on after its last frame: its suspend point returned, or the wait for the frames-ahead limit,
//          Anti-Lag or Reflex ended. Without one of these: the moment it handed the last frame over.
//   handed the game submitted the commands that end in the frame's flip.
//   began  the graphics thread started on the frame's first commands.
//   done   the graphics card finished the frame (seen by the scheduler's callback thread).
//   shown  the present call returned.
//
// `start` is an assumption: the engine sees what the game waits for, not when its logic runs. The number can be about one
// frame off, in both directions, and a frame is not equally long with every setting. The key below says what the
// "latency-order:" line can and cannot tell about it.
// Not in it: the controller itself, USB or Bluetooth, SDL's own reading, the screen copy on the card after the present
// call, pictures that wait in Windows' queue (Fifo), the real picture's wait behind a generated one, the screen.
//
// The parts add up to the whole: read = start - read, game = handed - start, wait = began - handed (0 when the
// graphics thread began before the game was finished), card = done - the later of began and handed (graphics thread
// and card together, with the wait of a frame rate cap, which the graphics thread sits out), show = shown - done.
//
// KEY to the two lines (the only place where it is written down). ms: middle / 95 of 100 / worst.
//   latency: n 285, out 3, fg 240, draws 4012, all 62/81/140, pad 3.9/7.6/8.0, game .., wait .., card .., show .., ahead 1/1/2
//     n: frames with a number. out: frames left out (no or an old controller read, a second and more, never shown).
//     fg: generated pictures shown; only there with frame generation. draws: per frame; a fight has about 4000.
//     pad is `read`. ahead: earlier frames not finished at the hand-over. "~" at the end: something did not fit.
//   latency-order: n 288, sp 288/0/0/0 t288, irq 0/0/0/288 t0 early 288, vo 0/0/0/288 t0, pad 0/285/0/0/3 t0, reads 610, irqs 288
//     Frames, by where the game's work lies: behind the wait / before it / not clear / no such wait. sp: suspend point.
//     irq: the graphics interrupt, taken from an event queue. vo: a flip or vblank event, taken from an event queue.
//     t: on the thread that submits. early: submitted before the graphics thread came to the last frame's flip.
//     pad: the last read before the first commands came after both sp and the interrupt / after sp only / after the interrupt
//     only / before both / too old or none. reads, irqs: controller reads and interrupts in the 5 seconds.
//   What a pattern allows to say:
//     sp mostly 2nd: the suspend point stands before the flip. With pad t 0 the number is about a frame too low.
//     sp and irq mostly 1st, irq t about n, early 0: the submitting thread works after the interrupt. With pad t 0 the number is
//       up to a frame too high.
//     pad t about n: the submitting thread reads itself, and the number starts at its last read before the first commands. It is
//       right if the frame is made from that read.
//     sp mostly 1st, irq mostly 4th: nothing seen that speaks against the number. That does not make it right.
//     early above 0: the submitting thread did not wait for the END of the last frame's commands. No more than that.
//   What stays open, because it looks the same as a right number:
//     the logic runs a frame ahead of the drawing (a frame too low), or before the suspend point (up to a frame too low);
//     the game waits for the interrupt outside an event queue, in memory or through another thread: irq 4th although irqs is
//       about n (up to a frame too high), also with early above 0 when the interrupt stands early in the frame's commands;
//     with pad t 0, which read the logic took.
//   Only the last wait of each kind in a frame counts; waiting in short slices looks like work.
//   Mailbox and Immediate give the same number: they differ behind the present call.
//
// Threads: every value is written by one thread and travels to the next one inside data that is handed over anyway
// (GuestGpu::Submission, FlipQueue::Request). Only what the game's threads note and the overlay's values are atomics.
// No locks, no allocations.
namespace Common::Latency {

[[nodiscard]] inline uint64_t NowNs() noexcept {
	return static_cast<uint64_t>(
	    std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

[[nodiscard]] inline bool Enabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_LATENCY");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

[[nodiscard]] inline bool OverlayWanted() noexcept {
	static const bool wanted = [] {
		const char* text = KYTY_GETENV("KYTY_LATENCY_OVERLAY");
		return Enabled() && text != nullptr && std::strcmp(text, "1") == 0;
	}();
	return wanted;
}

// A small number for each thread that notes something, never 0. Only compared.
[[nodiscard]] inline uint32_t ThreadTag() noexcept {
	static std::atomic<uint32_t> next {0};
	thread_local const uint32_t  tag = next.fetch_add(1, std::memory_order_relaxed) % 255u + 1u;
	return tag;
}

// What the game waits for between two frames: its suspend point, the graphics interrupt (it took the event from its
// queue), a video-out event (flip or vblank, taken from its queue).
enum WaitKind : size_t { Suspend, Interrupt, Video, WaitCount };

// One wait in one word, so that any thread may write it and none ever reads half of it: when it ended (36 bits), how long
// it took, up to a second (20 bits), both in 1024 ns, and the thread (8 bits). 0 = none.
struct Wait {
	uint64_t from_ns = 0;
	uint64_t to_ns   = 0;
	uint32_t thread  = 0;

	[[nodiscard]] static uint64_t Pack(uint64_t from_ns, uint64_t to_ns, uint32_t thread) noexcept {
		const uint64_t to   = (to_ns + 1023u) >> 10u; // Rounded up: a wait just behind a submit is not before it.
		const uint64_t took = std::min<uint64_t>(to - std::min(from_ns >> 10u, to), 0xfffffu);
		return (to & 0xfffffffffu) << 28u | took << 8u | thread;
	}
	// `now_ns`: a moment after the wait, at most 19 hours.
	[[nodiscard]] static Wait Unpack(uint64_t word, uint64_t now_ns) noexcept {
		if (word == 0) {
			return {};
		}
		const uint64_t now = (now_ns >> 10u) + 1u;
		const uint64_t to  = now - ((now - (word >> 28u)) & 0xfffffffffu);
		return {(to - std::min<uint64_t>(word >> 8u & 0xfffffu, to)) << 10u, std::min(to << 10u, now_ns), static_cast<uint32_t>(word & 0xffu)};
	}
};

// What a submission of the game carries: when it was made, by which thread, the last controller read then, the same for
// the last time the game went on after a wait for the frames-ahead limit, the last waits and the last interrupt.
struct Stamp {
	uint64_t                        at_ns           = 0;
	uint64_t                        read_ns         = 0;
	uint64_t                        resumed_ns      = 0;
	uint64_t                        resumed_read_ns = 0;
	uint64_t                        interrupt_ns    = 0;
	std::array<uint64_t, WaitCount> waits {};
	uint32_t                        thread      = 0;
	uint32_t                        read_thread = 0;
};

// The game's side. Any thread of the game, and for interrupts the thread that raises them.
class GameSide {
public:
	void NoteRead(uint64_t now_ns, uint32_t thread = ThreadTag()) noexcept {
		m_reads.fetch_add(1, std::memory_order_relaxed);
		m_read_thread.store(thread, std::memory_order_relaxed);
		m_read_ns.store(now_ns, std::memory_order_release);
	}
	[[nodiscard]] uint64_t LastRead() const noexcept { return m_read_ns.load(std::memory_order_acquire); }

	void NoteWait(WaitKind kind, uint64_t from_ns, uint64_t to_ns, uint32_t thread = ThreadTag()) noexcept {
		m_waits[kind].store(Wait::Pack(from_ns, to_ns, thread), std::memory_order_relaxed);
	}
	// The graphics queue's end-of-pipe interrupt goes out to the game.
	void NoteInterrupt(uint64_t now_ns) noexcept {
		m_interrupts.fetch_add(1, std::memory_order_relaxed);
		m_interrupt_ns.store(now_ns, std::memory_order_relaxed);
	}
	[[nodiscard]] uint32_t Reads() const noexcept { return m_reads.load(std::memory_order_relaxed); }
	[[nodiscard]] uint32_t Interrupts() const noexcept { return m_interrupts.load(std::memory_order_relaxed); }

	// The game goes on after a wait at the end of a frame. The read first, then the clock: a read is never newer than
	// the moment it belongs to.
	template <class Clock = uint64_t (*)()>
	void NoteResumed(Clock now = NowNs) noexcept {
		const uint64_t read = LastRead();
		m_resumed_read_ns.store(read, std::memory_order_relaxed);
		m_resumed_ns.store(now(), std::memory_order_release);
	}

	template <class Clock = uint64_t (*)()>
	[[nodiscard]] Stamp Take(Clock now = NowNs, uint32_t thread = ThreadTag()) const noexcept {
		Stamp stamp;
		stamp.resumed_ns      = m_resumed_ns.load(std::memory_order_acquire);
		stamp.resumed_read_ns = m_resumed_read_ns.load(std::memory_order_relaxed);
		stamp.interrupt_ns    = m_interrupt_ns.load(std::memory_order_relaxed);
		for (size_t i = 0; i < WaitCount; i++) {
			stamp.waits[i] = m_waits[i].load(std::memory_order_relaxed);
		}
		stamp.read_ns     = LastRead();
		stamp.read_thread = m_read_thread.load(std::memory_order_relaxed);
		stamp.thread      = thread;
		stamp.at_ns       = now();
		return stamp;
	}

private:
	alignas(64) std::atomic<uint64_t> m_read_ns {0};
	std::atomic<uint32_t>             m_read_thread {0};
	std::atomic<uint32_t>             m_reads {0};
	alignas(64) std::atomic<uint64_t> m_resumed_ns {0};
	std::atomic<uint64_t>             m_resumed_read_ns {0};
	std::array<std::atomic<uint64_t>, WaitCount> m_waits {};
	std::atomic<uint64_t>             m_interrupt_ns {0};
	std::atomic<uint32_t>             m_interrupts {0};
};

// Where in the frame, from one flip's submit to the next, the game waited: with its work mostly behind the wait (Start),
// mostly before it (End), neither clearly (Unclear: also two suspend points, or under half a millisecond of work), or not
// at all (None). The time in one of the other waits is no work.
enum class Place : uint8_t { Start, End, Unclear, None, Count };
// The last controller read before the frame's first commands, against the suspend point's return and the last frame's
// interrupt going out.
enum class ReadPlace : uint8_t { AfterBoth, AfterSuspend, AfterInterrupt, Before, Old, Count };

struct Order {
	bool                         known = false;
	std::array<Place, WaitCount> waits {};
	ReadPlace                    read = ReadPlace::Old;
	std::array<bool, WaitCount>  same {}; // The wait was on the thread that submits the flip.
	bool                         read_same = false;
	// The flip was submitted before the graphics thread came to the last frame's flip.
	bool                         early = false;
};

// A controller read older than this at `start` makes up no lag: the game has stopped reading (a scene without control,
// loading). Two frames, so that a game that reads once a frame has a number on a slow PC too, but at least 50 ms (the game
// reads every 8 ms, or 2) and at most 250.
constexpr uint64_t ReadLimitNs    = 50'000'000;
constexpr uint64_t ReadLimitMaxNs = 250'000'000;

// One frame's points in time, 0 = not known. The flip request carries it to the present thread.
struct FrameTimes {
	uint64_t read_ns   = 0;
	uint64_t start_ns  = 0;
	uint64_t handed_ns = 0;
	uint64_t began_ns  = 0;
	uint64_t done_ns   = 0;
	Order    order;
	uint64_t read_limit_ns = ReadLimitNs;
};

// The graphics thread's side: cuts its queue into frames, from the first commands after one flip to the next flip.
// Only that thread.
class FrameCutter {
public:
	// The thread starts on commands of the game. Reads the clock once per frame.
	template <class Clock = uint64_t (*)()>
	void Commands(const Stamp& stamp, Clock now = NowNs) noexcept {
		m_current = stamp;
		if (m_began_ns != 0) {
			return;
		}
		m_first = stamp;
		if (m_start_ns == 0 && m_handed_ns != 0 && stamp.resumed_ns > m_handed_ns) {
			m_start_ns = stamp.resumed_ns;
			m_read_ns  = stamp.resumed_read_ns;
		}
		// The submitting thread read after the start: its frame is made from that read, not from the one before the start.
		if (m_handed_ns != 0 && stamp.read_thread == stamp.thread && stamp.read_ns > std::max(m_start_ns, m_handed_ns)) {
			m_start_ns = stamp.read_ns;
			m_read_ns  = stamp.read_ns;
		}
		m_began_ns = now();
	}

	// The game's suspend point, stamped when it returned. Only the first one between a flip and the next commands
	// starts a frame; a later one is inside it.
	void SuspendPoint(const Stamp& stamp) noexcept {
		m_suspends++;
		if (m_began_ns == 0 && m_start_ns == 0 && m_handed_ns != 0) {
			m_start_ns = stamp.at_ns;
			m_read_ns  = stamp.read_ns;
		}
	}

	// The thread came to the frame's flip (before a frame rate cap holds it there).
	template <class Clock = uint64_t (*)()>
	void ReachedFlip(Clock now = NowNs) noexcept {
		m_reached_ns = now();
	}

	// The frame's flip. Empty when no commands came since the last one.
	[[nodiscard]] FrameTimes Flip() noexcept {
		FrameTimes frame;
		if (m_began_ns == 0) {
			return frame;
		}
		if (m_handed_ns != 0) {
			frame.start_ns = m_start_ns != 0 ? m_start_ns : m_handed_ns;
			frame.read_ns  = m_start_ns != 0 ? m_read_ns : m_handed_read_ns;
			const uint64_t length = m_current.at_ns - std::min(m_handed_ns, m_current.at_ns);
			frame.read_limit_ns   = std::clamp(2 * std::max(length, m_length_ns), ReadLimitNs, ReadLimitMaxNs);
			m_length_ns           = length;
			frame.order           = MakeOrder(frame);
		}
		frame.handed_ns  = m_current.at_ns;
		frame.began_ns   = m_began_ns;
		m_handed_ns      = m_current.at_ns;
		m_handed_read_ns = m_current.read_ns;
		m_start_ns       = 0;
		m_read_ns        = 0;
		m_began_ns       = 0;
		m_suspends       = 0;
		m_last_reached_ns = m_reached_ns;
		m_reached_ns      = 0;
		return frame;
	}

private:
	[[nodiscard]] Order MakeOrder(const FrameTimes& frame) const noexcept {
		Order          order;
		const uint64_t to   = m_current.at_ns;
		const uint64_t from = std::max(m_handed_ns, m_current.resumed_ns < to ? m_current.resumed_ns : 0);
		order.known         = true;
		order.early         = to < m_last_reached_ns;
		std::array<Wait, WaitCount> waits;
		for (size_t i = 0; i < WaitCount; i++) {
			waits[i]         = Wait::Unpack(m_current.waits[i], to);
			waits[i].from_ns = std::max(waits[i].from_ns, from);
		}
		// Time between two moments without the other waits (two of them can overlap, on different threads).
		const auto work = [&](uint64_t a, uint64_t b, size_t without) -> uint64_t {
			if (b <= a) {
				return 0;
			}
			uint64_t       taken = 0, begin[2] {}, end[2] {};
			for (size_t i = 0, n = 0; i < WaitCount; i++) {
				if (i != without) {
					begin[n] = std::clamp(waits[i].from_ns, a, b);
					end[n]   = std::clamp(waits[i].to_ns, begin[n], b);
					taken += end[n] - begin[n];
					n++;
				}
			}
			const uint64_t both = std::max(begin[0], begin[1]), until = std::min(end[0], end[1]);
			return b - a - taken + (until > both ? until - both : 0);
		};
		for (size_t i = 0; i < WaitCount; i++) {
			const auto& wait = waits[i];
			if (wait.to_ns < from || wait.to_ns == 0) {
				order.waits[i] = Place::None;
				continue;
			}
			const uint64_t before = work(from, wait.from_ns, i);
			const uint64_t behind = work(wait.to_ns, to, i);
			order.same[i]         = wait.thread == m_current.thread;
			order.waits[i]        = (i == Suspend && m_suspends > 1) || std::max(before, behind) < 500'000 ? Place::Unclear
			                        : before * 2 <= behind                                                ? Place::Start
			                        : behind * 2 <= before                                                ? Place::End
			                                                                                              : Place::Unclear;
		}
		if (frame.read_ns != 0 && frame.start_ns - std::min(frame.read_ns, frame.start_ns) <= frame.read_limit_ns) {
			const auto suspend         = Wait::Unpack(m_first.waits[Suspend], m_first.at_ns);
			const bool after_suspend   = suspend.to_ns > m_handed_ns && m_first.read_ns >= suspend.to_ns;
			const bool after_interrupt = m_first.at_ns >= m_last_reached_ns && m_first.interrupt_ns != 0 &&
			                             m_first.read_ns >= m_first.interrupt_ns;
			order.read = after_suspend ? (after_interrupt ? ReadPlace::AfterBoth : ReadPlace::AfterSuspend)
			                           : (after_interrupt ? ReadPlace::AfterInterrupt : ReadPlace::Before);
			order.read_same = m_first.read_thread == m_current.thread;
		}
		return order;
	}

	Stamp    m_current;
	Stamp    m_first; // The frame's first commands.
	uint32_t m_suspends       = 0; // Since the last flip.
	uint64_t m_began_ns       = 0;
	uint64_t m_start_ns       = 0;
	uint64_t m_read_ns        = 0;
	uint64_t m_handed_ns      = 0; // The last frame's, 0 before the first.
	uint64_t m_handed_read_ns = 0;
	uint64_t m_length_ns      = 0; // The last frame, from flip to flip.
	uint64_t m_reached_ns      = 0;
	uint64_t m_last_reached_ns = 0; // The last frame's.
};

// When a picture was handed to Windows. One picture can be presented twice (a swapchain made anew takes it again):
// the first time counts.
class FirstShown {
public:
	void Reset() noexcept { m_ns = 0; }
	template <class Clock = uint64_t (*)()>
	void Presented(bool accepted, Clock now = NowNs) noexcept {
		if (accepted && m_ns == 0) {
			m_ns = now();
		}
	}
	[[nodiscard]] uint64_t Ns() const noexcept { return m_ns; }

private:
	uint64_t m_ns = 0;
};

enum Part : size_t { All, Read, Game, Wait, Card, Show, PartCount };

using Parts = std::array<uint32_t, PartCount>; // Microseconds.

// False: the frame has no number (never shown, a point is missing or out of order, an old read, or a second and more,
// which is a loading screen or a pause and not a controller lag).
[[nodiscard]] inline bool Split(const FrameTimes& frame, uint64_t shown_ns, Parts& parts) noexcept {
	constexpr uint64_t TooLongNs = 1'000'000'000;
	const uint64_t     card_from = std::max(frame.began_ns, frame.handed_ns);
	if (frame.read_ns == 0 || frame.start_ns < frame.read_ns ||
	    frame.start_ns - frame.read_ns > frame.read_limit_ns || frame.handed_ns < frame.start_ns || frame.began_ns == 0 ||
	    frame.done_ns < card_from || shown_ns < frame.done_ns || shown_ns - frame.read_ns >= TooLongNs) {
		return false;
	}
	const auto us = [](uint64_t from, uint64_t to) { return static_cast<uint32_t>((to - from) / 1000u); };
	parts[All]    = us(frame.read_ns, shown_ns);
	parts[Read]   = us(frame.read_ns, frame.start_ns);
	parts[Game]   = us(frame.start_ns, frame.handed_ns);
	parts[Wait]   = us(frame.handed_ns, card_from);
	parts[Card]   = us(card_from, frame.done_ns);
	parts[Show]   = us(frame.done_ns, shown_ns);
	return true;
}

// The newest `Capacity` values of a window. Middle and 95 of 100: the value at (n - 1) * percent / 100 in order of size.
template <size_t Capacity>
class Samples {
public:
	void Clear() noexcept {
		m_count = 0;
		m_worst = 0;
	}
	void Add(uint32_t value) noexcept {
		m_values[m_count % Capacity] = value;
		m_count++;
		m_worst = std::max(m_worst, value);
	}
	[[nodiscard]] uint32_t Count() const noexcept { return m_count; }
	[[nodiscard]] uint32_t Worst() const noexcept { return m_worst; }
	// Reorders the values: call it once the window is over.
	[[nodiscard]] uint32_t Percentile(uint32_t percent) noexcept {
		const size_t kept = std::min<size_t>(m_count, Capacity);
		if (kept == 0) {
			return 0;
		}
		const auto at = m_values.begin() + static_cast<std::ptrdiff_t>((kept - 1) * percent / 100);
		std::nth_element(m_values.begin(), at, m_values.begin() + static_cast<std::ptrdiff_t>(kept));
		return *at;
	}

private:
	std::array<uint32_t, Capacity> m_values {};
	uint32_t                       m_count = 0; // Since Clear, also the overwritten ones.
	uint32_t                       m_worst = 0;
};

// Middle value, 95 of 100, worst.
struct Three {
	uint32_t middle = 0;
	uint32_t p95    = 0;
	uint32_t worst  = 0;
};

// How many of the window's frames had which order. All of them, also those without a number.
struct OrderCounts {
	uint32_t                                                                      frames = 0;
	std::array<std::array<uint32_t, static_cast<size_t>(Place::Count)>, WaitCount> waits {};
	std::array<uint32_t, WaitCount>                                               same {};
	std::array<uint32_t, static_cast<size_t>(ReadPlace::Count)>                   read {};
	uint32_t                                                                      read_same  = 0;
	uint32_t                                                                      early      = 0;
	uint32_t                                                                      reads      = 0; // Controller reads in the window.
	uint32_t                                                                      interrupts = 0; // Interrupts in the window.

	void Add(const Order& order) noexcept {
		if (!order.known) {
			return;
		}
		frames++;
		for (size_t i = 0; i < WaitCount; i++) {
			waits[i][static_cast<size_t>(order.waits[i])]++;
			same[i] += order.same[i] ? 1 : 0;
		}
		read[static_cast<size_t>(order.read)]++;
		read_same += order.read_same ? 1 : 0;
		early += order.early ? 1 : 0;
	}
};

struct Summary {
	std::array<Three, PartCount> parts {}; // Microseconds.
	Three                        ahead;    // Earlier frames that were not finished when the game handed this one over.
	uint32_t                     frames = 0;
	uint32_t                     out    = 0; // Frames without a number (Split).
	uint32_t                     generated = 0; // Pictures of frame generation that were shown.
	uint32_t                     draws     = 0; // Per frame of the game.
	OrderCounts                  order;
};

// What else went on, each counted since the start of the game.
struct Totals {
	uint32_t reads      = 0;
	uint32_t interrupts = 0;
	uint32_t generated  = 0; // Generated pictures shown (HudStats::fg_generated, once a second).
	uint64_t draws      = 0; // DebugCounters::Counter::Draws.
};

constexpr size_t LineMax = 150;

// Puts texts into one line. What does not fit is left out whole, and the line then ends in "~".
class LineText {
public:
	explicit LineText(char (&line)[LineMax + 1]) noexcept: m_line(line) { m_line[0] = '\0'; }
	void Add(const char* text) noexcept {
		const size_t more = std::strlen(text);
		if (m_length + more < LineMax) {
			std::memcpy(m_line + m_length, text, more + 1);
			m_length += more;
		} else {
			m_cut = true;
		}
	}
	template <class... Args>
	void Add(const char* format, Args... args) noexcept {
		char text[96];
		std::snprintf(text, sizeof(text), format, args...);
		Add(static_cast<const char*>(text));
	}
	size_t End() noexcept {
		if (m_cut) {
			m_line[m_length++] = '~';
			m_line[m_length]   = '\0';
		}
		return m_length;
	}

private:
	char*  m_line;
	size_t m_length = 0;
	bool   m_cut    = false;
};

// The "latency:" line, see KEY. What must not be lost comes first.
inline size_t WriteLine(char (&line)[LineMax + 1], const Summary& summary) noexcept {
	static constexpr const char* NAMES[PartCount] = {"all", "pad", "game", "wait", "card", "show"};
	LineText                     text(line);
	const auto ms = [](char (&out)[16], uint32_t us) {
		std::snprintf(out, sizeof(out), us < 9'950u ? "%.1f" : "%.0f", static_cast<double>(us) / 1000.0);
	};
	text.Add("latency: n %u, out %u", summary.frames, summary.out);
	if (summary.generated != 0) {
		text.Add(", fg %u", summary.generated);
	}
	text.Add(", draws %u", summary.draws);
	for (size_t i = 0; i < PartCount; i++) {
		char middle[16], p95[16], worst[16];
		ms(middle, summary.parts[i].middle);
		ms(p95, summary.parts[i].p95);
		ms(worst, summary.parts[i].worst);
		text.Add(", %s %s/%s/%s", NAMES[i], middle, p95, worst);
	}
	text.Add(", ahead %u/%u/%u", summary.ahead.middle, summary.ahead.p95, summary.ahead.worst);
	return text.End();
}

// The "latency-order:" line, see KEY.
inline size_t WriteOrderLine(char (&line)[LineMax + 1], const OrderCounts& order) noexcept {
	LineText text(line);
	text.Add("latency-order: n %u", order.frames);
	const auto& sp = order.waits[Suspend];
	const auto& iq = order.waits[Interrupt];
	const auto& vo = order.waits[Video];
	text.Add(", sp %u/%u/%u/%u t%u", sp[0], sp[1], sp[2], sp[3], order.same[Suspend]);
	text.Add(", irq %u/%u/%u/%u t%u early %u", iq[0], iq[1], iq[2], iq[3], order.same[Interrupt], order.early);
	text.Add(", vo %u/%u/%u/%u t%u", vo[0], vo[1], vo[2], vo[3], order.same[Video]);
	text.Add(", pad %u/%u/%u/%u/%u t%u", order.read[0], order.read[1], order.read[2], order.read[3], order.read[4], order.read_same);
	text.Add(", reads %u", order.reads);
	text.Add(", irqs %u", order.interrupts);
	return text.End();
}

// The present thread's side, and only that thread, but for LastSecond.
class Statistics {
public:
	static constexpr uint64_t WindowNs = 5'000'000'000;
	static constexpr uint64_t SecondNs = 1'000'000'000;
	static constexpr size_t   Kept     = 1024; // 5 s at 200 frames a second.
	static constexpr size_t   KeptSec  = 256;

	// A frame of the game was presented (shown_ns 0: it was not, the present failed). `now_ns` closes the windows.
	// True: 5 seconds with at least one frame are over; `summary` has them, without this frame. `overlay`: also keep the
	// last second's values.
	[[nodiscard]] bool Add(const FrameTimes& frame, uint64_t shown_ns, uint64_t now_ns, Summary& summary, const Totals& totals = {},
	                       bool overlay = false) noexcept {
		if (overlay && (m_second_from == 0 || now_ns - m_second_from >= SecondNs)) {
			CloseSecond(now_ns);
		}
		bool line = false;
		if (m_window_from == 0 || now_ns - m_window_from >= WindowNs) {
			line = CloseWindow(now_ns, summary, totals);
		}
		m_order.Add(frame.order);
		m_all++;
		Parts parts {};
		if (Split(frame, shown_ns, parts)) {
			for (size_t i = 0; i < PartCount; i++) {
				m_parts[i].Add(parts[i]);
			}
			if (overlay) {
				m_second.Add(parts[All]);
			}
			m_ahead.Add(static_cast<uint32_t>(std::count_if(
			    m_done_ns.begin(), m_done_ns.end(), [&](uint64_t done) { return done > frame.handed_ns; })));
		} else {
			m_out++;
		}
		m_done_ns[m_done_next] = frame.done_ns;
		m_done_next            = (m_done_next + 1) % m_done_ns.size();
		return line;
	}

	// The last full second with frames in it: middle and worst in microseconds. False: there was none in the last two.
	// Any thread.
	[[nodiscard]] bool LastSecond(uint64_t now_ns, uint32_t& middle, uint32_t& worst) const noexcept {
		const uint64_t at    = m_published_ns.load(std::memory_order_acquire);
		const uint64_t value = m_published.load(std::memory_order_relaxed);
		middle               = static_cast<uint32_t>(value >> 32u);
		worst                = static_cast<uint32_t>(value);
		return at != 0 && (now_ns < at || now_ns - at < 2 * SecondNs);
	}

private:
	void CloseSecond(uint64_t now_ns) noexcept {
		if (m_second.Count() != 0) {
			const uint64_t middle = m_second.Percentile(50);
			m_published.store(middle << 32u | m_second.Worst(), std::memory_order_relaxed);
			m_published_ns.store(now_ns, std::memory_order_release);
		}
		m_second.Clear();
		m_second_from = now_ns;
	}

	bool CloseWindow(uint64_t now_ns, Summary& summary, const Totals& totals) noexcept {
		const bool any = m_ahead.Count() != 0 || m_order.frames != 0;
		if (any) {
			const auto three = [](auto& samples) {
				return Three {samples.Percentile(50), samples.Percentile(95), samples.Worst()};
			};
			for (size_t i = 0; i < PartCount; i++) {
				summary.parts[i] = three(m_parts[i]);
			}
			summary.ahead  = three(m_ahead);
			summary.frames = m_ahead.Count();
			summary.out    = m_out;
			summary.generated        = totals.generated - m_totals.generated;
			summary.draws            = static_cast<uint32_t>((totals.draws - m_totals.draws) / std::max(m_all, 1u));
			summary.order            = m_order;
			summary.order.reads      = totals.reads - m_totals.reads;
			summary.order.interrupts = totals.interrupts - m_totals.interrupts;
		}
		m_order  = {};
		m_totals = totals;
		for (auto& part: m_parts) {
			part.Clear();
		}
		m_ahead.Clear();
		m_out         = 0;
		m_all         = 0;
		m_window_from = now_ns;
		return any;
	}

	std::array<Samples<Kept>, PartCount> m_parts {};
	Samples<Kept>                        m_ahead;
	Samples<KeptSec>                     m_second;
	OrderCounts                          m_order;
	Totals                               m_totals; // At the window's start.
	std::array<uint64_t, 8>              m_done_ns {}; // The last frames' `done`.
	size_t                               m_done_next   = 0;
	uint32_t                             m_out         = 0;
	uint32_t                             m_all         = 0;
	uint64_t                             m_window_from = 0;
	uint64_t                             m_second_from = 0;
	alignas(64) std::atomic<uint64_t> m_published {0}; // Middle << 32 | worst.
	std::atomic<uint64_t> m_published_ns {0};
};

// The engine's own. Who may touch which: see the classes.
inline GameSide    g_game;
inline FrameCutter g_cutter;
inline Statistics  g_statistics;

} // namespace Common::Latency

#endif // KYTY_COMMON_LATENCYMETER_H_
