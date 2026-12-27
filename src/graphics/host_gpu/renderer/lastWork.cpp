// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/host_gpu/renderer/lastWork.h"

#include "common/switches.h"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>

namespace Libs::Graphics::LastWork {

namespace {

// The shaders this run has used, with the time of their first use. Any thread adds: a place is taken by exchanging its
// mark from 0, nothing is ever taken out. `time` is written last (0: not yet).
struct Known {
	std::atomic<uint64_t> mark {0};
	std::atomic<uint64_t> time {0};
	std::atomic<uint64_t> key {0};
	std::atomic<uint64_t> vertex {0};
	std::atomic<uint64_t> kind {0};
};
constexpr uint64_t            KnownSize   = 16384; // A power of two.
constexpr uint64_t            KnownProbes = 256;
std::array<Known, KnownSize>  g_known {};
std::atomic<uint64_t>         g_known_full {0}; // First uses that found no place.

std::atomic<const std::atomic<uint64_t>*> g_finished {nullptr};
std::atomic<const std::atomic<uint64_t>*> g_refused {nullptr};

uint64_t NowNs() noexcept {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
	                                 std::chrono::steady_clock::now().time_since_epoch())
	                                 .count());
}

bool IsDraw(uint8_t kind) noexcept {
	return kind == Draw || kind == DrawPredicated;
}
bool IsDispatch(uint8_t kind) noexcept {
	return kind == Dispatch || kind == DispatchAsync;
}

uint64_t Mark(uint8_t kind, uint64_t key, uint64_t vertex) noexcept {
	uint64_t mark = (key ^ (IsDispatch(kind) ? 0x5851f42d4c957f2du : 0u)) * 0x9e3779b97f4a7c15u;
	mark          = (mark ^ (mark >> 32u) ^ vertex) * 0xd6e8feb86659fd93u;
	mark ^= mark >> 32u;
	return mark != 0 ? mark : 1;
}

// When these shaders were used first, or 0.
uint64_t FirstTime(uint8_t kind, uint64_t key, uint64_t vertex) noexcept {
	const auto mark = Mark(kind, key, vertex);
	for (uint64_t i = 0; i < KnownProbes; i++) {
		const auto& known = g_known[(mark + i) % KnownSize];
		const auto  there = known.mark.load(std::memory_order_acquire);
		if (there == mark) {
			return known.time.load(std::memory_order_acquire);
		}
		if (there == 0) {
			break;
		}
	}
	return 0;
}

bool IsNew(uint64_t time, uint64_t now) noexcept {
	return time != 0 && (now <= time || now - time <= NewPipeline);
}

struct Copy {
	uint64_t key = 0, vertex = 0, what = 0;
};
// The note number `index` of a lane, or nothing when it was (or is being) written over.
std::optional<Copy> Read(const Lane& lane, uint64_t index) noexcept {
	const auto& note = lane.notes[index % RingSize];
	const Copy  copy {note.key.load(std::memory_order_acquire), note.vertex.load(std::memory_order_acquire),
                     note.what.load(std::memory_order_acquire)};
	const auto  next = lane.next.load(std::memory_order_acquire);
	// The writer works on number `next`, in the place of `next - RingSize`.
	return index < next && index + RingSize > next ? std::optional(copy) : std::nullopt;
}

// Everything the report needs, in one piece without a pointer: it is made when the process is about to end, maybe for
// want of memory. (No initial values: Clear sets what counts.)
struct Desk {
	struct Item { // Different work, in the order the card meets it.
		uint64_t key, vertex;
		uint64_t time; // Of the first use, if that is new; else 0.
		uint64_t last; // The place of its newest note.
		uint32_t times, fewest, most;
		uint8_t  kind;
		bool     shown;
	};
	static constexpr uint32_t MostItems = 4096;
	static constexpr uint32_t MostNews  = 1024;

	Item     items[MostItems];
	uint16_t place[2 * MostItems]; // Hash of an item: its number plus one.
	uint32_t size;
	struct New {
		uint64_t key, vertex, time;
		uint8_t  kind;
	} news[MostNews]; // New shaders that are not in that work.
	uint32_t news_size, news_lost;
	uint16_t pick[MostItems];

	uint64_t notes, draws, dispatches, others;
	uint64_t nameless; // A worker's notes that are gone: draws without a name.
	uint64_t crowded;  // Notes whose shaders found no place here.
	bool     cut;      // Older notes existed that the ring no longer has.

	char     line[MaxLines + MoreLines + 1][MaxChars + 1];
	uint32_t lines;

	void ClearWork() noexcept {
		std::memset(place, 0, sizeof(place));
		size  = 0;
		notes = draws = dispatches = others = nameless = crowded = 0;
		cut                                            = false;
	}

	// (The emulator's own work has no shader of the game, its key is an address or a small number: told by its kind alone.)
	Item* Find(uint8_t kind, uint64_t key, uint64_t vertex, bool add) noexcept {
		if (!IsDraw(kind) && !IsDispatch(kind)) {
			key = kind;
			vertex = 0;
		}
		for (uint64_t at = Mark(kind, key, vertex);; at++) {
			auto& slot = place[at % std::size(place)];
			if (slot == 0) {
				if (!add || size == MostItems) {
					return nullptr;
				}
				items[size] = {key, vertex, 0, 0, 0, UINT32_MAX, 0, kind, false};
				slot        = static_cast<uint16_t>(size + 1u);
				return &items[size++];
			}
			auto& item = items[slot - 1u];
			if (item.key == key && item.vertex == vertex &&
			    (IsDraw(kind) ? IsDraw(item.kind) : IsDispatch(kind) ? IsDispatch(item.kind) : item.kind == kind)) {
				return &item;
			}
		}
	}

	void Take(const Copy& note) noexcept {
		const auto kind = static_cast<uint8_t>(note.what);
		(IsDraw(kind) ? draws : IsDispatch(kind) ? dispatches : others)++;
		notes++;
		auto* const item = Find(kind, note.key, note.vertex, true);
		if (item == nullptr) {
			crowded++;
			return;
		}
		item->last = notes;
		item->times++;
		if (const auto count = CountOf(note.what); count != 0) { // (0: only the card knows.)
			item->fewest = std::min(item->fewest, count);
			item->most   = std::max(item->most, count);
		}
	}

	// What was recorded for the ticks after `finished` and up to `submitted`, oldest first; at most the newest `most` notes.
	void Collect(uint64_t finished, uint64_t submitted, uint64_t most, uint64_t open) noexcept {
		ClearWork();
		const auto& lane  = g_lanes[0];
		const auto  next  = lane.next.load(std::memory_order_acquire);
		uint64_t    begin = next;
		for (uint64_t index = next; index-- > 0 && next - index <= most; begin = index) {
			const auto note = Read(lane, index);
			if (!note) {
				cut = true;
				break;
			}
			if (TickOf(note->what, open) <= finished) {
				break;
			}
		}
		for (uint64_t index = begin; index < next; index++) {
			const auto note = Read(lane, index);
			if (!note) {
				cut = true; // Written over since: the recording goes on.
				continue;
			}
			if (TickOf(note->what, open) > submitted) {
				continue;
			}
			if (static_cast<uint8_t>(note->what) != Spliced) {
				Take(*note);
				continue;
			}
			const auto worker = static_cast<uint32_t>(note->vertex >> 32u);
			const auto count  = static_cast<uint32_t>(note->vertex);
			for (uint32_t i = 0; i < count; i++) {
				if (const auto part = worker < Workers ? Read(g_lanes[1 + worker], note->key + i) : std::nullopt; part) {
					Take(*part);
				} else {
					draws++;
					nameless++;
				}
			}
		}
	}

	// Which of it is new, and what else is.
	void LookUpNew(uint64_t now) noexcept {
		for (uint32_t i = 0; i < size; i++) {
			const auto time = FirstTime(items[i].kind, items[i].key, items[i].vertex);
			items[i].time   = IsNew(time, now) ? time : 0;
		}
		news_size = news_lost = 0;
		for (const auto& known: g_known) {
			const auto time = known.time.load(std::memory_order_acquire);
			const New  one {known.key.load(std::memory_order_acquire), known.vertex.load(std::memory_order_acquire), time,
                            static_cast<uint8_t>(known.kind.load(std::memory_order_acquire))};
			if (!IsNew(time, now) || Find(one.kind, one.key, one.vertex, false) != nullptr) {
				continue;
			}
			if (news_size == MostNews) {
				news_lost++;
				continue;
			}
			news[news_size++] = one;
		}
		std::sort(news, news + news_size, [](const New& a, const New& b) noexcept {
			return a.time != b.time ? a.time < b.time : a.key < b.key;
		});
	}

	// Text. Everything is cut to the line; no line holds half a part (Fill).
	struct Text {
		char   text[MaxChars + 1] {};
		size_t size = 0;
		void   Add(const char* format, ...) noexcept
#if defined(__GNUC__) || defined(__clang__)
		    __attribute__((format(printf, 2, 3)))
#endif
		{
			va_list arguments;
			va_start(arguments, format);
			const int got = std::vsnprintf(text + size, sizeof(text) - size, format, arguments);
			va_end(arguments);
			size = std::min(size + static_cast<size_t>(std::max(got, 0)), sizeof(text) - 1u);
		}
	};
	void Put(const Text& text) noexcept {
		if (lines < std::size(line)) {
			std::memcpy(line[lines++], text.text, text.size + 1u);
		}
	}

	enum Style : uint32_t { Times = 1, Counts = 2, Ages = 4, Short = 8 };
	static void Name(Text& out, uint8_t kind, uint64_t key, uint64_t vertex, uint32_t style) noexcept {
		// As the checkpoints name the zones (masterSemaphore.cpp).
		static constexpr const char* Names[Kinds] {
		    "unmarked",     "draw", "draw-predicated", "dispatch",    "mesh-args",     "tiler", "dcc-clear",
		    "fault-buffer", "blit", "image-copy",      "buffer-copy", "dispatch-async"};
		const char* const name = kind < Kinds ? Names[kind] : "?";
		if (IsDraw(kind) && (style & Short) != 0) {
			key != vertex ? out.Add("%016" PRIx64 "/%016" PRIx64, key, vertex) : out.Add("-/%016" PRIx64, vertex);
		} else if (IsDraw(kind) && key != vertex) {
			out.Add("%s ps=%016" PRIx64 " vs=%016" PRIx64, name, key, vertex);
		} else if (IsDraw(kind)) {
			out.Add("%s vs=%016" PRIx64, name, vertex);
		} else if (IsDispatch(kind)) {
			out.Add("%s%scs=%016" PRIx64, (style & Short) != 0 ? "" : name, (style & Short) != 0 ? "" : " ", key);
		} else {
			out.Add("%s", name);
		}
	}
	static void Age(Text& out, uint64_t time, uint64_t now) noexcept {
		const auto tenths = now > time ? (now - time) / 100'000'000u : 0;
		out.Add(" %" PRIu64 ".%" PRIu64 "s ago", tenths / 10u, tenths % 10u);
	}
	void NameItem(Text& out, const Item& item, uint32_t style, uint64_t now) const noexcept {
		Name(out, item.kind, item.key, item.vertex, style);
		if ((style & Times) != 0 && item.times > 1) {
			out.Add(" x%u", item.times);
		}
		if ((style & Counts) != 0 && item.most != 0) {
			item.fewest != item.most ? out.Add(" n=%u-%u", item.fewest, item.most) : out.Add(" n=%u", item.most);
		}
		if ((style & Ages) != 0 && item.time != 0) {
			Age(out, item.time, now);
		}
	}

	// One line: `head`, then the parts from `at` on that fit. `rest`: the last line of its kind counts what did not fit.
	template <class Part>
	bool Fill(const char* head, uint32_t count, uint32_t& at, bool rest, Part&& part) noexcept {
		Text out;
		out.Add("%s", head);
		const auto begin = at;
		const auto more  = [&](Text& text, uint32_t shown) noexcept {
			if (rest && shown < count) {
				text.Add(" +%u more", count - shown);
			}
		};
		for (; at < count; at++) {
			Text one, tail;
			part(one, at);
			more(tail, at + 1u);
			if (out.size + (at != begin ? 2u : 0u) + one.size + tail.size > MaxChars) {
				break;
			}
			out.Add("%s%s", at != begin ? ", " : "", one.text);
		}
		more(out, at);
		Put(out);
		return at != begin;
	}

	// The whole report. `refused`: an answer of the driver's that cannot be a finished tick, or 0.
	void Write(uint64_t finished, uint64_t submitted, uint64_t refused, uint64_t open, uint64_t now) noexcept {
		lines = 0;
		Collect(finished, submitted, UINT64_MAX, open);
		LookUpNew(now);
		const bool nothing = draws + dispatches + others == 0;

		uint32_t   picked = 0, at = 0;
		const auto part = [this, now](uint32_t style) noexcept {
			return [this, style, now](Text& out, uint32_t i) noexcept { NameItem(out, items[pick[i]], style, now); };
		};
		const auto choose = [&](auto&& wanted) noexcept {
			picked = at = 0;
			for (uint32_t i = 0; i < size; i++) {
				if (wanted(items[i])) {
					pick[picked++] = static_cast<uint16_t>(i);
				}
			}
		};
		const auto shown = [&]() noexcept {
			for (uint32_t i = 0; i < at; i++) {
				items[pick[i]].shown = true;
			}
		};

		// The best clue first: new shaders in the unfinished work, in the order the card meets them. The game goes on making
		// new ones after the draw that hangs.
		choose([](const Item& item) noexcept { return item.time != 0; });
		const auto fresh = picked;
		if (fresh != 0) {
			Fill("gpu-last: new shaders, oldest first: ", picked, at, true, part(Counts));
			shown();
		}
		// Then the oldest work: the card does its work in order.
		choose([](const Item& item) noexcept { return !item.shown; });
		if (picked != 0) {
			Fill("gpu-last: oldest: ", picked, at, false, part(Times | Counts));
			shown();
		}
		{
			Text out;
			out.Add("gpu-last: finished tick %" PRIu64 "%s, submitted %" PRIu64 ": ", finished,
			        refused != 0 ? " (last good answer)" : "", submitted);
			if (nothing) {
				out.Add("nothing unfinished");
			} else {
				out.Add("%s%" PRIu64 " draws, %" PRIu64 " dispatches, %" PRIu64 " other unfinished", cut ? "at least " : "", draws,
				        dispatches, others);
			}
			if (fresh + news_size == 0) {
				out.Add("; no new shaders in 10 s");
			}
			Put(out);
		}
		choose([](const Item& item) noexcept { return !item.shown; });
		if (picked != 0) {
			std::sort(pick, pick + picked, [this](uint16_t a, uint16_t b) noexcept { return items[a].last > items[b].last; });
			Fill("gpu-last: newest: ", picked, at, true, part(Times | Counts));
		}

		const auto news_part = [&](Text& out, uint32_t i) noexcept {
			Name(out, news[i].kind, news[i].key, news[i].vertex, 0);
			Age(out, news[i].time, now);
		};
		uint32_t news_at = 0;
		if (nothing) {
			if (news_size != 0) {
				Fill("gpu-last: new shaders, oldest first: ", news_size, news_at, true, news_part);
				news_at = 0;
			}
			Collect(0, submitted, 64, open);
			choose([](const Item&) noexcept { return true; });
			if (picked != 0) {
				std::sort(pick, pick + picked, [this](uint16_t a, uint16_t b) noexcept { return items[a].last > items[b].last; });
				Fill("gpu-last: finished last: ", picked, at, false, part(Times | Counts));
			}
			ClearWork();
		}

		// For the log alone: everything.
		const uint32_t end = lines + static_cast<uint32_t>(MoreLines);
		if (refused != 0) {
			Text out;
			out.Add("gpu-last-more: the driver then named tick %" PRIu64 " as finished; the newest handed out is %" PRIu64
			        ", so its last good answer counts",
			        refused, open != 0 ? open - 1u : 0);
			Put(out);
		}
		const auto fill = [&](const char* head, uint32_t count, uint32_t& from, uint32_t most, auto&& one) noexcept {
			for (uint32_t i = 0; i < most && lines < end && from < count; i++) {
				if (!Fill(head, count, from, false, one)) {
					return;
				}
			}
		};
		choose([](const Item& item) noexcept { return item.time != 0; });
		uint32_t new_at = 0;
		fill("gpu-last-more: new: ", picked, new_at, 20, part(Times | Counts | Ages));
		const auto new_left = [&] { return fresh - std::min(new_at, fresh); };
		fill("gpu-last-more: new, not unfinished: ", news_size, news_at, 6, news_part);
		choose([](const Item& item) noexcept { return item.time == 0; });
		if (picked != 0 && lines < end) {
			Text out;
			out.Add("gpu-last-more: the rest, oldest first (draws ps/vs, dispatches cs, xN: N times, n: vertices or indices)");
			Put(out);
			fill("gpu-last-more: ", picked, at, UINT32_MAX, part(Times | Counts | Short));
		}
		const auto rest_left = picked - at;
		choose([](const Item& item) noexcept { return item.time != 0; });
		fill("gpu-last-more: new: ", picked, new_at, UINT32_MAX, part(Times | Counts | Ages));
		fill("gpu-last-more: new, not unfinished: ", news_size, news_at, UINT32_MAX, news_part);
		const auto unlisted = new_left() + rest_left;
		const auto unused   = news_size - news_at + news_lost;
		const auto full     = g_known_full.load(std::memory_order_acquire);
		if (unlisted + unused + crowded + nameless + full != 0) {
			Text out;
			// How many of the unfinished ones are new is said too: they are the first suspects, and "0 new ones" stood
			// here while 161 new unfinished shaders were left out (the critic's case "200").
			out.Add("gpu-last-more: left out: %u unfinished shaders (%u new), %u finished new ones", unlisted, new_left(), unused);
			if (crowded + nameless != 0) {
				out.Add(", %" PRIu64 " draws without a name", crowded + nameless);
			}
			if (full != 0) {
				out.Add(", %" PRIu64 " first uses", full);
			}
			Put(out);
		}
	}

	// Which finished tick to believe, and the report from it.
	void Make(uint64_t finished, uint64_t submitted, uint64_t refused, uint64_t now) noexcept {
		const auto open = g_open_tick.load(std::memory_order_acquire)->load(std::memory_order_acquire);
		if (finished > open) {
			// No tick that was ever handed out: the last answer that can be true.
			const auto* const good = FinishedTick();
			refused                = finished;
			finished               = good != nullptr ? good->load(std::memory_order_acquire) : 0;
			finished               = finished > open ? 0 : finished;
		}
		// (A tick can be finished before its vkQueueSubmit has come back.)
		Write(finished, std::max(submitted, finished), refused, open, now);
	}
};
static_assert(std::is_trivially_default_constructible_v<Desk>);

Desk g_desk;

} // namespace

bool Enabled() {
	static const bool on = [] {
		const bool value = OnValue(KYTY_GETENV("KYTY_GPU_LAST"));
		if (!value) {
			std::printf("gpu-last off: a lost device will not name the last draws (KYTY_GPU_LAST=0)\n");
			std::fflush(stdout);
		}
		return value;
	}();
	return on;
}

void Start(const std::atomic<uint64_t>& open_tick, const std::atomic<uint64_t>& finished_tick,
           const std::atomic<uint64_t>* refused_tick) {
	g_finished.store(&finished_tick, std::memory_order_release);
	g_refused.store(refused_tick, std::memory_order_release);
	g_open_tick.store(&open_tick, std::memory_order_release);
	g_submitted.store(0, std::memory_order_release);
	if (Enabled()) {
		g_on.store(true, std::memory_order_release);
	}
}

void Stop(const std::atomic<uint64_t>& open_tick) {
	const std::atomic<uint64_t>* expected = &open_tick;
	if (g_open_tick.compare_exchange_strong(expected, &g_no_tick)) {
		g_finished.store(nullptr, std::memory_order_release);
		g_refused.store(nullptr, std::memory_order_release);
	}
}

const std::atomic<uint64_t>* FinishedTick() noexcept {
	return g_finished.load(std::memory_order_acquire);
}

void NotePipeline(Kind kind, uint64_t key, uint64_t vertex) noexcept {
	if (g_on.load(std::memory_order_relaxed)) {
		NotePipelineAt(NowNs(), kind, key, vertex);
	}
}

void NotePipelineAt(uint64_t now_ns, Kind kind, uint64_t key, uint64_t vertex) noexcept {
	const auto mark = Mark(kind, key, vertex);
	for (uint64_t i = 0; i < KnownProbes; i++) {
		auto&    known = g_known[(mark + i) % KnownSize];
		uint64_t there = 0;
		if (known.mark.compare_exchange_strong(there, mark, std::memory_order_acq_rel)) {
			known.key.store(key, std::memory_order_release);
			known.vertex.store(vertex, std::memory_order_release);
			known.kind.store(kind, std::memory_order_release);
			known.time.store(std::max<uint64_t>(now_ns, 1), std::memory_order_release);
			return;
		}
		if (there == mark) {
			return; // Known.
		}
	}
	g_known_full.fetch_add(1, std::memory_order_relaxed);
}

std::vector<std::string> Describe(uint64_t finished, uint64_t submitted, uint64_t now_ns) {
	const std::unique_ptr<Desk> desk(new Desk);
	desk->Make(finished, submitted, 0, now_ns);
	return {desk->line, desk->line + desk->lines};
}

void Report() noexcept {
	static std::atomic_flag reported = ATOMIC_FLAG_INIT;
	const auto* const       finished = FinishedTick();
	const auto* const       refused  = g_refused.load(std::memory_order_acquire);
	if (!g_on.load(std::memory_order_acquire) || finished == nullptr || reported.test_and_set()) {
		return;
	}
	g_desk.Make(finished->load(std::memory_order_acquire), g_submitted.load(std::memory_order_acquire),
	            refused != nullptr ? refused->load(std::memory_order_acquire) : 0, NowNs());
	for (uint32_t i = 0; i < g_desk.lines; i++) {
		std::fputs(g_desk.line[i], stdout);
		std::fputc('\n', stdout);
	}
	std::fflush(stdout);
}

} // namespace Libs::Graphics::LastWork
