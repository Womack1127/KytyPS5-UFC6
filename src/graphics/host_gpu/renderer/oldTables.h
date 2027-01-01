// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_OLDTABLES_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_OLDTABLES_H_

#include "graphics/guest_gpu/pm4.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <mutex>
#include <span>
#include <string>

namespace Libs::Graphics {

// Did a draw get old bytes, and did a value in them change? A fork worker, or the look-ahead of the GPU thread, can use a
// table (a list of register values, or a draw's vertex tables) that a compute step wrote and whose bytes are still on the
// card. The words it used are kept here. When a download brings the card's words, they are compared; nobody waits for the
// card, and nobody starts a download for it. The log's "old-bytes:" line, every 5 seconds, says for each kind what came out:
//   changed        a draw was made while a register that draws can look at, or a vertex attribute that it uses, had another
//                  value than the card had given it. (Whether this draw looked at that register is not known.)
//   same           old bytes, but every value that can matter to a draw is the same
//   never-arrived  no download brought these bytes in WaitFrames frames, or the card wrote them again first: not known
//   unsure         other values, but it is not sure that a draw was made with them, or that the card had written them before
//                  the draw; or only registers of compute shaders differ, which draws do not look at: not known
//   not-kept       used while on the card, but there was no room to keep it, or no time to follow it: not known
//   looked-at      tables whose bytes were asked for; not-looked-at: tables that were not, to save time
// and behind them waiting=, the kept tables whose bytes have not come yet: what comes out is in one of the next lines.
// The work is bounded whatever the game does: Slots tables of each kind at a time, of at most MaxWords words; Budget::FrameNs
// of questions for each kind, thread and frame; Work::FrameNs for the card's writes and the downloads of a frame, on the GPU
// thread, and the same on all others. Where the bytes are is the business of BufferCache, which owns this.
class OldTables {
public:
	enum Kind : uint32_t { Registers, WorkerVertices, AheadVertices, Kinds };
	enum Result : uint32_t { Changed, Same, NeverArrived, Unsure, NotKept, LookedAt, NotLookedAt, Unbacked, Results };
	enum class Space : uint8_t { Context, Shader, User }; // Of a register table.
	static constexpr uint32_t Slots      = 12;
	static constexpr uint32_t MaxWords   = 160;
	static constexpr uint32_t WaitFrames = 60;
	static constexpr uint32_t MaxRanges  = 1024; // Of downloads on their way: looked at to keep one table. For a question, twice as many.
	static constexpr uint32_t MaxCompare = 12;   // Tables compared in a frame.
	static constexpr int32_t  MaxFollow  = 2000; // Register pairs a worker looks at in a frame to see which are written again.
	static constexpr uint32_t OnTheCard  = UINT32_MAX;
	static constexpr uint32_t Shown      = Kinds; // In the log line.

	struct Read {
		uint64_t address = 0;
		uint32_t dwords  = 0;
		uint32_t first   = 0; // Into the words.
		[[nodiscard]] uint64_t End() const noexcept { return address + uint64_t {dwords} * 4u; }
	};
	// A table as a draw used it.
	struct Use {
		Kind                      kind  = Registers;
		Space                     space = Space::Shader;
		std::array<Read, 2>       reads {}; // Registers: one. Vertices: attributes, then buffers.
		uint32_t                  count = 1;
		const uint32_t*           words = nullptr;
		uint64_t                  backing_writes = 0; // Memory::BackingWriteGeneration in front of the read.
		std::array<uint8_t, 32>   semantics {};       // Vertices: the attributes used, by their place in the list.
		uint32_t                  semantics_num = 0;
		[[nodiscard]] uint32_t    Dwords() const noexcept { return reads[0].dwords + (count > 1 ? reads[1].dwords : 0u); }
	};

	enum State : uint8_t { Free, Open, Waiting }; // Open: of a window that may still be dropped.
	enum Pair : uint8_t { Live, Dead, Doubtful };  // Of a register table: written again in front of the first draw; perhaps.
	struct Slot {
		std::atomic<uint8_t>           state {Free};
		std::atomic<uint32_t>          missing {0}; // Words that are still to come.
		Kind                           kind  = Registers;
		Space                          space = Space::Shader;
		std::atomic<bool>              lost {false}; // There was no time to look for its words in a download.
		bool                           drawn = false, unsure = false;
		uint32_t                       on_card = 0; // Words that no download is on its way for.
		uint32_t                       frame = 0, count = 0, dwords = 0, semantics_num = 0;
		uint64_t                       log_from = 0;
		std::array<Read, 2>            reads {};
		std::array<uint8_t, 32>        semantics {};
		std::array<uint32_t, MaxWords> used {}, now {};
		std::array<uint32_t, MaxWords> from {}; // The download that brings the word; OnTheCard: none yet; 0: it is there.
		std::array<uint8_t, MaxWords / 2u> pair {};

		// Calls f(index of the word, its address) for the table's words in the range.
		template <class F>
		void Words(uint64_t begin, uint64_t end, F&& f) const {
			for (uint32_t i = 0; i < count; i++) {
				const auto& read = reads[i];
				const auto  last = std::min(end, read.End());
				for (auto at = std::max(begin, read.address); at < last; at += 4u) {
					f(read.first + static_cast<uint32_t>((at - read.address) / 4u), at);
				}
			}
		}
	};

	// Time for questions: FrameNs of a thread's time for one kind of table in one frame. Where that is not enough, the next
	// frame begins somewhere else in the frame's tables, so that all of them have their turn.
	class Budget {
	public:
		static constexpr int32_t FrameNs = 3000, HintNs = 5, HeldNs = 20, AskNs = 180, CompareNs = 180, KeepNs = 500;
		// (One counter for all that is asked: this stands in front of each table a worker reads.)
		[[nodiscard]] bool Next(uint32_t frame) noexcept {
			if (frame == m_frame && m_left <= 0) {
				m_total++;
				return false;
			}
			if (frame != m_frame) {
				const uint32_t seen = m_total - m_first;
				m_start = m_total - m_yes != m_cut && seen != 0 ? (frame * 2654435761u >> 8u) % seen : 0u;
				m_cut   = m_total - m_yes;
				m_first = m_total;
				m_frame = frame;
				m_left  = FrameNs;
			}
			m_failed = false;
			if (m_total++ - m_first < m_start) {
				return false;
			}
			m_yes++;
			return true;
		}
		// How often there was no time, since the start.
		[[nodiscard]] uint32_t Skipped() const noexcept { return m_total - m_yes; }
		void Spend(int32_t ns) noexcept { m_left -= ns; }
		// The question had no end in the time there is.
		void               Fail() noexcept { m_failed = true; }
		[[nodiscard]] bool Failed() const noexcept { return m_failed; }

	private:
		uint32_t m_frame = UINT32_MAX, m_start = 0;
		uint32_t m_total = 0, m_yes = 0; // Tables, and those there was time for.
		uint32_t m_first = 0, m_cut = 0; // m_total, and Skipped, at the frame's start.
		int32_t  m_left   = 0;
		bool     m_failed = false;
	};
	// Time for what the card writes and what downloads bring, in one frame.
	class Work {
	public:
		static constexpr int32_t FrameNs = 4000, RangeNs = 2, WriteNs = 3, SpansNs = 70, WordNs = 3;
		[[nodiscard]] bool       Left(uint32_t frame) noexcept {
            if (frame != m_frame) {
                m_frame = frame;
                m_left  = FrameNs;
            }
            return m_left > 0;
		}
		void Spend(int32_t ns) noexcept { m_left -= ns; }

	private:
		uint32_t m_frame = UINT32_MAX;
		int32_t  m_left  = 0;
	};

	// What a fork worker used since its job began. As ForkDrawCounts: it counts when the draws stand, and is forgotten when
	// the window is dropped.
	class Lane {
	public:
		struct Place {
			uint32_t                                   kept = 0;
			std::array<std::array<uint32_t, Results>, 2> counts {};
		};
		std::array<Budget, 2> budgets;
		void NewFrame(uint32_t frame) noexcept {
			if (frame != m_frame) {
				m_frame  = frame;
				m_follow = MaxFollow;
			}
		}
		void               Count(Kind kind, Result result) noexcept { m_here.counts[kind][result]++; }
		[[nodiscard]] Place Here() const noexcept { return m_here; }
		void               Rollback(const Place& mark) noexcept {
            while (m_here.kept > mark.kept) {
                m_slots[--m_here.kept]->state.store(Free, std::memory_order_release);
            }
            m_drawn = std::min(m_drawn, mark.kept);
            m_here  = mark;
		}
		void Clear() noexcept {
			Rollback({});
			(void)TakeSkipped();
		}
		// The tables there was no time for since the last call.
		[[nodiscard]] std::array<uint32_t, 2> TakeSkipped() noexcept {
			std::array<uint32_t, 2> skipped {};
			for (uint32_t kind = 0; kind < skipped.size(); kind++) {
				skipped[kind]   = budgets[kind].Skipped() - m_skipped[kind];
				m_skipped[kind] = budgets[kind].Skipped();
			}
			return skipped;
		}
		void Keep(Slot& slot) noexcept {
			slot.unsure             = slot.unsure || (slot.kind == Registers && m_follow < 0);
			m_slots[m_here.kept++] = &slot;
		}

		// A draw was made: with all registers as they are now.
		void Drawn() noexcept {
			for (; m_drawn < m_here.kept; m_drawn++) {
				m_slots[m_drawn]->drawn = true;
			}
		}
		[[nodiscard]] bool Undrawn() const noexcept { return m_drawn < m_here.kept && m_follow >= 0; }
		// Registers are written behind a kept table, and no draw was made in between.
		void Overwritten(Space space, uint32_t first, uint32_t count) noexcept {
			Mark(space, [&](uint32_t reg) { return reg - first < count; });
		}
		// The same by another table. (`doubtful`: too long to look at each of its registers.)
		void Overwritten(Space space, std::span<const uint32_t> pairs) noexcept {
			if (!Undrawn()) {
				return;
			}
			std::bitset<1024> written;
			const bool        all = pairs.size() > MaxWords;
			for (size_t i = 0; i + 1u < pairs.size() && !all; i += 2u) {
				written.set(pairs[i] % 1024u);
			}
			Mark(space, [&](uint32_t reg) { return all || written[reg % 1024u]; }, all);
		}
		// Whatever registers the packet writes: a pair of this space may be written again.
		void Doubt(Space space) noexcept {
			Mark(space, [](uint32_t) { return true; }, true);
		}

	private:
		friend class OldTables;
		template <class F>
		void Mark(Space space, F&& written, bool doubtful = false) noexcept {
			for (uint32_t s = m_drawn; s < m_here.kept; s++) {
				m_follow -= static_cast<int32_t>(m_slots[s]->dwords / 2u);
			}
			if (m_follow < 0) { // No time to follow them, in this frame (Undrawn).
				for (uint32_t s = m_drawn; s < m_here.kept; s++) {
					m_slots[s]->unsure = true;
				}
				return;
			}
			for (uint32_t s = m_drawn; s < m_here.kept; s++) {
				auto& slot = *m_slots[s];
				if (slot.kind != Registers || slot.space != space) {
					continue;
				}
				for (uint32_t i = 0; i < slot.dwords / 2u; i++) {
					if (slot.pair[i] != Dead && written(slot.used[i * 2u] & 0xffffu)) {
						// (Packets for the user registers have forms that write none.)
						slot.pair[i] = doubtful || space == Space::User ? Doubtful : Dead;
					}
				}
			}
		}
		Place                                 m_here;
		std::array<uint32_t, 2>               m_skipped {};
		uint32_t                              m_drawn = 0, m_frame = UINT32_MAX;
		int32_t                               m_follow = MaxFollow;
		std::array<Slot*, size_t {Slots} * 2> m_slots {};
	};

	std::mutex mutex; // The slots' words. Only its owner fills a slot, or puts words that arrive into one.

	[[nodiscard]] uint32_t Frame() const noexcept { return m_frame.load(std::memory_order_relaxed); }
	void StartAt(uint32_t frame) noexcept { m_frame.store(frame, std::memory_order_relaxed); } // (For tests with several of these.)
	void Count(Kind kind, Result result, uint32_t n = 1) noexcept { m_counts[kind][result].fetch_add(n, std::memory_order_relaxed); }

	[[nodiscard]] uint64_t Counted(Kind kind, Result result) const noexcept { return m_counts[kind][result].load(std::memory_order_relaxed); }

	// Under the mutex: a free slot with the table in it; null: no room. The caller says which words are to come (`from`,
	// `missing`, `on_card`), and puts the others as they are in memory into `now`. Then it sets the state.
	[[nodiscard]] Slot* Take(const Use& use) noexcept {
		const auto dwords = use.Dwords();
		if (dwords > MaxWords || use.semantics_num > use.semantics.size()) {
			return nullptr;
		}
		for (uint32_t i = 0; i < Slots; i++) {
			auto& slot = m_slots[use.kind * Slots + i];
			if (slot.state.load(std::memory_order_acquire) != Free) {
				continue;
			}
			slot.kind          = use.kind;
			slot.space         = use.space;
			slot.drawn         = use.kind != Registers;
			slot.unsure        = false;
			slot.on_card       = 0;
			slot.lost.store(false, std::memory_order_relaxed);
			slot.count         = use.count;
			slot.dwords        = dwords;
			slot.reads         = use.reads;
			slot.semantics     = use.semantics;
			slot.semantics_num = use.semantics_num;
			std::copy_n(use.words, dwords, slot.used.begin());
			std::copy_n(use.words, dwords, slot.now.begin());
			std::fill_n(slot.from.begin(), dwords, 0u);
			slot.pair.fill(Live);
			return &slot;
		}
		return nullptr;
	}

	// Under the mutex: whether the download has arrived; and whether it has, or (token 0) one with these bytes, since that many
	// writes into guest memory. (Only the last ones are known: a table whose download is older waits in vain, and is then
	// counted as never-arrived.)
	[[nodiscard]] bool HasArrived(uint32_t token) const noexcept {
		return std::any_of(m_arrivals.begin(), m_arrivals.end(), [&](const auto& a) { return a.token == token && token != 0; });
	}
	[[nodiscard]] bool ArrivedSince(uint32_t token, uint64_t address, uint64_t backing_writes) const noexcept {
		return std::any_of(m_arrivals.begin(), m_arrivals.end(), [&](const Arrival& a) {
			return a.token != 0 && a.backing_writes > backing_writes && (token == 0 || a.token == token) &&
			       (token != 0 || std::any_of(a.ranges.begin(), a.ranges.begin() + a.ranges_num,
			                   [&](const auto& r) { return address >= r.first && address < r.second; }));
		});
	}

	// Any thread, behind the publication of a download, while its bytes are at hand. at(i) is one of its `count` ranges:
	// {address, size, data}. `own`: this is the GPU thread. (It waits for the lock here, as whoever publishes. Its other owners
	// are workers, for as long as it takes to fill a slot, and other publishers.)
	template <class At>
	void Arrived(uint64_t token, uint64_t backing_writes, size_t count, bool own, At&& at) {
		if (own && !m_own_work.Left(Frame())) {
			if (m_own_lost != Frame()) { // Once a frame. One kept later in it waits in vain: never-arrived.
				m_own_lost = Frame();
				LoseWaiting();
			}
			return;
		}
		const std::lock_guard lock(mutex);
		auto&                 work = own ? m_own_work : m_other_work;
		if (!work.Left(Frame())) {
			LoseWaiting();
			return;
		}
		auto& arrival = m_arrivals[m_next_arrival++ % m_arrivals.size()];
		arrival = {.token = static_cast<uint32_t>(token), .backing_writes = backing_writes, .ranges_num = 0, .ranges = {}};
		for (size_t i = 0; i < std::min(count, arrival.ranges.size()); i++) {
			const auto [address, size, data]     = at(i);
			arrival.ranges[arrival.ranges_num++] = {address, address + size};
		}
		const Spans spans(m_slots, Waits);
		work.Spend(Work::SpansNs);
		for (size_t i = 0; i < count && spans.count != 0; i++) {
			const auto [address, size, data] = at(i);
			int32_t cost                     = Work::RangeNs;
			spans.Touched(address, address + size, cost, [&, address = address, size = size, data = data](Slot& slot) {
				uint32_t came = 0;
				slot.Words(address, address + size, [&](uint32_t w, uint64_t word) {
					cost += Work::WordNs;
					if (slot.from[w] == static_cast<uint32_t>(token)) {
						std::copy_n(data + (word - address), 4u, reinterpret_cast<uint8_t*>(&slot.now[w]));
						slot.from[w] = 0;
						came++;
					}
				});
				slot.missing.fetch_sub(came, std::memory_order_release);
			});
			work.Spend(cost);
			if (i + 1u < count && !work.Left(Frame())) {
				LoseWaiting();
				return;
			}
		}
	}

	// --- GPU thread ---
	// The worker's draws stand: its tables wait for their bytes. `last`: its registers are the GPU thread's now.
	// `log_end`: how much the card's write log holds.
	void Commit(Lane& lane, bool last, uint64_t log_end) noexcept {
		const auto skipped = lane.TakeSkipped();
		for (uint32_t kind = 0; kind < skipped.size(); kind++) {
			lane.m_here.counts[kind][NotLookedAt] += skipped[kind];
		}
		for (uint32_t kind = 0; kind < lane.m_here.counts.size(); kind++) {
			for (uint32_t r = 0; r < Results; r++) {
				if (lane.m_here.counts[kind][r] != 0) {
					Count(static_cast<Kind>(kind), static_cast<Result>(r), lane.m_here.counts[kind][r]);
				}
			}
		}
		for (uint32_t i = 0; i < lane.m_here.kept; i++) {
			auto& slot = *lane.m_slots[i];
			if (slot.drawn || last) {
				Wait(slot, log_end);
			} else {
				slot.state.store(Free, std::memory_order_release); // Nobody drew with it, and nobody will.
			}
		}
		lane.m_here  = {};
		lane.m_drawn = 0;
	}
	void Wait(Slot& slot, uint64_t log_end) noexcept {
		if (!OnCardWaits()) {
			m_log_seen = log_end;
		}
		slot.log_from = log_end;
		slot.frame    = Frame();
		m_holding += slot.on_card != 0 ? 1u : 0u;
		slot.state.store(Waiting, std::memory_order_release);
	}
	// Whether a kept table has words that no download is on its way for. Then the card's later writes matter.
	[[nodiscard]] bool OnCardWaits() const noexcept { return m_holding != 0; }
	// What the card's log has got since the last look. `at(i)`: entry i, its number counted from the start of the game;
	// `begin`: the oldest that is still there. False: not all of it was looked at.
	template <class At>
	bool FollowLog(uint64_t begin, uint64_t end, At&& at) noexcept {
		if (m_log_seen < begin) {
			ForgetOnCard(); // What was in between, nobody knows.
			m_log_seen = end;
			return true;
		}
		const Spans spans(m_slots, Holds);
		uint64_t    by_address = 0; // The last store by address, plus 1.
		m_own_work.Spend(Work::SpansNs);
		for (; m_log_seen < end && m_own_work.Left(Frame()); m_log_seen++) {
			const auto& write = at(m_log_seen);
			int32_t     cost  = Work::WriteNs;
			if (write.end == UINT64_MAX) {
				by_address = m_log_seen + 1u; // Anywhere.
			} else {
				spans.Touched(write.begin, write.end, cost, [&](Slot& slot) {
					if (Holds(slot) && slot.log_from <= m_log_seen) {
						Settle(slot, NeverArrived); // A download brings the later bytes now.
					}
				});
			}
			m_own_work.Spend(cost);
		}
		for (auto& slot: m_slots) {
			if (by_address != 0 && Holds(slot) && by_address > slot.log_from) {
				slot.unsure = true;
			}
		}
		return m_log_seen == end;
	}
	void DoubtOnCard() noexcept {
		for (auto& slot: m_slots) {
			if (Holds(slot)) {
				slot.unsure = true;
			}
		}
	}
	void ForgetOnCard() noexcept { // There was no time to follow them.
		for (auto& slot: m_slots) {
			if (Holds(slot)) {
				Settle(slot, NotKept);
			}
		}
	}
	// A download of these ranges is recorded, behind FollowLog.
	template <class Ranges>
	void DownloadRecorded(uint64_t token, const Ranges& ranges) noexcept {
		const std::unique_lock lock(mutex, std::try_to_lock);
		const Spans            spans(m_slots, Holds);
		m_own_work.Spend(Work::SpansNs);
		for (const auto& [address, size]: ranges) {
			if (!m_own_work.Left(Frame())) {
				ForgetOnCard();
				return;
			}
			int32_t cost = Work::RangeNs;
			spans.Touched(address, address + size, cost, [&, address = address, size = size](Slot& slot) {
				if (!Holds(slot)) {
					return;
				}
				if (!lock) {
					Settle(slot, NotKept);
					return;
				}
				slot.Words(address, address + size, [&](uint32_t i, uint64_t) {
					cost += Work::WordNs;
					if (slot.from[i] == OnTheCard) {
						slot.from[i] = static_cast<uint32_t>(token);
						m_holding -= --slot.on_card == 0 ? 1u : 0u;
					}
				});
			});
			m_own_work.Spend(cost);
		}
	}
	// Once a frame: says what came out, and prints the line. Behind FollowLog.
	void Tick() {
		uint32_t compared = 0;
		for (uint32_t i = 0; i < m_slots.size(); i++) {
			auto& slot = m_slots[(Frame() + i) % m_slots.size()];
			if (slot.state.load(std::memory_order_acquire) != Waiting) {
				continue;
			}
			if (slot.missing.load(std::memory_order_acquire) == 0) {
				if (compared++ < MaxCompare) {
					Settle(slot, Compare(slot));
				}
			} else if (slot.lost.load(std::memory_order_acquire)) {
				Settle(slot, NotKept);
			} else if (Frame() - slot.frame >= WaitFrames) {
				Settle(slot, NeverArrived);
			}
		}
		m_frame.fetch_add(1, std::memory_order_relaxed);
		if (const auto now = std::chrono::steady_clock::now(); now - m_printed >= std::chrono::seconds(5)) {
			m_printed       = now;
			const auto line = Line();
			std::fflush(stdout);
			std::fwrite(line.data(), 1, line.size(), stdout);
			std::fflush(stdout);
		}
	}
	// The log line, and the counts start again.
	[[nodiscard]] std::string Line() {
		static constexpr std::array<const char*, Kinds> Names {"registers", "worker-vertices", "own-look-ahead-vertices"};
		std::string                                     line = "old-bytes:";
		for (uint32_t kind = 0; kind < Shown; kind++) {
			std::array<uint64_t, Results> n {};
			for (uint32_t r = 0; r < Results; r++) {
				n[r] = m_counts[kind][r].exchange(0, std::memory_order_relaxed);
			}
			char text[320];
			std::snprintf(text, sizeof(text),
			              "%s %s changed=%" PRIu64 " same=%" PRIu64 " never-arrived=%" PRIu64 " unsure=%" PRIu64 " not-kept=%" PRIu64
			              " looked-at=%" PRIu64 " not-looked-at=%" PRIu64,
			              kind != 0 ? " |" : "", Names[kind], n[Changed], n[Same], n[NeverArrived], n[Unsure], n[NotKept], n[LookedAt],
			              n[NotLookedAt]);
			line += text;
			if (kind == Registers && n[Unbacked] != 0) {
				line += " read-in-place=" + std::to_string(n[Unbacked]);
			}
		}
		const auto waiting = std::count_if(m_slots.begin(), m_slots.end(), [](const auto& s) { return s.state.load() == Waiting; });
		return line + " | waiting=" + std::to_string(waiting) + "\n";
	}

	[[nodiscard]] static Result Compare(const Slot& slot) noexcept {
		return slot.kind == Registers ? CompareRegisters(slot) : CompareVertices(slot);
	}

private:
	static bool Holds(const Slot& slot) noexcept { return slot.state.load(std::memory_order_acquire) == Waiting && slot.on_card != 0; }
	static bool Waits(const Slot& slot) noexcept {
		return slot.state.load(std::memory_order_acquire) != Free && slot.missing.load(std::memory_order_relaxed) != 0;
	}
	void LoseWaiting() noexcept {
		for (auto& slot: m_slots) {
			if (Waits(slot)) {
				slot.lost.store(true, std::memory_order_release);
			}
		}
	}
	// Where the tables are that `which` is true of.
	struct Spans {
		struct Span {
			uint64_t begin = 0, end = 0;
			Slot*    slot  = nullptr;
		};
		std::array<Span, size_t {Kinds} * Slots * 2u> all;
		uint32_t                                      count = 0;
		uint64_t                                      begin = UINT64_MAX, end = 0; // Around all of them.
		template <class Which>
		Spans(std::array<Slot, size_t {Kinds} * Slots>& slots, Which&& which) noexcept {
			for (auto& slot: slots) {
				for (uint32_t i = 0; i < slot.count && which(slot); i++) {
					all[count++] = {slot.reads[i].address, slot.reads[i].End(), &slot};
					begin        = std::min(begin, slot.reads[i].address);
					end          = std::max(end, slot.reads[i].End());
				}
			}
		}
		// Calls f(slot) for each table in the range, once.
		template <class F>
		void Touched(uint64_t from, uint64_t to, int32_t& cost, F&& f) const {
			if (from >= end || to <= begin) {
				return;
			}
			cost += static_cast<int32_t>(count);
			const Slot* last = nullptr;
			for (uint32_t i = 0; i < count; i++) {
				if (all[i].begin < to && from < all[i].end && all[i].slot != last) {
					last = all[i].slot;
					f(*all[i].slot);
				}
			}
		}
	};
	void Settle(Slot& slot, Result result) noexcept {
		Count(slot.kind, result);
		m_holding -= slot.on_card != 0 ? 1u : 0u;
		slot.on_card = 0;
		slot.state.store(Free, std::memory_order_release);
	}

	// Whether a pair of an indirect register table does nothing in this emulator: the offsets that write no register
	// (IndirectRegistersKnown), and the registers whose handlers in pm4Handlers.cpp throw the value away.
	static bool ThrownAway(Space space, uint32_t reg) noexcept {
		const auto among = [offset = reg & 0x8fffffffu](std::initializer_list<uint32_t> list) {
			return std::find(list.begin(), list.end(), offset) != list.end();
		};
		const auto offset = reg & 0x8fffffffu;
		switch (space) {
			case Space::Context:
				return reg == UINT32_MAX || offset >= Pm4::CX_NUM ||
				       among({Pm4::CX_NOP, Pm4::CB_DCC_CONTROL, Pm4::TA_BC_BASE_ADDR, Pm4::TA_BC_BASE_ADDR_HI, Pm4::PA_SU_POINT_SIZE,
				              Pm4::PA_SU_POINT_MINMAX, Pm4::SPI_TMPRING_SIZE, Pm4::VGT_DRAW_PAYLOAD_CNTL, Pm4::VGT_PRIMITIVEID_RESET,
				              Pm4::PA_CL_OBJPRIM_ID_CNTL, Pm4::PA_SC_FOV_WINDOW_LR, Pm4::PA_SC_FOV_WINDOW_TB, Pm4::PA_SC_FSR_ENABLE,
				              Pm4::FSR_RECURSIONS0, Pm4::FSR_RECURSIONS1, Pm4::PA_SC_MODE_CNTL_1, Pm4::PA_SC_AA_MASK_X0Y0_X1Y0,
				              Pm4::PA_SC_AA_MASK_X0Y1_X1Y1, Pm4::PA_SU_VTX_CNTL, Pm4::PS_SHADER_SAMPLE_EXCLUSION_MASK,
				              Pm4::PA_SC_BINNER_CNTL_0, Pm4::PA_SC_BINNER_CNTL_1, Pm4::PA_SC_CONSERVATIVE_RASTERIZATION_CNTL});
			case Space::Shader:
				return reg == UINT32_MAX || offset - Pm4::SPI_SHADER_USER_ACCUM_PS_0 < 4u ||
				       offset - Pm4::SPI_SHADER_USER_ACCUM_ESGS_0 < 4u || offset - Pm4::SPI_SHADER_USER_ACCUM_LSHS_0 < 4u ||
				       offset - Pm4::COMPUTE_USER_ACCUM_0 < 4u ||
				       among({Pm4::SH_NOP, Pm4::SPI_SHADER_PACE_ID_PS, Pm4::SPI_GRAPHICS_SHADER_CONTROL_PS, Pm4::SPI_SHADER_PACE_ID_GS,
				              Pm4::SPI_SHADER_PGM_RSRC4_GS, 0x0cau, Pm4::SPI_GRAPHICS_SHADER_CONTROL_GS, Pm4::SPI_SHADER_PGM_CHKSUM_HS,
				              Pm4::SPI_SHADER_PGM_RSRC4_HS, Pm4::SPI_GRAPHICS_SHADER_CONTROL_HS, Pm4::COMPUTE_PACE_ID});
			default:
				return among({Pm4::UC_NOP, Pm4::UC_PARAMETER_OVERSUBSCRIPTION, Pm4::TEXTURE_GRADIENT_FACTORS, Pm4::TEXTURE_GRADIENT_CONTROL,
				              Pm4::IA_MULTI_VGT_PARAM, Pm4::TA_CS_BC_BASE_ADDR, Pm4::TA_CS_BC_BASE_ADDR_HI, Pm4::GE_STEREO_CNTL});
		}
	}
	// Registers that only dispatches look at.
	static bool OfCompute(Space space, uint32_t reg) noexcept {
		return space == Space::Shader && (reg & 0x8fffffffu) >= 0x200u && (reg & 0x8fffffffu) < Pm4::SH_NOP;
	}

	static Result CompareRegisters(const Slot& slot) noexcept {
		std::bitset<0x4000> behind; // Written by a later pair of the table: of several values the last one stays.
		bool                differs = false, sure = !slot.unsure && slot.drawn, changed = false;
		for (uint32_t i = slot.dwords / 2u; i-- > 0;) {
			const uint32_t reg = slot.used[i * 2u], value = slot.used[i * 2u + 1u];
			const bool     last = !behind[reg % behind.size()];
			behind.set(reg % behind.size());
			if (slot.now[i * 2u] != reg) {
				differs = true;
				sure    = false; // Another register, whose value was perhaps the same before.
			} else if (slot.now[i * 2u + 1u] != value && slot.pair[i] != Dead && last && !ThrownAway(slot.space, reg)) {
				differs = true;
				changed = changed || (slot.pair[i] == Live && !OfCompute(slot.space, reg));
			}
		}
		return !differs ? Same : changed && sure ? Changed : Unsure;
	}
	// Whether each attribute the shader uses comes out the same (as ShaderApplyAttribSemantics makes it of the two tables):
	// its buffer's address with the offset, stride and count, its format, and what counts it up.
	static Result CompareVertices(const Slot& slot) noexcept {
		bool changed = false;
		// The buffers' table was read from the first buffer used on.
		uint32_t first = UINT32_MAX;
		for (uint32_t s = 0; s < slot.semantics_num && slot.semantics[s] < slot.reads[0].dwords; s++) {
			first = std::min(first, slot.used[slot.reads[0].first + slot.semantics[s]] & 0x1fu);
		}
		for (uint32_t s = 0; s < slot.semantics_num; s++) {
			const auto at = slot.semantics[s];
			if (at >= slot.reads[0].dwords || slot.count < 2) {
				return Unsure;
			}
			const auto make = [&](const std::array<uint32_t, MaxWords>& words, std::array<uint64_t, 4>& out) {
				const auto attribute = words[slot.reads[0].first + at];
				const auto index     = attribute & 0x1fu;
				if (index < first || (index - first + 1u) * 4u > slot.reads[1].dwords) {
					return false; // One that was not read.
				}
				const auto* buffer = &words[slot.reads[1].first + (index - first) * 4u];
				const auto  format = (attribute >> 5u) & 0x1ffu;
				const auto  channels = (format & 3u) + 1u;
				const auto  selected = 4u | (channels > 1u ? 5u << 3u : 0u) | (channels > 2u ? 6u << 6u : 0u) | (channels > 3u ? 7u << 9u : 1u << 9u);
				const auto  last     = format != 0 ? (buffer[3] & ~0x7ffffu) | ((format >> 2u) << 12u) | selected : buffer[3];
				out = {((buffer[0] | (uint64_t {buffer[1] & 0xffffu} << 32u)) + ((attribute >> 14u) & 0xfffu)) & 0xffffffffffffull,
				       buffer[1] >> 16u, buffer[2], last | (uint64_t {(attribute >> 26u) & 1u} << 32u)};
				return true;
			};
			std::array<uint64_t, 4> used {}, now {};
			if (!make(slot.used, used) || !make(slot.now, now)) {
				return Unsure;
			}
			changed = changed || used != now;
		}
		return !changed ? Same : slot.unsure ? Unsure : Changed;
	}

	struct Arrival {
		uint32_t                                     token = 0;
		uint64_t                                     backing_writes = 0;
		uint32_t                                     ranges_num = 0;
		std::array<std::pair<uint64_t, uint64_t>, 8> ranges {};
	};
	std::array<Slot, size_t {Kinds} * Slots>                         m_slots;
	std::array<Arrival, 32>                                          m_arrivals {};
	uint32_t                                                         m_next_arrival = 0;
	uint64_t                                                         m_log_seen     = 0;
	uint32_t                                                         m_holding      = 0; // Kept tables that Holds is true of. GPU thread.
	uint32_t                                                         m_own_lost     = UINT32_MAX;
	Work                                                             m_own_work;         // The GPU thread's;
	Work                                                             m_other_work;       // all others', under the mutex.
	std::atomic<uint32_t>                                            m_frame {0};
	std::array<std::array<std::atomic<uint64_t>, Results>, Kinds>    m_counts {};
	std::chrono::steady_clock::time_point                            m_printed = std::chrono::steady_clock::now();
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_OLDTABLES_H_
