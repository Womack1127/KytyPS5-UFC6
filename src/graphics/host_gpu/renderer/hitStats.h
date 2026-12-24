// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HITSTATS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HITSTATS_H_

#include "common/switches.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>

// KYTY_DEBUG_HITS=1: how often the cloud-46..48 shortcuts are taken, per frame, every 5 s.
// Thread_Gpu only, so plain counters.
namespace Libs::Graphics::HitStats {

enum Id : uint32_t {
	ComputeCalls, ComputeFast, ComputeLocks, ComputeNoSlot, ComputeNoInputs, ComputeStale,
	ComputeInputs, PipelineCalls, PipelineHits, RebindHits, RebindChecked, RebindDiffs,
	WrittenCalls, WrittenReady, WrittenRange, DccEmpty, DccLock, PlanKey, PlanExact, RunCount,
	RunPackets, PlainPackets, ImageNone, ImageSearch, AsyncNoSlot, Count
};
inline constexpr std::array<const char*, Count> Names {
    "compute", "compute-fast", "compute-locks", "no-slot", "no-inputs", "stale",
    "inputs-differ", "pipelines", "pipeline-hits", "rebind-tight", "rebind-checked", "rebind-diffs",
    "written", "written-ready", "written-range", "dcc-empty", "dcc-lock", "plan-key", "plan-exact",
    "reg-runs", "reg-packets", "plain-packets", "image-none", "image-search", "async-no-slot"};
inline std::array<uint64_t, Count> g_counts {};
inline std::array<uint64_t, 256>   g_ops {};

[[nodiscard]] inline bool On() noexcept {
	static const bool on = KYTY_GETENV("KYTY_DEBUG_HITS") != nullptr;
	return on;
}
inline void Add(Id id, uint64_t n = 1) noexcept {
	if (On()) [[unlikely]] {
		g_counts[id] += n;
	}
}
inline void Flip() {
	if (!On()) [[likely]] {
		return;
	}
	static uint64_t frames = 0;
	static auto     start  = std::chrono::steady_clock::now();
	frames++;
	const auto now = std::chrono::steady_clock::now();
	if (now - start < std::chrono::seconds(5)) {
		return;
	}
	const double f = static_cast<double>(frames);
	std::printf("hits (%llu frames, per frame):", static_cast<unsigned long long>(frames));
	for (uint32_t i = 0; i < Count; i++) {
		std::printf(" %s=%.1f", Names[i], static_cast<double>(g_counts[i]) / f);
	}
	std::printf("\nhits packets outside register runs:");
	for (uint32_t op = 0; op < g_ops.size(); op++) {
		if (static_cast<double>(g_ops[op]) >= 50.0 * f) {
			std::printf(" op%02x=%.0f", op, static_cast<double>(g_ops[op]) / f);
		}
	}
	std::printf("\n");
	std::fflush(stdout);
	g_counts = {};
	g_ops    = {};
	frames   = 0;
	start    = now;
}

} // namespace Libs::Graphics::HitStats

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HITSTATS_H_
