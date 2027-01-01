// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HOTPATHLOCKS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HOTPATHLOCKS_H_

#include "common/switches.h"

#include <cstdint>
#include <cstdio>

namespace Libs::Graphics {

[[nodiscard]] constexpr bool LockedHotPathValue(const char* text) noexcept {
	return text != nullptr && text[0] == '1' && text[1] == '\0';
}

// KYTY_LOCKED_HOT_PATH=1 (off by default): the graphics thread takes three locks for every draw, dispatch or
// written buffer again, as before they were left out: for the overlay's draw counts (HudCountDraw), to look at the
// pending operations (PopPendingOperations), and for the DCC question of --drain-stats (ObtainBuffer). To
// compare the two in one build.
[[nodiscard]] inline bool LockedHotPath() {
	static const bool locked = [] {
		const bool on = LockedHotPathValue(KYTY_GETENV("KYTY_LOCKED_HOT_PATH"));
		if (on) {
			std::printf("hot-path-locks: all taken, as before (KYTY_LOCKED_HOT_PATH=1)\n");
			std::fflush(stdout);
		}
		return on;
	}();
	return locked;
}

// A yes or no that holds while `generation` (never 0) stays the same, kept in one word (0: not asked yet).
// The caller reads `generation` before this: a change during the question then only asks again next time.
template <class Ask>
inline bool AnswerFor(uint64_t generation, uint64_t& kept, Ask&& ask) {
	if ((kept >> 1u) != generation) {
		kept = (generation << 1u) | (ask() ? 1u : 0u);
	}
	return (kept & 1u) != 0;
}

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HOTPATHLOCKS_H_
