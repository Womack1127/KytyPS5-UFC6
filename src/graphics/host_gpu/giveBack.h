// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_GIVEBACK_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_GIVEBACK_H_

#include "common/switches.h"

#include <algorithm>
#include <cstdint>

// KYTY_CARD_GIVE_BACK=1 (off by default): a graphics card that is short of room gets back what the engine only keeps for
// later: the tiler's idle working buffers (image/tiler.cpp, up to 1,024 MiB) and the deleted pictures (vma.cpp, up to 24 of
// any size). Without it neither is freed because the card is full, while the texture cache throws out the game's pictures.
// TextureCache::CollectGarbage asks for it, once in a frame at most, before it looks for pictures to throw out.
//
// And when there is no memory for a picture or a working buffer, both lists are emptied at once, without an age and without a
// limit, and the request is tried once more (CardMemory::TryTwice): the alternative is the end of the game.
//
// This file is the rule alone, without Vulkan: tests/CardMemoryTests.cpp runs it as it is. Frames are g_game_frames.
namespace Libs::Graphics::GiveBack {

[[nodiscard]] inline bool Enabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_CARD_GIVE_BACK");
		return text != nullptr && text[0] == '1';
	}();
	return enabled;
}

// How many entries of each list go in one frame, the ones that wait longest first. Freeing one can be a call into the driver
// of some tenths of a millisecond (streamBuffer.cpp: about 0.3 ms for a buffer with memory of its own, made and freed), and a
// frame has dozens of cleanups: so this counts for a frame, not for a cleanup.
inline constexpr uint32_t Most = 2;
// How many frames an entry has to wait unused before it goes. Over the critical limit about a second: what a frame uses
// again and again stays, or it would be made anew all the time. A 6 GB card is over that limit nearly always (gcLimits.h: 3.7 GiB),
// so this is its everyday rule. There the texture cache throws out the game's own pictures after 20 frames. Over the pressure limit about
// five seconds: there is still room, but the texture cache already throws out what was not used for ten frames.
inline constexpr uint64_t AgeCritical = 60;
inline constexpr uint64_t AgePressure = 300;

struct Order {
	uint32_t most = 0; // entries of each list, 0: nothing to do
	uint64_t age  = 0; // frames
};
// `used`, `pressure`, `critical`: the texture cache's numbers (cache/gcLimits.h).
[[nodiscard]] constexpr Order For(uint64_t used, uint64_t pressure, uint64_t critical) noexcept {
	return used >= critical ? Order {Most, AgeCritical} : used >= pressure ? Order {Most, AgePressure} : Order {};
}
[[nodiscard]] constexpr bool Old(uint64_t since, uint64_t frame, uint64_t age) noexcept {
	return frame >= since && frame - since >= age;
}

// The most that one frame of the last 150 to 300 (2.5 to 5 s) needed: every working buffer it took, counted once. So much
// always stays in the pool (idle or handed out), also when it is old: work that comes every second or two would else make its buffers anew
// each time. Not the most of the whole session: the pool only grows when it has to, so that would be all of it.
class RecentNeed {
public:
	static constexpr uint64_t Window = 150;

	// A buffer is taken for the first time in `frame`.
	void Take(uint64_t frame, uint64_t bytes) noexcept {
		Roll(frame);
		if (frame != m_frame) {
			m_frame = frame;
			m_sum   = 0;
		}
		m_sum += bytes;
		m_most = std::max(m_most, m_sum);
	}
	[[nodiscard]] uint64_t Bytes(uint64_t frame) noexcept {
		Roll(frame);
		return std::max(m_most, m_most_before);
	}

private:
	void Roll(uint64_t frame) noexcept {
		// (A thread that read the frame's number a moment earlier changes nothing.)
		if (const auto window = frame / Window; window > m_window) {
			m_most_before = window == m_window + 1 ? m_most : 0;
			m_most        = 0;
			m_window      = window;
		}
	}

	uint64_t m_window      = 0;
	uint64_t m_most        = 0; // in this window ...
	uint64_t m_most_before = 0; // ... and in the one before
	uint64_t m_frame       = 0;
	uint64_t m_sum         = 0; // in m_frame
};

} // namespace Libs::Graphics::GiveBack

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_GIVEBACK_H_
