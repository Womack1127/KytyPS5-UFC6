// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CHAINORDER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CHAINORDER_H_

#include "common/switches.h"

#include <cstdint>
#include <cstdio>

namespace Libs::Graphics {

// On by default; KYTY_CHAIN_FLUSH_ORDER=0 brings the old barriers back. A flush, wait or end-of-pipe event of the
// game that comes while no compute chain is pending records nothing, and a dispatch that writes nothing then opens a
// chain without a barrier. A later dispatch of that chain that writes left its barrier out as well ("the chain is
// already open"), so its writes were not ordered after the reads of the draws before the flush. That dispatch now
// records the write-hazard barrier (CommandBuffer::GameOrderOwed says when).
[[nodiscard]] inline bool ChainFlushOrderOn() {
	static const bool on = [] {
		const char* text  = KYTY_GETENV("KYTY_CHAIN_FLUSH_ORDER");
		const bool  value = text == nullptr || text[0] != '0';
		if (!value) {
			std::printf("chain-flush-order: off, barriers as before (KYTY_CHAIN_FLUSH_ORDER=0)\n");
			std::fflush(stdout);
		}
		return value;
	}();
	return on;
}

// KYTY_THREADCOUNT_FENCE=1 (off by default): the barrier before a merged thread-count pass also counts as the one a
// chain has to begin with before the game's compute flushes inside it may be left out (CommandBuffer::DeferGuestFlush).
// It is the write-hazard barrier with the same or a wider first half, for all memory (DispatchThreadGroups::Record).
[[nodiscard]] inline bool ThreadCountFenceOn() {
	static const bool on = [] {
		const char* text = KYTY_GETENV("KYTY_THREADCOUNT_FENCE");
		return text != nullptr && text[0] == '1';
	}();
	return on;
}

// Shown at the end of the "compute chain:" line. Changed and read by the thread that records dispatches only.
struct ChainOrderCounts {
	uint64_t barriers_added     = 0; // Write-hazard barriers KYTY_CHAIN_FLUSH_ORDER added inside a chain.
	uint64_t thread_count_fence = 0; // Chains KYTY_THREADCOUNT_FENCE marked as begun with a barrier.
};
inline ChainOrderCounts g_chain_order_counts;

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CHAINORDER_H_
