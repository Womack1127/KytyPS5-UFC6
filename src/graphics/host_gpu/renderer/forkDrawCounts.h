// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FORKDRAWCOUNTS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FORKDRAWCOUNTS_H_

#include "graphics/host_gpu/renderer/frameCensus.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace Libs::Graphics {

// The draws a fork worker did since its job began, for the counts that mean "draws the card got" (the info display, the
// 30-second report). The worker writes them here and nowhere else. The graphics thread has them once the worker is done:
// it adds them to the counts when the draws stand (DrawForker::Finish), and forgets them when it does the draws itself
// (DrawForker::Discard). Works as CommandCapture does: Here before a draw, Rollback when the draw is given up.
class ForkDrawCounts {
public:
	struct Size {
		uint64_t size  = 0; // As HudDrawCounts::Count takes it.
		uint64_t draws = 0;
	};
	struct Mark {
		uint64_t draws      = 0;
		uint64_t instances  = 0;
		size_t   sizes      = 0;
		uint64_t last_draws = 0;
	};

	void Draw(uint64_t instances) noexcept {
		m_draws++;
		m_instances += instances;
	}
	// A draw's viewport, for the info display. Neighbours of one size share an entry.
	void Viewport(uint64_t size) {
		if (m_sizes.empty() || m_sizes.back().size != size) {
			m_sizes.push_back({size, 0});
		}
		m_sizes.back().draws++;
	}

	[[nodiscard]] Mark Here() const noexcept {
		return {m_draws, m_instances, m_sizes.size(), m_sizes.empty() ? 0 : m_sizes.back().draws};
	}
	void Rollback(const Mark& mark) noexcept {
		m_draws     = mark.draws;
		m_instances = mark.instances;
		m_sizes.erase(m_sizes.begin() + static_cast<std::ptrdiff_t>(mark.sizes), m_sizes.end());
		if (!m_sizes.empty()) {
			m_sizes.back().draws = mark.last_draws;
		}
		if (!m_frame.Empty()) [[unlikely]] {
			m_frame.Cut(static_cast<size_t>(mark.draws)); // (One entry for each Draw.)
		}
	}
	void Clear() noexcept { Rollback({}); }

	// While FrameCensus::Taking(): what each of these draws was. Filled behind Draw, once for each.
	[[nodiscard]] FrameCensus::List& Frame() noexcept { return m_frame; }

	[[nodiscard]] uint64_t                 Draws() const noexcept { return m_draws; }
	[[nodiscard]] uint64_t                 Instances() const noexcept { return m_instances; }
	[[nodiscard]] const std::vector<Size>& Sizes() const noexcept { return m_sizes; }

private:
	uint64_t          m_draws     = 0;
	uint64_t          m_instances = 0;
	std::vector<Size> m_sizes; // In the draws' order; keeps its memory.
	FrameCensus::List m_frame; // Empty but in a frame that is taken apart.
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FORKDRAWCOUNTS_H_
