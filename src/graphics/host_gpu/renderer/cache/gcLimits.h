// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CACHE_GCLIMITS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CACHE_GCLIMITS_H_

#include <algorithm>
#include <cstdint>

namespace Libs::Graphics {

// When the texture and buffer caches start to throw out what was not used lately, from the memory
// budget of the card (GraphicContext::GetTotalMemoryBudget, which already leaves up to 1 GiB free).
struct GcLimits {
	uint64_t trigger  = 0; // textures not used for a while go
	uint64_t pressure = 0; // sooner, and also ones that must be read back first (waits for the GPU)
	uint64_t critical = 0; // whatever can go
};

// The former limits. Their trigger is 0 on cards up to 8 GB and about 1 GiB on 12 GB, and their
// pressure limit 2.5 GiB on 8 GB, so such cards never stop collecting, with gigabytes unused.
constexpr GcLimits OldGcLimits(uint64_t memory_budget) noexcept {
	constexpr int64_t GiB       = 1024ll * 1024 * 1024;
	const auto        budget    = static_cast<int64_t>(std::min<uint64_t>(memory_budget, INT64_MAX));
	const auto        threshold = std::min<int64_t>(budget, 8 * GiB);
	return {
	    static_cast<uint64_t>(std::max<int64_t>((budget - threshold) / 2, 0)),
	    static_cast<uint64_t>(
	        std::max<int64_t>(std::min(budget - 6 * threshold / 10, budget - GiB), GiB + GiB / 2)),
	    static_cast<uint64_t>(
	        std::max<int64_t>(std::min(budget - 2 * threshold / 10, budget - GiB / 2), 3 * GiB))};
}

// Limits near the end of the budget: critical 512 MiB before it, pressure at 85 % and trigger at 70 %
// of that. Small budgets (4 and 6 GB cards) keep the former ones: there the game does not fit anyway.
// A limit is never lower than the former one.
constexpr GcLimits CacheGcLimits(uint64_t memory_budget) noexcept {
	constexpr uint64_t GiB    = 1024ull * 1024 * 1024;
	const auto         former = OldGcLimits(memory_budget);
	if (memory_budget < 5 * GiB) {
		return former;
	}
	const uint64_t critical = std::max(memory_budget - GiB / 2, former.critical);
	return {std::max(critical / 20 * 14, former.trigger), std::max(critical / 20 * 17, former.pressure),
	        critical};
}

// KYTY_GC_LIMITS=0: the former limits and ages (A/B runs).
[[nodiscard]] bool NewGcLimitsEnabled() noexcept;

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CACHE_GCLIMITS_H_
