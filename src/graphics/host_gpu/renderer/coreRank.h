// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CORERANK_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CORERANK_H_

#include <algorithm>
#include <cstdint>
#include <span>
#include <tuple>
#include <vector>

namespace Libs::Graphics {

struct LogicalProcessor {
	uint32_t group      = 0;
	uint32_t core       = 0; // Same for the logical processors of one physical core.
	uint32_t efficiency = 0; // Windows' EfficiencyClass: higher is faster, equal on ordinary CPUs.
	uint32_t id         = 0;
};

struct PhysicalCore {
	uint32_t group      = 0;
	uint32_t core       = 0;
	uint32_t efficiency = 0;
};

// The physical cores, the fast ones first, each kind in the system's order. The number of a reserved
// core (KYTY_GPU_CORE etc.) counts in this order: on a CPU with fast and efficiency cores mixed (Intel
// Core Ultra 200S), core 2 or 3 in the system's order can be an efficiency core.
inline std::vector<PhysicalCore> RankCores(std::span<const LogicalProcessor> processors) {
	std::vector<PhysicalCore> cores;
	for (const auto& processor: processors) {
		if (std::ranges::none_of(cores, [&](const PhysicalCore& core) {
			    return core.group == processor.group && core.core == processor.core;
		    })) {
			cores.push_back({processor.group, processor.core, processor.efficiency});
		}
	}
	std::ranges::sort(cores, {}, [](const PhysicalCore& core) {
		return std::tuple(~core.efficiency, core.group, core.core);
	});
	return cores;
}

// How many of the ranked cores are of the fastest kind.
inline uint32_t FastCoreCount(std::span<const PhysicalCore> ranked) {
	return static_cast<uint32_t>(std::ranges::count_if(ranked, [&](const PhysicalCore& core) {
		return core.efficiency == ranked.front().efficiency;
	}));
}

// Which threads get a core of their own by default. What is left has to run the game.
struct CorePlan {
	bool gpu        = false;
	bool speculator = false;
	bool worker     = false;
};

inline CorePlan PlanReservedCores(uint32_t all, uint32_t fast) {
	CorePlan plan;
	plan.gpu = all == 0 || all >= 6;
	// Each needs a fast core, and at least two fast ones stay for the game (three with the worker).
	plan.speculator = plan.gpu && (all == 0 || fast >= 4);
	plan.worker     = all >= 8 && fast >= 6;
	return plan;
}

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CORERANK_H_
