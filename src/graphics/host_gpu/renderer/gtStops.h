// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTSTOPS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTSTOPS_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace Libs::Graphics {

class BufferCache;

// With KYTY_GT_WHERE: how often would a first stage in front of the GPU thread have to stop at a table? Nothing changes: this
// only counts, on today's one thread, by comparing addresses. No table is read for it and no lock is taken. It pretends that the
// thread that owns the caches is Queue items (draws, compute steps, flushes, labels ...) behind the point where the packets are
// read. A table that is read there may be written by an item that still waits, or by one that was recorded and whose bytes are
// still on the card. The log's "gt-stops: " line, for each frame:
//   stops=   how often a first stage that knows the bytes each item writes would have to wait: a table with a byte that an item in
//            the queue writes, or that is on the card and not in memory. One stop empties the queue and brings the table's pages, so
//            what that covers is no second stop. First all, then those at each kind of table:
//   regs=    lists of registers;  vertex=  a draw's vertex tables;  shader=  the tables that name the resources of the shaders of
//            draws and compute steps. Each is the number of tables read, and of these ("hits", not stops: bytes/page only)
//     queue=   those that an item in the queue writes: the table's bytes / else, only other bytes of its memory pages
//     card=    of the rest, those on the card: a byte of the table / else, only its page is held for the card
//   writes=  ranges the card was given to write;  by-address=  compute steps that write wherever they like: nobody knows
//            whether these hit a table, so they are in none of the numbers above
//   looked=  the part of all items that was looked at, in percent. (12k: 12,000.)
// Not counted at all: other reads that a first stage might do too early (the arguments of indirect draws and steps, the
// values the game's waits ask for, indices), and writes to storage images and render targets. On the other side a "write" is the
// range that the game bound for writing; the engine does not know which bytes of it a shader really stores to. So the
// numbers are neither an upper nor a lower limit for all stops.
//
// The card's writes are the engine's own log (BufferCache::m_gpu_writes) and what is on the card is its own answer
// (BufferCache::FindNewestBytesForked, made for "old-bytes:"). New here is only how long that log was when each item began, and
// the small writes that this thread makes itself (WRITE_DATA, labels), which that log does not have.
// A stop depends on the one before it, so tables cannot be picked one by one. Instead whole stretches of the stream are looked
// at: Queue items are only noted, for the queue that the first look needs; at the next Queue items it looks and does not count
// (to know the last stop); then Stretch items count. The gap to the next stretch is drawn by chance, so that no frame's work and
// no work that comes every few frames can keep step with it. KYTY_GT_WHERE=2: everything counts, from the first item on.

// GPU thread: GtStops::Looking, for code that other threads run, too.
inline constinit thread_local bool t_gt_looking = false;

class GtStops {
public:
	static constexpr uint64_t Queue     = 256;
	static constexpr uint64_t PageBytes = 4096;
	static constexpr uint64_t Stretch = 768, MeanGap = 300'000; // Items.
	static constexpr uint32_t MaxSteps = 150'000; // Writes compared in a stretch; one that needs more ends early.
	enum Table : uint32_t { Registers, Vertices, Shaders, Tables };
	enum Hit : uint32_t { QueueBytes, CardBytes, QueuePage, CardPage, Hits, InMemory = Hits };
	enum class Card : uint32_t { InMemory, OnHeldPage, OnTheCard }; // As BufferCache::NewestBytes.

	struct Count {
		std::array<uint64_t, Tables>                   read {}, stops {};
		std::array<std::array<uint64_t, Hits>, Tables> hits {};
		uint64_t                                       items = 0, writes = 0, by_address = 0; // Of the stretches, as all above.
		uint64_t                                       all_items = 0, frames = 0;             // Of the whole stream.
	};

	// The tables of a fork worker's part of a run. It only notes them; the GPU thread looks when the draws stand.
	class Worker {
	public:
		struct Read {
			Table    table   = Registers;
			uint64_t address = 0, bytes = 0;
			uint32_t draw    = 0; // Draws of this part in front of it.
		};
		// GPU thread, in front of the job.
		void Begin(const GtStops& stops) noexcept {
			Clear();
			m_on = stops.Looking();
		}
		// The worker.
		[[nodiscard]] bool   On() const noexcept { return m_on; }
		void                 Note(Table table, uint64_t address, uint64_t bytes, uint32_t draw) { m_reads.push_back({table, address, bytes, draw}); }
		[[nodiscard]] size_t Here() const noexcept { return m_reads.size(); }
		void                 Rollback(size_t place) { m_reads.resize(place); }
		void                 Clear() noexcept {
            m_reads.clear();
            m_on = false;
		}

	private:
		friend class GtStops;
		std::vector<Read> m_reads;
		bool              m_on = false;
	};

	// --- GPU thread ---
	void Start(bool all, uint32_t seed) noexcept {
		m_random  = seed | 1u;
		m_all     = all;
		m_started = true;
		m_item    = 0;
		Enter(all ? Counting : Idle);
		if (all) {
			m_idle = 0;
			Begin(0);
		}
	}
	void Stop() noexcept {
		m_started = false;
		CountIdle();
		Enter(Idle);
		m_idle = m_idle_from = UINT64_MAX;
	}
	[[nodiscard]] bool     Logging() const noexcept { return m_phase != Idle; }
	[[nodiscard]] bool     Looking() const noexcept { return m_phase >= Warming; }
	[[nodiscard]] uint64_t NextItem() const noexcept { return m_item + 1u; }

	// The next `count` items begin. True: call Items for them. (Most of the time this is all that is done for an item.)
	[[nodiscard]] bool Due(uint64_t count = 1) noexcept {
		if (m_idle > count) [[likely]] {
			m_idle -= count;
			return false;
		}
		return m_started;
	}
	template <class Log>
	void Items(const Log& log, uint64_t count = 1) noexcept {
		if (m_phase == Idle) {
			CountIdle();
			m_idle = 0;
			Begin(log.End());
			Enter(Noting);
		} else if (m_left == 0) {
			Enter(m_phase == Noting ? Warming : m_phase == Warming ? Counting : Idle);
			if (m_phase == Idle) {
				m_now.all_items += count;
				return;
			}
		}
		m_now.all_items += count;
		TakeIn(log);
		for (uint64_t i = 0; i < count; i++) {
			m_log_at[++m_item % m_log_at.size()] = log.End();
			if (m_item % Queue == 0) { // The other half forgets what has left the queue by now.
				m_half ^= 1u;
				m_pages[m_half].reset();
				m_large[m_half].count = 0;
			}
		}
		m_now.items += m_phase == Counting ? count : 0u;
		m_left -= m_all ? 0u : std::min(m_left, count);
	}
	// The item that began last writes this itself, while its packet is read.
	void OwnWrite(uint64_t address, uint64_t bytes) noexcept {
		if (Logging() && bytes != 0) {
			m_own[m_own_count++ % m_own.size()] = {address, address + bytes, m_item};
			Filter(address, address + bytes);
		}
	}
	// A frame ends.
	void NextFrame() noexcept {
		if (m_started) {
			CountIdle();
			m_now.frames++;
			Publish();
		}
	}

	// While Looking: looks at a table that `item` needs. Log: From(), End() and At(i), the engine's writes i from From() to End();
	// `card()`: where the table's newest bytes are.
	template <class Log, class Where>
	Hit Look(Table table, uint64_t address, uint64_t bytes, uint64_t item, const Log& log, Where&& card) noexcept {
		TakeIn(log);
		const auto end        = address + bytes;
		const auto page_begin = address & ~(PageBytes - 1u), page_end = (end + PageBytes - 1u) & ~(PageBytes - 1u);
		// The log's length when this item began.
		const auto to = item <= m_item ? m_log_at[item % m_log_at.size()] : log.End();
		bool       hit = false, page = false, since = false; // `since`: written by an item behind the last stop.
		if (MayBeWritten(page_begin, page_end)) {
			// In front of `item` wait the items item - Queue .. item - 1.
			const auto oldest = std::max(item - std::min(item, Queue), m_first_item);
			const auto look   = [&](uint64_t begin, uint64_t last) {
				page = page || (begin < page_end && page_begin < last);
				return begin < end && address < last;
			};
			if (oldest <= m_item) {
				const auto from = std::max(oldest == m_first_item ? m_log_from : m_log_at[oldest % m_log_at.size()], log.From());
				for (auto i = to; i > from && !hit; i--) {
					if (const auto& write = log.At(i - 1u); write.end != UINT64_MAX && look(write.begin, write.end)) { // (Not one by address.)
						hit   = true;
						since = i - 1u >= m_stop_log;
					}
					m_steps++;
				}
				for (uint64_t i = 0; i < std::min<uint64_t>(m_own_count, m_own.size()) && !since; i++) {
					const auto& write = m_own[(m_own_count - 1u - i) % m_own.size()];
					if (write.item < oldest) {
						break;
					}
					if (write.item < item && look(write.begin, write.end)) {
						hit   = true;
						since = write.item >= m_stop_item;
						break;
					}
				}
			}
		}
		const auto where  = since ? Card::InMemory : card();
		const auto result = hit                          ? QueueBytes
		                    : where == Card::OnTheCard   ? CardBytes
		                    : page                       ? QueuePage
		                    : where == Card::OnHeldPage  ? CardPage
		                                                 : InMemory;
		const bool stop = since || (where == Card::OnTheCard && !Brought(address, end, to, log));
		if (stop) {
			m_stop_item = item;
			m_stop_log  = to;
			for (auto p = page_begin; p < page_end && p - page_begin < m_brought.size() * PageBytes; p += PageBytes) {
				m_brought[(p / PageBytes) % m_brought.size()] = {p, to};
			}
		}
		if (m_phase == Counting) {
			m_now.read[table]++;
			m_now.stops[table] += stop ? 1u : 0u;
			if (result != InMemory) {
				m_now.hits[table][result]++;
			}
		}
		if (m_steps > MaxSteps && !m_all) [[unlikely]] {
			m_left = 0;
		}
		return result;
	}
	// Whether the card was given the table's pages to write since this item began.
	template <class Log>
	[[nodiscard]] bool WrittenSince(uint64_t address, uint64_t bytes, uint64_t item, const Log& log) const noexcept {
		return Written(address & ~(PageBytes - 1u), (address + bytes + PageBytes - 1u) & ~(PageBytes - 1u), m_log_at[item % m_log_at.size()], log.End(), log);
	}
	// A worker's draws stand: `begun` items of the window are in front of its part. `look`: as Look(table, address, bytes, item).
	template <class F>
	void Commit(Worker& worker, uint64_t begun, F&& look) {
		if (worker.m_on && Looking()) {
			for (const auto& read: worker.m_reads) {
				look(read.table, read.address, read.bytes, m_item + 1u + begun + read.draw);
			}
		}
		worker.Clear();
	}
	[[nodiscard]] const Count& Now() const noexcept { return m_now; } // Of all looked at so far.

	// --- The looking thread (gtWhere.cpp) ---
	class Report {
	public:
		// The log line for what came since the last call.
		[[nodiscard]] std::string Line(const GtStops& stops) {
			const Count now = stops.Published();
			Count       n   = now;
			{
				std::array<uint64_t, Numbers> last {};
				Each(m_last, [&last](size_t i, uint64_t v) { last[i] = v; });
				Each(n, [&last](size_t i, uint64_t& v) { v -= last[i]; });
			}
			m_last = now;

			// From the items looked at to all items of a frame.
			const auto scale = n.items != 0 ? static_cast<double>(n.all_items) / static_cast<double>(n.items) / static_cast<double>(std::max<uint64_t>(n.frames, 1)) : 0.0;
			const auto each  = [&](uint64_t count) { return Number(static_cast<double>(count) * scale); };
			const bool log   = stops.m_has_log.load(std::memory_order_relaxed);
			const auto known = [&](uint64_t count) { return log ? each(count) : "?"; };
			std::string line = "gt-stops: stops=" + known(n.stops[Registers] + n.stops[Vertices] + n.stops[Shaders]);
			for (uint32_t t = 0; t < Tables; t++) {
				static constexpr std::array<const char*, Tables> Names {" | regs=", " | vertex=", " | shader="};
				const auto& hits = n.hits[t];
				line += Names[t] + each(n.read[t]) + " stops=" + known(n.stops[t]) + " queue=" + known(hits[QueueBytes]) + "/" + known(hits[QueuePage]) +
				        " card=" + each(hits[CardBytes]) + "/" + each(hits[CardPage]);
			}
			char looked[32];
			std::snprintf(looked, sizeof(looked), "%.2f", n.all_items != 0 ? 100.0 * static_cast<double>(n.items) / static_cast<double>(n.all_items) : 0.0);
			return line + " | writes=" + known(n.writes) + " by-address=" + known(n.by_address) + " looked=" + looked + "\n";
		}

	private:
		static std::string Number(double value) {
			char text[32];
			std::snprintf(text, sizeof(text), value < 9.95 ? "%.1f" : value < 9999.5 ? "%.0f" : "%.0fk", value < 9999.5 ? value : value / 1000.0);
			return text;
		}
		Count m_last;
	};
	// Whether the engine keeps its log of the card's writes at all (it does with KYTY_READBACK_QUEUE on a card that has the queue).
	void HasLog(bool has) noexcept { m_has_log.store(has, std::memory_order_relaxed); }

private:
	enum Phase : uint32_t { Idle, Noting, Warming, Counting };

	static constexpr size_t Numbers = Tables * (2u + Hits) + 5u;
	template <class C, class F>
	static void Each(C& count, F&& f) {
		size_t i = 0;
		for (uint32_t t = 0; t < Tables; t++) {
			f(i++, count.read[t]);
			f(i++, count.stops[t]);
			for (auto& hits: count.hits[t]) {
				f(i++, hits);
			}
		}
		for (auto* n: {&count.items, &count.writes, &count.by_address, &count.all_items, &count.frames}) {
			f(i++, *n);
		}
	}
	void Publish() noexcept {
		Each(m_now, [this](size_t i, uint64_t n) { m_published[i].store(n, std::memory_order_relaxed); });
	}
	[[nodiscard]] Count Published() const noexcept {
		Count count;
		Each(count, [this](size_t i, uint64_t& n) { n = m_published[i].load(std::memory_order_relaxed); });
		return count;
	}

	void Enter(Phase phase) noexcept {
		m_phase      = phase;
		t_gt_looking = Looking();
		if (phase == Idle) { // 1 to 2 * m_gap - 1, by xorshift32.
			m_random ^= m_random << 13u;
			m_random ^= m_random >> 17u;
			m_random ^= m_random << 5u;
			m_idle = m_idle_from = 1u + m_random % (2u * m_gap - 1u);
		} else {
			m_left = phase == Counting ? Stretch : Queue;
		}
	}
	// The items since the last time, while nothing is looked at.
	void CountIdle() noexcept {
		if (m_idle != 0) {
			m_now.all_items += m_idle_from - m_idle;
			m_idle_from = m_idle;
		}
	}
	// A stretch begins: nothing in front of it is known.
	void Begin(uint64_t log_end) noexcept {
		m_log_from = m_taken_in = m_stop_log = log_end;
		m_first_item = m_stop_item = m_item + 1u;
		m_own_count                = 0;
		m_steps                    = 0;
		m_pages                    = {};
		m_large                    = {};
		m_brought                  = {};
	}

	// Whether a write in this part of the log (by address: none) has a byte of the range.
	template <class Log>
	static bool Written(uint64_t begin, uint64_t end, uint64_t from, uint64_t to, const Log& log) noexcept {
		for (auto i = std::max(from, log.From()); i < to; i++) {
			if (const auto& write = log.At(i); write.end != UINT64_MAX && write.begin < end && begin < write.end) {
				return true;
			}
		}
		return false;
	}
	// Whether earlier stops have brought all that is on the card of this table into memory.
	template <class Log>
	[[nodiscard]] bool Brought(uint64_t address, uint64_t end, uint64_t to, const Log& log) const noexcept {
		for (auto p = address & ~(PageBytes - 1u); p < end; p += PageBytes) {
			const auto& brought = m_brought[(p / PageBytes) % m_brought.size()];
			if (brought.page != p || p == 0 || Written(std::max(p, address), std::min(p + PageBytes, end), brought.log, to, log)) {
				return false;
			}
		}
		return true;
	}

	// A filter in front of the comparison with each write of the queue: most tables are on pages that nobody writes. Two halves,
	// each for Queue items: what is in the queue is in one of them, with some that has left it.
	static constexpr size_t PageBits = 16384;
	static size_t           PageBit(uint64_t page) noexcept { return (page * 0x9e3779b97f4a7c15ull) >> 50u; }
	struct Large {
		std::array<std::pair<uint64_t, uint64_t>, 32> ranges {};
		uint32_t                                      count = 0;
	};
	void Filter(uint64_t begin, uint64_t end) noexcept {
		const auto first = begin / PageBytes, last = (end - 1u) / PageBytes;
		if (end <= begin) {
			return;
		}
		if (last - first >= 32u) { // (A full list: everything may be written.)
			auto& large = m_large[m_half];
			if (large.count == large.ranges.size()) {
				large.ranges[0] = {0, UINT64_MAX};
			} else {
				large.ranges[large.count++] = {first * PageBytes, (last + 1u) * PageBytes};
			}
			return;
		}
		for (auto p = first; p <= last; p++) {
			m_pages[m_half].set(PageBit(p));
		}
	}
	[[nodiscard]] bool MayBeWritten(uint64_t page_begin, uint64_t page_end) const noexcept {
		for (uint32_t half = 0; half < 2; half++) {
			for (auto p = page_begin; p < page_end; p += PageBytes) {
				if (m_pages[half].test(PageBit(p / PageBytes))) {
					return true;
				}
			}
			for (uint32_t i = 0; i < m_large[half].count; i++) {
				if (m_large[half].ranges[i].first < page_end && page_begin < m_large[half].ranges[i].second) {
					return true;
				}
			}
		}
		return false;
	}
	// What came to the log since the last time.
	template <class Log>
	void TakeIn(const Log& log) noexcept {
		const auto end = log.End();
		for (auto i = std::max(m_taken_in, log.From()); i < end; i++) {
			const auto& write      = log.At(i);
			const bool  by_address = write.end == UINT64_MAX;
			if (!by_address) {
				Filter(write.begin, write.end);
			}
			if (m_phase == Counting) {
				(by_address ? m_now.by_address : m_now.writes)++;
			}
		}
		m_taken_in = end;
	}

	struct OwnWrites {
		uint64_t begin = 0, end = 0, item = 0;
	};
	struct Page {
		uint64_t page = 0, log = 0; // Brought by a stop when the log was so long.
	};
	Phase    m_phase = Idle;
	bool     m_started = false, m_all = false;
	uint32_t m_random = 1, m_half = 0, m_steps = 0;
	uint64_t m_idle = UINT64_MAX, m_idle_from = UINT64_MAX; // Items until the next stretch (and when they were counted last); 0 in one.
	uint64_t m_left = 0; // In a stretch: items until the next phase.
	uint64_t m_gap = MeanGap; // (Tests have other ones.)
	uint64_t m_item = 0, m_first_item = 1, m_own_count = 0;
	uint64_t m_log_from = 0, m_taken_in = 0;
	uint64_t m_stop_item = 0, m_stop_log = 0; // The last stop: what these and later items write is not done yet.
	Count    m_now;
	std::array<uint64_t, 1024>                 m_log_at {}; // By item: how long the log was when it began.
	std::array<OwnWrites, 1024>                m_own {};
	std::array<std::bitset<PageBits>, 2>       m_pages {};
	std::array<Large, 2>                       m_large {};
	std::array<Page, 256>                      m_brought {};
	std::array<std::atomic<uint64_t>, Numbers> m_published {};
	std::atomic<bool>                          m_has_log {false};
};
inline GtStops g_gt_stops;

// The shader tables that the item at hand was seen to read, each once. Null while nothing is looked at, and on other threads.
struct GtShaderReads {
	const BufferCache*                            buffers = nullptr;
	uint32_t                                      count   = 0;
	std::array<std::pair<uint64_t, uint64_t>, 96> seen {}; // Address, bytes.
	[[nodiscard]] bool First(uint64_t address, uint64_t bytes) noexcept {
		const std::pair table {address, bytes};
		if (std::find(seen.begin(), seen.begin() + count, table) != seen.begin() + count) {
			return false;
		}
		if (count < seen.size()) {
			seen[count++] = table;
		}
		return true;
	}
};
inline constinit thread_local GtShaderReads* t_gt_shader_reads = nullptr;

// Reads of the GPU thread that waited for the card, while a draw is looked at that nobody prepared ahead: where its vertex
// tables are is known only when they have been read. Null else, and on all other threads.
struct GtWaitedReads {
	uint32_t                                       count = 0;
	std::array<std::pair<uint64_t, uint64_t>, 16> ranges {}; // Begin, end.
	[[nodiscard]] bool Overlaps(uint64_t begin, uint64_t end) const noexcept {
		return std::any_of(ranges.begin(), ranges.begin() + std::min<size_t>(count, ranges.size()),
		                   [&](const auto& r) { return r.first < end && begin < r.second; });
	}
	// Where a table was that the draw has read by now: such a wait brings the whole page. (Of two tables on one page that were
	// both on the card, the second is found on a held page: its own read did not wait any more.)
	[[nodiscard]] GtStops::Card Where(uint64_t address, uint64_t bytes) const noexcept {
		constexpr auto Page = GtStops::PageBytes;
		return Overlaps(address, address + bytes) ? GtStops::Card::OnTheCard
		       : Overlaps(address & ~(Page - 1u), (address + bytes + Page - 1u) & ~(Page - 1u)) ? GtStops::Card::OnHeldPage
		                                                                                         : GtStops::Card::InMemory;
	}
};
inline constinit thread_local GtWaitedReads* t_gt_waited_reads = nullptr;
inline void                                  NoteWaitedRead(uint64_t address, uint64_t bytes) noexcept {
    if (auto* reads = t_gt_waited_reads; reads != nullptr) {
        reads->ranges[reads->count++ % reads->ranges.size()] = {address, address + bytes};
    }
}

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTSTOPS_H_
