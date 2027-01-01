// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HUDDRAWCOUNTS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HUDDRAWCOUNTS_H_

#include <algorithm>
#include <cstdint>
#include <map>

namespace Libs::Graphics {

// The info display's draw counts by viewport size (see HudStats). The graphics thread's alone, so without a lock: what
// the fork workers draw comes in when their draws stand (ForkDrawCounts, DrawForker::Finish).
class HudDrawCounts {
public:
	struct Window {
		uint64_t size  = 0; // The size counted most often (the smallest of several), 0: none.
		uint64_t draws = 0;
	};

	// `size` 0: only the draws count.
	void Count(uint64_t size, uint64_t draws = 1) {
		m_draws += draws;
		if (size != 0) {
			m_sizes[size] += draws;
		}
	}

	// Everything counted since the last Take.
	[[nodiscard]] Window Take() {
		const auto   top = std::max_element(m_sizes.begin(), m_sizes.end(),
		                                    [](const auto& a, const auto& b) { return a.second < b.second; });
		const Window window {top != m_sizes.end() ? top->first : 0, m_draws};
		m_sizes.clear();
		m_draws = 0;
		return window;
	}

private:
	std::map<uint64_t, uint64_t> m_sizes;
	uint64_t                     m_draws = 0;
};

inline HudDrawCounts g_hud_draws;

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HUDDRAWCOUNTS_H_
