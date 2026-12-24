// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Which physical cores the graphics threads get, on ordinary CPUs and on ones with efficiency cores.
#include "graphics/host_gpu/renderer/coreRank.h"

#include <cstdio>
#include <cstdlib>
#include <string_view>

using namespace Libs::Graphics;

namespace {

void Check(bool condition, const char* text) {
	if (!condition) {
		std::fprintf(stderr, "CoreRankTests: %s\n", text);
		std::abort();
	}
}

// One letter per physical core in the system's order: P (two threads), p (one thread), e (efficiency).
std::vector<PhysicalCore> Rank(std::string_view layout) {
	std::vector<LogicalProcessor> processors;
	for (uint32_t core = 0; core < layout.size(); core++) {
		const bool efficient = layout[core] == 'e';
		for (int thread = 0; thread < (layout[core] == 'P' ? 2 : 1); thread++) {
			processors.push_back({0, core, efficient ? 0u : 1u, 0x100u + static_cast<uint32_t>(processors.size())});
		}
	}
	return RankCores(processors);
}

CorePlan Plan(std::string_view layout) {
	const auto cores = Rank(layout);
	return PlanReservedCores(static_cast<uint32_t>(cores.size()), FastCoreCount(cores));
}

bool Is(const CorePlan& plan, bool gpu, bool speculator, bool worker) {
	return plan.gpu == gpu && plan.speculator == speculator && plan.worker == worker;
}

} // namespace

int main() {
	// Ordinary CPUs keep cores 1, 2 and 3, as before.
	const auto ordinary = Rank("PPPPPPPP");
	Check(ordinary.size() == 8 && FastCoreCount(ordinary) == 8, "sibling threads were counted as cores");
	for (uint32_t i = 0; i < 8; i++) {
		Check(ordinary[i].core == i, "an ordinary CPU's cores changed order");
	}
	Check(Is(Plan("PPPP"), false, false, false), "a 4-core CPU gave cores away");       // i3-12100F
	Check(Is(Plan("PPPPPP"), true, true, false), "a 6-core CPU's plan changed");         // Ryzen 5 5600X
	Check(Is(Plan("PPPPPPPP"), true, true, true), "an 8-core CPU's plan changed");       // Ryzen 7 5700X
	Check(Is(PlanReservedCores(0, 0), true, true, false), "an unknown CPU's plan changed");

	// Fast cores first, then efficiency cores: nothing moves, but fewer cores are given away.
	const auto raptor = Rank("PPPPPPeeee"); // i5-13400F
	Check(FastCoreCount(raptor) == 6 && raptor[1].core == 1 && raptor[3].core == 3, "fast cores moved");
	Check(Is(Plan("PPPPPPeeee"), true, true, true), "a 6+4 CPU's plan changed");
	Check(Is(Plan("PPPPeeee"), true, true, false), "a 4+4 CPU kept one fast core for the game"); // i5-12450H
	Check(Is(Plan("PPeeeeeeee"), true, false, false), "the speculator got an efficiency core");  // i5-1235U

	// Mixed (Core Ultra 9 285K): core 2 and 3 in the system's order are efficiency cores.
	const auto arrow = Rank("ppeeeeeeeeppppeeeeeeeepp");
	Check(arrow.size() == 24 && FastCoreCount(arrow) == 8, "wrong number of fast cores");
	Check(arrow[1].core == 1 && arrow[2].core == 10 && arrow[3].core == 11,
	      "a graphics thread got an efficiency core");
	Check(Is(Plan("ppeeeeeeeeppppeeeeeeeepp"), true, true, true), "an 8+16 CPU's plan is wrong");

	// Two processor groups number their cores separately.
	const std::vector<LogicalProcessor> groups {{0, 0, 0, 1}, {0, 1, 0, 2}, {1, 0, 0, 3}, {1, 1, 0, 4}};
	Check(RankCores(groups).size() == 4, "cores of two processor groups were merged");

	std::puts("CoreRankTests: passed");
	return 0;
}
