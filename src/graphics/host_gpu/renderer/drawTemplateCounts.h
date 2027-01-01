// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAWTEMPLATECOUNTS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAWTEMPLATECOUNTS_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// The counts behind the log's "draw-template: " line (KYTY_DRAW_TEMPLATE=1, every 5 seconds).
//
// Every RenderExecutor has a template table of its own, and with Multi-thread rendering there are up to three of them
// (Thread_Gpu's and one for each fork lane). So each table gets a Thread here, which only the thread that draws with it writes: a count is a
// plain load, add and store in memory of that thread's own (no lock, no locked instruction, no cache line that another
// thread writes). Whoever prints adds them all up and takes away what earlier lines have said. Nothing is ever set back,
// so no count can get lost, and each one is in exactly one line.
//
// This file knows neither Vulkan nor the renderer: tests/DrawTemplateCountsTests.cpp runs it as it is.
namespace Libs::Graphics::DrawTemplateCounts {

// What became of a draw that asked for a template.
enum Reason : uint32_t {
	Hit = 0,
	NotIndexed,
	Stages,
	Unsupported,
	TooLarge,
	NoEntry,
	PipelineInvalid,
	TargetsMeta,
	TargetsDirty,
	ImagesDirty,
	FeedbackOrClear,
	ReasonCount
};
inline constexpr std::array<const char*, ReasonCount> ReasonNames {
    "hit",      "not-indexed", "stages",   "unsupported", "too-large", "no-entry",
    "pipeline", "rt-meta",     "rt-dirty", "img-dirty",   "feedback"};

// The check mode (KYTY_VERIFY_DRAW_TEMPLATE=1): in what the template differs from the normal way. A draw counts at most
// once for each check, and each check belongs to one of these names. verify-diff= is their sum.
enum Diff : uint32_t {
	DiffPipe,    // the pipeline
	DiffTarget,  // the targets: which pictures, which part of them, layout, clear, size
	DiffState,   // viewport, scissor, line width, blend constants, depth test, and what is switched on
	DiffBias,    // the numbers of the depth offset
	DiffStencil, // the stencil's operations, masks and reference values
	DiffMask,    // which color targets may be written
	DiffPush,    // the shaders' user data, as push words or in the small table for it
	DiffDesc,    // the descriptors' bytes, their hash and size
	DiffBuf,     // the shaders' buffers: old bytes, or another range
	DiffImage,   // the sampled pictures: which one, which part of it, layout
	DiffWrite,   // which shader stages have written memory that later work has to wait for
	DiffAfter,   // what the draw leaves for the next ones: the marks of the dynamic state chain, the depth's clear value
	DiffCount
};
inline constexpr std::array<const char*, DiffCount> DiffNames {
    "pipe", "target", "state", "bias", "stencil", "mask", "push", "desc", "buf", "image", "write",
    "after"};

// What the first difference of each kind was: texts that never go away. (nullptr: there was none.)
using DiffWhat = std::array<const char*, DiffCount>;

inline constexpr uint32_t                              BufReasonCount = 8; // RenderExecutor::DrawTemplateBufStats
inline constexpr std::array<const char*, BufReasonCount> BufReasonNames {
    "vsharp", "written", "formatted", "no-rebind", "map-gen", "buf-alive", "cpu-dirty", "clamped0"};

inline constexpr uint32_t                               MetaReasonCount = 29; // TextureCache::TemplateMetaReason
inline constexpr std::array<const char*, MetaReasonCount> MetaReasonNames {
    "ok",            "c-valid",       "c-desc",          "c-meta",           "c-gpudirty", "c-dcc",
    "c-keys",        "d-dlgen",       "d-gen",           "d-stale",          "d-stencil-reuse",
    "d-stencil-gctick", "d-st-restored", "d-st-noid",    "d-st-nogen",       "d-st-missing",
    "d-st-unreg",    "d-st-depthid",  "d-st-rebind",     "d-st-data",        "d-st-extent",
    "d-st-cpudirty", "d-st-bufmod",   "d-st-track",      "d-st-rangegen",    "d-st-alone",
    "d-pfill",       "d-memo",        "d-clear"};

inline constexpr uint32_t                             KeyPartCount = 6;
inline constexpr std::array<const char*, KeyPartCount> KeyPartNames {"cx", "prog", "topo", "vtx", "img", "smp"};

// Where each count stands in a Thread.
enum Field : uint32_t {
	Reasons     = 0,
	BufReasons  = Reasons + uint32_t {ReasonCount},
	MetaReasons = BufReasons + BufReasonCount,
	NewParts    = MetaReasons + MetaReasonCount,
	Diffs       = NewParts + KeyPartCount,
	Checked     = Diffs + uint32_t {DiffCount}, // draws that the check mode compared
	HitTsc,
	HitTimed,
	MissTsc,
	MissTimed,
	PatchedBuffers,
	PatchedImages,
	BufKept,
	BufSame,
	BufFull,
	NewCombo,
	// Of the hits: those whose draw command was really recorded, and those given up on purpose before it. Every hit is one of
	// them, or it is a draw that is missing in the picture. (Behind Reasons: they are read after the hits, see Count.)
	Drawn,
	GivenUp,
	Entries, // valid entries of the table now: the only one that can also fall
	FieldCount
};
using Sums = std::array<uint64_t, FieldCount>;

// One thread writes, any thread may read. (Release and acquire: who sees a hit also sees that every hit before it was drawn or
// given up. On x86 these are the same instructions as without.)
class Count {
public:
	void Add(uint64_t more = 1u) noexcept {
		m_value.store(m_value.load(std::memory_order_relaxed) + more, std::memory_order_release);
	}
	[[nodiscard]] uint64_t Get() const noexcept { return m_value.load(std::memory_order_acquire); }

private:
	static_assert(std::atomic<uint64_t>::is_always_lock_free);
	std::atomic<uint64_t> m_value {0};
};

// The counts of one table. (alignas: no cache line is shared with anything else.)
struct alignas(64) Thread {
	std::array<Count, FieldCount> counts {};

	void Add(Field field, uint64_t more = 1u) noexcept { counts[field].Add(more); }
	void AddAt(Field first, uint32_t which, uint64_t more = 1u) noexcept { counts[first + which].Add(more); }

	// True once in 4,096 calls: time to see whether a line is due.
	[[nodiscard]] bool LookAtClock() noexcept { return (++m_asked & 4095u) == 0; }

	// Which part of the key of a draw without an entry was not there in the last 4 frames.
	void NoteNoEntryParts(const std::array<uint64_t, KeyPartCount>& parts, uint32_t frame) noexcept {
		bool any_new = false;
		for (uint32_t p = 0; p < KeyPartCount; p++) {
			auto&      slot = m_parts[p][parts[p] & (PartSlots - 1u)];
			const bool seen = slot.hash == parts[p] && slot.last_frame != 0 && frame > slot.last_frame &&
			                  (frame - slot.last_frame) <= 4u;
			if (!seen) {
				AddAt(NewParts, p);
				any_new = true;
			}
			slot.hash       = parts[p];
			slot.last_frame = frame;
		}
		if (!any_new) {
			Add(NewCombo);
		}
	}

private:
	friend class Book;
	static constexpr size_t PartSlots = 4096;
	struct PartSlot {
		uint64_t hash       = 0;
		uint32_t last_frame = 0;
	};
	uint64_t                                                  m_asked = 0;
	uint64_t                                                  m_bytes = 0; // of the table and of this
	std::array<std::array<PartSlot, PartSlots>, KeyPartCount> m_parts {};
};

// The time of a line, as its caller knows it.
struct Moment {
	uint64_t tick  = 0; // submissions
	uint64_t frame = 0;
	uint64_t tsc   = 0; // DrawPhaseTimer::Now(), the clock of HitTsc and MissTsc
};

// Multi-thread rendering: draws that a fork worker asked a template for, and how many got one. (They are in hits= as well.)
inline constexpr uint32_t WorkerLanes = 2; // forkJoin.h: ForkLanes
struct WorkerDraws {
	uint64_t hits  = 0; // in this window
	uint64_t asked = 0;
	uint64_t all   = 0; // since the start
};

// The line. `window`: what is new since the last one; `all`: since the start; `us_per_tsc`: 0 = unknown.
[[nodiscard]] inline std::string Line(const Sums& window, const Sums& all, double us_per_tsc, uint64_t ticks,
                                      uint64_t frames, uint32_t tables, uint64_t table_bytes,
                                      const WorkerDraws& workers = {}, const DiffWhat& first = {}) {
	std::string line;
	char        text[256];
	const auto  add = [&line, &text](const char* format, auto... values) {
		std::snprintf(text, sizeof(text), format, values...);
		line += text;
	};
	const auto share = [](uint64_t part, uint64_t whole) {
		return whole != 0 ? static_cast<double>(part) / static_cast<double>(whole) : 0.0;
	};
	const auto asked_for = [&window](Reason reason) { return window[Reasons + uint32_t {reason}]; };
	uint64_t   asked = 0, differ = 0;
	for (uint32_t i = 0; i < ReasonCount; i++) {
		asked += window[Reasons + i];
	}
	for (uint32_t i = 0; i < DiffCount; i++) {
		differ += all[Diffs + i];
	}
	const uint64_t hits = asked_for(Hit);
	add("draw-template: hits=%" PRIu64 "/%" PRIu64 " (%.1f%%) entries=%" PRIu64 " us/hit=%.2f us/miss=%.2f ", hits,
	    asked, 100.0 * share(hits, asked), all[Entries], share(window[HitTsc], window[HitTimed]) * us_per_tsc,
	    share(window[MissTsc], window[MissTimed]) * us_per_tsc);
	add("submits/f=%.1f patch-buf=%.2f patch-img=%" PRIu64 " verify-diff=%" PRIu64 "/%" PRIu64 " | miss:",
	    share(ticks, frames), share(window[PatchedBuffers], hits), window[PatchedImages], differ, all[Checked]);
	const auto named = [&](const auto& names, uint32_t first, const Sums& from, uint32_t skip) {
		bool any = false;
		for (uint32_t i = skip; i < names.size(); i++) {
			if (from[first + i] != 0) {
				add(" %s=%" PRIu64, names[i], from[first + i]);
				any = true;
			}
		}
		return any;
	};
	// (A thread may be between two counts of one draw while the line is made. Then the second one is in the next line,
	// perhaps without the first: so a group is there when any count of it is.)
	const auto some = [&window](uint32_t first, uint32_t count) {
		return std::any_of(window.begin() + first, window.begin() + first + count, [](uint64_t sum) { return sum != 0; });
	};
	(void)named(ReasonNames, Reasons, window, 1);
	const bool reasons_of_full = some(BufReasons, BufReasonCount);
	if (window[BufKept] != 0 || window[BufSame] != 0 || window[BufFull] != 0 || reasons_of_full) {
		add(" | buf: kept=%" PRIu64 " same=%" PRIu64 " full=%" PRIu64, window[BufKept], window[BufSame],
		    window[BufFull]);
		if (window[BufFull] != 0 || reasons_of_full) {
			line += " (";
			const auto begin = line.size();
			(void)named(BufReasonNames, BufReasons, window, 0);
			if (line.size() > begin) {
				line.erase(begin, 1); // the blank in front of the first
			}
			line += ')';
		}
	}
	if (asked_for(TargetsMeta) != 0 || some(MetaReasons + 1u, MetaReasonCount - 1u)) {
		line += " | rt-meta:";
		(void)named(MetaReasonNames, MetaReasons, window, 1);
	}
	if (const uint64_t none = asked_for(NoEntry); none != 0) {
		line += " | new:";
		for (uint32_t p = 0; p < KeyPartCount; p++) {
			add(" %s=%.1f%%", KeyPartNames[p], 100.0 * share(window[NewParts + p], none));
		}
		add(" combo=%.1f%%", 100.0 * share(window[NewCombo], none));
	}
	// (New parts go behind the old ones: tools and people read those.)
	if (all[Checked] != 0 || differ != 0) {
		line += " | diff:"; // as verify-diff, since the start
		if (differ == 0) {
			line += " none";
		}
		for (uint32_t i = 0; i < DiffCount; i++) {
			if (all[Diffs + i] == 0) {
				continue;
			}
			add(" %s=%" PRIu64, DiffNames[i], all[Diffs + i]);
			if (first[i] != nullptr) { // "buf=227(pre-sync-kept-cpu-dirty)": without blanks, they stand between the fields
				std::string what = first[i];
				std::replace(what.begin(), what.end(), ' ', '-');
				add("(%s)", what.c_str());
			}
		}
	}
	// Since the start, for the launcher (tries.inc): `of` hits are drawn or given up. A thread that is between its hit and its
	// draw while the line is made is short of one: at most one for each table.
	add(" | drawn=%" PRIu64 " given-up=%" PRIu64 " of=%" PRIu64, all[Drawn], all[GivenUp], all[Reasons + uint32_t {Hit}]);
	add(" | tables=%u MiB=%.1f", tables, static_cast<double>(table_bytes) / (1024.0 * 1024.0));
	// (Nothing is off because of Multi-thread rendering.)
	if (workers.all == 0) {
		line += " mt=-\n";
	} else {
		add(" mt=worker-hits:%" PRIu64 "/%" PRIu64 "\n", workers.hits, workers.asked);
	}
	return line;
}

// All tables there are, and what the lines have said so far.
class Book {
public:
	explicit Book(int64_t window_ns = 5'000'000'000): m_window_ns(window_ns) {}

	// A table of `table_bytes` begins, on the thread that draws with it. The book owns the result.
	[[nodiscard]] Thread* Open(uint64_t table_bytes, const Moment& now) {
		auto thread     = std::make_unique<Thread>();
		thread->m_bytes = table_bytes + sizeof(Thread);
		std::scoped_lock lock {m_lock};
		if (!m_started) {
			m_started = true;
			Begin(now, Clock());
		}
		m_threads.push_back(std::move(thread));
		return m_threads.back().get();
	}
	// The table is gone, and nobody counts for it any more. What it counted stays.
	void Close(const Thread* thread) {
		std::scoped_lock lock {m_lock};
		const auto       found = std::find_if(m_threads.begin(), m_threads.end(),
		                                      [thread](const auto& other) { return other.get() == thread; });
		if (found == m_threads.end()) {
			return;
		}
		AddUp(**found, m_gone);
		m_gone[Entries] = 0;
		m_threads.erase(found);
	}

	// Prints the line when 5 seconds have passed since the last one. Any thread may call it at any time.
	void PrintIfDue(const Moment& now) {
		const int64_t clock = Clock();
		if (clock < m_due.load(std::memory_order_relaxed)) {
			return;
		}
		std::unique_lock lock {m_lock, std::try_to_lock};
		if (lock.owns_lock() && clock >= m_due.load(std::memory_order_relaxed)) {
			const auto line = Next(now, clock);
			std::fputs(line.c_str(), stdout);
			std::fflush(stdout);
		}
	}
	// The line as it would be now, and the next one begins (tests).
	[[nodiscard]] std::string TakeLine(const Moment& now) {
		std::scoped_lock lock {m_lock};
		return Next(now, Clock());
	}
	// A fork worker asks for a template, and got one. Lane `lane` has one worker, which alone writes these counts.
	void NoteWorkerDraw(uint32_t lane) noexcept { m_worker_draws[lane].asked.Add(); }
	void NoteWorkerHit(uint32_t lane) noexcept { m_worker_draws[lane].hits.Add(); }

	// Of the lines that name one difference each ("draw-template verify-diff #1: ..."), 64 may be printed: its number, 0: no more.
	[[nodiscard]] uint32_t TakeDiffLine() noexcept {
		const uint32_t number = m_diff_lines.fetch_add(1, std::memory_order_relaxed) + 1u;
		return number <= 128u ? number : 0u;
	}

	// A difference of this kind, before it is counted. The first one's name stays in every line: a report has the last line only.
	void NameDiff(Diff diff, const char* what) noexcept {
		const char* none = nullptr;
		(void)m_first_diffs[diff].compare_exchange_strong(none, what, std::memory_order_relaxed);
	}

private:
	static int64_t Clock() noexcept {
		return std::chrono::duration_cast<std::chrono::nanoseconds>(
		           std::chrono::steady_clock::now().time_since_epoch())
		    .count();
	}
	static void AddUp(const Thread& thread, Sums& sums) noexcept {
		for (uint32_t i = 0; i < FieldCount; i++) {
			sums[i] += thread.counts[i].Get();
		}
	}
	void Begin(const Moment& now, int64_t clock) noexcept {
		m_begin       = now;
		m_begin_clock = clock;
		m_due.store(clock + m_window_ns, std::memory_order_relaxed);
	}
	std::string Next(const Moment& now, int64_t clock) {
		Sums     all   = m_gone;
		uint64_t bytes = 0;
		for (const auto& thread: m_threads) {
			AddUp(*thread, all);
			bytes += thread->m_bytes;
		}
		Sums window {};
		for (uint32_t i = 0; i < FieldCount; i++) {
			window[i] = all[i] - m_said[i];
		}
		const auto since = [](uint64_t later, uint64_t earlier) { return later > earlier ? later - earlier : 0u; };
		const auto tsc        = since(now.tsc, m_begin.tsc);
		const auto us_per_tsc = tsc != 0 ? static_cast<double>(clock - m_begin_clock) / 1000.0 / static_cast<double>(tsc)
		                                 : 0.0;
		WorkerDraws workers;
		for (const auto& lane: m_worker_draws) {
			workers.hits += lane.hits.Get();
			workers.all += lane.asked.Get();
		}
		DiffWhat first {};
		for (uint32_t i = 0; i < DiffCount; i++) {
			first[i] = m_first_diffs[i].load(std::memory_order_relaxed);
		}
		auto line = Line(window, all, us_per_tsc, since(now.tick, m_begin.tick), since(now.frame, m_begin.frame),
		                 static_cast<uint32_t>(m_threads.size()), bytes, {workers.hits - m_said_workers.hits, workers.all - m_said_workers.all, workers.all}, first);
		m_said         = all;
		m_said_workers = workers;
		Begin(now, clock);
		return line;
	}

	struct alignas(64) LaneCount {
		Count asked;
		Count hits;
	};

	const int64_t                        m_window_ns;
	std::array<LaneCount, WorkerLanes>   m_worker_draws {};
	WorkerDraws                          m_said_workers;
	std::mutex                           m_lock;
	std::vector<std::unique_ptr<Thread>> m_threads;
	Sums                                 m_gone {}; // of tables that are no more
	Sums                                 m_said {}; // the sums at the last line
	Moment                               m_begin;
	int64_t                              m_begin_clock = 0;
	bool                                 m_started     = false;
	std::atomic<int64_t>                 m_due {INT64_MAX};
	std::atomic<uint32_t>                m_diff_lines {0};
	std::array<std::atomic<const char*>, DiffCount> m_first_diffs {};
};

// (Never destroyed: an executor may end after the program's other static objects.)
[[nodiscard]] inline Book& TheBook() {
	static Book* const book = new Book;
	return *book;
}

} // namespace Libs::Graphics::DrawTemplateCounts

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DRAWTEMPLATECOUNTS_H_
