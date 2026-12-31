// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Multi-thread rendering: every draw the card gets counts once in "Draws" and "Instances" of the info display, in draws/f of the
// 30-second report, and in the render size, whatever becomes of the workers' part of a run. A worker's draws that are
// thrown away are done again by the graphics thread, and must not count twice. The same for the list of a frame that KYTY_GT_WHERE takes apart
// (frameCensus.h): each draw once, in the game's order.
// It runs the real DrawForker (drawForker.cpp, included below), the real fork functions of graphicsRun.cpp and the real CountCardDraw
// and HudCountDraw of renderDraw.cpp (forkCountsSources.cmake) with real worker threads; around them stands forkHooks/engine.h in place
// of the renderer. How far each thread is when something happens is set by the draws themselves, which wait for each
// other, so the numbers of thrown-away draws are known beforehand.
#include "engine.h"

#include "common/debugCounters.h"
#include "graphics/host_gpu/renderer/frameCensus.h"
#include "graphics/host_gpu/renderer/hudDrawCounts.h"

#include <cmath>
#include <random>
#include <utility>
#define private public // The test reads the forker's counters.
#include "graphics/guest_gpu/command_processor/drawForker.cpp"
#undef private

namespace std::chrono {
struct StandingClock { // The info display's second never ends here: the test looks at its counts itself.
	using duration                  = nanoseconds;
	using rep                       = duration::rep;
	using period                    = duration::period;
	using time_point                = chrono::time_point<StandingClock>;
	static constexpr bool is_steady = true;
	static time_point     now() noexcept { return time_point(duration(1)); }
};
} // namespace std::chrono

namespace Libs::Graphics {

CommandProcessor::~CommandProcessor() = default;
#include "fork_functions.inc"

namespace {

struct {
	std::atomic<uint64_t> render_size {0}, draws_per_second {0};
} g_hud;
bool LockedHotPath() { return false; }
#define steady_clock StandingClock
#include "card_draws.inc"
#undef steady_clock

std::string g_part;
void        Check(bool condition, const char* text, uint64_t got = 0, uint64_t want = 0) {
	if (!condition) {
		std::fprintf(stderr, "ForkDrawCountsTests: %s: %s (got %llu, want %llu)\n", g_part.c_str(), text,
		             static_cast<unsigned long long>(got), static_cast<unsigned long long>(want));
		std::fflush(stderr);
		std::_Exit(1);
	}
}
void Same(uint64_t got, uint64_t want, const char* text) { Check(got == want, text, got, want); }

enum Action : uint32_t {
	Plain,
	Drop,     // The graphics thread: waits until the workers did `arg` draws (and `Held` ones hold), then changes what they read.
	Held,     // A worker: does not end this draw before it is told to stop.
	Cannot,   // A worker: gives the draw up before it is counted.
	GivesUp,  // A worker: gives the draw up when it is recorded and counted already.
	TakeLock, // The graphics thread: takes the game's lock,
	Waits,    // a worker waits for it,
	DropWaiting, // the graphics thread: as Drop, but one worker waits for the lock,
	GiveLock, // and it gives the lock back.
	Slow,     // A worker: takes `arg` milliseconds for this draw.
	Actions
};
constexpr std::array<std::array<uint32_t, 2>, 4> Sizes {{{1920, 1080}, {1280, 720}, {4096, 4096}, {2560, 1440}}};

std::atomic<uint32_t> g_worker_draws {0}; // Recorded and counted, in the open window.
std::atomic<uint32_t> g_holding {0}, g_waiting {0};
std::mutex            g_game_lock;

// Body: number, action, arg, instances | size << 16, unused. In the order of the renderer's draw: the viewport is counted, the pass
// begins (a worker may leave here), the draw is recorded and counted, and a guard may still follow.
uint32_t Draw(CommandProcessor& cp, uint32_t header, const uint32_t* body, uint32_t, uint32_t) {
	auto&          scheduler = cp.m_renderer.scheduler;
	const bool     worker    = t_fork != nullptr;
	const auto     action = body[1], arg = body[2], instances = body[3] & 0xffffu, size = body[3] >> 16u;
	const uint32_t length = KYTY_PM4_LEN(header) - 1u;
	const auto     until  = [](const auto& condition) {
		while (!condition()) {
			std::this_thread::yield();
		}
	};
	if (!worker && t_fork_quiesce != nullptr) {
		// (A worker that has not started when it is needed is another way to lose a window: not here.)
		until([&] { return scheduler.begun.load(std::memory_order_acquire) == scheduler.posted; });
		if (action == Drop || action == DropWaiting) {
			until([&] { return g_worker_draws.load(std::memory_order_acquire) >= arg; });
			until([&] { return action == Drop || g_waiting.load(std::memory_order_acquire) != 0; });
		}
	}
	if (!worker) {
		switch (action) {
			case Drop:
			case DropWaiting: ForkGuard("gpu write"); break;
			case TakeLock: g_game_lock.lock(); break;
			case GiveLock: g_game_lock.unlock(); break;
			default: break;
		}
	} else if (action == Cannot && ForkBailHard("8-bit indices")) {
		return length;
	} else if (action == Slow) {
		std::this_thread::sleep_for(std::chrono::milliseconds(arg));
	}
	HudCountDraw(static_cast<float>(Sizes[size][0]), -static_cast<float>(Sizes[size][1]));
	if (worker && action == Waits) {
		g_waiting.store(1, std::memory_order_release);
		Common::LockContended("game lock", [] { g_game_lock.lock(); }, [] { g_game_lock.unlock(); });
		g_game_lock.unlock();
		ForkCheckpoint();
	}
	if (auto& buffer = cp.CurrentBuffer(); !buffer.rendering) {
		if (ForkBail("new pass")) {
			return length;
		}
		ForkNote("new pass");
		buffer.rendering = true;
	}
	(worker ? scheduler.capture[t_fork->index].draws : scheduler.stream).push_back({.args = {.index_count = body[0]}});
	CountCardDraw(instances);
	if (FrameCensus::Taking()) {
		const uint64_t names[] {body[0], uint64_t {body[0]} << 32u};
		NoteFrameDraw({.vertex = body[0], .instances = instances}, {names, 1}, {names + 1, 1});
	}
	if (worker) {
		if (action == GivesUp) {
			ForkGuard("shader write");
		}
		g_worker_draws.fetch_add(1, std::memory_order_release);
		if (action == Held) {
			until([] { return g_fork_stop.load(std::memory_order_acquire); });
		}
	}
	return length;
}
uint32_t EndPass(CommandProcessor& cp, uint32_t header, const uint32_t*, uint32_t, uint32_t) {
	ForkNote("pass end");
	cp.CurrentBuffer().rendering = false;
	return KYTY_PM4_LEN(header) - 1u;
}

} // namespace

constinit const std::array<cp_op_parser_func_t, 256> g_cp_op_func = [] {
	std::array<cp_op_parser_func_t, 256> table {};
	table[Pm4::IT_DRAW_INDEX_2] = Draw;
	table[Pm4::IT_WRITE_DATA]   = EndPass;
	return table;
}();

namespace {

struct Stream {
	std::vector<uint32_t>        words;
	uint32_t                     draws     = 0;
	uint64_t                     instances = 0;
	std::map<uint64_t, uint64_t> sizes; // Draws by viewport, the square ones apart.

	void Draw(uint32_t action = Plain, uint32_t arg = 0, uint32_t size = 0) {
		const uint32_t n = 1u + draws % 7u;
		words.insert(words.end(), {0xc0042700u, draws++, action, arg, n | size << 16u, 0u});
		instances += n;
		if (Sizes[size][0] != Sizes[size][1]) {
			sizes[uint64_t {Sizes[size][0]} << 32u | Sizes[size][1]]++;
		}
	}
	void Break() { words.insert(words.end(), {KYTY_PM4(5, Pm4::IT_WRITE_DATA, 0u), 0u, 0u, 0u, 0u}); }
	// A run of 102 draws: the first begins the pass, behind the second 100 are handed out, the last 50 to the workers, 25 each.
	// `special`: what draw i of the run (from 0) does.
	void Run(const std::map<uint32_t, std::pair<uint32_t, uint32_t>>& special = {}, uint32_t worker_size = 0) {
		for (uint32_t i = 0; i < 102; i++) {
			const auto found = special.find(i);
			Draw(found != special.end() ? found->second.first : Plain, found != special.end() ? found->second.second : 0,
			     i > 51 ? worker_size : 0);
		}
		Break();
	}
};
constexpr uint32_t First = 52, Second = 77; // The first draws of the two workers.

struct Outcome {
	uint64_t kept = 0, thrown = 0, dropped = 0, dropped2 = 0;
};

// As CommandProcessor::ProcessPm4 runs the packets of a submission; then the counts, against the stream's.
Outcome Play(const std::string& part, const Stream& stream) {
	using Common::DebugCounters::Counter;
	g_part = part;
	(void)g_hud_draws.Take();
	(void)Hitch::g_ledger.Take();
	// The whole stream is one frame, and every second one is taken apart.
	static uint32_t played = 0;
	const bool      taken  = ++played % 2 != 0;
	if (taken) {
		Check(FrameCensus::g_census.Want(0), "the last frame was not read");
		FrameCensus::g_census.TakeAny();
		FrameCensus::g_census.Flip(Common::DebugCounters::Get(Counter::Draws), 0);
	}
	const auto       draws     = Common::DebugCounters::Get(Counter::Draws);
	const auto       instances = Common::DebugCounters::Get(Counter::DrawInstances);
	auto             renderer  = std::make_unique<RenderContext>();
	CommandProcessor cp(*renderer, 0);
	cp.m_speculator = std::make_unique<DrawSpeculator>();
	cp.m_forker     = std::make_unique<DrawForker>(*renderer, 0);
	g_worker_draws = g_holding = g_waiting = 0;
	Pm4Execution execution;
	execution.m_buffer_stack.push_back({std::span<const uint32_t>(stream.words), 0});
	while (!execution.m_buffer_stack.empty()) {
		if (cp.m_fork_busy) {
			cp.ForkLoopCheck(execution, false);
		}
		auto& cursor = execution.m_buffer_stack.back();
		if (cursor.offset_dw == cursor.commands.size()) {
			execution.m_buffer_stack.pop_back();
			continue;
		}
		const auto* packet = cursor.commands.data() + cursor.offset_dw;
		const auto  total  = static_cast<uint32_t>(cursor.commands.size());
		const auto  opcode = (packet[0] >> 8u) & 0xffu;
		if (t_fork_quiesce == nullptr && !cp.m_forker->WindowOpen()) {
			g_worker_draws = 0;
		}
		cursor.offset_dw += g_cp_op_func[opcode](cp, packet[0], packet + 1, total - cursor.offset_dw, total) + 1u;
		if (opcode == Pm4::IT_DRAW_INDEX_2) {
			cp.ForkAfterDraw(cursor.commands, cursor.offset_dw, true);
		}
	}
	if (cp.m_fork_busy) {
		cp.ForkLeave(execution);
	}
	while (!cp.m_forker->ReclaimWorkers()) { // A worker that was left comes back: what it did goes, too.
		std::this_thread::yield();
	}
	const auto&   stats = cp.m_forker->m_stats;
	const Outcome outcome {stats.worker_draws, stats.discarded_draws, stats.discards, stats.discards2};
	// What the log's "hitch:" line gets of it: each dropped window, and each wait for the workers of 1 ms or more.
	const auto hitch  = Hitch::g_ledger.Take();
	const auto waited = hitch.ns[static_cast<size_t>(Hitch::Part::Worker)];
	Same(hitch.fork_drops, stats.discards, "dropped windows in the hitch line");
	Check(waited <= stats.wait_ns && stats.wait_ns - waited < stats.forks * 1'000'000u + 1u, "waits for workers in the hitch line",
	      waited, stats.wait_ns);
	cp.m_forker.reset();
	const auto& recorded = renderer->scheduler.stream;
	Same(recorded.size(), stream.draws, "draws the card got");
	for (uint32_t i = 0; i < recorded.size(); i++) {
		Same(recorded[i].args.index_count, i, "a draw is not in its place");
	}
	Same(Common::DebugCounters::Get(Counter::Draws) - draws, stream.draws, "\"Draws\" counts");
	Same(Common::DebugCounters::Get(Counter::DrawInstances) - instances, stream.instances, "\"Instances\" counts");
	if (taken) {
		FrameCensus::g_census.Flip(Common::DebugCounters::Get(Counter::Draws), 0);
	}
	Same(FrameCensus::g_census.Take([&stream](const FrameCensus::Frame& frame) {
		uint64_t copies = 0;
		Same(frame.list.Draws().size(), stream.draws, "the frame's list");
		Same(frame.all_draws, stream.draws, "the frame's draws by the counter");
		Same(frame.lost, 0, "draws without room in the list");
		for (uint32_t i = 0; i < stream.draws; i++) {
			const auto& draw = frame.list.Draws()[i];
			Same(draw.vertex, i, "a draw is not in its place in the frame's list");
			Same(frame.list.Colors(draw)[0], i, "a draw has another one's target");
			Same(frame.list.Buffers(draw)[0] >> 32u, i, "a draw has another one's buffer");
			copies += draw.instances;
		}
		Same(copies, stream.instances, "copies in the frame's list");
	}) ? 1 : 0, taken ? 1 : 0, "a frame that was asked for, and no other");
	const auto hud = g_hud_draws.Take();
	Same(hud.draws, stream.draws, "the info display's draws");
	const auto top = std::max_element(stream.sizes.begin(), stream.sizes.end(),
	                                  [](const auto& a, const auto& b) { return a.second < b.second; });
	Same(hud.size, top != stream.sizes.end() ? top->first : 0, "the info display's render size");
	return outcome;
}

void AllStand() {
	Stream s;
	for (uint32_t i = 0; i < 4; i++) {
		s.Run({}, i);
	}
	const auto o = Play("all windows stand", s);
	Same(o.kept, 200, "worker draws kept");
	Same(o.thrown, 0, "worker draws thrown away");
}

// The window is dropped when both workers are done: 50 draws are done twice. Were they counted twice, the size only
// the workers' part has would become the render size (100 against 52).
void AllThrownAway() {
	Stream s;
	s.Run({{30, {Drop, 50}}}, 1);
	const auto o = Play("a finished window is dropped", s);
	Same(o.dropped, 1, "windows dropped");
	Same(o.thrown, 50, "worker draws thrown away");
	Same(o.kept, 0, "worker draws kept");
}

// ...and when they are in the middle: the first in its 5th draw, the second in its 3rd.
void SomeThrownAway() {
	Stream s;
	s.Run({{First + 4, {Held, 0}}, {Second + 2, {Held, 0}}, {30, {Drop, 8}}}, 1);
	s.Run();
	const auto o = Play("an unfinished window is dropped", s);
	Same(o.thrown, 8, "worker draws thrown away");
	Same(o.kept, 50, "worker draws kept"); // The second run's.
}

// The first worker leaves its 10th draw, before or behind the count: nine stand, and the second one's 25 do not. The draw it left
// and those behind it are the graphics thread's or another window's.
void OneGivenUp(uint32_t action, const char* part) {
	Stream s;
	s.Run({{First + 9, {action, 0}}}, 3);
	const auto o = Play(part, s);
	Check(o.kept >= 9, "worker draws kept", o.kept, 9);
	Same(o.dropped, 0, "windows dropped");
	Same(o.dropped2, 1, "second parts dropped");
	Same(o.thrown, 25, "worker draws thrown away");
}

// The first worker waits for a lock the graphics thread holds. It is left there, and comes back much later.
void OneLeft() {
	Stream s;
	s.Draw(TakeLock);
	s.Run({{First + 6, {Waits, 0}}, {30, {DropWaiting, 6 + 25}}}, 1);
	s.Draw(GiveLock);
	const auto o = Play("a worker is left at a lock", s);
	Same(o.dropped, 1, "windows dropped");
	Same(o.thrown, 6 + 25, "worker draws thrown away");
}

// The graphics thread is done with its part long before a worker is.
void OneSlow() {
	Stream s;
	s.Run({{First + 3, {Slow, 30}}});
	const auto o = Play("a slow worker", s);
	Same(o.kept, 50, "worker draws kept");
}

// Anything, anywhere: how much is thrown away depends on the threads here, the counts do not.
void Anything(uint32_t seed) {
	std::mt19937 random(seed);
	const auto   pick = [&random](uint32_t n) { return static_cast<uint32_t>(random() % n); };
	Stream       s;
	for (uint32_t runs = 1 + pick(5); runs != 0; runs--) {
		const uint32_t rate = 10u + pick(100);
		for (uint32_t i = 1 + pick(300); i != 0; i--) {
			constexpr std::array<uint32_t, 3> Some {Drop, Cannot, GivesUp};
			s.Draw(pick(rate) == 0 ? Some[pick(3)] : Plain, 0, pick(pick(2) == 0 ? 4 : 1));
		}
		s.Break();
	}
	(void)Play("random stream " + std::to_string(seed), s);
}

} // namespace
} // namespace Libs::Graphics

static void Switch(const char* name, const char* value) {
#ifdef _WIN32
	_putenv_s(name, value);
#else
	setenv(name, value, 1);
#endif
}

int main() {
	using namespace Libs::Graphics;
	Switch("KYTY_FORK_DRAWS", "3");
	Switch("KYTY_FORK_WORKERS", "2");
	Switch("KYTY_FORK_WORKER_PERCENT", "25");
	Switch("KYTY_FORK_RUNS", "0");
	Hitch::g_on = true;
	std::printf("ForkDrawCountsTests\n"); // (The forker prints its own lines below.)
	AllStand();
	for (uint32_t i = 0; i < 2; i++) { // (Once in a frame that is taken apart.)
		AllThrownAway();
		SomeThrownAway();
		SomeThrownAway();
		OneGivenUp(Cannot, "a worker leaves a draw before it counts");
		OneGivenUp(GivesUp, "a worker leaves a draw after it counted");
		OneLeft();
		OneSlow();
	}
	for (uint32_t seed = 0; seed < 60; seed++) {
		Anything(seed);
	}
	std::printf("ForkDrawCountsTests: ok\n");
	return 0;
}
