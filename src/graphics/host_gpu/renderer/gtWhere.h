// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTWHERE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTWHERE_H_

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

// KYTY_GT_WHERE=1: where the time of the GPU thread (Thread_Gpu) goes. That thread stores one byte, the kind of work it is
// in, and another thread looks at the byte at random moments and counts: no clock, no lock and no call on the GPU thread. Every
// 30 seconds with a frame in them the log gets a line that starts with "gt-where: ", and behind it "gt-cache: ", "gt-buffers: ", "gt-draw: ", "gt-stops: " (gtStops.h)
// and, with Multi-thread rendering, "gt-fork: " and "gt-fork2: " (forkGains.h); then "gt-time: " and "gt-threads: " (gtTime.h, gtThreads.h) and last the lines "gt-frame..." about one whole frame (frameCensus.h). Without the
// switch the byte is never written and no thread is started. (KYTY_GT_WHERE=2: the same, and "gt-stops:" looks at each table of each frame, see gtStops.h. Slower.)
//
// The line, for these 30 seconds; all shares in percent:
//   first=  "what a first stage could take": regs + tests + find, of the looks that were not in a wait. That is the work that
//           a thread in front of this one could do without the caches: reading packets and registers, the tests that look at
//           registers only, and finding the programs with their resource tables.
//   wait=   idle + card + upload + join + cap + other, of all looks.
//   cpu=    the thread's own CPU time, of the time that passed. Where wait + cpu is less than 100, the rest is time in which the
//           thread had work but no core (Windows gave it to another thread), or stood at a lock that is not named below.
//   regs= .. fork=, idle= .. other=   each kind (below), of all looks.
//   draws= disp=   for each frame: draws (with those of the draw workers) and compute steps. Tells fights from menus.
//   looks=  how often the other thread looked.
// The second line splits cache= of the first, in the same 30 seconds:
//   cache=  the first line's number again, here always with a digit behind the point.
//   targets= .. rest=   its parts (below), of all looks: they add up to cache=.
//   Then what this thread did in each frame. The draw workers' draws are not in it, though draws= has them.
//   buf=a/b   buffers that shaders name: a were made ready, b of them by the short way: address known, and not written by the game since.
//             a - b is NO number of misses: it also has empty places (cheap) and all buffers that the shader writes (they may never take the
//             short way). b is 0 without KYTY_REBIND_TIGHT, which the launcher sets.
//   vtx=      vertex and index buffers bound for draws. (They have a small cache of their own; how often it served is not counted.)
//   tex=a/b   textures that shaders name: a were made ready, b of them were in a set that still stood as a whole.
//   buf= and tex= add up draws and compute steps. The steps share one record of their bindings, so a set of theirs stands only behind a step
//   with the same program and textures: b of a is not how often it works for draws.
//   rt=a/b    color and depth targets of draws: a were set, b of them with the look-ups of the draw before. (Draws without an index buffer are never in b.)
//   pso=a/b   draws that got their pipeline: a in all, b of them by the short key in front of the look-up. (Not in a: a draw that is left out
//             because its pipeline is still being built, and compute steps: one for each, disp= has them.)
// The third line splits buffers= of the second. Numbers behind the bar: for each frame, what this thread did (draws and compute steps), one digit below 10.
//   all=      buffers= again. What the six parts leave over: decoding, look-ups that hit, all copies and the
//             marking of pages (which card and game have written what), binding again what the game has written, shader data.
//   range= .. vi=   its parts (below), of all looks. A "table" is the small one that answers most look-ups of a shader's buffer (16,384 places).
//   map= dead= back= both= new=   shader buffers that the table did not have. Each miss is in one of them, by what would have kept its entry:
//             map: it is still there, but the memory map has changed since: keeping entries over such a change would do. back: another buffer
//             pushed it out, and the map has not changed since: a larger table would do. both: pushed out, and the map has changed: it would take
//             both. dead: it is there and the map is the same, but its Buffer was dropped or merged. new: none of these: never seen, or too long ago.
//             The five add up to the misses. back= and both= can be too low (a loss that was forgotten counts as new, see Lost) and too high: that
//             the Buffer behind a pushed out entry was dropped meanwhile is not noticed. The same goes for map=, whose Buffer nobody asks for.
//   void=     addresses that no memory is mapped at: they never get a place, so they miss each time. Not in the five.
//   maps=     NOT for each frame: in these 30 seconds, how often a miss saw another state of the memory map than the miss before.
//   slows=    binds behind slow=.   vis=   vertex and index ranges behind vi=.
//   made=a/b  Buffers made: a inside make=, b by other work (events, textures, targets). gone= Buffers dropped, but not by one that make= has.
//   newKiB=   the size of the Buffers made, without what the ones they took in had.
// The fourth line: recording, and why the color and depth targets of a draw had to be found again.
//   record=   the first line's number again. bind= + cmds= are record= (below), of all looks.
//   refused   indexed draws of this thread that could not take the targets of the draw before as they were, for each frame, by the first reason
//             that applied: none= there was no draw before whose targets can be taken. regs= context registers were changed since. slots= other color
//             slots, slice or pixel outputs. images= a picture came or went. tick= the commands before were sent to the card. gc= a new frame
//             began (nearly always tick= was asked first and has it; what the caches' clean-up drops is in images=). clear= a clear of a target waits. off= KYTY_DRAW_CHAIN is off. (Draws without an index buffer never ask. rt= b has those that could.)
//   color     color targets whose slot's own memory, the last one it had, did not serve: missed= all. last8= of these: the same registers were among
//             the last 8 of this slot and would still give the same picture: a memory of 8 would have had it. stale= they were among the last 8, but
//             pictures came or went there since, so no memory helps. The rest was not there. (With packets that only clear or resolve.)
//             Depth targets are not in it, and most draws have only those: last8= alone does not say how large a memory for all targets has to be.
// A share is its percentage of 1,000,000 / fps microseconds: buffers=15.3 at 54 fps is 2.8 ms a frame. By buf= + vtx=
// that is an average with all uploads in it, not the price of a usual look-up.
//
// A thread without a core stands still between two looks, so a line with much of that (cpu well under 100 - wait) is worth
// little: ufc6/lab/tools/gtwhere.py refuses it.
namespace Libs::Graphics::GtWhere {

enum Kind : uint8_t {
	Registers, // regs: the packet loop, registers and their tables, taking what the look-ahead prepared. Whatever has no mark.
	Tests,     // tests: a draw behind the cache's tests and in front of the program look-up. Only registers are looked at (and
	           //   the indices, for a restart value of the game's own).
	LookUp,    // find: the programs of a draw or compute step, with the tables that name their resources.
	Start,     // start: a draw or compute step up to its render lock, and what it asks the caches first (clears, copies, resolves).
	// cache: from here to Record. Which part has the time is a matter of who asked: an upload that a texture's look-up starts is the
	// texture's, one that a buffer starts is the buffer's. Two things are always their own part, whoever asked: a view that has to be made
	// (Views), and the pass for shaders that read by address (Addresses). A wait is a wait: it is in no part. (See Part, below.)
	Targets,   // targets: color and depth targets: which ones, finding them, their clears, making them ready to be drawn to.
	Textures,  // textures: finding textures, looking whether they changed, the uploads that this starts; bindless tables.
	Views,     // views: mostly the samplers. Besides: making a view of an image that did not exist yet, which should be rare in a fight. (An
	           //   existing view is found with its texture or target.)
	Buffers,   // buffers: finding buffers, looking whether they changed, the uploads that this starts, what a write of the card marks;
	           //   vertex and index buffers; the tables and constants that are copied for each draw.
	// Six ways inside Buffers, for the third line. In the second line they are buffers=. (See BufferPart, below.)
	BufferRange,   // range: a shader's buffer that the table does not have: how far its range is mapped.
	BufferMiss,    // miss: the same buffer: finding its Buffer, until the table has it.
	BufferMake,    // make: a Buffer made, with the older ones it takes in and the card's table of addresses.
	BufferSlow,    // slow: binding a buffer for reading whose place in the table is still empty. Without copies from the game's memory.
	BufferWritten, // written: binding a buffer that the shader writes. Without copies, and without the marking of its pages as the card's, which
	               //   takes a lock: both are in what the six parts leave over. So this is not the whole price of such a buffer.
	BufferVertex,  // vi: vertex and index ranges that their own small table did not serve: not there, or there and the game has written them since
	               //   (that is new data, not a table that is too small). Without copies.
	Addresses, // bda: bringing over all that changed, before the first shader of a submission that reads by address.
	Pipelines, // pipeline: its key and its look-up, for draws and for compute steps. (Building one that another thread builds is a wait.)
	Caches,    // rest: compute steps only: whether a step clears a picture, the metadata of depth targets, ending a render pass,
	           //   thread counts that the card has to divide. And recording: steps that were postponed (KYTY_THREADCOUNT_BATCH) are recorded
	           //   when a later one cannot wait with them, and that is here, not in record. (Any command that needs the command buffer records
	           //   them too: then they are in the part that asked for it.)
	Record,    // record: descriptors, state and the commands themselves. Two parts, for the fourth line. This one, bind: up to the descriptors: does the
	           //   draw read what an earlier one writes, its vertex and index bind, layouts with their barriers, descriptors, constants. For a compute
	           //   step also the barriers in front of it, and recording steps that were postponed.
	Commands,  //   cmds: behind that: state, the render pass, the draw or dispatch itself. Not sending the commands to the card: that is in the part that
	           //   asks for it, mostly events.
	Events,    // events: flushes, labels, WRITE_DATA, waits of the game, flips, clean-up, commands of other threads.
	Fork,      // fork: handing draws to the draw workers and taking them back (not the wait for them).
	// Waits:
	Idle,    // idle: nothing to do, or the game has to come first.
	Card,    // card: for the graphics card.
	Uploads, // upload: until the helper threads have copied (with the copies this thread makes meanwhile).
	Workers, // join: for the draw workers.
	Cap,     // cap: the frame cap, and a screen that takes frames slower than they come.
	Stream,  // other: until the recording thread has caught up, or its ring has room;
	Compile, //   for a pipeline that another thread builds;
	Lock,    //   for the render lock while the present thread has it, and for the program cache's lock.
	Kinds
};
constexpr uint32_t FirstWait = Idle, FirstCache = Targets, BehindCache = Record, FirstBuffer = Buffers, BehindBuffer = Addresses;

struct alignas(128) Place {
	std::atomic<uint8_t> kind {Events};
};
inline Place g_place; // Alone on its cache line.

// Set on the GPU thread by Attach, for good. Every store below asks this first, or a flag that is only set where this is.
inline constinit thread_local bool t_on = false;

inline void Set(Kind kind) noexcept { g_place.kind.store(kind, std::memory_order_relaxed); }

// What the GPU thread did, for the lines behind the first. Written by that thread alone, only where a place is stored as well.
enum Counter : uint8_t { BufferBinds, BufferHits, VertexBinds, TextureBinds, TextureHits, TargetBinds, TargetHits, PipelineLooks, PipelineHits,
                         // For the third line. Only where a small table did not serve.
                         MissMap, MissDead, MissBack, MissBoth, MissNew, MissVoid, MapsSeen, SlowBinds, VertexMisses, MadeInside, MadeOutside, Gone, NewKiB,
                         // For the fourth, the same. (The first eight: in the order of TakeDrawChain's reasons 1 to 8.)
                         RefusedNone, RefusedRegisters, RefusedSlots, RefusedImages, RefusedTick, RefusedFrame, RefusedClear, RefusedOff,
                         TargetMisses, TargetsRecent, TargetsStale, Counters };
struct alignas(128) Counts {
	std::array<std::atomic<uint64_t>, Counters> n {};
};
inline constinit Counts g_counts;
// (A load, an add and a store of their own: no lock on the memory. The looking thread only reads.)
inline void Add(Counter counter, uint64_t n) noexcept {
	auto& count = g_counts.n[counter];
	count.store(count.load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
}

// What the table of shader buffers lost last, by address and size: so that a buffer that comes back is not taken for a new one. With the number
// of the memory map that its entry was good for: where that is no longer the number, no table would have served it.
// One place for each: a loss may overwrite an older one's, and such a buffer then counts as new. As many places as the table has,
// twice: found here, a table of about three times the size would probably still have had it. (GPU thread only, behind a miss only.)
class Lost final {
public:
	enum Why : uint32_t { Never, Pushed, Stale }; // Pushed: another buffer took its place. Stale: that, and the memory map has changed since it was put in.
	static constexpr size_t Places = 32768;
	void Note(uint64_t address, uint64_t size, uint64_t map) noexcept {
		const auto key         = Key(address, size);
		m_places[PlaceOf(key)] = Mark(key, map);
	}
	// Once for each loss.
	[[nodiscard]] Why Take(uint64_t address, uint64_t size, uint64_t map) noexcept {
		const auto key   = Key(address, size);
		auto&      place = m_places[PlaceOf(key)];
		const auto other = place ^ Mark(key, map);
		if ((other & ~MapBits) != 0) {
			return Never;
		}
		place = 0;
		return other == 0 ? Pushed : Stale;
	}

private:
	static constexpr uint32_t MapBits = 0xfff, Taken = 0x80000000u;
	static uint32_t Mark(uint64_t key, uint64_t map) noexcept { return (static_cast<uint32_t>(key >> 17u) & ~MapBits) | Taken | (static_cast<uint32_t>(map) & MapBits); }
	// (One multiplication for each: this runs behind every miss. The upper bits are the well mixed ones.)
	static uint64_t Key(uint64_t address, uint64_t size) noexcept { return (address ^ (size * 0x9e3779b97f4a7c15ull)) * 0xd6e8feb86659fd93ull; }
	static size_t   PlaceOf(uint64_t key) noexcept { return static_cast<size_t>(key >> 49u); }
	static_assert(Places == size_t {1} << (64u - 49u));
	std::array<uint32_t, Places> m_places {};
};
inline constinit Lost g_lost;

// The last color targets of one slot, by the registers they were made from: would a memory with 8 of them have served, where the one with
// the last one did not? As such a memory would work: the one that was not used for longest makes room. (GPU thread only, behind a miss only.)
template <class Registers>
class LastTargets final {
public:
	static constexpr size_t Places = 8;
	struct Target {
		Registers registers {};
		uint64_t  address = 0, size = 0;
		uint64_t  generation = 0; // Of the pictures there, when it was found. 0: an empty place.
		bool      overlap    = false;
		uint64_t  used       = 0;
	};
	// `holds(target)`: the same registers would still find the same picture. Asked only for a target with these registers.
	template <class Holds>
	void Missed(const Registers& registers, Holds&& holds) const {
		Add(TargetMisses, 1u);
		for (const auto& target: m_targets) {
			if (target.generation != 0 && target.registers == registers) {
				Add(holds(target) ? TargetsRecent : TargetsStale, 1u);
				return;
			}
		}
	}
	// What was found for them. (generation 0: a picture that cannot be found again by them alone is not kept.)
	void Note(const Registers& registers, uint64_t address, uint64_t size, uint64_t generation, bool overlap) {
		if (generation == 0) {
			return;
		}
		auto* place = &m_targets[0];
		for (auto& target: m_targets) {
			if (target.generation != 0 && target.registers == registers) {
				place = &target;
				break;
			}
			place = target.used < place->used ? &target : place;
		}
		*place = {registers, address, size, generation, overlap, ++m_uses};
	}

private:
	std::array<Target, Places> m_targets {};
	uint64_t                   m_uses = 0;
};

// The number of the memory map, where a buffer was not in the table: how often it was another one than before.
inline constinit uint64_t g_map_seen = 0; // (GPU thread only.)
inline void               SeesMap(uint64_t generation) noexcept {
	if (g_map_seen != generation) {
		g_map_seen = generation;
		Add(MapsSeen, 1u);
	}
}

// Where nothing else is at hand that says whether to store.
inline void Mark(Kind kind) noexcept {
	if (t_on) [[unlikely]] {
		Set(kind);
	}
}

// The GPU thread is here until the end of the scope, then where it was before. Nothing on other threads.
class Scope final {
public:
	explicit Scope(Kind kind) noexcept: m_on(t_on) {
		if (m_on) [[unlikely]] {
			m_before = static_cast<Kind>(g_place.kind.load(std::memory_order_relaxed));
			Set(kind);
		}
	}
	~Scope() {
		if (m_on) [[unlikely]] {
			Set(m_before);
		}
	}
	Scope(const Scope&)            = delete;
	Scope& operator=(const Scope&) = delete;

private:
	Kind m_before = Events;
	bool m_on;
};

// The same for a part of the caches' work that is rare and stands in the middle of another part. Only where the thread is in the caches
// anyway: what the first line calls start, record or events stays that, whatever it asks the caches for. For ways that are seldom taken: it
// asks for the thread where nothing else has.
class Part final {
public:
	explicit Part(Kind kind) noexcept: m_on(t_on) {
		if (m_on) [[unlikely]] {
			m_before = static_cast<Kind>(g_place.kind.load(std::memory_order_relaxed));
			m_on     = m_before >= FirstCache && m_before < BehindCache;
			if (m_on) {
				Set(kind);
			}
		}
	}
	~Part() {
		if (m_on) [[unlikely]] {
			Set(m_before);
		}
	}
	Part(const Part&)            = delete;
	Part& operator=(const Part&) = delete;

private:
	Kind m_before = Caches;
	bool m_on;
};

// The same inside Buffers only: an upload that a texture or an event asks for stays theirs. (Kinds: nothing.)
class BufferPart final {
public:
	explicit BufferPart(Kind kind) noexcept: m_on(kind != Kinds && t_on) { // (In this order: an empty slot has no test more.)
		if (m_on) [[unlikely]] {
			m_before = static_cast<Kind>(g_place.kind.load(std::memory_order_relaxed));
			m_on     = m_before >= FirstBuffer && m_before < BehindBuffer;
			if (m_on) {
				Set(kind);
			}
		}
	}
	~BufferPart() {
		if (m_on) [[unlikely]] {
			Set(m_before);
		}
	}
	BufferPart(const BufferPart&)            = delete;
	BufferPart& operator=(const BufferPart&) = delete;
	[[nodiscard]] bool On() const noexcept { return m_on; }
	// The next piece of the same work. True: it counts, so what is known here may be counted (Add).
	bool To(Kind kind) const noexcept {
		if (m_on) [[unlikely]] {
			Set(kind);
		}
		return m_on;
	}

private:
	Kind m_before = Buffers;
	bool m_on;
};

// Common::LockGuard for a lock that other threads can hold for long. Where the GPU thread finds it taken, that is a wait.
template <class M>
class LockGuard final {
public:
	explicit LockGuard(M& mutex): m_mutex(mutex) { Take(mutex); }
	~LockGuard() { m_mutex.Unlock(); }
	LockGuard(const LockGuard&)            = delete;
	LockGuard& operator=(const LockGuard&) = delete;

private:
	// (A call, as mutex.Lock() is: the code around it stays what it was.)
	[[gnu::noinline]] static void Take(M& mutex) {
		if (!t_on) {
			mutex.Lock();
		} else if (!mutex.TryLock()) {
			const Scope place(Lock);
			mutex.Lock();
		}
	}
	M& m_mutex;
};

// The present thread, while it has the render lock. A draw or compute step that is in Start then stands at that lock (what it
// does in front of the lock is short): the looking thread counts it as Lock, so that the draw path has no store for it.
inline std::atomic<bool> g_render_lock_taken {false};
class RenderLockTaken final {
public:
	RenderLockTaken() noexcept { g_render_lock_taken.store(true, std::memory_order_relaxed); }
	~RenderLockTaken() { g_render_lock_taken.store(false, std::memory_order_relaxed); }
	RenderLockTaken(const RenderLockTaken&)            = delete;
	RenderLockTaken& operator=(const RenderLockTaken&) = delete;
};

[[nodiscard]] inline Kind Look() noexcept {
	const auto kind = static_cast<Kind>(g_place.kind.load(std::memory_order_relaxed));
	return kind == Start && g_render_lock_taken.load(std::memory_order_relaxed) ? Lock : kind;
}

// The moments to look at. A wait of 5 to 15 ms by the system's timer, then one look at a random point of the next half
// millisecond. The second half is for a timer that wakes threads on a grid (Windows' high-resolution one: 0.5 ms): the looks
// would all fall on it, and work that keeps step with it (a frame of exactly 20 ms) would be seen always or never.
// (On a grid of 1 ms, the second half of each would stay unseen in a frame of exactly so many ms. The looker sleeps with the
// engine's high-resolution timer, Common::Thread::SleepNano, not with that.)
// About 2,900 looks in 30 seconds: a share of 30% then has a standard deviation of sqrt(0.3 * 0.7 / 2900) = 0.85 points.
// Clock: Sleep(ns), Now() in ns, SpinUntil(ns).
class Moments {
public:
	static constexpr uint64_t WaitFromNs = 5'000'000, WaitToNs = 15'000'000, SpreadNs = 500'000;

	explicit Moments(uint64_t seed) noexcept: m_state(seed) {}

	template <class Clock, class F>
	void Round(Clock& clock, F&& look) {
		clock.Sleep(WaitFromNs + Random(WaitToNs - WaitFromNs));
		const auto start = clock.Now();
		clock.SpinUntil(start + Random(SpreadNs));
		look();
	}

private:
	[[nodiscard]] uint64_t Random(uint64_t below) noexcept { // splitmix64
		auto z = m_state += 0x9e3779b97f4a7c15ull;
		z      = (z ^ (z >> 30u)) * 0xbf58476d1ce4e5b9ull;
		z      = (z ^ (z >> 27u)) * 0x94d049bb133111ebull;
		return (z ^ (z >> 31u)) % below;
	}
	uint64_t m_state;
};

// What was counted in one interval, and its log line.
struct Interval {
	std::array<uint64_t, Kinds> looks {};
	uint64_t                    wall_ns = 0;
	int64_t                     cpu_ns  = -1; // -1: this system does not say.
	uint64_t                    draws = 0, dispatches = 0, frames = 0;
	std::array<uint64_t, Counters> counts {};

	void Count(Kind kind) noexcept { looks[kind]++; }
	[[nodiscard]] uint64_t Sum(uint32_t from, uint32_t to) const noexcept {
		uint64_t sum = 0;
		for (uint32_t kind = from; kind < to; kind++) {
			sum += looks[kind];
		}
		return sum;
	}
	[[nodiscard]] double Percent(uint64_t n, uint64_t of) const noexcept {
		return of != 0 ? 100.0 * static_cast<double>(n) / static_cast<double>(of) : 0.0;
	}
	// What a first stage could take: of the looks that were not in a wait.
	[[nodiscard]] double First() const noexcept {
		return Percent(looks[Registers] + looks[Tests] + looks[LookUp], Sum(0, FirstWait));
	}
	[[nodiscard]] double Wait() const noexcept { return Percent(Sum(FirstWait, Kinds), Sum(0, Kinds)); }

	[[nodiscard]] std::string Line() const {
		struct Field {
			const char* name;
			uint32_t    from, to;
		};
		static constexpr std::array<Field, 14> Fields {{{" | regs", Registers, Tests}, {" tests", Tests, LookUp}, {" find", LookUp, Start}, {" start", Start, FirstCache},
		                                               {" cache", FirstCache, BehindCache}, {" record", Record, Events}, {" events", Events, Fork}, {" fork", Fork, Idle},
		                                               {" | idle", Idle, Card}, {" card", Card, Uploads}, {" upload", Uploads, Workers}, {" join", Workers, Cap},
		                                               {" cap", Cap, Stream}, {" other", Stream, Kinds}}};
		std::string line = "gt-where: first=" + Number(First(), 99.95) + " wait=" + Number(Wait(), 99.95) +
		                   " cpu=" + (cpu_ns >= 0 && wall_ns != 0 ? Number(100.0 * static_cast<double>(cpu_ns) / static_cast<double>(wall_ns)) : "?");
		for (const auto& field: Fields) {
			line += field.name;
			line += "=" + Number(Percent(Sum(field.from, field.to), Sum(0, Kinds)));
		}
		const auto frame = static_cast<double>(std::max<uint64_t>(frames, 1));
		const auto fps   = wall_ns != 0 ? static_cast<double>(frames) * 1e9 / static_cast<double>(wall_ns) : 0.0;
		return line + " | draws=" + Number(static_cast<double>(draws) / frame, 0.0) + " disp=" + Number(static_cast<double>(dispatches) / frame, 0.0) +
		       " fps=" + Number(fps) + " looks=" + std::to_string(Sum(0, Kinds)) + "\n";
	}
	// The second line. (Lines of their own: with their characters the first would be too long to paste in one piece, and what
	// reads it today goes on reading it.)
	[[nodiscard]] std::string CacheLine() const {
		static constexpr std::array<const char*, 7> Names {" targets=", " textures=", " views=", " buffers=", " bda=", " pipeline=", " rest="};
		static constexpr std::array<uint32_t, Names.size() + 1u> From {Targets, Textures, Views, Buffers, Addresses, Pipelines, Caches, BehindCache};
		const auto  each = [this](Counter counter) { return Each(counter, 0.0); };
		std::string line = "gt-cache: cache=" + Share(FirstCache, BehindCache);
		for (size_t i = 0; i < Names.size(); i++) {
			line += Names[i] + Share(From[i], From[i + 1u]);
		}
		return line + " | buf=" + each(BufferBinds) + "/" + each(BufferHits) + " vtx=" + each(VertexBinds) + " tex=" + each(TextureBinds) + "/" + each(TextureHits) +
		       " rt=" + each(TargetBinds) + "/" + each(TargetHits) + " pso=" + each(PipelineLooks) + "/" + each(PipelineHits) + "\n";
	}
	// The third line.
	[[nodiscard]] std::string BufferLine() const {
		static constexpr std::array<const char*, 6> Names {" range=", " miss=", " make=", " slow=", " written=", " vi="};
		const auto  each = [this](Counter counter) { return Each(counter, 9.95); };
		std::string line = "gt-buffers: all=" + Share(FirstBuffer, BehindBuffer);
		for (uint32_t i = 0; i < Names.size(); i++) {
			line += Names[i] + Share(BufferRange + i, BufferRange + i + 1u);
		}
		return line + " | map=" + each(MissMap) + " dead=" + each(MissDead) + " back=" + each(MissBack) + " both=" + each(MissBoth) + " new=" + each(MissNew) + " void=" + each(MissVoid) +
		       " maps=" + std::to_string(counts[MapsSeen]) + " slows=" + each(SlowBinds) + " vis=" + each(VertexMisses) + " made=" + each(MadeInside) + "/" + each(MadeOutside) +
		       " gone=" + each(Gone) + " newKiB=" + each(NewKiB) + "\n";
	}
	// The fourth line.
	[[nodiscard]] std::string DrawLine() const {
		static constexpr std::array<const char*, RefusedOff - RefusedNone + 1u> Reasons {" none=", " regs=", " slots=", " images=", " tick=", " gc=", " clear=", " off="};
		const auto  each = [this](Counter counter) { return Each(counter, 9.95); };
		std::string line = "gt-draw: record=" + Share(Record, Events) + " bind=" + Share(Record, Commands) + " cmds=" + Share(Commands, Events) + " | refused";
		for (uint32_t i = 0; i < Reasons.size(); i++) {
			line += Reasons[i] + each(static_cast<Counter>(RefusedNone + i));
		}
		return line + " | color missed=" + each(TargetMisses) + " last8=" + each(TargetsRecent) + " stale=" + each(TargetsStale) + "\n";
	}

private:
	// Of all looks, always with a digit behind the point, so that they can be added up. And a count for each frame.
	[[nodiscard]] std::string Share(uint32_t from, uint32_t to) const { return Number(Percent(Sum(from, to), Sum(0, Kinds)), 1000.0); }
	[[nodiscard]] std::string Each(Counter counter, double point_below) const {
		return Number(static_cast<double>(counts[counter]) / static_cast<double>(std::max<uint64_t>(frames, 1)), point_below);
	}
	// One digit behind the point below `point_below`, none from there on.
	static std::string Number(double value, double point_below = 9.95) {
		char text[32];
		std::snprintf(text, sizeof(text), value < point_below ? "%.1f" : "%.0f", value);
		return text;
	}
};

inline std::atomic<uint64_t> g_line_every_ns {30'000'000'000}; // (Tests do not wait that long.)
// Whether KYTY_GT_WHERE is on; whether it is 2.
[[nodiscard]] bool On() noexcept;
[[nodiscard]] bool Exact() noexcept;
// GPU thread, at its start and end: with the switch on, starts and stops the looking thread.
void Attach();
void Detach();

} // namespace Libs::Graphics::GtWhere

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GTWHERE_H_
