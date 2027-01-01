// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The log's "card-memory: " line (src/graphics/host_gpu/cardMemoryLine.h): that it adds up, how long it gets, what it does
// with numbers that cannot be, how often a failure is told, and what KYTY_CARD_MEMORY= takes. And the rule by which a card short
// of room gets back what the engine keeps for later (src/graphics/host_gpu/giveBack.h). No graphics card. The same against a real allocator:
// CardMemoryGpuTests.inc.
#include "graphics/host_gpu/cardMemoryLine.h"
#include "graphics/host_gpu/giveBack.h"

#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace Libs::Graphics::CardMemory;
namespace GiveBack = Libs::Graphics::GiveBack;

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
	int64_t                        idle_mib = -1, idle = -1, kept_mib = -1, kept = -1; // freed, -1: not there
	int64_t                        fresh = -1;
	bool                           freed = false; // the text is there
	bool                           by_driver = false;
	int64_t                        both_mib = -1; // one number for both lists
	int                            emptied_idle = -1, emptied_kept = -1, retry = -1;
	std::map<std::string, int64_t> parts;
};

// "card-memory: <why> at <s>s, <used>[+] of <budget> MiB[ by the driver, <ours> by us][, limit <n>]:<name number ...>[; spilled n][; freed ...][; PC n]"
// (with ", emptied <n> idle, <n> kept, retry ok|failed" behind the limit when the request was tried again).
Read Parse(const std::string& line) {
	Read        read;
	const char* p    = line.c_str();
	int         n    = 0;
	const auto  take = [&](const char* format, int64_t* value) {
		n = 0;
		if (value == nullptr) { // a fixed text
			n = std::strncmp(p, format, std::strlen(format) - 2) == 0 ? static_cast<int>(std::strlen(format)) - 2 : 0;
			p += n;
			return n != 0;
		}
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
	if (!take(" by the driver, %" SCNd64 " by us%n", &read.ours)) {
		read.by_driver = take(" by the driver%n", nullptr); // (without our own number)
	}
	(void)take(", limit %" SCNd64 "%n", &read.limit);
	if (char word[8] = {}; std::sscanf(p, ", emptied %d idle, %d kept, retry %7[a-z]%n", &read.emptied_idle, &read.emptied_kept, word, &n) == 3) {
		read.retry = std::strcmp(word, "ok") == 0 ? 1 : 0;
		p += n;
	}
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
	if (take("; freed%n", nullptr)) {
		(void)(take(" since the start:%n", nullptr) || take(" so far%n", nullptr));
		read.freed = take(" %" SCNd64 "%n", &read.both_mib);
		for (const bool idle: {true, false}) {
			const char* start = idle ? " idle %" SCNd64 "%n" : read.idle_mib >= 0 ? ", kept %" SCNd64 "%n" : " kept %" SCNd64 "%n";
			if (take(start, idle ? &read.idle_mib : &read.kept_mib)) {
				read.freed = true;
				(void)take(" MiB%n", nullptr);
				(void)take(" in %" SCNd64 "%n", idle ? &read.idle : &read.kept);
				(void)take(" pieces%n", nullptr);
			}
		}
		if (take(", new %" SCNd64 "%n", &read.fresh) || !take(", %" SCNd64 " MiB of it since the last line%n", &read.fresh)) {
		}
	}
	(void)take("; PC %" SCNd64 "%n", &read.pc);
	read.good = *p == 0 && (read.by_driver || (read.sum > read.used && line.size() > 170 && line.find(" gaps ") == std::string::npos) ? read.sum > read.used : read.sum == (read.ours >= 0 ? read.ours : read.used));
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

// KYTY_CARD_GIVE_BACK: what went back since the last line.
void CheckFreed() {
	Snapshot s;
	s.groups[static_cast<size_t>(Group::Idle)] = s.allocated = s.blocks = 252 * MiB;
	s.used                                                              = 300 * MiB;
	s.budget                                                            = 7168 * MiB;
	s.pc                                                                = 640 * MiB;
	s.freed_idle = {12, 480 * MiB};
	const std::string start = "card-memory: now at 0s, 300 of 7168 MiB: engine idle 252 driver 48", end = "; PC 640";
	Check(Line(Why::Now, s) == start + end, "the switch is off", Line(Why::Now, s));
	s.gives     = true;
	s.freed_new = 480 * MiB;
	Check(Line(Why::Now, s) == start + "; freed since the start: idle 480 MiB in 12 pieces, 480 MiB of it since the last line" + end, "idle ones went",
	      Line(Why::Now, s));
	s.freed_kept = {3, 96 * MiB + 1000};
	s.freed_new  = 0;
	Check(Line(Why::Now, s) == start + "; freed since the start: idle 480 MiB in 12 pieces, kept 96 MiB in 3, 0 MiB of it since the last line" + end,
	      "the total stays when nothing new went", Line(Why::Now, s));
	s.freed_idle = {};
	s.freed_kept = {1, 4096};
	Check(Line(Why::Now, s) == start + "; freed since the start: kept 0 MiB in 1 pieces, 0 MiB of it since the last line" + end, "a small one went",
	      Line(Why::Now, s));
	s.freed_kept = {};
	Check(Line(Why::Now, s) == start + "; freed since the start: 0" + end, "nothing went", Line(Why::Now, s));

	// A "tight" line has no more room than before: shorter texts, the smallest groups go together, PC goes.
	auto fight       = Fight();
	fight.gives      = true;
	fight.freed_idle = {40, 1480 * MiB};
	fight.freed_kept = {3, 96 * MiB};
	fight.freed_new  = 576 * MiB;
	const auto tight = Line(Why::Tight, fight);
	Check(tight == "card-memory: tight at 1830s, 6035 of 7168 MiB, limit 5760: cached buffers 812 textures 2210 targets 1030 engine "
	               "idle 100 kept 123 other 1613 gaps 77 driver 70; spilled 96; freed idle 1480, kept 96",
	      "a full line", tight);
	auto lighter = fight;
	lighter.spilled = 0;
	lighter.groups[static_cast<size_t>(Group::Kept)] = 0;
	lighter.groups[static_cast<size_t>(Group::Table)] += 123 * MiB;
	Check(Line(Why::Tight, lighter).ends_with(" driver 70; freed so far idle 1480, kept 96, new 576"), "a line with some room", Line(Why::Tight, lighter));
	// The "now" line has the room.
	const auto now = Line(Why::Now, fight);
	Check(now.ends_with(" driver 70; spilled 96; freed since the start: idle 1480 MiB in 40 pieces, kept 96 MiB in 3, 576 MiB of it since the last line; PC 1180") &&
	          now.find(" copies 676 table 780 scratch 112 idle 100 kept 123 screen 33 ") != std::string::npos, "a full now line", now);
	const auto read = Parse(now);
	Check(read.good && read.idle_mib == 1480 && read.idle == 40 && read.kept_mib == 96 && read.kept == 3 && read.fresh == 576, "a full now line", now);

	// A request that was tried again.
	fight.emptied_idle = 12;
	fight.emptied_kept = 3;
	const auto rescued = Line(Why::Rescued, fight);
	Check(rescued.starts_with("card-memory: rescued at 1830s, 6035 of 7168 MiB, emptied 12 idle, 3 kept, retry ok: cached buffers 812 ") &&
	          rescued.size() <= MostCharacters && Parse(rescued).good, "rescued", rescued);
	const auto twice = Line(Why::FailedTwice, fight);
	Check(twice.starts_with("card-memory: failed at 1830s, 6035 of 7168 MiB, emptied 12 idle, 3 kept, retry failed: cached ") && Parse(twice).good,
	      "tried again in vain", twice);
	Check(Line(Why::Failed, fight).starts_with("card-memory: failed at 1830s, 6035 of 7168 MiB, limit 5760: "), "not tried again", Line(Why::Failed, fight));
	// Our own number beside a smaller one of the driver: only where there is room, or the switch is off.
	auto less = fight;
	less.used = 5000 * MiB;
	Check(Line(Why::Tight, less).starts_with("card-memory: tight at 1830s, 5000 of 7168 MiB by the driver, limit 5760: ") &&
	          Line(Why::Now, less).starts_with("card-memory: now at 1830s, 5000 of 7168 MiB by the driver, 5965 by us, limit 5760: "),
	      "a driver that counts less, the switch on", Line(Why::Tight, less));
	less.gives = false;
	Check(Line(Why::Tight, less).starts_with("card-memory: tight at 1830s, 5000 of 7168 MiB by the driver, 5965 by us, limit 5760: "),
	      "a driver that counts less, the switch off", Line(Why::Tight, less));
}

// The longest line of each form: every group there, every number as long as it gets (99,999 MiB and seconds, 24 pictures, a week's
// worth of what was given back).
void CheckLongest() {
	const std::pair<Why, const char*> forms[] {{Why::Now, "now"}, {Why::Tight, "tight"}, {Why::Failed, "failed"}, {Why::Rescued, "rescued"}, {Why::FailedTwice, "failed twice"}};
	for (const auto& [why, name]: forms) {
		size_t longest = 0;
		for (int i = 0; i < 1 << 7; i++) {
			const auto bit = [&](int n) { return (i >> n & 1) != 0; };
			Snapshot   s;
			for (auto& group: s.groups) {
				group = (bit(0) ? 99999 : 7777) * MiB;
				s.allocated += group;
			}
			s.blocks       = s.allocated + (bit(1) ? 99999 * MiB : 0);
			s.used         = bit(2) ? s.blocks + 99999 * MiB : bit(3) ? 99999 * MiB : 5000 * MiB;
			s.budget       = 99999 * MiB;
			s.limit        = 99999 * MiB;
			s.pc           = 99999 * MiB;
			s.spilled      = bit(4) ? 99999 * MiB : 0;
			s.seconds      = 99999;
			s.gives        = true;
			s.freed_idle   = {bit(5) ? 999999 : 0, bit(5) ? 9999999 * MiB : 0};
			s.freed_kept   = {bit(6) ? 999999 : 0, bit(6) ? 9999999 * MiB : 0};
			s.freed_new    = 9999999 * MiB;
			s.emptied_idle = 99999;
			s.emptied_kept = 24;
			const auto line = Line(why, s);
			const auto read = Parse(line);
			longest         = std::max(longest, line.size());
			Check(read.good && read.freed && line.size() <= (why == Why::Now ? MostCharactersNow : MostCharacters), name, line);
			Check(read.both_mib < 0 || read.both_mib * MiB == s.freed_idle.bytes + s.freed_kept.bytes, name, line);
		}
		std::printf("longest \"%s\" line: %zu characters\n", name, longest);
	}
}

void CheckGiveBackRule() {
	using namespace GiveBack;
	Check(!Enabled(), "KYTY_CARD_GIVE_BACK is off without a word");
	Check(For(4895, 4896, 5760).most == 0 && For(0, 4896, 5760).most == 0, "below the pressure limit nothing goes");
	Check(For(4896, 4896, 5760).most == Most && For(5759, 4896, 5760).age == AgePressure, "over the pressure limit");
	Check(For(5760, 4896, 5760).most == Most && For(5760, 4896, 5760).age == AgeCritical, "over the critical limit");
	Check(AgeCritical == 60 && AgePressure == 300 && Most == 2, "the numbers NOTES.md argues with");
	Check(Old(100, 160, 60) && !Old(100, 159, 60) && !Old(100, 99, 0) && Old(100, 100, 0), "an entry's age");

	// A thread that is a frame behind, over the edge of a window, does not make it forget.
	RecentNeed edge;
	edge.Take(299, 100);
	edge.Take(300, 100);
	Check(edge.Bytes(299) == 100 && edge.Bytes(300) == 100, "an older frame's number");

	// A frame's need counts each buffer once, the largest frame counts, and it is forgotten after 150 to 300 frames.
	for (uint64_t first = 1000; first < 1000 + 2 * RecentNeed::Window; first++) {
		RecentNeed need;
		need.Take(first, 64);
		need.Take(first, 32);
		need.Take(first + 1, 50);
		Check(need.Bytes(first + 1) == 96, "the most one frame needed");
		need.Take(first + 2, 50);
		Check(need.Bytes(first + 2) == 96, "a smaller frame changes nothing");
		uint64_t frame = first + 3;
		while (need.Bytes(frame) == 96 && frame < first + 1000) {
			frame++;
		}
		Check(frame > first + RecentNeed::Window && frame <= first + 2 * RecentNeed::Window, "how long a need counts",
		      std::to_string(frame - first));
		Check(need.Bytes(first + 1000) == 0, "a long time without any");
	}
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
		s.gives      = next(2) == 0;
		s.freed_idle = {static_cast<int64_t>(next(1000)), static_cast<int64_t>(next(10000) << 20u)};
		s.freed_kept = {static_cast<int64_t>(next(3) == 0 ? next(1000) : 0), static_cast<int64_t>(next(10000) << 20u)};
		s.freed_idle.bytes *= s.freed_idle.entries > 0 ? 1 : 0;
		s.freed_kept.bytes *= s.freed_kept.entries > 0 ? 1 : 0;
		s.freed_new  = static_cast<int64_t>(next(10000) << 20u);
		s.emptied_idle = static_cast<int64_t>(next(1000));
		s.emptied_kept = static_cast<int64_t>(next(24));
		const auto why  = static_cast<Why>(next(s.gives ? 5 : 3));
		const auto line = Line(why, s);
		const auto read = Parse(line);
		longest         = std::max(longest, line.size());
		if (!read.good || line.size() > MostOf(why, s) || (read.spilled > 0) != (s.spilled >= MiB / 2) || read.seconds != s.seconds) {
			Check(false, "any numbers", line);
			return;
		}
		// What was given back is right where it is told, and a "now" line always tells all of it.
		const auto same = [](const Freed& freed, int64_t mib, int64_t entries, bool all) {
			return freed.entries == 0 ? mib < 0 : (mib >= 0 ? mib * MiB == freed.bytes : !all) && (entries >= 0 ? entries == freed.entries : !all);
		};
		const bool all = why == Why::Now;
		if ((read.freed && !s.gives) || read.freed != s.gives ||
		    (read.both_mib >= 0 && read.both_mib * MiB != s.freed_idle.bytes * (s.freed_idle.entries > 0) + s.freed_kept.bytes * (s.freed_kept.entries > 0)) ||
		    (read.freed && read.both_mib < 0 && (!same(s.freed_idle, read.idle_mib, read.idle, all) || !same(s.freed_kept, read.kept_mib, read.kept, all) ||
		                    (read.fresh >= 0 && read.fresh * MiB != s.freed_new))) ||
		    (read.retry >= 0) != (why == Why::Rescued || why == Why::FailedTwice) ||
		    (read.retry >= 0 && (read.retry != (why == Why::Rescued ? 1 : 0) || read.emptied_idle != s.emptied_idle || read.emptied_kept != s.emptied_kept))) {
			Check(false, "what was given back", line);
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
	again.Told(3500);
	Check(!again.Print(4499), "a line past the rule");
	Check(again.Print(5000) && !again.Print(5000) && !again.Print(5999) && again.Print(6000), "once a second");
}

} // namespace

int main() {
	CheckLines();
	CheckFreed();
	CheckLongest();
	CheckAnyNumbers();
	CheckGiveBackRule();
	CheckInterval();
	CheckCounters();
	CheckFailureRule();
	std::printf(g_failed == 0 ? "card memory: ok\n" : "card memory: %d checks failed\n", g_failed);
	return g_failed == 0 ? 0 : 1;
}
