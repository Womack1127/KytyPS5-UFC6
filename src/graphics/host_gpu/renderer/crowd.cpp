// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/host_gpu/renderer/crowd.h"

#include "common/switches.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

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

std::atomic<int> g_level {-1}; // -1: as KYTY_CROWD_REDUCED says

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
	            Get() == Level::Full ? "full" : Get() == Level::Half ? "half" : "reduced",
	            g_draws.load(std::memory_order_relaxed),
	            g_single.load(std::memory_order_relaxed), g_drawn.load(std::memory_order_relaxed),
	            g_people.load(std::memory_order_relaxed), g_skipped.load(std::memory_order_relaxed));
}

} // namespace

Level Get() noexcept {
	const int level = g_level.load(std::memory_order_relaxed);
	if (level >= 0) [[likely]] {
		return static_cast<Level>(level);
	}
	const char* text = KYTY_GETENV("KYTY_CROWD_REDUCED");
	const auto  from = text == nullptr    ? Level::Full
	                   : text[0] == '1' ? Level::Reduced
	                   : text[0] == '2' ? Level::Half
	                                    : Level::Full;
	g_level.store(static_cast<int>(from), std::memory_order_relaxed);
	return from;
}

void Set(Level level) noexcept {
	g_level.store(static_cast<int>(level), std::memory_order_relaxed);
}

bool Seen() noexcept {
	return g_draws.load(std::memory_order_relaxed) != 0;
}

bool Skip(uint64_t vertex_hash, uint64_t pixel_hash, bool writes_depth) noexcept {
	if (static_cast<uint32_t>(vertex_hash >> 32u) != Movement ||
	    static_cast<uint32_t>(pixel_hash >> 32u) != MotionPs || writes_depth || Get() == Level::Full) [[likely]] {
		return false;
	}
	g_skipped.fetch_add(1, std::memory_order_relaxed);
	return true;
}

uint32_t Instances(uint64_t vertex_hash, uint32_t instances) noexcept {
	if (!IsCrowd(vertex_hash)) [[likely]] {
		return instances;
	}
	const uint32_t drawn = Get() == Level::Half ? instances - instances / 2 : instances;
	g_single.fetch_add(instances == 1 ? 1 : 0, std::memory_order_relaxed);
	g_people.fetch_add(instances, std::memory_order_relaxed);
	g_drawn.fetch_add(drawn, std::memory_order_relaxed);
	if (const auto draws = g_draws.fetch_add(1, std::memory_order_relaxed) + 1; draws == 2000 || draws % LogEvery == 0) {
		Log();
	}
	return drawn;
}

namespace {

// The draws of the crowd after which Note looks: some seconds into a fight, and about a minute later.
constexpr std::array<uint64_t, 2> NoteAt {400'000, 6'000'000};
// The next frame, and one about half a second later (the camera has moved, people have come and gone).
constexpr std::array<uint64_t, 3> NoteFrames {0, 1, 30};
constexpr size_t                  MaxBuffers = 8;

struct Probe {
	// A mesh in a pass, and one of its buffers. Its people, in the order in which they were drawn.
	struct Listed {
		std::vector<uint64_t> people;
		std::vector<uint64_t> half; // the first half of every draw: whom Half draws
	};
	using Key   = std::tuple<uint64_t, uint64_t, uint32_t, uint32_t>; // vertex and pixel shader, index count, buffer
	using Frame = std::map<Key, Listed>;

	std::array<Frame, NoteFrames.size()>             frames;
	std::map<std::pair<uint64_t, uint32_t>, uint32_t> strides; // of a vertex shader's buffers
	std::vector<std::string>                         samples;
	std::array<uint64_t, NoteFrames.size()>          draws {};
	uint64_t                                         first  = 0;
	uint64_t                                         unread = 0; // records that only the graphics card has
};

std::mutex          g_probe_mutex;
Probe               g_probe;
std::atomic<size_t> g_notes {0}; // finished ones

uint64_t HashRecord(const uint8_t* bytes, uint32_t size) noexcept {
	uint64_t hash = 0xcbf29ce484222325ull;
	for (uint32_t i = 0; i < size; i++) {
		hash = (hash ^ bytes[i]) * 0x100000001b3ull;
	}
	return hash;
}

// How many of a's people are in b as well.
uint64_t Both(std::vector<uint64_t> a, std::vector<uint64_t> b) {
	std::ranges::sort(a);
	std::ranges::sort(b);
	std::vector<uint64_t> both;
	std::ranges::set_intersection(a, b, std::back_inserter(both));
	return both.size();
}

struct Kept {
	uint64_t people = 0;
	uint64_t there  = 0; // still in the list
	uint64_t placed = 0; // at the same place of it
	uint64_t half   = 0; // whom Half draws
	uint64_t swaps  = 0; // of them, how many Half does not draw in the later frame
};

void Compare(const Probe::Listed& now, const Probe::Listed* later, Kept* kept) {
	kept->people += now.people.size();
	kept->half += now.half.size();
	if (later == nullptr) {
		kept->swaps += now.half.size();
		return;
	}
	kept->there += Both(now.people, later->people);
	kept->swaps += now.half.size() - Both(now.half, later->half);
	for (size_t i = 0; i < std::min(now.people.size(), later->people.size()); i++) {
		kept->placed += now.people[i] == later->people[i] ? 1 : 0;
	}
}

std::string g_report;

template <typename... Args>
void Line(const char* format, Args... args) {
	std::array<char, 512> text {};
	std::snprintf(text.data(), text.size(), format, args...);
	g_report += std::string("crowd-probe: ") + text.data() + "\n";
}

void PrintProbe(size_t number) {
	g_report.clear();
	Line("report %zu, %" PRIu64 " / %" PRIu64 " / %" PRIu64 " draws in the frames 0, 1 and %" PRIu64 ", %" PRIu64
	     " records only on the graphics card",
	     number + 1, g_probe.draws[0], g_probe.draws[1], g_probe.draws[2], NoteFrames[2], g_probe.unread);
	const auto percent = [](uint64_t part, uint64_t all) {
		return all == 0 ? 0.0 : 100.0 * static_cast<double>(part) / static_cast<double>(all);
	};
	for (const auto& [buffer, stride]: g_probe.strides) {
		std::array<Kept, 2> kept {};
		uint64_t            different = 0;
		for (const auto& [key, listed]: g_probe.frames[0]) {
			if (std::get<0>(key) != buffer.first || std::get<3>(key) != buffer.second) {
				continue;
			}
			auto sorted = listed.people;
			std::ranges::sort(sorted);
			different += static_cast<uint64_t>(std::ranges::unique(sorted).begin() - sorted.begin());
			for (size_t later = 0; later < kept.size(); later++) {
				const auto& frame = g_probe.frames[later + 1];
				const auto  found = frame.find(key);
				Compare(listed, found == frame.end() ? nullptr : &found->second, &kept[later]);
			}
		}
		Line("vs=%08x buffer %u stride %u: %" PRIu64 " people, %.0f%% different; next frame %.0f%% there, %.0f%% same "
		     "place, half swaps %.0f%%; later %.0f%% there, %.0f%% same place, half swaps %.0f%%",
		     static_cast<uint32_t>(buffer.first >> 32u), buffer.second, stride, kept[0].people,
		     percent(different, kept[0].people), percent(kept[0].there, kept[0].people),
		     percent(kept[0].placed, kept[0].people), percent(kept[0].swaps, kept[0].half),
		     percent(kept[1].there, kept[1].people), percent(kept[1].placed, kept[1].people),
		     percent(kept[1].swaps, kept[1].half));
	}
	for (const auto& sample: g_probe.samples) {
		Line("%s", sample.c_str());
	}
	std::printf("%s", g_report.c_str());
	std::fflush(stdout);
}

} // namespace

bool WantsNote(uint64_t vertex_hash) noexcept {
	const auto done = g_notes.load(std::memory_order_relaxed);
	return done < NoteAt.size() && IsCrowd(vertex_hash) && g_draws.load(std::memory_order_relaxed) >= NoteAt[done];
}

void Note(const People& people, uint64_t frame, ReadMemory read) {
	const std::scoped_lock lock(g_probe_mutex);
	if (!WantsNote(people.vertex_hash)) {
		return; // finished meanwhile
	}
	if (g_probe.first == 0) {
		g_probe.first = frame + 1; // the frame on screen has begun already
	}
	if (frame < g_probe.first) {
		return;
	}
	const auto since = frame - g_probe.first;
	if (since > NoteFrames.back()) {
		PrintProbe(g_notes.load(std::memory_order_relaxed));
		g_probe = {};
		g_notes.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	const auto which = std::ranges::find(NoteFrames, since);
	if (which == NoteFrames.end()) {
		return;
	}
	const auto index = static_cast<size_t>(which - NoteFrames.begin());
	g_probe.draws[index]++;
	std::vector<uint8_t> bytes;
	for (size_t slot = 0; slot < std::min(people.buffers.size(), MaxBuffers); slot++) {
		const auto& buffer = people.buffers[slot];
		if (buffer.address == 0 || buffer.stride < 4 || buffer.stride > 256 || people.instances == 0 ||
		    people.instances > 1024 || uint64_t {people.first_instance} + people.instances > buffer.records) {
			continue;
		}
		bytes.resize(size_t {buffer.stride} * people.instances);
		if (!read(buffer.address + uint64_t {buffer.stride} * people.first_instance, bytes.data(), bytes.size())) {
			g_probe.unread += people.instances;
			continue;
		}
		const auto id = static_cast<uint32_t>(slot);
		const bool is_new = g_probe.strides.emplace(std::pair {people.vertex_hash, id}, buffer.stride).second;
		auto&      list =
		    g_probe.frames[index][{people.vertex_hash, people.pixel_hash, people.index_count, id}];
		for (uint32_t i = 0; i < people.instances; i++) {
			const auto person = HashRecord(bytes.data() + size_t {buffer.stride} * i, buffer.stride);
			list.people.push_back(person);
			if (i < people.instances - people.instances / 2) {
				list.half.push_back(person);
			}
		}
		if (is_new) { // what a record looks like: the first two people of the buffer's first draw
			for (uint32_t i = 0; i < std::min(people.instances, 2u); i++) {
				char text[32];
				std::snprintf(text, sizeof(text), "vs=%08x buffer %u #%u:",
				              static_cast<uint32_t>(people.vertex_hash >> 32u), id, i);
				std::string line = text;
				for (uint32_t at = 0; at + 4 <= std::min(buffer.stride, 64u); at += 4) {
					uint32_t word = 0;
					std::copy_n(bytes.data() + size_t {buffer.stride} * i + at, 4, reinterpret_cast<uint8_t*>(&word));
					std::snprintf(text, sizeof(text), " %08x", word);
					line += text;
				}
				g_probe.samples.push_back(std::move(line));
			}
		}
	}
}

std::string LastReport() {
	const std::scoped_lock lock(g_probe_mutex);
	return g_report;
}

} // namespace Libs::Graphics::Crowd
