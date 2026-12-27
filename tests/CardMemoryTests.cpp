// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The log's "card-memory: " line (src/graphics/host_gpu/cardMemoryLine.h): that it adds up, how long it gets, what it does
// with numbers that cannot be, how often a failure is told, and what KYTY_CARD_MEMORY= takes. No graphics card. The same against a real allocator:
// CardMemoryGpuTests.inc.
#include "graphics/host_gpu/cardMemoryLine.h"

#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace Libs::Graphics::CardMemory;

int g_failed = 0;

void Check(bool ok, const char* what, const std::string& line = {}) {
	if (!ok) {
		g_failed++;
		std::printf("FAILED: %s%s%s\n", what, line.empty() ? "" : ": ", line.c_str());
	}
}

constexpr int64_t MiB = int64_t {1} << 20u;

struct Read {
	bool                           good = false;
	int64_t                        seconds = 0, used = 0, ours = -1, budget = 0, limit = 0, sum = 0, pc = -1, spilled = 0;
	std::map<std::string, int64_t> parts;
};

// "card-memory: <why> at <s>s, <used>[+] of <budget> MiB[ by the driver, <ours> by us][, limit <n>]:<name number ...>[; spilled n][; PC n]"
Read Parse(const std::string& line) {
	Read        read;
	const char* p    = line.c_str();
	int         n    = 0;
	const auto  take = [&](const char* format, int64_t* value) {
		n = 0;
		if (std::sscanf(p, format, value, &n) != 1 || n == 0) {
			return false;
		}
		p += n;
		return true;
	};
	p = std::strstr(p, " at ");
	if (p == nullptr || !take(" at %" SCNd64 "s, %n", &read.seconds) || !take("%" SCNd64 "%n", &read.used)) {
		return read;
	}
	p += *p == '+' ? 1 : 0;
	if (!take(" of %" SCNd64 " MiB%n", &read.budget)) {
		return read;
	}
	(void)take(" by the driver, %" SCNd64 " by us%n", &read.ours);
	(void)take(", limit %" SCNd64 "%n", &read.limit);
	if (*p++ != ':') {
		return read;
	}
	char    name[32];
	int64_t value = 0;
	while (*p == ' ') {
		if (std::strncmp(p, " cached ", 8) == 0 || std::strncmp(p, " engine ", 8) == 0) {
			p += 7;
		}
		n = 0;
		if (std::sscanf(p, " %31s %" SCNd64 "%n", name, &value, &n) != 2 || n == 0 || !read.parts.emplace(name, value).second) {
			return read;
		}
		p += n;
		read.sum += value;
	}
	(void)take("; spilled %" SCNd64 "%n", &read.spilled);
	(void)take("; PC %" SCNd64 "%n", &read.pc);
	read.good = *p == 0 && read.sum == (read.ours >= 0 ? read.ours : read.used);
	return read;
}

// An 8 GB card in a long session (made-up numbers).
Snapshot Fight() {
	Snapshot                          s;
	const std::array<int64_t, Groups> mib {0, 812, 2210, 1030, 676, 780, 112, 100, 123, 33, 12, 0, 0};
	for (size_t i = 0; i < Groups; i++) {
		s.groups[i] = mib[i] * MiB;
		s.allocated += s.groups[i];
	}
	s.direct = 12 * MiB;
	s.allocated -= s.direct;
	s.blocks  = s.allocated + 77 * MiB;
	s.used    = s.blocks + s.direct + 70 * MiB;
	s.budget  = 7168 * MiB;
	s.limit   = 5760 * MiB;
	s.pc      = 1180 * MiB;
	s.spilled = 96 * MiB;
	s.seconds = 1830;
	return s;
}

void CheckLines() {
	auto       fight = Fight();
	const auto tight = Line(Why::Tight, fight);
	Check(tight == "card-memory: tight at 1830s, 6035 of 7168 MiB, limit 5760: cached buffers 812 textures 2210 targets 1030 engine "
	               "copies 676 table 780 idle 100 kept 123 other 157 gaps 77 driver 70; spilled 96; PC 1180",
	      "the line of a card short of room", tight);
	Check(Parse(tight).good && tight.size() <= MostCharacters, "it adds up", tight);
	Check(fight.Tight(), "over the limit");
	fight.used = fight.limit - 1;
	Check(!fight.Tight(), "below the limit");
	fight.used = fight.limit;
	Check(fight.Tight(), "at the limit");
	fight.limit = 0;
	Check(!fight.Tight(), "no limit known");
	Check(Line(Why::Failed, Fight()).starts_with("card-memory: failed at 1830s, 6035 of 7168 MiB, limit 5760: cached "), "a failure");

	// Few groups: all of them, and the PC's memory.
	Snapshot few;
	few.groups[static_cast<size_t>(Group::Table)] = few.allocated = 768 * MiB;
	few.blocks                                                    = 768 * MiB;
	few.used                                                      = 800 * MiB;
	few.budget                                                    = 8000 * MiB;
	few.pc                                                        = 640 * MiB;
	few.seconds                                                   = 30;
	Check(Line(Why::Now, few) == "card-memory: now at 30s, 800 of 8000 MiB: engine table 768 driver 32; PC 640", "few groups",
	      Line(Why::Now, few));
	// Buffers that found no room on the card.
	few.spilled = 200 * MiB;
	Check(Line(Why::Now, few) == "card-memory: now at 30s, 800 of 8000 MiB: engine table 768 driver 32; spilled 200; PC 640",
	      "spilled buffers", Line(Why::Now, few));
	few.spilled = 0;
	// The driver counts less than the engine holds: both numbers, and no "driver".
	few.used = 500 * MiB;
	Check(Line(Why::Now, few) == "card-memory: now at 30s, 500 of 8000 MiB by the driver, 768 by us: engine table 768; PC 640",
	      "a driver that counts less", Line(Why::Now, few));
	// A driver that does not say how much is in use: what is known, with a plus.
	few.used = -1;
	Check(Line(Why::Now, few) == "card-memory: now at 30s, 768+ of 8000 MiB: engine table 768; PC 640", "no budget extension",
	      Line(Why::Now, few));
	Check(!few.Tight(), "no budget extension");
	// Memory that nobody claimed shows up as "other".
	few.used      = 900 * MiB;
	few.allocated = few.blocks = 800 * MiB;
	Check(Line(Why::Now, few) == "card-memory: now at 30s, 900 of 8000 MiB: engine table 768 other 32 driver 100; PC 640",
	      "a forgotten place", Line(Why::Now, few));
	Check(Parse(Line(Why::Now, Snapshot {})).used == 0, "nothing at all");
}

// Any numbers: up to 99,999 MiB a group, also some that cannot be (read while other threads allocate). Always the same ones.
void CheckAnyNumbers() {
	uint64_t   seed = 1;
	const auto next = [&](uint64_t below) {
		seed = seed * 6364136223846793005ull + 1442695040888963407ull;
		return (seed >> 33u) % below;
	};
	size_t longest = 0;
	for (int round = 0; round < 60000; round++) {
		Snapshot       s;
		const uint64_t most = round % 3 == 0 ? 100000ull << 20u : round % 3 == 1 ? 3000ull << 20u : 2ull << 20u;
		for (auto& bytes: s.groups) {
			bytes = next(4) == 0 ? 0 : static_cast<int64_t>(next(most) / (round % 3 == 0 ? Groups : 1));
			s.allocated += bytes;
		}
		s.direct = s.groups[static_cast<size_t>(Group::Overlay)];
		s.allocated += static_cast<int64_t>(next(5) << 18u) - s.direct;
		s.blocks  = s.allocated + static_cast<int64_t>(next(1024) << 20u) - static_cast<int64_t>(next(2) << 20u);
		s.used    = next(8) == 0 ? -1 : s.blocks + s.direct + static_cast<int64_t>(next(4096) << 20u) - (int64_t {512} << 20u);
		s.budget  = static_cast<int64_t>(next(100000) << 20u);
		s.limit   = next(4) == 0 ? 0 : static_cast<int64_t>(next(100000) << 20u);
		s.pc      = static_cast<int64_t>(next(100000) << 20u);
		s.spilled = next(2) == 0 ? 0 : static_cast<int64_t>(next(100000) << 20u);
		s.seconds = static_cast<int64_t>(next(100000));
		const auto line = Line(static_cast<Why>(next(3)), s);
		const auto read = Parse(line);
		longest         = std::max(longest, line.size());
		if (!read.good || line.size() > MostCharacters || (read.spilled > 0) != (s.spilled >= MiB / 2) || read.seconds != s.seconds) {
			Check(false, "any numbers", line);
			return;
		}
		// A group's number is its bytes to half a MiB, unless it went into "other".
		for (size_t i = 1; i < Groups; i++) {
			const auto part = read.parts.find(Names[i]);
			if (part != read.parts.end() && std::abs(part->second * MiB - s.groups[i]) > MiB / 2) {
				Check(false, "a group's number", line);
			}
		}
	}
	std::printf("longest line: %zu characters\n", longest);
}

void CheckInterval() {
	const std::pair<const char*, int64_t> cases[] {{nullptr, 30}, {"", 30},    {"0", 0},    {"1", 30},           {"2", 2},
	                                              {"30", 30},    {"on", 30},  {"-5", 30},  {"3600", 3600},      {"9300000000", 3600},
	                                              {"00", 0},     {"20s", 20}, {" 0", 30}, {"99999999999999999999999", 3600}};
	for (const auto& [text, seconds]: cases) {
		Check(IntervalOf(text) == seconds, "KYTY_CARD_MEMORY", text == nullptr ? "(not set)" : text);
	}
}

void CheckCounters() {
	Counters counters;
	{
		std::vector<std::jthread> threads;
		for (int t = 0; t < 4; t++) {
			threads.emplace_back([&counters, t] {
				for (int i = 0; i < 50000; i++) {
					const auto group = static_cast<Group>((t + i) % static_cast<int>(Groups));
					counters.Add(group, i % 2 == 0, 4096 + i);
					counters.Add(group, i % 2 == 0, -4096 - i + (i % 1000 == 0 ? 1 : 0));
				}
			});
		}
	}
	int64_t sum = 0;
	for (size_t i = 0; i < Groups; i++) {
		sum += counters.Of(static_cast<Group>(i), true) + counters.Of(static_cast<Group>(i), false);
	}
	Check(sum == 4 * 50, "four threads' adds");
}

void CheckFailureRule() {
	FailureRule rule;
	int         lines = 0;
	// A request that fails in every frame (60 a second) for ten minutes.
	for (int64_t ms = 0; ms < 600000; ms += 16) {
		lines += rule.Print(ms) ? 1 : 0;
	}
	Check(lines >= 20 + 18 && lines <= 20 + 21, "a failure in every frame", std::to_string(lines));
	FailureRule again;
	Check(again.Print(5000) && !again.Print(5000) && !again.Print(5999) && again.Print(6000), "once a second");
}

} // namespace

int main() {
	CheckLines();
	CheckAnyNumbers();
	CheckInterval();
	CheckCounters();
	CheckFailureRule();
	std::printf(g_failed == 0 ? "card memory: ok\n" : "card memory: %d checks failed\n", g_failed);
	return g_failed == 0 ? 0 : 1;
}
