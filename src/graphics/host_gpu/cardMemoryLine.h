// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_CARDMEMORYLINE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_CARDMEMORYLINE_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

// Who holds the graphics card's memory: the counters behind the log's "card-memory: " line, and the line itself. No engine
// headers and no Vulkan here, so tests/CardMemoryTests.cpp runs this file as it is. What fills it: cardMemory.h.
namespace Libs::Graphics::CardMemory {

enum class Group : uint8_t {
	Other,    // nobody said whose it is
	Buffers,  // copies of the game's memory. These three hold everything the caches have not thrown out yet, and they
	Textures, // throw little out before the card gets full: not what the game needs. Textures: also those that only
	Targets,  // compute shaders write. Targets: pictures it has drawn into (color and depth).
	Copies,   // the engine's from here on: rings and buffers that copy between the PC and the card
	Table,    // the table of addresses that shaders look the game's memory up in
	Scratch,  // working buffers for rearranging pictures, in use
	Idle,     // working buffers that wait for the next picture (counted in Scratch, see Read)
	Kept,     // deleted pictures kept for the next one of the same kind
	Screen,   // finished frames on their way to the screen
	Overlay,  // the numbers, messages and menus over the game
	FrameGen, // the copies that frame generation needs (AMD's and NVIDIA's own memory counts as the driver's)
	Threads,  // what each extra drawing thread has for itself
	Count,
};
inline constexpr size_t Groups = static_cast<size_t>(Group::Count);

inline constexpr std::array<const char*, Groups> Names {
    "other", "buffers", "textures", "targets", "copies",   "table",   "scratch",
    "idle",  "kept",    "screen",   "overlay", "framegen", "threads",
};

// Bytes per group, in the card's memory and in the PC's. One relaxed add when memory is taken and one when it is given
// back; nothing else on the way there.
class Counters {
public:
	void Add(Group group, bool on_card, int64_t bytes) noexcept {
		m_bytes[on_card ? 1u : 0u][static_cast<size_t>(group)].fetch_add(bytes, std::memory_order_relaxed);
	}
	[[nodiscard]] int64_t Of(Group group, bool on_card) const noexcept {
		return m_bytes[on_card ? 1u : 0u][static_cast<size_t>(group)].load(std::memory_order_relaxed);
	}

private:
	alignas(64) std::array<std::array<std::atomic<int64_t>, Groups>, 2> m_bytes {};
};

// What was given back of one of the two lists, or of both (KYTY_CARD_GIVE_BACK).
struct Freed {
	int64_t entries = 0;
	int64_t bytes   = 0;
};

// What a line is made of. Bytes, of the card's own memory unless it says otherwise.
struct Snapshot {
	std::array<int64_t, Groups> groups {}; // from the allocator and from Direct
	int64_t                     allocated = 0; // the allocator's own total of what it has handed out ...
	int64_t                     blocks    = 0; // ... and of what it has taken from the driver for that
	int64_t                     direct    = 0; // in `groups`, but taken from the driver past the allocator
	int64_t                     pc        = 0; // the allocator's total in the PC's memory ...
	int64_t                     spilled   = 0; // ... and the game's buffers in it, which found no room on the card
	int64_t                     used      = -1; // the driver's total for this process, -1: it does not say
	int64_t                     budget    = 0; // what Windows lets this process have; without `used` the card's size
	int64_t                     limit     = 0; // from here on the engine throws out whatever it can, 0: not known
	int64_t                     seconds   = 0; // since the start
	bool                        gives     = false; // KYTY_CARD_GIVE_BACK is on; then what went back since the start:
	Freed                       freed_idle;
	Freed                       freed_kept;
	int64_t                     freed_new = 0; // of both, since the last line
	// For Rescued and FailedTwice: how many entries of the two lists went for the second try.
	int64_t                     emptied_idle = 0;
	int64_t                     emptied_kept = 0;
	[[nodiscard]] bool Tight() const noexcept { return limit > 0 && used >= limit; }
};

enum class Why : uint8_t {
	Now,    // every 30 seconds
	Tight,  // the same, while the card is over the engine's limit
	Failed, // there was no memory for a request
	Rescued,     // the same, but both lists were emptied (KYTY_CARD_GIVE_BACK) and the second try got it: the game goes on
	FailedTwice, // the second try found none either
};

// "card-memory: tight at 812s, 5990 of 7168 MiB, limit 5760: cached buffers 812 textures 2310 targets 1030 engine copies 676
//  table 780 idle 201 gaps 111 driver 70; spilled 96; PC 1180"
// - At 812 seconds, in use, of what Windows lets the game have. Over the limit the engine throws out whatever it can: the card
//   is not full yet, but it is short of room.
// - The numbers behind the colon add up to what is in use. A group that has less than half a MiB is left out.
// - cached: copies of the game's memory, kept until room is needed. engine: what the engine adds. gaps: free room inside the
//   blocks the allocator holds. driver: everything the driver holds past the engine (the screen's pictures, shaders and
//   pipelines, DLSS, FSR, frame generation); it also takes up the rounding.
// - spilled: the game's buffers that found no room on the card and are in the PC's memory, where the card reads them slowly.
//   PC: everything the engine holds there, those included; some 640 MiB are always there.
// - "; freed since the start: idle 1480 MiB in 40 pieces, kept 96 MiB in 3, 576 MiB of it since the last line" (only with
//   KYTY_CARD_GIVE_BACK=1): what of these two was given back. "; freed since the start: 0": the switch is on and nothing went.
//   Where a line has no room for that: "; freed so far idle 1480 in 40, kept 96 in 3, new 576", at worst one number for
//   both: "; freed 1576". With the switch on, every line has one of these.
// - "rescued at 812s, ..., emptied 12 idle, 3 kept, retry ok:": a request found no memory, both lists were emptied for it, and the
//   second try got it: the game goes on. Not "failed", which the launcher takes for the cause of an end. "failed at ..., retry
//   failed:": the second try found none either. The groups are those from before the emptying.
// - A driver that counts less than the engine holds: "1435 of 8024 MiB by the driver, 2272 by us". Then these add up to ours. With
//   the switch on, only a "now" line says the second number (the others have no room for it).
// - Never longer than `most` characters (MostOf): when it would be, the engine's smallest groups go into "other", and PC goes. The
//   launcher takes the last "failed" line into the report form, else the last "tight" one, and only when the game did not
//   end for another reason (launch.c, LaunchLogEnding).
inline constexpr size_t MostCharacters = 200;
// A "now" line with KYTY_CARD_GIVE_BACK can be longer: the launcher does not cut those (launch.c, MLINE) or leaves them out.
inline constexpr size_t MostCharactersNow = 360;
[[nodiscard]] inline size_t MostOf(Why why, const Snapshot& s) noexcept {
	return why == Why::Now && s.gives ? MostCharactersNow : MostCharacters;
}

// What went back, in words: 0 the longest text, FreedTexts - 1 one number. With the switch on there always is one.
inline constexpr int FreedTexts = 5;
[[nodiscard]] inline std::string FreedText(const Snapshot& s, int shorter) {
	const auto mib = [](int64_t bytes) { return std::to_string((bytes + (int64_t {1} << 19u)) >> 20u); };
	if (!s.gives) {
		return {};
	}
	if (shorter >= FreedTexts - 1) {
		return "; freed " + mib(s.freed_idle.bytes + s.freed_kept.bytes);
	}
	std::string text = shorter == 0 ? "; freed since the start:" : shorter == 3 ? "; freed" : "; freed so far";
	if (s.freed_idle.entries + s.freed_kept.entries == 0) {
		return text + " 0";
	}
	const char* between = " ";
	const char* pieces  = shorter == 0 ? " pieces" : "";
	for (const auto& [name, freed]: {std::pair {"idle ", s.freed_idle}, std::pair {"kept ", s.freed_kept}}) {
		if (freed.entries != 0) {
			text += between;
			text += name + mib(freed.bytes) + (shorter == 0 ? " MiB" : "");
			text += shorter <= 1 ? " in " + std::to_string(freed.entries) + pieces : "";
			between = ", ";
			pieces  = "";
		}
	}
	return text + (shorter == 0 ? ", " + mib(s.freed_new) + " MiB of it since the last line" : shorter <= 2 ? ", new " + mib(s.freed_new) : "");
}

[[nodiscard]] inline std::string Line(Why why, const Snapshot& s, size_t most) {
	const auto mib = [](int64_t bytes) {
		return bytes <= 0 ? int64_t {0} : (bytes + (int64_t {1} << 19u)) >> 20u;
	};
	std::array<int64_t, Groups> parts {};
	int64_t                     known = 0;
	for (size_t i = 0; i < Groups; i++) {
		parts[i] = mib(s.groups[i]);
		known += s.groups[i];
	}
	// Memory that the allocator has handed out and no group knows.
	parts[0] += mib(s.allocated + s.direct - known);
	int64_t       gaps = mib(s.blocks - s.allocated);
	int64_t       ours = gaps;
	for (const auto part: parts) {
		ours += part;
	}
	const int64_t used   = mib(s.used);
	const bool    less   = s.used >= 0 && used < ours;
	int64_t       driver = s.used >= 0 && !less ? used - ours : 0;

	std::string head = why == Why::Now ? "card-memory: now" : why == Why::Tight ? "card-memory: tight" : why == Why::Rescued ? "card-memory: rescued" : "card-memory: failed";
	head += " at " + std::to_string(s.seconds) + "s, ";
	head += (s.used < 0 ? std::to_string(ours) + "+" : std::to_string(used)) + " of " + std::to_string(mib(s.budget)) + " MiB";
	if (less) {
		head += " by the driver" + (s.gives && why != Why::Now ? std::string {} : ", " + std::to_string(ours) + " by us");
	}
	if (why == Why::Rescued || why == Why::FailedTwice) { // (In place of the limit: there is no room for both.)
		head += ", emptied " + std::to_string(s.emptied_idle) + " idle, " + std::to_string(s.emptied_kept) + " kept, retry " +
		        (why == Why::Rescued ? "ok" : "failed");
	} else if (s.limit > 0) {
		head += ", limit " + std::to_string(mib(s.limit));
	}
	head += ":";
	int        shorter = 0; // which text for what was given back
	const auto text    = [&] {
		std::string line = head;
		const auto  add  = [&](const char* name, int64_t value) {
			if (value > 0) {
				line += ' ';
				line += name;
				line += ' ';
				line += std::to_string(value);
			}
		};
		constexpr auto engine = static_cast<size_t>(Group::Copies);
		for (size_t i = 1; i < Groups; i++) {
			if (i == 1 && parts[1] + parts[2] + parts[3] > 0) {
				line += " cached";
			}
			if (i == engine && (parts[0] > 0 || std::any_of(parts.begin() + engine, parts.end(), [](int64_t part) { return part > 0; }))) {
				line += " engine";
			}
			add(Names[i], parts[i]);
		}
		add(Names[0], parts[0]);
		add("gaps", gaps);
		add("driver", driver);
		if (mib(s.spilled) > 0) {
			line += "; spilled " + std::to_string(mib(s.spilled));
		}
		return line + FreedText(s, shorter);
	};
	auto line = text();
	// What could be given back (idle, kept) stays as long as there is something else to put together.
	const auto last = [](size_t i) { return i == static_cast<size_t>(Group::Idle) || i == static_cast<size_t>(Group::Kept); };
	const auto all  = parts;
	// The longest text for what was given back that leaves every group its place; if none does, the short one, and groups give way.
	while (line.size() > most && shorter < FreedTexts - 2 && s.gives) {
		shorter++;
		line = text();
	}
	if (line.size() > most && s.gives) {
		shorter = 2;
		line    = text();
	}
	while (line.size() > most) {
		size_t least = 0;
		for (size_t i = static_cast<size_t>(Group::Copies); i < Groups; i++) {
			if (parts[i] > 0 && (least == 0 || (last(i) == last(least) ? parts[i] < parts[least] : last(least)))) {
				least = i;
			}
		}
		if ((least == 0 || last(least)) && shorter < FreedTexts - 1 && s.gives) {
			parts = all; // The next shorter text, with every group again.
			shorter++;
			line = text();
			continue;
		}
		if (least == 0 && s.gives && gaps + driver > 0) {
			parts[0] += gaps + driver; // (From here on only with numbers far past any card's.)
			gaps = driver = 0;
			line          = text();
			continue;
		}
		if (const auto by = head.find(" by the driver"); least == 0 && s.gives && by != std::string::npos) {
			head.erase(by, std::strlen(" by the driver"));
			line = text();
			continue;
		}
		if (least == 0) {
			break;
		}
		parts[0] += parts[least];
		parts[least] = 0;
		line         = text();
	}
	if (const auto tail = "; PC " + std::to_string(mib(s.pc)); s.pc > 0 && line.size() + tail.size() <= most) {
		line += tail;
	}
	return line;
}
[[nodiscard]] inline std::string Line(Why why, const Snapshot& s) {
	return Line(why, s, MostOf(why, s));
}

// The seconds between two lines from what a player wrote behind KYTY_CARD_MEMORY=: "0" turns the lines off; nothing, "1" and
// anything that is no number: 30 seconds; else that many, 2 to 3,600.
[[nodiscard]] inline int64_t IntervalOf(const char* text) noexcept {
	if (text == nullptr || *text < '0' || *text > '9') {
		return 30;
	}
	int64_t seconds = 0;
	for (; *text >= '0' && *text <= '9'; text++) {
		seconds = std::min<int64_t>(seconds * 10 + (*text - '0'), 3600);
	}
	return seconds == 1 ? 30 : seconds;
}

// A request that fails can fail again in every frame. The first 20 lines come up to once a second, then one in 30.
class FailureRule {
public:
	[[nodiscard]] bool Print(int64_t now_ms) noexcept {
		auto       next = m_next.load(std::memory_order_relaxed);
		const auto wait = m_lines.load(std::memory_order_relaxed) < 20u ? 1000 : 30000;
		if (now_ms < next || !m_next.compare_exchange_strong(next, now_ms + wait, std::memory_order_relaxed)) {
			return false;
		}
		m_lines.fetch_add(1, std::memory_order_relaxed);
		return true;
	}
	// A line went out past this rule: none for a second.
	void Told(int64_t now_ms) noexcept {
		auto next = m_next.load(std::memory_order_relaxed);
		while (next < now_ms + 1000 && !m_next.compare_exchange_weak(next, now_ms + 1000, std::memory_order_relaxed)) {
		}
	}

private:
	std::atomic<int64_t>  m_next {INT64_MIN};
	std::atomic<uint32_t> m_lines {0};
};

} // namespace Libs::Graphics::CardMemory

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_CARDMEMORYLINE_H_
