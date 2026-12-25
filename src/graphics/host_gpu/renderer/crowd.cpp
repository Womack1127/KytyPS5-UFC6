// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/host_gpu/renderer/crowd.h"

#include "common/switches.h"

#include <atomic>
#include <cinttypes>
#include <cstdio>

namespace Libs::Graphics::Crowd {

namespace {

// The first half of a hash is all that the notes have, and enough to tell.
constexpr uint32_t PeopleA  = 0x52b4cf2eu;
constexpr uint32_t PeopleB  = 0x7ea71c7bu; // the same code, built twice
constexpr uint32_t Movement = 0x2ecbace3u; // reads where everybody was one frame ago, too
constexpr uint32_t MotionPs = 0x0aabe032u; // writes motion vectors, for fighters as well

constexpr bool IsCrowd(uint64_t vertex_hash) noexcept {
	const auto start = static_cast<uint32_t>(vertex_hash >> 32u);
	return start == PeopleA || start == PeopleB || start == Movement;
}

std::atomic<int> g_reduced {-1}; // -1: as KYTY_CROWD_REDUCED says

// What the crowd's draws look like, for the play log: whether groups or single people come in a draw decides how
// much Reduced can do.
std::atomic<uint64_t> g_draws {0};
std::atomic<uint64_t> g_single {0};
std::atomic<uint64_t> g_people {0};
std::atomic<uint64_t> g_drawn {0};
std::atomic<uint64_t> g_skipped {0};
constexpr uint64_t    LogEvery = 1u << 23u; // some minutes of a fight

void Log() {
	std::printf("crowd: %s, %" PRIu64 " draws (%" PRIu64 " of one person), %" PRIu64 " of %" PRIu64
	            " people drawn, %" PRIu64 " motion draws left out\n",
	            Reduced() ? "reduced" : "full", g_draws.load(std::memory_order_relaxed),
	            g_single.load(std::memory_order_relaxed), g_drawn.load(std::memory_order_relaxed),
	            g_people.load(std::memory_order_relaxed), g_skipped.load(std::memory_order_relaxed));
}

} // namespace

bool Reduced() noexcept {
	const int reduced = g_reduced.load(std::memory_order_relaxed);
	if (reduced >= 0) [[likely]] {
		return reduced == 1;
	}
	const char* text = KYTY_GETENV("KYTY_CROWD_REDUCED");
	const bool  on   = text != nullptr && text[0] == '1';
	g_reduced.store(on ? 1 : 0, std::memory_order_relaxed);
	return on;
}

void SetReduced(bool reduced) noexcept {
	g_reduced.store(reduced ? 1 : 0, std::memory_order_relaxed);
}

bool Seen() noexcept {
	return g_draws.load(std::memory_order_relaxed) != 0;
}

bool Skip(uint64_t vertex_hash, uint64_t pixel_hash, bool writes_depth) noexcept {
	if (static_cast<uint32_t>(vertex_hash >> 32u) != Movement ||
	    static_cast<uint32_t>(pixel_hash >> 32u) != MotionPs || writes_depth || !Reduced()) [[likely]] {
		return false;
	}
	g_skipped.fetch_add(1, std::memory_order_relaxed);
	return true;
}

uint32_t Instances(uint64_t vertex_hash, uint32_t instances) noexcept {
	if (!IsCrowd(vertex_hash)) [[likely]] {
		return instances;
	}
	const uint32_t drawn = Reduced() ? instances - instances / 2 : instances;
	g_single.fetch_add(instances == 1 ? 1 : 0, std::memory_order_relaxed);
	g_people.fetch_add(instances, std::memory_order_relaxed);
	g_drawn.fetch_add(drawn, std::memory_order_relaxed);
	if (const auto draws = g_draws.fetch_add(1, std::memory_order_relaxed) + 1; draws == 2000 || draws % LogEvery == 0) {
		Log();
	}
	return drawn;
}

} // namespace Libs::Graphics::Crowd
