// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// What the graphics card was given last (lastWork.h): the "gpu-last:" and "gpu-last-more:" lines of a lost device for
// histories made up here, letter by letter, and the notes of three threads that write at the same time while a fourth
// makes the report. Threads are made to meet with relaxed atomics only: those order the test, and leave a missing order
// in the code itself for the thread checker to see.
//   last_work_tests          the tests
//   last_work_tests bench    the cost of the notes of a frame of 5,000 draws and 1,000 dispatches
#include "graphics/host_gpu/renderer/lastWork.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <thread>
#include <vector>

using namespace Libs::Graphics;

// The report has to work when no memory is left (TestReport). (The thread checker brings its own operator new.)
static std::atomic<bool> g_no_memory {false};
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete" // (It looks into the operator new below.)
#endif
#if defined(__SANITIZE_THREAD__)
#define LAST_WORK_TESTS_OWN_NEW 0
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define LAST_WORK_TESTS_OWN_NEW 0
#endif
#endif
#ifndef LAST_WORK_TESTS_OWN_NEW
#define LAST_WORK_TESTS_OWN_NEW 1
void*                    operator new(std::size_t size) {
	void* const memory = g_no_memory.load(std::memory_order_relaxed) ? nullptr : std::malloc(size != 0 ? size : 1);
	if (memory == nullptr) {
		throw std::bad_alloc();
	}
	return memory;
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
#endif

namespace {

constexpr uint64_t Second = 1'000'000'000; // (The tests' own time: none of them asks the clock.)

void Check(bool condition, const char* text) {
	if (!condition) {
		std::fprintf(stderr, "LastWorkTests: %s\n", text);
		std::fflush(stderr);
		std::_Exit(1);
	}
}

using Lines = std::vector<std::string>;

// The rules every report keeps.
void CheckForm(const Lines& lines) {
	size_t first = 0;
	while (first < lines.size() && lines[first].starts_with("gpu-last: ")) {
		first++;
	}
	Check(first != 0 && first <= LastWork::MaxLines, "the number of lines for the form");
	Check(lines.size() - first <= LastWork::MoreLines + 1u, "the number of lines for the log");
	Check(lines.size() - first <= LastWork::MoreLines || lines.back().starts_with("gpu-last-more: left out: "), "the last line");
	for (size_t i = 0; i < lines.size(); i++) {
		Check(lines[i].size() <= LastWork::MaxChars && lines[i].find('\n') == std::string::npos, "a line is too long");
		Check(i < first || lines[i].starts_with("gpu-last-more: "), "a line has another start");
	}
}

void Expect(uint64_t finished, uint64_t submitted, const Lines& want, const char* text, uint64_t now = Second) {
	const auto got = LastWork::Describe(finished, submitted, now);
	CheckForm(got);
	if (got != want) {
		std::fprintf(stderr, "LastWorkTests: %s\n", text);
		for (const auto& line: got) {
			std::fprintf(stderr, "  got  %s\n", line.c_str());
		}
		for (const auto& line: want) {
			std::fprintf(stderr, "  want %s\n", line.c_str());
		}
		std::_Exit(1);
	}
}

std::atomic<uint64_t> g_tick {1};     // As MasterSemaphore's open tick.
std::atomic<uint64_t> g_finished {0}; // The newest finished one it believes, and
std::atomic<uint64_t> g_refused {0};  // an answer it does not.

// From nothing. (No other thread runs.) The shaders used before stay known: each test has its own, or its own time.
void Clear() {
	for (auto& lane: LastWork::g_lanes) {
		lane.next = 0;
		for (auto& note: lane.notes) {
			note.key = note.vertex = note.what = 0;
		}
	}
	LastWork::Attach(0);
	g_tick = 1;
}
void Draw(uint64_t pixel, uint64_t vertex, uint32_t times = 1, uint32_t count = 0) {
	for (; times != 0; times--) {
		LastWork::Add(LastWork::Draw, pixel, vertex, count);
	}
}
void Dispatch(uint64_t shader, uint32_t times = 1) {
	for (; times != 0; times--) {
		LastWork::Add(LastWork::Dispatch, shader);
	}
}
// A worker's notes, made on a thread of its own.
template <class Run>
void AsWorker(uint32_t worker, Run&& run) {
	std::thread([&] {
		LastWork::Attach(1u + worker);
		run();
	}).join();
}

const std::string None = "; no new shaders in 10 s";
const std::string Rest = "gpu-last-more: the rest, oldest first (draws ps/vs, dispatches cs, xN: N times, n: vertices or indices)";
std::string       Hex(uint64_t value) {
    char text[20];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(value));
    return text;
}

void TestBeforeStart() {
	LastWork::Attach(0);
	Draw(1, 2);
	LastWork::NotePipeline(LastWork::Draw, 1, 2);
	Check(LastWork::t_lane == nullptr && LastWork::g_lanes[0].next == 0, "a note although it is not on");
	Check(LastWork::OnValue(nullptr) && LastWork::OnValue("") && LastWork::OnValue("1") && !LastWork::OnValue("0") &&
	          LastWork::OnValue("00"),
	      "KYTY_GPU_LAST");
	Check(LastWork::FinishedTick() == nullptr, "ticks before the start");
	LastWork::Start(g_tick, g_finished, &g_refused);
	Check(LastWork::FinishedTick() == &g_finished, "the ticks of the start");
}

void TestWord() {
	using LastWork::CountOf, LastWork::TickOf;
	constexpr uint64_t Turn = uint64_t {1} << 24u;
	for (const uint64_t tick: {uint64_t {0}, uint64_t {5}, Turn - 1, Turn, Turn + 3, 7 * Turn + 12345}) {
		const auto what = LastWork::Pack(LastWork::Dispatch, 77, tick);
		Check(static_cast<uint8_t>(what) == LastWork::Dispatch && CountOf(what) == 77, "a note's kind or count");
		for (const uint64_t apart: {0, 1, 5000, 8'000'000}) {
			Check(TickOf(what, tick + apart) == tick, "a tick behind the open one");
			Check(tick < apart || TickOf(what, tick - apart) == tick, "a tick in front of the open one");
		}
	}
	Check(CountOf(LastWork::Pack(LastWork::Draw, UINT32_MAX, UINT64_MAX)) == UINT32_MAX, "the largest count");
	Check(static_cast<uint8_t>(LastWork::Pack(LastWork::Spliced, UINT32_MAX, 0)) == LastWork::Spliced && TickOf(LastWork::Pack(LastWork::Spliced, UINT32_MAX, 9), 10) == 9, "a count runs over");
}

void TestLines() {
	Clear();
	Expect(0, 0, {"gpu-last: finished tick 0, submitted 0: nothing unfinished" + None}, "nothing at all");
	g_tick = 7; // Finished.
	Draw(0xaaaa, 0xbbbb);
	g_tick = 8;
	Draw(0x1111111111111111, 0x2222222222222222, 2, 36);
	Draw(0x1111111111111111, 0x2222222222222222, 1, 5120);
	Dispatch(0x3333333333333333, 2);
	LastWork::Add(10, 0x123456789000); // buffer-copy: its keys say nothing, so all of them are one.
	LastWork::Add(10, 0x123456789100);
	g_tick = 9;
	Draw(0x4444444444444444, 0x4444444444444444, 1, 3); // Without a pixel shader.
	LastWork::Add(LastWork::DispatchAsync, 0x5555555555555555);
	Draw(0x1111111111111111, 0x2222222222222222);
	g_tick = 10; // Handed out, but vkQueueSubmit has not taken it.
	Draw(0xdddd, 0xeeee);
	g_tick = 11; // Still being recorded.
	Draw(0xdddd, 0xffff);
	Expect(7, 9,
	       {"gpu-last: oldest: draw ps=1111111111111111 vs=2222222222222222 x4 n=36-5120, dispatch cs=3333333333333333 x2, buffer-copy x2",
	        "gpu-last: finished tick 7, submitted 9: 5 draws, 3 dispatches, 2 other unfinished" + None,
	        "gpu-last: newest: dispatch-async cs=5555555555555555, draw vs=4444444444444444 n=3", Rest,
	        "gpu-last-more: 1111111111111111/2222222222222222 x4 n=36-5120, cs=3333333333333333 x2, buffer-copy x2, -/4444444444444444 n=3, "
	        "cs=5555555555555555"},
	       "two unfinished ticks");
	const Lines last {"gpu-last: oldest: draw vs=4444444444444444 n=3, dispatch-async cs=5555555555555555, "
	                  "draw ps=1111111111111111 vs=2222222222222222",
	                  "gpu-last: finished tick 8, submitted 9: 2 draws, 1 dispatches, 0 other unfinished" + None, Rest,
	                  "gpu-last-more: -/4444444444444444 n=3, cs=5555555555555555, 1111111111111111/2222222222222222"};
	Expect(8, 9, last, "one unfinished tick");
	Expect(9, 9,
	       {"gpu-last: finished tick 9, submitted 9: nothing unfinished" + None,
	        "gpu-last: finished last: draw ps=1111111111111111 vs=2222222222222222 x4 n=36-5120, dispatch-async cs=5555555555555555, "
	        "draw vs=4444444444444444 n=3"},
	       "nothing unfinished");
	// A tick can be finished before its vkQueueSubmit has come back.
	Expect(9, 8, {"gpu-last: finished tick 9, submitted 9: nothing unfinished" + None,
	              "gpu-last: finished last: draw ps=1111111111111111 vs=2222222222222222 x4 n=36-5120, dispatch-async "
	              "cs=5555555555555555, draw vs=4444444444444444 n=3"},
	       "finished before the submit came back");
	// A driver that names a tick nobody was given: what it said before counts.
	for (const uint64_t answer: {UINT64_MAX, uint64_t {12}}) {
		g_finished = 8;
		Lines want = last;
		want[1]    = "gpu-last: finished tick 8 (last good answer), submitted 9: 2 draws, 1 dispatches, 0 other unfinished" + None;
		want.insert(want.begin() + 2, "gpu-last-more: the driver then named tick " + std::to_string(answer) +
		                                  " as finished; the newest handed out is 10, so its last good answer counts");
		Expect(answer, 9, want, "an impossible finished tick");
		g_finished = 0;
	}
}

// Workers: their parts stand where the graphics thread put them in, without draws given up or windows dropped.
void TestWorkers() {
	Clear();
	uint64_t from[2] {}, to[2] {};
	Draw(1, 1);
	AsWorker(0, [&] {
		Draw(0xbad, 1, 5); // A window that was dropped: nobody takes these.
		from[0] = to[0] = LastWork::Position();
		Draw(2, 9, 2, 12);
		to[0] = LastWork::Position();
		Draw(0xbad, 2); // Given up in the middle.
	});
	AsWorker(1, [&] {
		from[1] = LastWork::Position();
		Draw(3, 9);
		Draw(4, 9);
		to[1] = LastWork::Position();
	});
	LastWork::Splice(0, from[0], to[0]);
	LastWork::Splice(1, from[1], to[1]);
	LastWork::Splice(1, to[1], to[1]); // Nothing done.
	Check(LastWork::Position() == 3, "a part without draws got a note");
	Draw(5, 5);
	const std::string counts = "gpu-last: finished tick 0, submitted 1: 6 draws, 0 dispatches, 0 other unfinished" + None;
	const std::string newest = "gpu-last: newest: draw vs=" + Hex(5) + ", draw ps=" + Hex(4) + " vs=" + Hex(9);
	Expect(0, 1,
	       {"gpu-last: oldest: draw vs=" + Hex(1) + ", draw ps=" + Hex(2) + " vs=" + Hex(9) + " x2 n=12, draw ps=" + Hex(3) + " vs=" + Hex(9),
	        counts, newest, Rest,
	        "gpu-last-more: -/" + Hex(1) + ", " + Hex(2) + "/" + Hex(9) + " x2 n=12, " + Hex(3) + "/" + Hex(9) + ", " + Hex(4) + "/" + Hex(9),
	        "gpu-last-more: -/" + Hex(5)},
	       "the workers' parts");
	// The worker went on and wrote over its first draw: that one is counted and has no name any more.
	AsWorker(0, [&] { Draw(0xbad, 3, static_cast<uint32_t>(from[0] + LastWork::RingSize - LastWork::Position())); });
	Expect(0, 1,
	       {"gpu-last: oldest: draw vs=" + Hex(1) + ", draw ps=" + Hex(2) + " vs=" + Hex(9) + " n=12, draw ps=" + Hex(3) + " vs=" + Hex(9),
	        counts, newest, Rest,
	        "gpu-last-more: -/" + Hex(1) + ", " + Hex(2) + "/" + Hex(9) + " n=12, " + Hex(3) + "/" + Hex(9) + ", " + Hex(4) + "/" + Hex(9),
	        "gpu-last-more: -/" + Hex(5), "gpu-last-more: left out: 0 unfinished shaders (0 new), 0 finished new ones, 1 draws without a name"},
	       "a worker's lane that went round");
}

// More than the lines hold, and more than the ring holds.
void TestMany() {
	Clear();
	for (uint32_t i = 1; i <= 400; i++) {
		g_tick = i <= 200 ? 1 : 2;
		Draw(i, 0x1000);
	}
	Dispatch(0x77);
	Lines want {"gpu-last: oldest: draw ps=" + Hex(1) + " vs=" + Hex(0x1000) + ", draw ps=" + Hex(2) + " vs=" + Hex(0x1000),
	            "gpu-last: finished tick 0, submitted 2: 400 draws, 1 dispatches, 0 other unfinished" + None,
	            "gpu-last: newest: dispatch cs=" + Hex(0x77) + ", draw ps=" + Hex(400) + " vs=" + Hex(0x1000) + ", draw ps=" + Hex(399) +
	                " vs=" + Hex(0x1000) + " +396 more",
	            Rest};
	for (uint32_t line = 0; line < 39; line++) {
		want.push_back("gpu-last-more: ");
		for (uint32_t i = 1; i <= 3; i++) {
			want.back() += (i != 1 ? ", " : "") + Hex(line * 3 + i) + "/" + Hex(0x1000);
		}
	}
	want.push_back("gpu-last-more: left out: 284 unfinished shaders (0 new), 0 finished new ones"); // 401 - 39 * 3.
	Expect(0, 2, want, "more than the lines hold");
	// More different shaders than the report has places: the oldest stay.
	Clear();
	for (uint32_t i = 1; i <= 5000; i++) {
		Draw(0x10000 + i, 0x1000);
	}
	auto lines = LastWork::Describe(0, 1, Second);
	CheckForm(lines);
	Check(lines[0].starts_with("gpu-last: oldest: draw ps=" + Hex(0x10001)) &&
	          lines[1].starts_with("gpu-last: finished tick 0, submitted 1: 5000 draws") &&
	          lines.back() == "gpu-last-more: left out: 3979 unfinished shaders (0 new), 0 finished new ones, 904 draws without a name", // 4096 - 39 * 3.
	      "more shaders than places");
	// Around the ring: tick 2 has RingSize + 5 notes. The writer may be at work on the oldest place, so one less is read.
	const auto around = [](const std::string& tail) {
		return Lines {"gpu-last: oldest: draw vs=" + Hex(0xa) + " x" + std::to_string(LastWork::RingSize - 5) + ", draw vs=" + Hex(0xb) + " x4",
		              "gpu-last: finished tick 1, submitted 2: at least " + std::to_string(LastWork::RingSize - 1) +
		                  " draws, 0 dispatches, 0 other unfinished" + None,
		              Rest, "gpu-last-more: -/" + Hex(0xa) + " x" + std::to_string(LastWork::RingSize - 5) + ", -/" + Hex(0xb) + " x4" + tail};
	};
	Clear();
	g_tick = 2;
	Draw(0xa, 0xa, static_cast<uint32_t>(LastWork::RingSize) + 1);
	Draw(0xb, 0xb, 4);
	Expect(1, 2, around(""), "around the ring");
	// The same place while the writer has begun the next note there (number `next`, not counted yet): nobody reads it.
	auto&      lane = LastWork::g_lanes[0];
	const auto next = lane.next.load();
	lane.notes[next % LastWork::RingSize].key    = 0xbad;
	lane.notes[next % LastWork::RingSize].vertex = 0xbad;
	Expect(1, 2, around(""), "a note half written");
	// The ring went round, but what it lost was finished: the numbers are exact.
	g_tick = 3;
	Draw(0xc, 0xc, 2);
	Expect(2, 3,
	       {"gpu-last: oldest: draw vs=" + Hex(0xc) + " x2",
	        "gpu-last: finished tick 2, submitted 3: 2 draws, 0 dispatches, 0 other unfinished" + None, Rest,
	        "gpu-last-more: -/" + Hex(0xc) + " x2"},
	       "around the ring with little unfinished");
	// The longest numbers there are.
	Clear();
	g_tick = uint64_t {1} << 60u;
	Draw(UINT64_MAX, UINT64_MAX - 1, 12000, UINT32_MAX);
	Draw(UINT64_MAX, UINT64_MAX - 1);
	lines = LastWork::Describe(g_tick - 1, g_tick, Second);
	CheckForm(lines);
	Check(lines[0].ends_with("vs=fffffffffffffffe x12001 n=4294967295"), "long numbers");
}

// New shaders: first used in the last ten seconds, whoever made their pipelines when.
void TestNew() {
	constexpr uint64_t At   = 1000 * Second;
	const auto         used = [](uint64_t time, LastWork::Kind kind, uint64_t key, uint64_t vertex) {
        LastWork::NotePipelineAt(At + time, kind, key, vertex);
	};
	const auto draw = [](uint64_t key, uint64_t vertex) { return "draw ps=" + Hex(key) + " vs=" + Hex(vertex); };
	Clear();
	const auto counts = [](uint32_t draws) {
		return "gpu-last: finished tick 0, submitted 1: " + std::to_string(draws) + " draws, 1 dispatches, 0 other unfinished";
	};
	used(0, LastWork::Draw, 0x61, 0x62); // Long known when the others come.
	used(1 * Second, LastWork::Dispatch, 0x71, 0);
	used(7 * Second, LastWork::Draw, 0x63, 0x62);
	used(8 * Second, LastWork::Draw, 0x64, 0x62);
	used(8 * Second, LastWork::Dispatch, 0x72, 0);
	used(9 * Second, LastWork::Draw, 0x65, 0x62);      // Its window was dropped: the card never got it.
	used(9 * Second, LastWork::Dispatch, 0x64, 0x62);  // (Same numbers, but no draw.)
	used(9 * Second, LastWork::Draw, 0x61, 0x62);      // Again: it stays as old as it is.
	Draw(0x61, 0x62, 2);
	Draw(0x63, 0x62, 1, 5120);
	Draw(0x64, 0x62, 3, 36);
	Dispatch(0x72);
	const Lines want {"gpu-last: new shaders, oldest first: " + draw(0x63, 0x62) + " n=5120, " + draw(0x64, 0x62) + " n=36 +1 more",
	                  "gpu-last: oldest: " + draw(0x61, 0x62) + " x2, dispatch cs=" + Hex(0x72), counts(6),
	                  "gpu-last-more: new: " + draw(0x63, 0x62) + " n=5120 5.5s ago, " + draw(0x64, 0x62) + " x3 n=36 4.5s ago",
	                  "gpu-last-more: new: dispatch cs=" + Hex(0x72) + " 4.5s ago",
	                  "gpu-last-more: new, not unfinished: dispatch cs=" + Hex(0x64) + " 3.5s ago, " + draw(0x65, 0x62) + " 3.5s ago",
	                  Rest, "gpu-last-more: " + Hex(0x61) + "/" + Hex(0x62) + " x2"};
	Expect(0, 1, want, "new shaders", At + 12 * Second + Second / 2);
	// Ten seconds are still new, more is not.
	auto lines = LastWork::Describe(0, 1, At + 17 * Second);
	Check(lines[0].starts_with("gpu-last: new shaders, oldest first: " + draw(0x63, 0x62)) && lines[3].ends_with(" 9.0s ago"), "shaders of ten seconds");
	lines = LastWork::Describe(0, 1, At + 17 * Second + 1);
	Check(lines[0].starts_with("gpu-last: new shaders, oldest first: " + draw(0x64, 0x62)) && lines[3].find(" 9.0s ago") != std::string::npos,
	      "shaders of more than ten seconds");
	lines = LastWork::Describe(0, 1, At + 19 * Second + 1);
	Check(lines[0].starts_with("gpu-last: oldest: ") && lines[1] == counts(6) + None, "old shaders");
	// Nothing unfinished: what is new is there all the same.
	Expect(1, 1,
	       {"gpu-last: finished tick 1, submitted 1: nothing unfinished",
	        "gpu-last: new shaders, oldest first: dispatch cs=" + Hex(0x64) + " 9.5s ago, " + draw(0x65, 0x62) + " 9.5s ago",
	        "gpu-last: finished last: dispatch cs=" + Hex(0x72) + ", " + draw(0x64, 0x62) + " x3 n=36",
	        "gpu-last-more: new, not unfinished: dispatch cs=" + Hex(0x64) + " 9.5s ago, " + draw(0x65, 0x62) + " 9.5s ago"},
	       "new shaders and nothing unfinished", At + 18 * Second + Second / 2 + 1);
	// The game goes on making new ones after the draw that hangs: that one stands first in the form, and all are in the log.
	for (const uint32_t behind: {0u, 1u, 2u, 40u, 300u}) {
		Clear();
		const uint64_t base = 0x100000u * (behind + 1u);
		Draw(0x61, 0x62, 20);
		for (uint32_t i = 0; i <= behind; i++) {
			used(100 * Second + i, LastWork::Draw, base + i, 0x62);
			Draw(base + i, 0x62);
		}
		for (uint32_t i = 1; i <= 200; i++) {
			Draw(i, 0x1000);
		}
		lines = LastWork::Describe(0, 1, At + 102 * Second);
		CheckForm(lines);
		Check(lines[0].starts_with("gpu-last: new shaders, oldest first: " + draw(base, 0x62)), "the first new shader stands first");
		uint32_t there = 0;
		for (uint32_t i = 0; i <= behind; i++) {
			there += std::any_of(lines.begin() + 1, lines.end(), [&](const std::string& line) {
				return line.starts_with("gpu-last-more: ") && line.find(draw(base + i, 0x62)) != std::string::npos;
			});
		}
		Check(there == (behind >= 40 ? 40u : behind + 1u), "new shaders in the log"); // 20 lines of 40, 2 on each.
		Check(behind < 40 || std::any_of(lines.begin(), lines.end(), [](const std::string& line) { return line == Rest; }), "room for the rest");
	}
	// Two threads use the same shaders for the first time; and FirstUse asks once.
	Clear();
	std::atomic<bool> flag {false};
	used(290 * Second, LastWork::Dispatch, 0x7777, 0);
	used(299 * Second, LastWork::Dispatch, 0x7777, 0);
	LastWork::FirstUse(flag, LastWork::Dispatch, 0x7777); // (The real time: known already.)
	Check(flag.load(), "the pipeline is not marked");
	lines = LastWork::Describe(0, 1, At + 300 * Second);
	Check(lines == Lines {"gpu-last: finished tick 0, submitted 1: nothing unfinished",
	                      "gpu-last: new shaders, oldest first: dispatch cs=" + Hex(0x7777) + " 10.0s ago",
	                      "gpu-last-more: new, not unfinished: dispatch cs=" + Hex(0x7777) + " 10.0s ago"},
	      "a second first use");
	used(500 * Second, LastWork::Draw, 0x8888, 1); // One pixel shader behind two vertex shaders: two pipelines.
	used(501 * Second, LastWork::Draw, 0x8888, 2);
	lines = LastWork::Describe(0, 1, At + 502 * Second);
	Check(lines[1] == "gpu-last: new shaders, oldest first: " + draw(0x8888, 1) + " 2.0s ago, " + draw(0x8888, 2) + " 1.0s ago",
	      "the vertex shader of a first use");
}

// Only one thread writes a lane: the graphics thread's goes to whoever records now.
void TestWriter() {
	Clear();
	Draw(1, 1);
	std::thread([] {
		Draw(0xbad, 1); // A thread without a lane.
		LastWork::Attach(0);
		Draw(2, 2);
	}).join();
	Draw(0xbad, 2); // Not this thread's lane now.
	LastWork::Attach(0);
	Draw(3, 3);
	Expect(0, 1,
	       {"gpu-last: oldest: draw vs=" + Hex(1) + ", draw vs=" + Hex(2) + ", draw vs=" + Hex(3),
	        "gpu-last: finished tick 0, submitted 1: 3 draws, 0 dispatches, 0 other unfinished" + None, Rest,
	        "gpu-last-more: -/" + Hex(1) + ", -/" + Hex(2) + ", -/" + Hex(3)},
	       "the writer of a lane");
}

// Three writers and a reader at the same time. The writers meet in front of every 64 notes: nobody can be done before the
// others began. The graphics thread then takes the workers' 64 before. The reader makes reports all the while.
void TestThreads() {
	Clear();
	constexpr uint64_t       Rounds = LastWork::RingSize + 128; // Around the rings.
	std::atomic<uint64_t>    arrived {0};
	std::atomic<bool>        done {false};
	std::atomic<uint64_t>    reports {0};
	const auto               meet = [&arrived](uint64_t round) {
        arrived.fetch_add(1, std::memory_order_relaxed);
        while (arrived.load(std::memory_order_relaxed) < (round / 64u + 1u) * 3u) {
            std::this_thread::yield();
        }
	};
	std::vector<std::thread> threads;
	for (uint32_t w = 0; w < 2; w++) {
		threads.emplace_back([&, w] {
			LastWork::Attach(1u + w);
			for (uint64_t i = 0; i < Rounds; i++) {
				if (i % 64u == 0) {
					meet(i);
				}
				LastWork::Add(LastWork::Draw, (w + 1u) * 0x100000u + i, w + 1u);
			}
		});
	}
	threads.emplace_back([&] {
		while (!done.load(std::memory_order_relaxed)) {
			const auto lines = LastWork::Describe(0, 1, Second);
			Check(!lines.empty() && lines.size() <= LastWork::MaxLines + LastWork::MoreLines + 1u, "a report while the others write");
			// Once more, with nothing to sort behind the reading: the thread checker forgets a read after too much else.
			Check(LastWork::Describe(0, 0, Second).size() == 1, "a report of nothing while the others write");
			reports.fetch_add(1, std::memory_order_relaxed);
		}
	});
	uint64_t parts = 0;
	for (uint64_t i = 0; i < Rounds; i++) {
		if (i % 64u == 0) {
			if (i >= LastWork::RingSize - 64u) {
				// Nearly full rings (and at the end, full ones): one whole report reads all there is before anything is
				// written over. (Were the notes plain numbers, the thread checker would see that nothing orders the two.)
				const auto before = reports.load(std::memory_order_relaxed);
				while (reports.load(std::memory_order_relaxed) < before + 2u) {
					std::this_thread::yield();
				}
			}
			meet(i);
			if (i != 0) {
				LastWork::Splice(0, i - 64u, i);
				LastWork::Splice(1, i - 64u, i);
				parts += 2;
			}
		}
		LastWork::Add(LastWork::Draw, 0x300000u + i, 3);
	}
	threads[0].join();
	threads[1].join();
	done.store(true, std::memory_order_relaxed);
	threads[2].join();
	g_tick = 2;
	LastWork::Splice(0, Rounds - 3u, Rounds);
	LastWork::Splice(1, Rounds - 3u, Rounds);
	const uint64_t A = 0x100000u + Rounds, B = 0x200000u + Rounds;
	const auto     of = [](uint64_t key, uint64_t who) { return Hex(key) + "/" + Hex(who); };
	Expect(1, 2,
	       {"gpu-last: oldest: draw ps=" + Hex(A - 3) + " vs=" + Hex(1) + ", draw ps=" + Hex(A - 2) + " vs=" + Hex(1),
	        "gpu-last: finished tick 1, submitted 2: 6 draws, 0 dispatches, 0 other unfinished" + None,
	        "gpu-last: newest: draw ps=" + Hex(B - 1) + " vs=" + Hex(2) + ", draw ps=" + Hex(B - 2) + " vs=" + Hex(2) + " +2 more", Rest,
	        "gpu-last-more: " + of(A - 3, 1) + ", " + of(A - 2, 1) + ", " + of(A - 1, 1),
	        "gpu-last-more: " + of(B - 3, 2) + ", " + of(B - 2, 2) + ", " + of(B - 1, 2)},
	       "three writers");
	for (uint32_t lane = 0; lane < 3; lane++) {
		const auto& l = LastWork::g_lanes[lane];
		Check(l.next == Rounds + (lane == 0 ? parts + 2u : 0u), "a lost note");
		uint64_t number = Rounds; // Of the thread's own notes, from the newest on.
		for (uint64_t i = l.next; i-- > l.next - LastWork::RingSize;) {
			const auto&    note = l.notes[i % LastWork::RingSize];
			const uint64_t who  = lane == 0 ? 3 : lane;
			if ((note.what & 0xffu) != LastWork::Spliced) {
				Check(note.key == who * 0x100000u + --number && note.vertex == who, "a note of another thread");
			}
		}
	}
}

// Shaders used for the first time by several threads at once (the graphics thread and the workers), some of them the same.
// More new unfinished shaders than the lines hold: the line that counts what was left out says how many of them are new.
void TestNewLeftOut() {
	Clear();
	for (uint32_t i = 1; i <= 201; i++) {
		LastWork::NotePipelineAt(2000 * Second, LastWork::Draw, 0x90000 + i, 0x62);
		Draw(0x90000 + i, 0x62);
	}
	const auto lines = LastWork::Describe(0, 1, 2001 * Second);
	CheckForm(lines);
	uint32_t named = 0;
	for (const auto& line: lines) {
		for (size_t at = 0; line.starts_with("gpu-last-more: new: ") && (at = line.find("ps=", at)) != std::string::npos; at++) {
			named++;
		}
	}
	const auto left = std::to_string(201 - named);
	Check(named != 0 && named < 201 &&
	          lines.back() == "gpu-last-more: left out: " + left + " unfinished shaders (" + left + " new), 0 finished new ones",
	      "more new unfinished shaders than lines");
}

void TestNewThreads() {
	std::vector<std::thread> threads;
	std::atomic<uint32_t>    begun {0};
	for (uint32_t t = 0; t < 4; t++) {
		threads.emplace_back([&begun, t] {
			begun.fetch_add(1, std::memory_order_relaxed);
			while (begun.load(std::memory_order_relaxed) < 4) {
				std::this_thread::yield();
			}
			for (uint32_t i = 0; i < 100; i++) {
				LastWork::NotePipelineAt(5000 * Second, LastWork::Dispatch, 0x70000 + (i % 2u != 0 ? t * 1000u : 0u) + i, 0);
				(void)LastWork::Describe(0, 0, 5001 * Second);
			}
		});
	}
	for (auto& thread: threads) {
		thread.join();
	}
	Clear();
	const auto lines = LastWork::Describe(0, 0, 5001 * Second);
	CheckForm(lines);
	uint32_t there = 0;
	for (const auto& line: lines) {
		for (size_t at = 0; line.starts_with("gpu-last-more: new, not") && (at = line.find("cs=", at)) != std::string::npos; at++) {
			there++;
		}
	}
	// 50 that all four use, and 50 of each. (Three on a line of 150.)
	Check(there == 40 * 2 && lines.back() == "gpu-last-more: left out: 0 unfinished shaders (0 new), " + std::to_string(250 - there) + " finished new ones",
	      "shaders used first by several threads");
}

void TestReport() {
	Clear();
	Draw(1, 2, 1, 36);
	LastWork::Submitted(1);
	std::fflush(stdout);
	const char* const name = "last_work_tests_out.txt";
	Check(std::freopen(name, "w", stdout) != nullptr, "freopen");
	std::puts("log"); // (The file's own buffer: a game has printed long before.)
	std::fflush(stdout);
	g_no_memory = true; // Nobody gets any: the report must not need it.
#if LAST_WORK_TESTS_OWN_NEW
	bool refused = false;
	try {
		::operator delete(::operator new(1)); // (A new expression may be left out by the compiler.)
	} catch (const std::bad_alloc&) {
		refused = true;
	}
	Check(refused, "memory although there is none");
#endif
	LastWork::Report();
	LastWork::Report(); // Once in a run.
	g_no_memory      = false;
	FILE* file       = std::fopen(name, "r"); // (Without a flush here: the process ends right behind the report.)
	char  text[2000] = {};
	Check(file != nullptr, "no output");
	const auto size = std::fread(text, 1, sizeof(text) - 1, file);
	std::fclose(file);
	std::fclose(stdout);
	std::remove(name);
	const std::string all(text, size);
	Check(all == "log\n"
	             "gpu-last: oldest: draw ps=0000000000000001 vs=0000000000000002 n=36\n"
	             "gpu-last: finished tick 0, submitted 1: 1 draws, 0 dispatches, 0 other unfinished" +
	                 None + "\n" + Rest + "\ngpu-last-more: 0000000000000001/0000000000000002 n=36\n",
	      "the printed report");
	static_assert(noexcept(LastWork::Report()) && noexcept(LastWork::NotePipeline(LastWork::Draw, 1, 2)));
}

void TestEnd() {
	// The end of the scheduler: its ticks are gone.
	const std::atomic<uint64_t> other {0};
	LastWork::Stop(other);
	Check(LastWork::FinishedTick() == &g_finished, "another scheduler's end");
	LastWork::Stop(g_tick);
	Check(LastWork::FinishedTick() == nullptr && LastWork::g_open_tick.load() == &LastWork::g_no_tick, "the end");
	Draw(1, 1);
}

struct Program { // As ShaderRecompiler::IR::CompiledShaderInfo: the hash behind a pointer.
	uint64_t shader_hash = 0;
	uint64_t rest[31] {};
};
struct Pipeline { // As PipelineCache::Pipeline: the mark beside `uses_bindless`, which each draw and dispatch reads anyway.
	uint64_t          front[6] {};
	bool              optimize_pending = false, uses_bindless = false;
	std::atomic<bool> used {false};
	uint64_t          rest[40] {};
};
struct Frame {
	std::vector<Program>  shaders = std::vector<Program>(300);
	std::vector<Pipeline> pipelines = std::vector<Pipeline>(300);
	std::vector<uint32_t> other; // The graphics thread's other data.
	uint32_t              m_seed = 1, m_sink = 0;

	explicit Frame(size_t bytes): other(bytes / sizeof(uint32_t)) {
		for (size_t i = 0; i < shaders.size(); i++) {
			shaders[i].shader_hash = (i + 1) * 0x9e3779b97f4a7c15u;
		}
	}
	// 5,000 draws and 1,000 dispatches as renderDraw.cpp, renderCompute.cpp and gpuZones.h note them, with other work between:
	// `reads` places of the other data for each. Off: that work, the hashes and the pipeline's other flag alone.
	template <bool On>
#if defined(_MSC_VER) && !defined(__clang__)
	__declspec(noinline)
#else
	__attribute__((noinline))
#endif
	void Run(uint32_t reads) {
		const auto     mask  = static_cast<uint32_t>(other.size()) - 1u;
		uint32_t* const data = other.data();
		uint32_t       seed = m_seed, sink = m_sink; // (In registers: the notes must not make the other work slower by themselves.)
		for (uint32_t i = 0; i < 6000; i++) {
			for (uint32_t k = 0; k < reads; k++) {
				seed = seed * 1664525u + 1013904223u;
				sink += data[(seed >> 8u) & mask]++;
			}
			const auto& program  = shaders[i * 31u % shaders.size()];
			const auto& vertex   = shaders[i * 7u % shaders.size()];
			auto&       pipeline = pipelines[i * 31u % pipelines.size()];
			sink += static_cast<uint32_t>(program.shader_hash ^ vertex.shader_hash) + (pipeline.uses_bindless ? 1u : 0u);
			if constexpr (On) {
				if (i % 6u != 0) {
					LastWork::Add(LastWork::Draw, program.shader_hash, vertex.shader_hash, seed >> 12u);
					LastWork::FirstUse(pipeline.used, LastWork::Draw, program.shader_hash, vertex.shader_hash);
				} else {
					LastWork::FirstUse(pipeline.used, LastWork::Dispatch, program.shader_hash);
					LastWork::Add(LastWork::Dispatch, program.shader_hash);
				}
			} else { // The same shape without the notes: the engine has both kinds of work and their hashes at hand anyway.
				sink += static_cast<uint32_t>(i % 6u != 0 ? program.shader_hash + vertex.shader_hash + (seed >> 12u) : program.shader_hash);
			}
		}
		m_seed = seed;
		m_sink = sink;
	}
};

// On and off in turns, so that a slow moment hits both. The cost is the difference of the lower quarters (other programs
// on this computer only ever add).
double Cost(const char* text, size_t bytes, uint32_t reads) {
	Frame               frame(bytes);
	std::vector<double> us[2];
	for (uint32_t i = 0; i < 1200; i++) {
		g_tick.fetch_add(1);
		const auto start = std::chrono::steady_clock::now();
		(i & 1u) != 0 ? frame.Run<true>(reads) : frame.Run<false>(reads);
		us[i & 1u].push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count());
	}
	std::ranges::sort(us[0]);
	std::ranges::sort(us[1]);
	const double cost = us[1][us[1].size() / 4] - us[0][us[0].size() / 4];
	std::printf("bench: %-48s off %7.1f, on %7.1f: %5.1f us a frame\n", text, us[0][us[0].size() / 4], us[1][us[1].size() / 4], cost);
	return cost;
}

int Bench() {
	double worst = Cost("nothing else in the caches", 4096, 0);
	for (const uint32_t kib: {1024, 2048, 4096, 16384}) {
		worst = std::max(worst, Cost(("other data: " + std::to_string(kib) + " KiB").c_str(), size_t {kib} * 1024, 24));
	}
	std::atomic<bool> quit {false};
	std::thread       worker([&] { // A worker that records without a pause.
        LastWork::Attach(1);
        Frame frame(4096);
        while (!quit.load(std::memory_order_relaxed)) {
            frame.Run<true>(0);
        }
    });
	(void)Cost("other data: 4096 KiB, a worker beside it (*)", 4096 * 1024, 24);
	quit  = true;
	worker.join();
	std::thread([&] {
		LastWork::Attach(2);
		worst = std::max(worst, Cost("a worker, were the whole frame its own, 4096 KiB", 4096 * 1024, 24));
	}).join();
	std::printf("bench: worst %.1f us, allowed 20 (* not counted: where the two share one core the worker slows both arms)\n", worst);
	return worst <= 20.0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
	TestBeforeStart();
	if (argc > 1 && std::strcmp(argv[1], "bench") == 0) {
		LastWork::Attach(0);
		return Bench();
	}
	TestWord();
	TestLines();
	TestWorkers();
	TestMany();
	TestWriter();
	TestThreads();
	TestReport(); // (Takes stdout. It asks the clock: in front of the shaders of the next two, whose times are made up.)
	TestNew();
	TestNewLeftOut();
	TestNewThreads();
	TestEnd();
	return 0;
}
