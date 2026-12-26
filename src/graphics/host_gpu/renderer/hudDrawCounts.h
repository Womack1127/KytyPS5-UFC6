// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HUDDRAWCOUNTS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HUDDRAWCOUNTS_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <mutex>

namespace Libs::Graphics {

// The info display's draw counts by viewport size (see HudStats). The graphics thread counts without a
// lock. Each fork worker counts under a lock of its own, which only Take, once a second, wants too.
template <uint32_t Workers, class Mutex = std::mutex>
class HudDrawCounts {
public:
	struct Window {
		uint64_t size  = 0; // The size counted most often (the smallest of several), 0: none.
		uint64_t draws = 0;
	};

	// `lane`: 0 the graphics thread, 1.. a fork worker. `size` 0: only the draw counts.
	void Count(uint32_t lane, uint64_t size) {
		if (lane == 0) [[likely]] {
			m_own.Note(size);
			return;
		}
		auto&            worker = m_workers[lane - 1u];
		std::scoped_lock lock(worker.mutex);
		worker.counts.Note(size);
	}

	// The graphics thread: everything counted since the last Take.
	[[nodiscard]] Window Take() {
		for (auto& worker: m_workers) {
			std::scoped_lock lock(worker.mutex);
			m_own.draws += worker.counts.draws;
			for (const auto& [size, count]: worker.counts.sizes) {
				m_own.sizes[size] += count;
			}
			worker.counts.Clear();
		}
		const auto   top = std::max_element(m_own.sizes.begin(), m_own.sizes.end(),
		                                    [](const auto& a, const auto& b) { return a.second < b.second; });
		const Window window {top != m_own.sizes.end() ? top->first : 0, m_own.draws};
		m_own.Clear();
		return window;
	}

private:
	struct Counts {
		std::map<uint64_t, uint64_t> sizes;
		uint64_t                     draws = 0;

		void Note(uint64_t size) {
			draws++;
			if (size != 0) {
				sizes[size]++;
			}
		}
		void Clear() {
			sizes.clear();
			draws = 0;
		}
	};
	struct alignas(64) Worker {
		Mutex  mutex;
		Counts counts;
	};
	alignas(64) Counts          m_own;
	std::array<Worker, Workers> m_workers;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HUDDRAWCOUNTS_H_
