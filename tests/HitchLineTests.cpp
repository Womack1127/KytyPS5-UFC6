// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The log's "hitch:" line (hitchLine.h): what it says for made-up frames, that time inside other time counts once, and that
// no count is lost when several threads record. Then the engine's own drainStats.cpp, compiled in, from the wait to the line.
// With the argument "bench" it prints what the new counting costs (a number for people, never a pass or fail).
#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/renderer/hitchLine.h"

#include "common/debugCounters.h"
#include "common/logging/log.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/host_gpu/renderer/threadSampler.h"
#include "kernel/pthread.h"
#include "loader/gamePatch.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace Libs::Graphics;
using Hitch::Frame;
using Hitch::Part;

// What drainStats.cpp asks of the rest of the engine.
static thread_local bool t_is_gpu_thread = false;
static thread_local bool t_is_game_thread = false;
static std::string       g_log;
namespace Libs::Graphics {
bool                  AbFeatureOff() noexcept { return false; }
std::atomic<uint32_t> g_debug_submission_queue {0};
void                  CoreGuardNoteFrame() noexcept {}
void                  CoreGuardNoteWindowFocus(bool) noexcept {}
void                  StopCoreGuards() noexcept {}
bool                  GuestGpu::IsGpuThread() noexcept { return t_is_gpu_thread; }
} // namespace Libs::Graphics
namespace Libs::LibKernel {
uint64_t KYTY_SYSV_ABI KernelReadTsc() { return 0; }
uint64_t KYTY_SYSV_ABI KernelGetTscFrequency() { return 0; }
Pthread                PthreadSelfOrNull() { return t_is_game_thread ? reinterpret_cast<Pthread>(&t_is_game_thread) : nullptr; }
int KYTY_SYSV_ABI      PthreadGetname(Pthread, char*) { return -1; }
} // namespace Libs::LibKernel
namespace Loader::GamePatch {
std::string GameSpeedLine() { return {}; }
} // namespace Loader::GamePatch
namespace Log {
void WriteToConsoleAndLog(std::string_view text) { g_log += text; }
} // namespace Log

namespace {

void Check(bool condition, const char* text, const char* line = "") {
	if (!condition) {
		std::fprintf(stderr, "HitchLineTests: %s\n%s\n", text, line);
		std::fflush(stderr);
		std::_Exit(1);
	}
}

constexpr uint64_t Ms = 1'000'000;

uint64_t& Ns(Frame& frame, Part part, uint64_t n = 1) {
	frame.n[static_cast<size_t>(part)] = n;
	return frame.ns[static_cast<size_t>(part)];
}

Frame Long(uint64_t ms) {
	Frame frame;
	frame.number = 8341;
	frame.ms     = ms;
	return frame;
}

std::string Text(const Frame& frame) {
	const auto line = Hitch::FormatLine(frame);
	return line.data();
}

void Is(const Frame& frame, const char* want) {
	const auto text = Text(frame);
	if (text != want) {
		std::fprintf(stderr, "want: %s\n", want);
		Check(false, "a line is not what it should be", text.c_str());
	}
}

void Ends(const Frame& frame, const std::string& end) {
	const auto text = Text(frame);
	if (!text.ends_with(end)) {
		std::fprintf(stderr, "want: ...%s\n", end.c_str());
		Check(false, "the last words are wrong", text.c_str());
	}
}
void Says(const Frame& frame, const char* words) { Ends(frame, std::string(" mostly: ") + words); }
void Two(const Frame& frame, const char* first, const char* second) { Ends(frame, std::string(" largest: ") + first + ", " + second); }
bool Has(const std::string& text, const char* what) { return text.find(what) != std::string::npos; }
constexpr const char* CardOrGame = "waiting for the card or the game";

// Whole lines.
void Lines() {
	auto frame = Long(61);
	Ns(frame, Part::Shader, 2) = 31'940'000;
	frame.write_n              = 812;
	frame.write_ns = frame.write_one_ns = 9'100'000;
	Ns(frame, Part::Collector)          = 5 * Ms;
	frame.busy_ns                       = 14 * Ms;
	frame.draws                         = 4100;
	Is(frame, "hitch: frame 8341 took 61 ms: draws=4100 shader 31.9ms n=2 other 24.1ms card-busy 14.0ms write-faults 9.1ms n=812 gc-wait 5.0ms n=1 "
	          "mostly: building a shader");
	// Nothing recorded at all: the graphics thread was at work the whole time, or not running.
	Is(Long(50), "hitch: frame 8341 took 50 ms: draws=0 other 50.0ms mostly: drawing and other work");
	Is(Frame {}, "hitch: frame 0 took 0 ms: draws=0 other 0.0ms mostly: drawing and other work");
	// Several threads in page faults at the same time: the time of the one that spent most, never longer than the frame.
	frame                    = Long(60);
	frame.write_n            = 9000;
	frame.write_ns           = 240 * Ms;
	frame.write_one_ns       = 41 * Ms;
	frame.write_sender_ns    = 41 * Ms;
	Ns(frame, Part::Idle, 3) = 44 * Ms;
	Is(frame, "hitch: frame 8341 took 60 ms: draws=0 no-work 44.0ms n=3 write-faults 41.0ms n=9000 other 16.0ms "
	          "mostly: the game writing to watched memory");
	// Uploads and dropped windows, when there is room.
	frame            = Long(50);
	frame.upload     = 300u * 1024u * 1024u + 5u;
	frame.fork_drops = 7;
	Is(frame, "hitch: frame 8341 took 50 ms: draws=0 other 50.0ms upload=300MiB fork-drops=7 mostly: drawing and other work");
	// Without a part of half the frame, the two largest. A time that began before the frame has a mark.
	frame                  = Long(100);
	Ns(frame, Part::Shader) = 40 * Ms;
	Ns(frame, Part::Card)   = 35 * Ms;
	frame.cut               = 1u << static_cast<uint32_t>(Part::Card);
	Is(frame, "hitch: frame 8341 took 100 ms: draws=0 shader 40.0ms n=1 card-wait 35.0ms+ n=1 other 25.0ms "
	          "largest: building a shader, waiting for the card");
}

// The largest part in words.
void Words() {
	const struct {
		Part        part;
		const char* words;
		const char* field;
	} parts[] = {
	    {Part::Shader, "building a shader", " shader 40.0ms n=1"},
	    {Part::Ahead, "preparing shaders ahead", " shader-ahead 40.0ms n=1"},
	    {Part::Pipeline, "building a pipeline", " pipeline 40.0ms n=1"},
	    {Part::Card, "waiting for the card", " card-wait 40.0ms n=1"},
	    {Part::Collector, "freeing graphics memory", " gc-wait 40.0ms n=1"},
	    {Part::WriteFault, "the game writing to watched memory", " write-faults 40.0ms n=1"},
	    {Part::Upload, "copying data for the card", " upload-wait 40.0ms n=1"},
	    {Part::Worker, "waiting for a drawing thread", " worker-wait 40.0ms n=1"},
	    {Part::Blocked, CardOrGame, " no-work 40.0ms n=1"},
	    {Part::Idle, CardOrGame, " no-work 40.0ms n=1"},
	};
	const auto none = [](Part part) { return part == Part::Blocked || part == Part::Idle; };
	Check(std::size(parts) == Hitch::PartCount, "a part has no test");
	for (const auto& test: parts) {
		for (const auto& less: parts) { // The larger one is named, wherever it stands in the list.
			if (none(test.part) && none(less.part) && test.part != less.part) {
				continue;
			}
			auto frame           = Long(60);
			Ns(frame, test.part) = 40 * Ms;
			if (less.part != test.part) {
				Ns(frame, less.part) = 10 * Ms;
			}
			Says(frame, test.words);
			Check(Has(Text(frame), test.field), "the named part is not in the line", Text(frame).c_str());
			// Half of the frame is mostly, less is not.
			frame                = Long(100);
			Ns(frame, test.part) = 50 * Ms;
			Says(frame, test.words);
			Ns(frame, test.part) = 50 * Ms - 1;
			if (less.part != test.part) {
				Ns(frame, less.part) = 45 * Ms;
				Two(frame, test.words, less.words);
				Check(Has(Text(frame), less.field) || Has(Text(frame), " 45.0ms"), "the second part is not in the line", Text(frame).c_str());
			}
		}
	}
	// The thread of the game that sends the work explains the time in which the graphics thread had nothing to do ...
	auto frame            = Long(60);
	Ns(frame, Part::Idle) = 45 * Ms;
	Says(frame, CardOrGame);
	frame.write_n = 10, frame.write_ns = frame.write_one_ns = 35 * Ms; // (Another thread of the game: nobody waited for that one.)
	Says(frame, CardOrGame);
	frame.write_sender_ns = 35 * Ms;
	Says(frame, "the game writing to watched memory");
	frame.write_ns = frame.write_one_ns = frame.write_sender_ns = 0;
	frame.read_n = 1, frame.read_ns = frame.read_one_ns = frame.read_sender_ns = 35 * Ms;
	Says(frame, "the game reading the card's results");
	Check(Has(Text(frame), " read-faults 35.0ms n=1"), "no read faults", Text(frame).c_str());
	// ... and no time in which it worked, or built a shader.
	Ns(frame, Part::Idle) = 0;
	Says(frame, "drawing and other work");
	Ns(frame, Part::Shader) = 40 * Ms;
	Says(frame, "building a shader");
	// Together with the graphics thread's own.
	frame                       = Long(60);
	Ns(frame, Part::Idle)       = 50 * Ms;
	Ns(frame, Part::WriteFault) = 6 * Ms;
	frame.write_n = 1, frame.write_one_ns = frame.write_sender_ns = 25 * Ms;
	Says(frame, "the game writing to watched memory");
	// A card that worked for most of the frame is why everybody waited, and explains the rest.
	frame                 = Long(100);
	Ns(frame, Part::Card) = 45 * Ms;
	Ns(frame, Part::Idle) = 50 * Ms;
	frame.busy_ns         = 74 * Ms;
	Says(frame, CardOrGame);
	frame.busy_ns = 75 * Ms;
	Says(frame, "the graphics card was busy");
	Check(Has(Text(frame), " card-busy 75.0ms"), "no card time", Text(frame).c_str());
	Ns(frame, Part::Card) = 0, Ns(frame, Part::Idle) = 0;
	Says(frame, "the graphics card was busy");
	Ns(frame, Part::Shader) = 60 * Ms; // (Not what the graphics thread did itself.)
	Says(frame, "building a shader");
	// A present call that hangs. One refresh is normal and not in the line.
	frame            = Long(60);
	frame.present_ns = 40 * Ms;
	Says(frame, "showing the picture");
	Check(Has(Text(frame), " present 40.0ms"), "no present time", Text(frame).c_str());
	frame.present_ns = 16 * Ms;
	Check(!Has(Text(frame), "present"), "a normal present is in the line", Text(frame).c_str());
	// No time is longer than the frame.
	frame                 = Long(60);
	Ns(frame, Part::Idle) = 250 * Ms;
	Is(frame, "hitch: frame 8341 took 60 ms: draws=0 no-work 60.0ms+ n=1 mostly: waiting for the card or the game");
}

// Any numbers: one line, never longer than MaxLine, with the frame and its draws at the start, the words at the end, and in between
// the parts that the words name. No time in it is longer than the frame.
void AnyNumbers() {
	std::mt19937_64 random(20261227);
	size_t          longest = 0;
	const auto      number  = [&]() -> uint64_t {
        switch (random() % 6u) {
            case 0: return 0;
            case 1: return UINT64_MAX >> 5u;
            case 2: return random() % 1000u;
            default: return random() % (uint64_t {1} << (random() % 50u + 1u));
        }
	};
	static_assert(Hitch::MaxLine == 200); // (The launcher cuts such a line without losing its end.)
	const auto check = [&](const Frame& frame) {
		const auto text = Text(frame);
		longest         = std::max(longest, text.size());
		Check(text.size() <= Hitch::MaxLine, "a line is too long", text.c_str());
		char head[80];
		std::snprintf(head, sizeof(head), " took %llu ms: draws=%llu", static_cast<unsigned long long>(std::min<uint64_t>(frame.ms, 999999)),
		              static_cast<unsigned long long>(std::min<uint64_t>(frame.draws, 99999)));
		Check(text.starts_with("hitch: frame ") && Has(text, head), "no start", text.c_str());
		Check(text.find('\n') == std::string::npos, "two lines", text.c_str());
		const auto largest = Hitch::LargestParts(frame);
		const bool mostly  = largest[0].ns * 2u >= frame.LengthNs();
		const auto end = std::string(mostly ? " mostly: " : " largest: ") + largest[0].words + (mostly || largest[1].ns == 0 ? "" : std::string(", ") + largest[1].words);
		Check(text.ends_with(end), "no end", text.c_str());
		static constexpr const char* Named[] = {" shader ", " shader-ahead ", " pipeline ", " card-wait ", " gc-wait ", " write-faults ", " upload-wait ",
		                                        " worker-wait ", nullptr, nullptr, " read-faults ", " present ", " card-busy ", " other ",
		                                        " no-work "};
		static_assert(std::size(Named) == Hitch::FieldCount);
		for (int i = 0; i < (mostly || largest[1].ns == 0 ? 1 : 2); i++) {
			Check(Has(text, Named[largest[i].field]), "a named part is missing", text.c_str());
		}
		uint64_t parts = 0;
		for (size_t at = text.find("ms", text.find("draws=")); at != std::string::npos; at = text.find("ms", at + 1)) {
			const auto from = text.rfind(' ', at);
			const auto time = std::strtod(text.c_str() + from + 1, nullptr);
			if (text[at - 2] != '.') {
				continue; // (A word.)
			}
			Check(time <= static_cast<double>(frame.ms) + 0.05, "a part is longer than the frame", text.c_str());
			parts++;
		}
		Check(parts != 0, "no part", text.c_str());
	};
	for (int i = 0; i < 300000; i++) {
		Frame frame;
		frame.number = random() % 4u == 0 ? UINT64_MAX : number();
		frame.ms     = random() % 4u != 0 ? 50u + random() % 200u : number() % (uint64_t {1} << 40u);
		for (size_t part = 0; part < Hitch::PartCount; part++) {
			frame.n[part]  = number();
			frame.ns[part] = random() % 2u != 0 ? number() : random() % (frame.LengthNs() + 1u) / 4u;
		}
		frame.cut     = static_cast<uint32_t>(random());
		frame.write_n = number(), frame.write_ns = number(), frame.write_one_ns = number(), frame.write_sender_ns = number();
		frame.read_n = number(), frame.read_ns = number(), frame.read_one_ns = number(), frame.read_sender_ns = number();
		frame.present_ns = number(), frame.busy_ns = number(), frame.fork_drops = number();
		frame.draws = number(), frame.usual_draws = number(), frame.upload = number();
		check(frame);
	}
	// The longest there can be: two parts of just under half, at the limit of every number.
	for (size_t a = 0; a < Hitch::PartCount; a++) {
		for (size_t b = 0; b < Hitch::PartCount; b++) {
			Frame frame;
			frame.number = UINT64_MAX, frame.ms = uint64_t {1} << 40u, frame.draws = UINT64_MAX;
			frame.n.fill(UINT64_MAX / 64u);
			frame.cut     = ~0u;
			frame.write_n = UINT64_MAX / 64u, frame.write_one_ns = UINT64_MAX;
			frame.ns[a] = frame.LengthNs() / 100u * 48u;
			frame.ns[b] = frame.LengthNs() / 100u * 47u;
			check(frame);
		}
	}
	// In a frame as they are, the write faults and the collector are in it as well.
	for (size_t a = 0; a < Hitch::PartCount; a++) {
		for (size_t b = 0; b < Hitch::PartCount; b++) {
			auto frame    = Long(96);
			frame.draws   = 4100;
			frame.write_n = 812, frame.write_one_ns = 9 * Ms;
			Ns(frame, static_cast<Part>(b), 2) += 41 * Ms;
			Ns(frame, static_cast<Part>(a), 2) += 42 * Ms;
			Ns(frame, Part::Collector, 1) += 5 * Ms;
			const auto text = Text(frame);
			Check(Has(text, " write-faults ") && Has(text, " gc-wait "), "write faults or the collector", text.c_str());
		}
	}
	std::printf("HitchLineTests: longest line %zu characters\n", longest);
}

// Times within times count once, and only what lies in the frame: against the same intervals, counted moment by moment. A wait that
// is still open when the frame ends counts up to there, and its rest in the next frame.
void Within() {
	std::mt19937 random(7);
	uint32_t     cut_waits = 0, open_waits = 0;
	for (int round = 0; round < 10000; round++) {
		struct Span {
			Part     part;
			uint64_t begin, end;
			int      depth;
		};
		constexpr uint64_t Zero = 1600; // (An open wait's start is kept in steps of 16.)
		std::vector<Span>  spans;       // In the order in which they end.
		std::vector<int>   owner(12000, -1);
		uint64_t           clock = Zero;
		// One level of nesting inside another, up to four deep.
		const auto build = [&](auto&& self, int depth) -> void {
			const auto part  = static_cast<Part>(random() % Hitch::PartCount);
			const auto begin = clock;
			clock += random() % 3u * 16u;
			for (uint32_t i = random() % 4u; depth < 3 && i != 0; i--) {
				self(self, depth + 1);
				clock += random() % 3u * 16u;
			}
			clock += random() % 5u * 16u;
			spans.push_back({part, begin, clock, depth});
			for (auto at = begin; at < clock; at++) {
				if (at - Zero < owner.size() && owner[at - Zero] < 0) {
					owner[at - Zero] = static_cast<int>(part);
				}
			}
		};
		for (int i = 0; i < 3; i++) {
			build(build, 0);
			clock += random() % 4u * 16u;
		}
		if (clock - Zero > owner.size()) {
			continue;
		}
		Hitch::Ledger ledger;
		Hitch::t_thread_times = {}; // (The clock starts again.)
		(void)ledger.Take(Zero);
		// The frame ends somewhere. If a wait of the outermost level alone is open there, it was announced.
		const uint64_t flip  = Zero + random() % (clock - Zero + 1u);
		bool           taken = false;
		std::array<uint64_t, Hitch::PartCount> want[2] {}, got[2] {};
		bool                                   sure = true;
		const auto take = [&](uint64_t now) {
			const auto frame = ledger.Take(now);
			got[taken ? 1 : 0] = frame.ns;
			for (const auto time: frame.ns) {
				Check(time <= now - (taken ? flip : Zero), "a part is longer than the frame");
			}
			taken = true;
		};
		for (const auto& span: spans) {
			if (!taken && span.end >= flip) {
				const bool inside = std::any_of(spans.begin(), spans.end(), [&](const Span& other) {
					return &other != &span && other.begin < flip && other.end >= span.begin && other.begin >= span.begin && other.end <= span.end;
				});
				const bool open = span.begin < flip;
				if (open && span.depth == 0 && !inside) {
					const auto outer = ledger.Open(span.part, span.begin);
					take(flip);
					ledger.Close(outer);
					open_waits++;
				} else {
					sure = !open && span.depth == 0; // (What is open further out is not announced: its first piece is missing.)
					take(flip);
				}
			}
			ledger.OnGraphicsThread(span.part, span.end - span.begin, span.end);
		}
		if (!taken) {
			take(flip);
		}
		take(clock + 1);
		for (uint64_t at = Zero; at < clock; at++) {
			if (const int who = owner[at - Zero]; who >= 0) {
				want[at < flip ? 0 : 1][static_cast<size_t>(who)]++;
			}
		}
		Check(got[1] == want[1], "a time in the second frame was counted wrong");
		Check(!sure || got[0] == want[0], "a time in the first frame was counted wrong");
		cut_waits += sure ? 0u : 1u;
	}
	std::fprintf(stderr, "HitchLineTests: %u waits open at the frame's end, %u more frames with a time across it\n", open_waits, cut_waits);
	Check(cut_waits > 1000 && open_waits > 300, "too few waits across a frame's end");
	// Many short waits within one lookup (the critic's case), and more than the ledger remembers: never more than the lookup.
	for (const int waits: {30, 128, 1000}) {
		Hitch::Ledger ledger;
		Hitch::t_thread_times = {};
		for (int i = 1; i <= waits; i++) {
			ledger.OnGraphicsThread(Part::Card, 200, 100000 + static_cast<uint64_t>(i) * 200u);
		}
		const auto all = static_cast<uint64_t>(waits) * 200u;
		ledger.OnGraphicsThread(Part::Shader, all + 50, 100000 + all + 50);
		const auto frame = ledger.Take();
		Check(frame.ns[static_cast<size_t>(Part::Card)] == all && frame.ns[static_cast<size_t>(Part::Shader)] == 50,
		      "many waits within one lookup");
	}
	Hitch::Ledger fresh;
	Hitch::t_thread_times = {};
	fresh.OnGraphicsThread(Part::Card, 5000, 100); // Longer than the clock.
	Check(fresh.Take().ns[static_cast<size_t>(Part::Card)] == 100, "a time before the clock's start");
}

// The wait that is open at the frame's end.
void OpenWaits() {
	Hitch::Ledger ledger;
	Hitch::t_thread_times = {};
	(void)ledger.Take(100 * Ms);
	const auto outer = ledger.Open(Part::Idle, 110 * Ms);
	auto       frame = ledger.Take(160 * Ms);
	constexpr auto Idle = static_cast<size_t>(Part::Idle), Card = static_cast<size_t>(Part::Card);
	Check(frame.n[Idle] == 1 && frame.ns[Idle] >= 50 * Ms && frame.ns[Idle] < 50 * Ms + 16 && frame.cut == 0, "the open wait");
	frame = ledger.Take(260 * Ms); // Still open: the whole frame.
	Check(frame.n[Idle] == 1 && frame.ns[Idle] == 100 * Ms && frame.cut == 1u << Idle, "a wait over a whole frame");
	const auto inner = ledger.Open(Part::Card, 270 * Ms); // (Within the other one.)
	frame            = ledger.Take(300 * Ms);
	Check(frame.n[Card] == 1 && frame.ns[Card] >= 30 * Ms && frame.ns[Card] < 30 * Ms + 16 && frame.ns[Idle] == 0, "the inner open wait");
	ledger.Close(inner);
	ledger.OnGraphicsThread(Part::Card, 35 * Ms, 305 * Ms);
	frame = ledger.Take(306 * Ms); // (The outer one is open again.)
	Check(frame.ns[Card] == 5 * Ms && frame.ns[Idle] == 6 * Ms, "the outer wait behind the inner one");
	ledger.Close(outer);
	ledger.OnGraphicsThread(Part::Idle, 197 * Ms, 307 * Ms);
	ledger.OnGraphicsThread(Part::Card, 15 * Ms, 320 * Ms);
	frame = ledger.Take(320 * Ms);
	Check(frame.ns[Card] == 13 * Ms && frame.ns[Idle] == 1 * Ms && frame.cut == (1u << Card | 1u << Idle), "the rest of a wait");
	frame = ledger.Take(340 * Ms);
	Check(frame.n[Idle] == 0 && frame.ns[Idle] == 0 && frame.cut == 0, "a wait that is over");
	// The card and the game's threads are cut to the frame, too.
	ledger.CardBusy(60 * Ms, 345 * Ms);
	ledger.OnGameThread(true, 60 * Ms, 350 * Ms);
	frame = ledger.Take(360 * Ms);
	Check(frame.busy_ns == 5 * Ms && frame.write_one_ns == 10 * Ms && frame.cut == (1u << Hitch::BusyField | 1u << Hitch::WriteField), "cut to the frame");
	ledger.CardBusy(60 * Ms, 355 * Ms); // (Read late: all of it was in the frame before.)
	Check(ledger.Take(380 * Ms).busy_ns == 0, "another frame's work");
}

// Many threads record while one thread takes frames: nothing is lost, and nothing is counted twice.
void Threads() {
	Hitch::Ledger            ledger;
	constexpr int            Game = 4, Rounds = 1000000; // (Long enough to run at the same time where two cores are free.)
	std::atomic<bool>        go {false};
	const auto               start = [&go] {
        while (!go.load()) {
            std::this_thread::yield();
        }
	};
	std::atomic<int>         running {Game + 2};
	std::vector<std::thread> threads;
	for (int t = 0; t < Game; t++) {
		threads.emplace_back([&, t] {
			start();
			for (int i = 0; i < Rounds; i++) {
				ledger.OnGameThread((i + t) % 2 == 0, static_cast<uint64_t>(t) + 1u, 100);
				if (i % 8 == 0) {
					ledger.CardBusy(3, 100);
					ledger.Present(5);
				}
			}
			running--;
		});
	}
	for (int t = 0; t < 2; t++) { // (KYTY_CMD_SPLIT has two threads that count as the graphics thread.)
		threads.emplace_back([&, t] {
			start();
			for (uint64_t i = 1; i <= Rounds; i++) {
				const auto part  = static_cast<Part>(i % Hitch::PartCount);
				const auto outer = t == 0 ? ledger.Open(part, i * 10u) : 0; // (Only one announces its waits.)
				if (t == 0) {
					ledger.Close(outer);
				}
				ledger.OnGraphicsThread(part, 2, i * 10u);
				ledger.ForkDrop();
			}
			running--;
		});
	}
	Frame      all;
	uint64_t   parts = 0, counts = 0;
	const auto take  = [&] {
        const auto frame = ledger.Take();
        Check(frame.present_ns == 0 || frame.present_ns == 5, "a present time that nobody recorded");
        for (size_t i = 0; i < Hitch::PartCount; i++) {
            parts += frame.ns[i];
            counts += frame.n[i];
        }
        all.write_n += frame.write_n, all.write_ns += frame.write_ns;
        all.read_n += frame.read_n, all.read_ns += frame.read_ns;
        all.busy_ns += frame.busy_ns, all.fork_drops += frame.fork_drops;
	};
	go = true;
	while (running.load() != 0) {
		take();
	}
	for (auto& thread: threads) {
		thread.join();
	}
	take();
	Check(all.write_n + all.read_n == uint64_t {Game} * Rounds && all.write_n == all.read_n, "a page fault is lost");
	Check(all.write_ns + all.read_ns == (1u + 2u + 3u + 4u) * uint64_t {Rounds}, "a page fault's time is lost");
	Check(all.busy_ns == uint64_t {Game} * (Rounds / 8) * 3u, "the card's time is lost");
	Check(parts == 4u * uint64_t {Rounds} && counts == 2u * uint64_t {Rounds} && all.fork_drops == 2u * uint64_t {Rounds},
	      "the graphics thread's time is lost");
}

// The thread that spent most in page faults, one frame after another.
void OneThread() {
	Hitch::Ledger ledger;
	const auto    on_thread = [&](auto what) { std::thread(what).join(); };
	on_thread([&] { ledger.OnGameThread(true, 10, 100), ledger.OnGameThread(true, 15, 100), ledger.OnGameThread(false, 7, 100); });
	on_thread([&] {
		Hitch::t_sends_work = true;
		ledger.OnGameThread(true, 20, 100);
	});
	auto frame = ledger.Take();
	Check(frame.write_n == 3 && frame.write_ns == 45 && frame.write_one_ns == 25, "the thread with most write faults");
	Check(frame.write_sender_ns == 20 && frame.read_sender_ns == 0, "the thread that sends the work");
	Check(frame.read_n == 1 && frame.read_ns == 7 && frame.read_one_ns == 7, "read faults");
	// A thread's time starts anew with each frame, and an empty frame has none.
	ledger.OnGameThread(true, 4, 100);
	Check(ledger.Take().write_one_ns == 4, "a thread's first frame");
	ledger.OnGameThread(true, 3, 100);
	Check(ledger.Take().write_one_ns == 3, "a thread's time went over into the next frame");
	frame = ledger.Take();
	Check(frame.write_n == 0 && frame.write_ns == 0 && frame.write_one_ns == 0, "an empty frame");
	ledger.Present(9), ledger.Present(30), ledger.Present(8);
	Check(ledger.Take().present_ns == 30, "the longest present call");
}

void Rule() {
	Hitch::PrintRule rule;
	for (int i = 0; i < 5; i++) {
		Check(rule.Print(100 - i, 5), "one of the first is missing"); // 100 99 98 97 96
	}
	Check(!rule.Print(98, 5) && !rule.Print(50, 5), "more than the limit");
	Check(rule.Print(500, 5), "the longest behind the limit is missing"); // 500 100 99
	Check(!rule.Print(99, 5) && rule.Print(101, 5) && !rule.Print(100, 5), "the third longest");
}

// The engine's drainStats.cpp: what the wait sites record arrives in the line. Each frame is long because the test waits, and what is
// recorded at its end covers all of it: times of a minute, which are cut to the frame.
void Engine() {
	using namespace DrainStats;
	Hitch::t_thread_times = {};
	constexpr uint64_t Min   = 60'000 * Ms;
	g_enabled                = true;
	std::string text;
	const auto  frame = [&](auto what) {
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		g_log.clear();
		what();
		CountFrame(true);
		if (const auto at = g_log.find("hitch: frame "); at != std::string::npos) {
			g_log.erase(0, at); // (Long waits have lines of their own.)
		}
		text = g_log.substr(0, g_log.find('\n'));
	};
	const auto nothing = [] {};
	const auto expect  = [&](auto what, const char* field, const char* words) {
		frame(what);
		Check(Has(text, field), field, text.c_str());
		Check(text.ends_with(std::string(" mostly: ") + words), words, text.c_str());
	};
	constexpr const char* Other = "drawing and other work";
	CountFrame(true); // The first frame has no length.
	expect(nothing, " other ", Other);
	Check(text.starts_with("hitch: frame 2 took "), "no line for a long frame", text.c_str());
	const auto detail = g_log.find("\nhitch-detail: frame 2:");
	Check(detail != std::string::npos && g_log.find(" | frame draws=", detail) != std::string::npos && g_log.ends_with("\n") &&
	          std::count(g_log.begin(), g_log.end(), '\n') == 2,
	      "the counts behind the line", g_log.c_str());
	t_is_gpu_thread = true;
	// Through the timers that the wait sites use: a wait within a shader lookup counts once, as the wait.
	(void)Hitch::g_ledger.Take(SteadyTime(std::chrono::steady_clock::now()));
	const auto before = std::chrono::steady_clock::now();
	std::thread([] { // (On a thread of its own: only one thread at a time announces its waits.)
		t_is_gpu_thread = true;
		SlowLookupTimer compile(Kind::ShaderCompile);
		{
			ReasonScope reason(Reason::BufferGc);
			WaitTimer   wait(Kind::TickWait);
			std::this_thread::sleep_for(std::chrono::milliseconds(60));
		}
	}).join();
	const auto passed = SteadyTime(std::chrono::steady_clock::now()) - SteadyTime(before);
	const auto timed  = Hitch::g_ledger.Take(SteadyTime(std::chrono::steady_clock::now()));
	Check(timed.n[static_cast<size_t>(Part::Shader)] == 1 && timed.n[static_cast<size_t>(Part::Collector)] == 1 &&
	          timed.ns[static_cast<size_t>(Part::Collector)] >= 50 * Ms &&
	          timed.ns[static_cast<size_t>(Part::Shader)] + timed.ns[static_cast<size_t>(Part::Collector)] <= passed + Ms,
	      "a wait counts for the shader as well");
	// Each wait site of the graphics thread, by its kind and reason. Cut to the frame: marked.
	const struct {
		Kind        kind;
		Reason      reason;
		const char* field;
		const char* words;
	} sites[] = {
	    {Kind::FullDrain, Reason::Unmap, " card-wait ", "waiting for the card"},
	    {Kind::TickWait, Reason::UploadRingWrap, " card-wait ", "waiting for the card"},
	    {Kind::PriorityWait, Reason::Predicate, " card-wait ", "waiting for the card"},
	    {Kind::FullDrain, Reason::BufferGc, " gc-wait ", "freeing graphics memory"},
	    {Kind::TickWait, Reason::TextureGc, " gc-wait ", "freeing graphics memory"},
	    {Kind::ShaderCompile, Reason::Unattributed, " shader ", "building a shader"},
	    {Kind::PipelineCreate, Reason::Unattributed, " pipeline ", "building a pipeline"},
	    {Kind::Lookahead, Reason::Unattributed, " shader-ahead ", "preparing shaders ahead"},
	    {Kind::BlockedPoll, Reason::Unattributed, " no-work ", CardOrGame},
	    {Kind::GpuThreadIdle, Reason::Unattributed, " no-work ", CardOrGame},
	};
	for (const auto& site: sites) {
		expect(
		    [&] {
			    Record(Kind::GpuGap, Reason::Unattributed, NoPm4Op, Min); // Parts of others, or no time of ours.
			    Record(Kind::QueueLockWait, Reason::Unattributed, NoPm4Op, Min);
			    Record(Kind::Submit, Reason::Unattributed, NoPm4Op, Min);
			    Record(Kind::Readback, Reason::Unattributed, NoPm4Op, Min);
			    Record(site.kind, site.reason, NoPm4Op, Min);
		    },
		    site.field, site.words);
		Check(Has(text, "ms+ n=1"), "a wait longer than the frame has no mark", text.c_str());
	}
	// A collection: one drain, then the callbacks. One wait.
	expect(
	    [&] {
		    const auto now = SteadyTime(std::chrono::steady_clock::now());
		    RecordUntil(Kind::FullDrain, Reason::BufferGc, NoPm4Op, Min, now - 5000);
		    RecordUntil(Kind::PriorityWait, Reason::BufferGc, NoPm4Op, 4000, now);
	    },
	    " gc-wait ", "freeing graphics memory");
	Check(Has(text, "ms+ n=1 "), "one collection", text.c_str());
	// The graphics thread's own write fault. Its read faults are waits for the card, recorded where it waits.
	const auto fault = [&](bool write, uint64_t ns) { RecordFaultSite(1, 0x1000, write, ns, SteadyTime(std::chrono::steady_clock::now())); };
	expect([&] { fault(true, Min); }, " write-faults ", "the game writing to watched memory");
	expect([&] { fault(false, Min); }, " other ", Other);
	// A wait for the upload helper, from 0.1 ms.
	expect([&] { NoteUploadWait(SteadyTime(std::chrono::steady_clock::now()) - Min); }, " upload-wait ", "copying data for the card");
	NoteUploadWait(SteadyTime(std::chrono::steady_clock::now()));
	(void)Hitch::g_ledger.Take(SteadyTime(std::chrono::steady_clock::now()));
	t_is_gpu_thread = false;

	// Case A of the critic: the graphics thread idles until behind the flip. The frame has the wait up to its end, the next one the rest.
	{
		std::atomic<int> step {0};
		const auto       until = [&step](int n) {
			while (step.load() < n) {
				std::this_thread::sleep_for(std::chrono::microseconds(200));
			}
		};
		CountFrame(true);
		std::thread graphics([&] {
			t_is_gpu_thread = true;
			{
				WaitTimer idle(Kind::GpuThreadIdle);
				step = 1;
				until(2);
			}
			step = 3;
			until(4);
		});
		until(1);
		expect(nothing, " no-work ", CardOrGame);
		Check(!Has(text, "+"), "an open wait that began in the frame", text.c_str());
		expect(nothing, "ms+ n=1", CardOrGame); // (A whole frame of it.)
		step = 2;
		until(3);
		expect(nothing, " other ", Other); // (The rest of the wait is short, and it is no longer open.)
		step = 4;
		graphics.join();
	}

	// The game's threads: a write fault of the one that sends work, while the graphics thread has nothing to do.
	const auto idle = [&] {
		t_is_gpu_thread = true;
		Record(Kind::GpuThreadIdle, Reason::Unattributed, NoPm4Op, Min);
		t_is_gpu_thread = false;
	};
	const auto on_thread = [&](bool game, bool sends, auto what) {
		std::thread([&] {
			t_is_game_thread    = game;
			Hitch::t_sends_work = sends;
			what();
		}).join();
	};
	expect([&] { on_thread(true, true, [&] { fault(true, Min); Record(Kind::TickWait, Reason::GuestWriteFault, NoPm4Op, Min); }); idle(); },
	       " write-faults ", "the game writing to watched memory");
	Check(Has(text, "ms+ n=1 ") && !Has(text, "card-wait"), "a wait within a fault counts once more", text.c_str());
	Check(Has(g_log, " game-faults write n=1 "), "all threads' faults in the detail line", g_log.c_str());
	expect([&] { on_thread(true, false, [&] { fault(true, Min); }); idle(); }, " write-faults ", CardOrGame); // Another thread of the game.
	expect([&] { on_thread(true, true, [&] { fault(true, Min); }); }, " write-faults ", Other);               // Nobody waited for it.
	expect([&] { on_thread(false, true, [&] { fault(true, Min); }); idle(); }, " no-work ", CardOrGame);      // A drawing worker.
	Check(!Has(text, "write-faults"), "a worker's fault is the game's", text.c_str());
	expect([&] { on_thread(true, true, [&] { fault(false, Min); }); idle(); }, " read-faults ", "the game reading the card's results");
	expect([&] { on_thread(true, true, [&] { Record(Kind::TickWait, Reason::KernelInvalidate, NoPm4Op, Min); }); idle(); }, " write-faults ",
	       "the game writing to watched memory");
	expect([&] { Record(Kind::Submit, Reason::PresentFrame, NoPm4Op, Min); }, " present ", "showing the picture");
	expect([&] { Record(Kind::Submit, Reason::Unattributed, NoPm4Op, Min); Record(Kind::TickWait, Reason::PresentFrame, NoPm4Op, Min); }, " other ", Other);
	Check(!Has(text, "submit") && !Has(text, "card-wait"), "another thread's time", text.c_str());
	expect([&] { Record(Kind::GpuBusy, Reason::Unattributed, NoPm4Op, Min); }, " card-busy ", "the graphics card was busy");
	expect([&] { RecordUntil(Kind::GpuBusy, Reason::Unattributed, NoPm4Op, Min, 1000); }, " other ", Other); // (Long before this frame.)
	expect([&] { Hitch::g_ledger.ForkDrop(); }, " fork-drops=1", Other);
	// Draws, uploads, and every frame starts anew.
	expect(
	    [&] {
		    Common::DebugCounters::Add(Common::DebugCounters::Counter::Draws, 4100);
		    Common::DebugCounters::Add(Common::DebugCounters::Counter::BufferUploadBytes, 30u << 20u);
		    Common::DebugCounters::Add(Common::DebugCounters::Counter::TextureUploadBytes, 12u << 20u);
	    },
	    " upload=42MiB", Other);
	Check(Has(text, " ms: draws=4100 "), "the draws", text.c_str());
	expect(nothing, " ms: draws=0 other ", Other);
	Check(!Has(text, "upload") && !Has(text, "drops"), "the last frame's counts are in this one", text.c_str());
}

void Bench() {
	using Clock             = std::chrono::steady_clock;
	const auto   per        = [](Clock::time_point begin, int n) {
        return std::chrono::duration<double, std::nano>(Clock::now() - begin).count() / n;
	};
	constexpr int Rounds = 2'000'000;
	auto&         ledger = Hitch::g_ledger;
	uint64_t      sum    = 0;
	for (int warm = 0; warm < 2; warm++) {
		auto begin = Clock::now();
		for (int i = 0; i < Rounds; i++) {
			ledger.OnGraphicsThread(Part::Card, 1, static_cast<uint64_t>(i) * 10u + 100u);
			ledger.OnGameThread(true, 1, 1000);
			sum += ledger.Take().ns[3];
		}
		const double frame = per(begin, Rounds);
		begin              = Clock::now();
		for (int i = 0; i < Rounds; i++) {
			ledger.OnGraphicsThread(Part::Card, 1, static_cast<uint64_t>(i) * 10u + 100u);
		}
		const double wait = per(begin, Rounds);
		begin             = Clock::now();
		for (int i = 0; i < Rounds; i++) {
			ledger.OnGameThread(true, 1, 1000);
		}
		const double fault = per(begin, Rounds);
		begin              = Clock::now();
		for (int i = 0; i < Rounds; i++) {
			DrainStats::Record(DrainStats::Kind::IndirectArgsCpu, DrainStats::Reason::Unattributed, 0x24, 1);
		}
		const double indirect = per(begin, Rounds);
		t_is_gpu_thread       = true;
		begin                 = Clock::now();
		for (int i = 0; i < Rounds; i++) {
			DrainStats::RecordUntil(DrainStats::Kind::TickWait, DrainStats::Reason::BufferGc, 0x24, 1, static_cast<uint64_t>(i) * 10u + 100u);
		}
		const double record = per(begin, Rounds);
		t_is_gpu_thread     = false;
		Frame long_frame    = Long(61);
		long_frame.ns.fill(3 * Ms), long_frame.n.fill(2);
		begin = Clock::now();
		for (int i = 0; i < 100000; i++) {
			sum += static_cast<uint64_t>(Hitch::FormatLine(long_frame)[i % 40]);
		}
		if (warm != 0) {
			std::printf("ns: a frame (one wait, one fault, Take) %.1f | a wait on the graphics thread %.1f | a page fault %.1f | "
			            "Record of an indirect draw %.1f, of a wait %.1f | the text of a long frame %.0f (%llu)\n",
			            frame, wait, fault, indirect, record, per(begin, 100000), static_cast<unsigned long long>(sum % 10u));
		}
	}
}

} // namespace

int main(int argc, char** argv) {
	if (argc > 1 && std::strcmp(argv[1], "bench") == 0) {
		Bench();
		return 0;
	}
	Lines();
	Words();
	AnyNumbers();
	Within();
	Threads();
	OpenWaits();
	OneThread();
	Rule();
	Engine();
	std::printf("HitchLineTests: ok\n");
	return 0;
}
