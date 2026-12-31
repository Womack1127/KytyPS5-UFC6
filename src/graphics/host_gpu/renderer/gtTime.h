// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTTIME_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTTIME_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

// With KYTY_GT_WHERE: how long the game's frames took, in the block of gtWhere.cpp every 30 seconds.
// gt-time: n=1620 fps=54.0 avg=18.5 p50=17.9 p95=24.1 p99=33.2 p99.9=48.0 max=61.4 shown=108 | fights=6 n=9720 fps=...
//   Times in milliseconds, from one new frame of the game on the screen to the next: the same frames as the window title, the overlay and the "hitch:" lines
//   have. Pictures of a frame generation and repeated ones are none.
//   n=      frames.  fps= 1000 / avg.  avg= the mean.  p50= half of the frames were quicker.
//   p99=    99 of 100 frames were quicker: "1% low", as a time. p99.9= the same for 999 of 1,000; only from 1,000 frames on.
//   max=    the longest.   shown= frames a second with those of a frame generation; only where one made some.
//   Behind the bar the same for all blocks of this game so far that look like a fight: fights= so many blocks with FightDraws draws a frame and more (the
//   launcher's rule, TRY_FIGHT_DRAWS in tries.inc). So a log's last line has the game's total, also behind a crash. A block that is half a menu counts whole
//   or not at all.
// The thread that shows the frames counts into fixed places: no clock of its own (the window title's is used), no lock, no memory.
namespace Libs::Graphics::GtTime {

inline constexpr uint64_t FightDraws = 1000;

class Frames {
public:
	// Tenths of a millisecond up to 100 ms, then milliseconds up to a second. Longer ones are in the last place; their length is only in sum and max.
	static constexpr size_t Fine = 1000, Places = Fine + 900 + 1;
	[[nodiscard]] static constexpr size_t PlaceOf(uint64_t ns) noexcept {
		const auto tenths = (ns + 50'000u) / 100'000u;
		return tenths < Fine ? static_cast<size_t>(tenths) : static_cast<size_t>(std::min<uint64_t>(Fine + (std::max<uint64_t>((ns + 500'000u) / 1'000'000u, 100u) - 100u), Places - 1u));
	}
	[[nodiscard]] static constexpr double MsOf(size_t place) noexcept { return place < Fine ? static_cast<double>(place) / 10.0 : static_cast<double>(place - Fine + 100u); }

	// The one thread that shows frames. `now`, `frequency`: its clock, which only goes up.
	void Shown(uint64_t now, uint64_t frequency) noexcept {
		const auto before = m_last;
		m_last            = now;
		if (before == 0 || now <= before || frequency == 0) {
			return;
		}
		const auto ticks = now - before;
		const auto ns    = ticks / frequency * 1'000'000'000u + ticks % frequency * 1'000'000'000u / frequency;
		auto&      n     = m_n[PlaceOf(ns)];
		n.store(n.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
		m_sum.store(m_sum.load(std::memory_order_relaxed) + ns, std::memory_order_relaxed);
		auto max = m_max.load(std::memory_order_relaxed);
		while (ns > max && !m_max.compare_exchange_weak(max, ns, std::memory_order_relaxed)) {
		}
	}

	struct Counts {
		std::array<uint64_t, Places> n {};
		uint64_t                     sum = 0, max = 0; // ns
	};
	// The thread that prints: everything so far; max only since the last call.
	void Read(Counts& to) noexcept {
		for (size_t i = 0; i < Places; i++) {
			to.n[i] = m_n[i].load(std::memory_order_relaxed);
		}
		to.sum = m_sum.load(std::memory_order_relaxed);
		to.max = m_max.exchange(0, std::memory_order_relaxed);
	}

private:
	std::array<std::atomic<uint64_t>, Places> m_n {};
	std::atomic<uint64_t>                     m_sum {0}, m_max {0};
	uint64_t                                  m_last = 0; // Of the thread that shows frames.
};
inline constinit Frames            g_frames;
inline constinit std::atomic<bool> g_on {false}; // KYTY_GT_WHERE.
inline constinit std::atomic<uint64_t> g_generated {0}; // Pictures of a frame generation since the start (HudStats::fg_generated).

[[nodiscard]] inline std::string Numbers(const Frames::Counts& c) {
	uint64_t n = 0;
	for (const auto one: c.n) {
		n += one;
	}
	const auto text = [](double value) {
		char t[32];
		std::snprintf(t, sizeof(t), "%.1f", value);
		return std::string(t);
	};
	const auto ms = [](uint64_t ns) { return static_cast<double>(ns) / 1e6; };
	// The smallest time that `of` of `all` frames did not pass.
	const auto part = [&](uint64_t of, uint64_t all) {
		const auto want = (n * of + all - 1u) / all;
		uint64_t   seen = 0;
		size_t     i    = 0;
		for (; i < Frames::Places; i++) {
			seen += c.n[i];
			if (seen >= want) {
				break;
			}
		}
		return text(i + 1u < Frames::Places ? Frames::MsOf(i) : ms(c.max)); // (In the last place only the longest is known.)
	};
	std::string line = " n=" + std::to_string(n);
	if (n == 0) {
		return line;
	}
	const auto mean = ms(c.sum) / static_cast<double>(n);
	line += " fps=" + text(mean > 0 ? 1000.0 / mean : 0.0) + " avg=" + text(mean) + " p50=" + part(1, 2) + " p95=" + part(95, 100) + " p99=" + part(99, 100);
	return line + (n >= 1000u ? " p99.9=" + part(999, 1000) : "") + " max=" + text(ms(c.max));
}

// The thread that prints.
class Report {
public:
	// For the time since the last call. `generated`: pictures of a frame generation so far.
	[[nodiscard]] std::string Line(Frames& frames, double seconds, bool fight, uint64_t generated) {
		frames.Read(m_now);
		auto     since = m_now;
		uint64_t n     = 0;
		for (size_t i = 0; i < Frames::Places; i++) {
			since.n[i] -= m_last.n[i];
			n += since.n[i];
		}
		since.sum -= m_last.sum;
		const auto made = generated - m_generated;
		m_last          = m_now;
		m_generated     = generated;
		std::string line = "gt-time:" + Numbers(since);
		if (made != 0 && seconds > 0) {
			line += " shown=" + std::to_string(static_cast<uint64_t>(static_cast<double>(n + made) / seconds + 0.5));
		}
		if (fight) { // (Also without a frame: the times of one that is counted just now can be here, and its place in the next block.)
			m_fights += n != 0 ? 1u : 0u;
			for (size_t i = 0; i < Frames::Places; i++) {
				m_all.n[i] += since.n[i];
			}
			m_all.sum += since.sum;
			m_all.max = std::max(m_all.max, since.max);
		}
		return line + " | fights=" + std::to_string(m_fights) + (m_fights != 0 ? Numbers(m_all) : std::string {}) + "\n";
	}
	// What was counted before is not this game's block. (Attach.)
	void Begin(Frames& frames, uint64_t generated) {
		frames.Read(m_last);
		m_generated = generated;
	}

private:
	Frames::Counts m_now, m_last, m_all;
	uint64_t       m_generated = 0, m_fights = 0;
};

} // namespace Libs::Graphics::GtTime

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTTIME_H_
