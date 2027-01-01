// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HITCHLINE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HITCHLINE_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <tuple>

// The log's "hitch:" line: where the time of a long frame went, and which part was the largest. The launcher copies
// the longest ones into the problem report. No engine headers, so tests/HitchLineTests.cpp runs all of it.
namespace Libs::Graphics::Hitch {

// What the graphics thread (Thread_Gpu) was busy with or waited for. The parts do not overlap. (With KYTY_CMD_SPLIT, which is
// off by default, that work is on two threads, and the parts are the sum of both.)
enum class Part : uint8_t {
	Shader,     // A draw or dispatch had to translate a shader (lookups of 1 ms or more).
	Ahead,      // Walking ahead in the game's commands to prepare shaders.
	Pipeline,   // A draw or dispatch had to create a pipeline (lookups of 1 ms or more).
	Card,       // Waiting for the graphics card.
	Collector,  // Waiting for the graphics card to free some of its memory (buffers or textures).
	WriteFault, // Writing to memory that the engine watches (the game's own writes are in Frame::write_*).
	Upload,     // Waiting for the thread that copies data for the card (waits of 0.1 ms or more).
	Worker,     // Waiting for a drawing thread of Multi-thread rendering (waits of 1 ms or more).
	Blocked,    // Every queue of the game waits for a value in memory, which the game or the card writes.
	Idle,       // Nothing to do: no new work from the game, which may itself wait for the card or for the flip.
	Count,
};
inline constexpr size_t PartCount = static_cast<size_t>(Part::Count);
static_assert(PartCount < 16); // (Four bits of the open wait, see Ledger.)
// Behind the parts: what else can be cut to the frame, or be named.
enum : int {
	WriteField = static_cast<int>(Part::WriteFault),
	ReadField  = static_cast<int>(PartCount),
	PresentField,
	BusyField,
	OtherField,
	NoWorkField, // Idle and Blocked together.
	FieldCount
};

// One game frame, as the line needs it. No time is longer than the frame: what began before it is cut to it.
struct Frame {
	uint64_t                        number = 0;
	uint64_t                        ms     = 0;
	std::array<uint64_t, PartCount> n {};
	std::array<uint64_t, PartCount> ns {};
	uint32_t                        cut = 0; // Bit f: something of field f began before the frame.
	// Page faults of the game's threads on watched memory: how many, all their time, that of the thread that spent most in
	// them, and that of the thread that sends the graphics work (only for that one the graphics thread can have waited).
	uint64_t write_n = 0, write_ns = 0, write_one_ns = 0, write_sender_ns = 0;
	uint64_t read_n = 0, read_ns = 0, read_one_ns = 0, read_sender_ns = 0;
	uint64_t present_ns  = 0; // The longest single present call.
	uint64_t busy_ns     = 0; // The card's own work, by its timestamps, as far as they are read yet.
	uint64_t fork_drops  = 0; // Windows of Multi-thread rendering that were thrown away.
	uint64_t draws       = 0;
	uint64_t usual_draws = 0;
	uint64_t upload      = 0; // Bytes copied for buffers and textures.

	[[nodiscard]] uint64_t LengthNs() const noexcept { return ms * 1'000'000u; }
	[[nodiscard]] uint64_t Fit(uint64_t time) const noexcept { return std::min(time, LengthNs()); }
	[[nodiscard]] uint64_t Ns(Part part) const noexcept { return Fit(ns[static_cast<size_t>(part)]); }
	[[nodiscard]] uint64_t NoWorkNs() const noexcept { return Fit(Ns(Part::Idle) + Ns(Part::Blocked)); }
	// What no part of the graphics thread explains: its own work, a lock, or Windows gave its core to somebody else.
	[[nodiscard]] uint64_t OtherNs() const noexcept { return LengthNs() - Fit(KnownNs()); }

private:
	[[nodiscard]] uint64_t KnownNs() const noexcept {
		uint64_t known = 0;
		for (size_t i = 0; i < PartCount; i++) {
			known += Ns(static_cast<Part>(i));
		}
		return known;
	}
};

struct ThreadFaults {
	uint32_t                frame = 0;
	std::array<uint64_t, 2> ns {};
};
inline thread_local ThreadFaults t_thread_faults;
// This thread of the game sends graphics work (GuestGpu::Enqueue).
inline thread_local bool t_sends_work = false;
// The last times that a graphics thread recorded, in the order in which they ended.
struct ThreadTimes {
	struct Ended {
		uint64_t end = 0, ns = 0;
	};
	std::array<Ended, 128> ended {};
	uint32_t               top   = 0;
	uint32_t               depth = 0;
};
inline thread_local ThreadTimes t_thread_times;

// Collects a frame's parts. Every count only goes up; the thread that shows the frames keeps the last values. All times are
// on one clock. The frame begins at the last Take: of a time that began earlier, only the rest counts.
class Ledger {
public:
	// The graphics thread: `part` took `ns` and ended at `end_ns`. What was recorded within that time already is taken off,
	// so a wait inside a shader lookup counts once, as the wait.
	void OnGraphicsThread(Part part, uint64_t ns, uint64_t end_ns, bool count = true) noexcept {
		const uint64_t start  = Begin(end_ns - std::min(ns, end_ns), end_ns, static_cast<int>(part));
		uint64_t       within = 0;
		auto&          mine   = t_thread_times;
		constexpr auto Size   = static_cast<uint32_t>(std::tuple_size_v<decltype(mine.ended)>);
		while (mine.depth != 0 && mine.ended[mine.top % Size].end > start) {
			const auto& inner = mine.ended[mine.top % Size];
			within += std::min(inner.ns, inner.end - start);
			mine.top--;
			mine.depth--;
		}
		if (mine.depth == Size) { // The two oldest become one.
			mine.ended[(mine.top - Size + 2u) % Size].ns += mine.ended[(mine.top - Size + 1u) % Size].ns;
			mine.depth--;
		}
		mine.ended[++mine.top % Size] = {end_ns, ns};
		mine.depth++;
		if (count) {
			m_n[static_cast<size_t>(part)].fetch_add(1, std::memory_order_relaxed);
		}
		const uint64_t took = end_ns - std::min(start, end_ns);
		m_ns[static_cast<size_t>(part)].fetch_add(took - std::min(took, within), std::memory_order_relaxed);
	}
	// One graphics thread: it waits since `start_ns`. Take counts such a wait up to the frame's end. Returns what was open before,
	// for Close when this wait ends (and before OnGraphicsThread is told of it). Two plain stores a wait, no lock.
	uint64_t Open(Part part, uint64_t start_ns) noexcept {
		const uint64_t outer = m_open.load(std::memory_order_relaxed);
		m_open.store((start_ns & ~uint64_t {15}) | (static_cast<uint64_t>(part) + 1u), std::memory_order_relaxed);
		return outer;
	}
	void Close(uint64_t outer) noexcept { m_open.store(outer, std::memory_order_relaxed); }
	// A window of Multi-thread rendering was thrown away.
	void ForkDrop() noexcept { m_fork_drops.fetch_add(1, std::memory_order_relaxed); }

	// A thread of the game: a page fault on watched memory (or a write of the kernel for the game) took `ns`.
	void OnGameThread(bool write, uint64_t ns, uint64_t end_ns) noexcept {
		auto&          all   = m_game[write ? 1 : 0];
		const uint64_t start = Begin(end_ns - std::min(ns, end_ns), end_ns, write ? WriteField : ReadField);
		const uint64_t took  = end_ns - std::min(start, end_ns);
		all.n.fetch_add(1, std::memory_order_relaxed);
		all.ns.fetch_add(took, std::memory_order_relaxed);
		const uint32_t frame = m_frame.load(std::memory_order_relaxed);
		auto&          mine  = t_thread_faults;
		if (mine.frame != frame) {
			mine = {frame, {}};
		}
		mine.ns[write ? 1 : 0] += took;
		Longest(all.one, frame, mine.ns[write ? 1 : 0]);
		if (t_sends_work) {
			Longest(all.sender, frame, mine.ns[write ? 1 : 0]);
		}
	}
	void Present(uint64_t ns) noexcept { Longest(m_present, m_frame.load(std::memory_order_relaxed), ns); }
	void CardBusy(uint64_t ns, uint64_t end_ns) noexcept {
		const uint64_t start = Begin(end_ns - std::min(ns, end_ns), end_ns, BusyField);
		m_busy.fetch_add(end_ns - std::min(start, end_ns), std::memory_order_relaxed);
	}

	// The thread that shows the frames, once per new game frame: what came since the last call, up to `now_ns`.
	[[nodiscard]] Frame Take(uint64_t now_ns = 0) noexcept {
		Frame          out;
		const uint64_t begin = m_begin.load(std::memory_order_relaxed);
		if (now_ns != 0) {
			m_begin.store(now_ns, std::memory_order_relaxed);
		}
		const uint64_t open = m_open.load(std::memory_order_relaxed);
		for (size_t i = 0; i < PartCount; i++) {
			out.n[i]  = Since(m_n[i], m_seen_n[i]);
			out.ns[i] = Since(m_ns[i], m_seen_ns[i]);
		}
		if (m_cut.load(std::memory_order_relaxed) != 0) {
			out.cut = m_cut.exchange(0, std::memory_order_relaxed);
		}
		if (const uint64_t start = open & ~uint64_t {15}; open != 0 && start < now_ns) {
			const auto part = static_cast<size_t>((open & 15u) - 1u);
			out.n[part]++;
			out.ns[part] += now_ns - std::max(start, begin);
			out.cut |= start < begin ? 1u << part : 0u;
		}
		const uint32_t frame = m_frame.load(std::memory_order_relaxed);
		out.read_n           = Since(m_game[0].n, m_seen_game[0].n);
		out.read_ns          = Since(m_game[0].ns, m_seen_game[0].ns);
		out.read_one_ns      = TakeLongest(m_game[0].one, frame);
		out.read_sender_ns   = TakeLongest(m_game[0].sender, frame);
		out.write_n          = Since(m_game[1].n, m_seen_game[1].n);
		out.write_ns         = Since(m_game[1].ns, m_seen_game[1].ns);
		out.write_one_ns     = TakeLongest(m_game[1].one, frame);
		out.write_sender_ns  = TakeLongest(m_game[1].sender, frame);
		out.present_ns       = TakeLongest(m_present, frame);
		out.busy_ns          = Since(m_busy, m_seen_busy);
		out.fork_drops       = Since(m_fork_drops, m_seen_drops);
		m_frame.store(frame + 1u, std::memory_order_relaxed);
		return out;
	}

private:
	struct Game {
		std::atomic<uint64_t> n {0}, ns {0}, one {0}, sender {0};
	};
	struct Seen {
		uint64_t n = 0, ns = 0;
	};
	// The time and, above it, the frame it belongs to: a late thread cannot leave a time behind for the next frame.
	static constexpr uint32_t NsBits = 40; // 18 minutes.

	// Where a time from `start` to `end` begins in this frame. (Its end can lie just before the frame when the frame ended
	// this very moment: nothing of it is left then.)
	uint64_t Begin(uint64_t start, uint64_t end, int field) noexcept {
		const uint64_t begin = m_begin.load(std::memory_order_relaxed);
		if (start >= begin) [[likely]] {
			return start;
		}
		if (end > begin) {
			m_cut.fetch_or(1u << static_cast<uint32_t>(field), std::memory_order_relaxed);
		}
		return begin;
	}
	static uint64_t Since(const std::atomic<uint64_t>& value, uint64_t& seen) noexcept {
		const uint64_t now  = value.load(std::memory_order_relaxed);
		const uint64_t more = now - seen;
		seen                = now;
		return more;
	}
	static void Longest(std::atomic<uint64_t>& value, uint32_t frame, uint64_t ns) noexcept {
		const uint64_t next = (uint64_t {frame} << NsBits) | std::min(ns, (uint64_t {1} << NsBits) - 1u);
		uint64_t       now  = value.load(std::memory_order_relaxed);
		while (next > now && !value.compare_exchange_weak(now, next, std::memory_order_relaxed)) {
		}
	}
	static uint64_t TakeLongest(std::atomic<uint64_t>& value, uint32_t frame) noexcept {
		uint64_t now = value.load(std::memory_order_relaxed);
		if (now != 0) {
			now = value.exchange(0, std::memory_order_relaxed);
		}
		return now >> NsBits == (uint64_t {frame} << NsBits) >> NsBits ? now & ((uint64_t {1} << NsBits) - 1u) : 0;
	}

	// The graphics thread's own cache lines.
	alignas(64) std::array<std::atomic<uint64_t>, PartCount> m_n {};
	std::array<std::atomic<uint64_t>, PartCount> m_ns {};
	std::atomic<uint64_t>                        m_fork_drops {0};
	std::atomic<uint64_t>                        m_open {0}; // Its wait: the start in ns, and in the last four bits the part + 1.
	// Everybody's.
	alignas(64) std::array<Game, 2> m_game {}; // 0 reads, 1 writes.
	std::atomic<uint64_t> m_present {0};
	std::atomic<uint64_t> m_busy {0};
	std::atomic<uint32_t> m_cut {0};
	std::atomic<uint32_t> m_frame {1};
	std::atomic<uint64_t> m_begin {0};
	// The presenting thread's.
	alignas(64) std::array<uint64_t, PartCount> m_seen_n {};
	std::array<uint64_t, PartCount> m_seen_ns {};
	std::array<Seen, 2>             m_seen_game {};
	uint64_t                        m_seen_busy  = 0;
	uint64_t                        m_seen_drops = 0;
};

inline Ledger g_ledger;
// Set with --drain-stats, for callers that do not know DrainStats::Enabled().
inline std::atomic<bool> g_on {false};

struct Cause {
	uint64_t    ns    = 0;
	const char* words = "";
	int         field = OtherField; // The field of the line that has its time.
};

// The two largest parts of the frame. The game's thread that sends the work and the presenting thread run beside the graphics
// thread: their time only explains time in which that one had nothing to do.
[[nodiscard]] inline std::array<Cause, 2> LargestParts(const Frame& frame) noexcept {
	const uint64_t length = frame.LengthNs();
	uint64_t       late   = frame.NoWorkNs();
	uint64_t       other  = frame.OtherNs();
	const auto     take   = [](uint64_t& from, uint64_t ns) {
		const uint64_t part = std::min(ns, from);
		from -= part;
		return part;
	};
	const uint64_t write   = frame.Ns(Part::WriteFault) + take(late, frame.write_sender_ns);
	uint64_t       read    = take(late, frame.read_sender_ns);
	const uint64_t present = frame.Fit(frame.present_ns);
	uint64_t       shown   = take(late, present);
	if (present >= length / 2u) { // The frame is over when this call is: it explains what nothing else does.
		shown += take(other, present - shown);
	}
	uint64_t card = frame.Ns(Part::Card);
	uint64_t busy = 0;
	if (length != 0 && frame.busy_ns >= length / 4u * 3u) {
		// The card worked for most of the frame: whoever waited, waited for that, and it can be behind the rest.
		busy = card + read + late + other;
		card = read = late = other = 0;
	}
	const std::array<Cause, 13> causes {{
	    {frame.Ns(Part::Shader), "building a shader", static_cast<int>(Part::Shader)},
	    {frame.Ns(Part::Ahead), "preparing shaders ahead", static_cast<int>(Part::Ahead)},
	    {frame.Ns(Part::Pipeline), "building a pipeline", static_cast<int>(Part::Pipeline)},
	    {frame.Ns(Part::Collector), "freeing graphics memory", static_cast<int>(Part::Collector)},
	    {write, "the game writing to watched memory", WriteField},
	    {busy, "the graphics card was busy", BusyField},
	    {card, "waiting for the card", static_cast<int>(Part::Card)},
	    {read, "the game reading the card's results", ReadField},
	    {frame.Ns(Part::Upload), "copying data for the card", static_cast<int>(Part::Upload)},
	    {frame.Ns(Part::Worker), "waiting for a drawing thread", static_cast<int>(Part::Worker)},
	    {shown, "showing the picture", PresentField},
	    // (Whether the game had work of its own or waited for the card, nobody measured.)
	    {late, "waiting for the card or the game", NoWorkField},
	    {other, "drawing and other work", OtherField}, // (Last: of two that are as long the other one is named.)
	}};
	std::array<Cause, 2> most {Cause {0, "drawing and other work", OtherField}, Cause {}};
	for (auto cause: causes) {
		cause.ns = frame.Fit(cause.ns);
		if (cause.ns > most[0].ns) {
			most[1] = most[0];
			most[0] = cause;
		} else if (cause.ns > most[1].ns) {
			most[1] = cause;
		}
	}
	return most;
}

inline constexpr size_t MaxLine = 200;
using Line                      = std::array<char, MaxLine + 1u>;

// "hitch: frame 8341 took 61 ms: draws=4100 shader 31.9ms n=2 write-faults 9.1ms n=812 gc-wait 5.0ms n=1 mostly: building a
// shader": the largest parts first. Every part is "name time" with its count behind it when it has one; "31.9ms+" began before the
// frame, and only its time in the frame counts. "mostly:" is a part that took half of the frame or more; without one the line ends
// "largest: this, that". The draws, the named parts and the words are always in it; then the write faults, the memory collector
// and as many of the others as fit. At most MaxLine characters. "card-busy" is the card's work, which runs beside the parts.
[[nodiscard]] inline Line FormatLine(const Frame& frame) noexcept {
	struct Field {
		uint64_t             ns   = 0;
		int                  rank = 0; // What gets its place first.
		bool                 used = false;
		size_t               length = 0;
		std::array<char, 48> text {};
	};
	std::array<Field, PartCount + 6u> fields {};
	size_t                            count = 0;
	// (Whole numbers: printf's %f follows the system's language. Beyond these limits nothing is told apart.)
	const auto number = [](uint64_t n) { return static_cast<unsigned long long>(std::min<uint64_t>(n, 99999)); };
	const auto largest = LargestParts(frame);
	const bool mostly  = largest[0].ns >= frame.LengthNs() - largest[0].ns;
	const auto add     = [&](int field, const char* name, uint64_t n, uint64_t ns, uint32_t cut, uint64_t least = 100'000) {
		const bool named = largest[0].field == field || (!mostly && largest[1].ns != 0 && largest[1].field == field);
		if ((ns < least && !named) || count == fields.size()) {
			return;
		}
		auto&          out    = fields[count++];
		const uint64_t fit    = frame.Fit(ns);
		const uint64_t tenths = std::min<uint64_t>((fit + 50'000u) / 100'000u, 999'999u);
		const char*    mark   = cut != 0 || ns > fit + 1'000'000u ? "+" : "";
		out.ns                = fit;
		out.rank              = named ? 3 : field == WriteField ? 2 : field == static_cast<int>(Part::Collector) ? 1 : 0;
		const int length      = n != 0 ? std::snprintf(out.text.data(), out.text.size(), " %s %llu.%llums%s n=%llu", name,
		                                               static_cast<unsigned long long>(tenths / 10u),
		                                               static_cast<unsigned long long>(tenths % 10u), mark, number(n))
		                               : std::snprintf(out.text.data(), out.text.size(), " %s %llu.%llums%s", name,
		                                               static_cast<unsigned long long>(tenths / 10u),
		                                               static_cast<unsigned long long>(tenths % 10u), mark);
		out.length            = static_cast<size_t>(std::clamp(length, 0, static_cast<int>(out.text.size()) - 1));
	};
	const auto part = [&](Part which, const char* name, uint64_t least = 100'000) {
		const auto i = static_cast<size_t>(which);
		add(static_cast<int>(which), name, frame.n[i], frame.ns[i], frame.cut >> i & 1u, least);
	};
	const auto cut = [&](int field) { return frame.cut >> static_cast<uint32_t>(field) & 1u; };
	part(Part::Shader, "shader");
	part(Part::Ahead, "shader-ahead");
	part(Part::Pipeline, "pipeline");
	part(Part::Card, "card-wait");
	part(Part::Collector, "gc-wait", frame.n[static_cast<size_t>(Part::Collector)] != 0 ? 0 : 1);
	part(Part::Upload, "upload-wait");
	part(Part::Worker, "worker-wait");
	constexpr auto Idle = static_cast<size_t>(Part::Idle), Blocked = static_cast<size_t>(Part::Blocked),
	               Write = static_cast<size_t>(Part::WriteFault);
	add(NoWorkField, "no-work", frame.n[Idle] + frame.n[Blocked], frame.ns[Idle] + frame.ns[Blocked],
	    (frame.cut >> Idle | frame.cut >> Blocked) & 1u);
	const uint64_t writes = frame.write_n + frame.n[Write];
	add(WriteField, "write-faults", writes, std::max(frame.write_one_ns, frame.ns[Write]), cut(WriteField), writes != 0 ? 0 : 1);
	add(ReadField, "read-faults", frame.read_n, frame.read_one_ns, cut(ReadField));
	add(OtherField, "other", 0, frame.OtherNs(), 0);
	add(PresentField, "present", 0, frame.present_ns, 0, 20'000'000); // (It waits for the screen: one refresh is normal.)
	add(BusyField, "card-busy", 0, frame.busy_ns, cut(BusyField));
	std::stable_sort(fields.begin(), fields.begin() + static_cast<ptrdiff_t>(count),
	                 [](const Field& a, const Field& b) { return a.ns > b.ns; });
	// Last, when there is room.
	const auto extra = [&](const char* format, uint64_t value) {
		if (value != 0 && count != fields.size()) {
			auto& out  = fields[count++];
			out.length = static_cast<size_t>(std::snprintf(out.text.data(), out.text.size(), format, number(value)));
		}
	};
	extra(" upload=%lluMiB", frame.upload / (1024u * 1024u));
	extra(" fork-drops=%llu", frame.fork_drops);

	Line                  line {};
	std::array<char, 100> last {};
	const auto            last_length = static_cast<size_t>(
        mostly || largest[1].ns == 0
	                   ? std::snprintf(last.data(), last.size(), " %s: %s", mostly ? "mostly" : "largest", largest[0].words)
	                   : std::snprintf(last.data(), last.size(), " largest: %s, %s", largest[0].words, largest[1].words));
	size_t length = static_cast<size_t>(std::snprintf(
	    line.data(), line.size(), "hitch: frame %llu took %llu ms: draws=%llu",
	    static_cast<unsigned long long>(std::min<uint64_t>(frame.number, 99'999'999u)),
	    static_cast<unsigned long long>(std::min<uint64_t>(frame.ms, 999'999u)), number(frame.draws)));
	size_t used   = length + last_length;
	for (int rank = 3; rank >= 0; rank--) {
		for (size_t i = 0; i < count; i++) {
			auto& field = fields[i];
			if (field.rank == rank && used + field.length <= MaxLine) {
				field.used = true;
				used += field.length;
			}
		}
	}
	for (size_t i = 0; i < count; i++) {
		if (fields[i].used) {
			std::memcpy(line.data() + length, fields[i].text.data(), fields[i].length);
			length += fields[i].length;
		}
	}
	std::memcpy(line.data() + length, last.data(), last_length);
	line[length + last_length] = '\0';
	return line;
}

// Which long frames get a line: the first `most`, and behind those every frame longer than the third longest so far. The
// report shows the three longest of a game, and a long session has more than `most`.
class PrintRule {
public:
	[[nodiscard]] bool Print(int64_t ms, size_t most) noexcept {
		if (m_printed >= most && ms <= m_longest[2]) {
			return false;
		}
		m_printed++;
		if (ms > m_longest[2]) {
			m_longest[2] = ms;
			std::sort(m_longest.begin(), m_longest.end(), [](int64_t a, int64_t b) { return a > b; });
		}
		return true;
	}

private:
	size_t                 m_printed = 0;
	std::array<int64_t, 3> m_longest {};
};

} // namespace Libs::Graphics::Hitch

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_HITCHLINE_H_
