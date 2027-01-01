// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The controller-to-screen time (common/latencyMeter.h): which moments make a frame, the parts, the middle / 95 of
// 100 / worst values, what the game waited for in each frame, the log lines, and the same with one thread per writer as
// in the engine. Every time in here is made up, so nothing depends on the machine's speed. "off": KYTY_LATENCY=0 is set
// and turns it off.
#include "common/latencyMeter.h"

#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

using namespace Common::Latency;

namespace {

void Check(bool condition, const std::string& text) {
	if (!condition) {
		std::fprintf(stderr, "LatencyMeterTests: %s\n", text.c_str());
		std::fflush(stderr);
		std::_Exit(1);
	}
}

constexpr uint64_t Ms = 1'000'000;

// A clock that shows what it was set to, and counts how often it was read.
uint64_t g_time  = 0;
int      g_reads = 0;
uint64_t Fake() {
	g_reads++;
	return g_time;
}
auto At(uint64_t ms) {
	return [ms] { return ms * Ms; };
}

FrameTimes Frame(uint64_t read, uint64_t start, uint64_t handed, uint64_t began, uint64_t done) {
	return {read * Ms, start * Ms, handed * Ms, began * Ms, done * Ms, {}, ReadLimitNs};
}

bool Same(const FrameTimes& a, const FrameTimes& b) {
	return a.read_ns == b.read_ns && a.start_ns == b.start_ns && a.handed_ns == b.handed_ns && a.began_ns == b.began_ns &&
	       a.done_ns == b.done_ns;
}

constexpr uint32_t Reader = 200; // A thread of the game that only reads the controller.

void TestParts() {
	Parts p {};
	Check(Split(Frame(100, 104, 120, 129, 141), 146 * Ms, p), "a whole frame has a number");
	Check(p == Parts({46'000, 4'000, 16'000, 9'000, 12'000, 5'000}), "its parts");
	// The graphics thread began on the first commands while the game still made the rest.
	Check(Split(Frame(100, 104, 120, 110, 141), 146 * Ms, p), "overlapping work has a number");
	Check(p == Parts({46'000, 4'000, 16'000, 0, 21'000, 5'000}), "overlapping work: no wait, the card part from the hand-over");
	Check(p[Read] + p[Game] + p[Wait] + p[Card] + p[Show] == p[All], "the parts add up");

	Check(!Split(Frame(0, 104, 120, 129, 141), 146 * Ms, p), "no controller read");
	Check(!Split(Frame(105, 104, 120, 129, 141), 146 * Ms, p), "a read after the start");
	Check(!Split(Frame(100, 121, 120, 129, 141), 146 * Ms, p), "a start after the hand-over");
	Check(!Split(Frame(100, 104, 120, 0, 141), 146 * Ms, p), "never begun");
	Check(!Split(Frame(100, 104, 120, 129, 128), 146 * Ms, p), "done before it began");
	Check(!Split(Frame(100, 104, 120, 129, 0), 146 * Ms, p), "never done");
	Check(!Split(Frame(100, 104, 120, 129, 141), 140 * Ms, p), "shown before it was done");
	Check(!Split(Frame(100, 104, 120, 129, 141), 0, p), "never shown");
	Check(!Split(Frame(100, 104, 120, 129, 141), 1100 * Ms, p), "a second is not a controller lag");
	Check(Split(Frame(100, 104, 120, 129, 141), 1100 * Ms - 1, p), "just under a second is");
	Check(!Split(FrameTimes {}, 5 * Ms, p), "an empty frame");
	Check(Split(Frame(100, 150, 160, 170, 180), 190 * Ms, p) && p[Read] == 50'000, "a read 50 ms old is the last that counts");
	auto old = Frame(100, 150, 160, 170, 180);
	old.read_ns--;
	Check(!Split(old, 190 * Ms, p), "an older one makes up no lag");
}

void TestCutter() {
	// The game's order: commands, commands with the flip, suspend point. Another thread reads every 8 ms.
	FrameCutter cutter;
	GameSide    game;
	g_time = 5 * Ms;
	Check(Same(cutter.Flip(), {}), "a flip without commands");
	cutter.SuspendPoint(game.Take(At(1)));
	cutter.Commands(game.Take(At(2)), At(3));
	Check(Same(cutter.Flip(), {0, 0, 2 * Ms, 3 * Ms, 0, {}, 0}), "the first frame has no start");

	game.NoteRead(8 * Ms, Reader);
	cutter.SuspendPoint(game.Take(At(10)));
	game.NoteRead(16 * Ms, Reader);
	g_reads = 0;
	g_time  = 21 * Ms;
	cutter.Commands(game.Take(At(20)), Fake);
	game.NoteRead(24 * Ms, Reader);
	g_time = 27 * Ms;
	cutter.Commands(game.Take(At(26)), Fake);
	Check(g_reads == 1, "the graphics thread reads the clock once per frame");
	Check(Same(cutter.Flip(), Frame(8, 10, 26, 21, 0)),
	      "read: the last one before the game went on, not the newest; handed: the commands with the flip; began: the first commands");

	// A second flip in the same commands is no frame and does not disturb the next.
	Check(Same(cutter.Flip(), {}), "two flips in one submission");

	// No suspend point: the game went on when it had handed the last frame over (26, read 24).
	game.NoteRead(32 * Ms, Reader);
	cutter.Commands(game.Take(At(40)), At(41));
	Check(Same(cutter.Flip(), Frame(24, 26, 40, 41, 0)), "no suspend point: from the last hand-over");

	// A limit of frames ahead: the game waited until 50 in its submit call and read at 48.
	game.NoteRead(48 * Ms, Reader);
	game.NoteResumed(At(50));
	game.NoteRead(56 * Ms, Reader);
	cutter.Commands(game.Take(At(60)), At(61));
	cutter.Commands(game.Take(At(62)), At(63));
	Check(Same(cutter.Flip(), Frame(48, 50, 62, 61, 0)), "the wait for the limit is before the frame, not in it");

	// The same wait is over: it does not start the next frame again.
	cutter.Commands(game.Take(At(80)), At(81));
	Check(Same(cutter.Flip(), Frame(56, 62, 80, 81, 0)), "an old wait starts no frame");

	// Both: the suspend point comes after the wait.
	game.NoteRead(82 * Ms, Reader);
	game.NoteResumed(At(84));
	game.NoteRead(86 * Ms, Reader);
	cutter.SuspendPoint(game.Take(At(88)));
	game.NoteRead(90 * Ms, Reader);
	cutter.SuspendPoint(game.Take(At(92)));
	cutter.Commands(game.Take(At(96)), At(97));
	// A suspend point inside the frame: the game had begun before it.
	cutter.SuspendPoint(game.Take(At(98)));
	Check(Same(cutter.Flip(), Frame(86, 88, 96, 97, 0)), "the first suspend point after the flip starts the frame");
	cutter.Commands(game.Take(At(110)), At(111));
	cutter.SuspendPoint(game.Take(At(112)));
	cutter.Commands(game.Take(At(114)), At(115));
	Check(Same(cutter.Flip(), Frame(90, 96, 114, 111, 0)), "a suspend point after the first commands starts no frame");
}

// The thread that submits reads the controller itself.
void TestOwnRead() {
	FrameCutter cutter;
	GameSide    game;
	const auto  frame = [&](uint64_t start, uint64_t first) {
		cutter.SuspendPoint(game.Take(At(start)));
		cutter.Commands(game.Take(At(first)), At(first));
	};
	cutter.Commands(game.Take(At(5)), At(5));
	(void)cutter.Flip();
	game.NoteRead(6 * Ms);
	cutter.SuspendPoint(game.Take(At(10)));
	game.NoteRead(11 * Ms);
	cutter.Commands(game.Take(At(20)), At(21));
	game.NoteRead(22 * Ms);
	cutter.Commands(game.Take(At(25)), At(26));
	Check(Same(cutter.Flip(), Frame(11, 11, 25, 21, 0)), "its read after the start and before the first commands is the frame's");
	frame(30, 40);
	Check(Same(cutter.Flip(), Frame(22, 30, 40, 40, 0)), "no newer read: the one before the start");
	game.NoteRead(45 * Ms);
	frame(50, 60);
	Check(Same(cutter.Flip(), Frame(45, 50, 60, 60, 0)), "a read before the suspend point: the wait counts");
	game.NoteRead(65 * Ms);
	cutter.Commands(game.Take(At(70)), At(70));
	Check(Same(cutter.Flip(), Frame(65, 65, 70, 70, 0)), "without a suspend point: a read after the last hand-over");
	cutter.Commands(game.Take(At(72)), At(72));
	Check(Same(cutter.Flip(), Frame(65, 70, 72, 72, 0)), "the last frame's read does not start this one");
	game.NoteResumed(At(75));
	game.NoteRead(77 * Ms);
	cutter.Commands(game.Take(At(80)), At(80));
	Check(Same(cutter.Flip(), Frame(77, 77, 80, 80, 0)), "a read after the wait for the limit");
	cutter.SuspendPoint(game.Take(At(90)));
	game.NoteRead(92 * Ms, Reader);
	cutter.Commands(game.Take(At(95)), At(95));
	Check(Same(cutter.Flip(), Frame(77, 90, 95, 95, 0)), "another thread's read proves nothing");
}

// How old a read may be: two frames, 50 to 250 ms.
void TestReadLimit() {
	const auto limit = [](uint64_t before, uint64_t length) {
		FrameCutter cutter;
		GameSide    game;
		uint64_t    t = 1000;
		for (const uint64_t step: {uint64_t {0}, before, length}) {
			t += step;
			cutter.Commands(game.Take(At(t)), At(t));
			if (step == length) break;
			(void)cutter.Flip();
		}
		return cutter.Flip().read_limit_ns / Ms;
	};
	Check(limit(17, 18) == 50 && limit(40, 30) == 80 && limit(30, 40) == 80 && limit(600, 20) == 250, "the limit follows the longer of two frames");
	// One read a frame by another thread at 16 FPS: 58 ms old at the start.
	Statistics  stats;
	FrameCutter cutter;
	GameSide    game;
	Summary     sum;
	for (uint64_t frame = 0; frame < 60; frame++) {
		const uint64_t t = 1000 + frame * 62;
		cutter.SuspendPoint(game.Take(At(t)));
		game.NoteRead((t + 4) * Ms, Reader);
		cutter.Commands(game.Take(At(t + 10)), At(t + 11));
		auto times    = cutter.Flip();
		times.done_ns = (t + 80) * Ms;
		(void)stats.Add(times, (t + 81) * Ms, (t + 81) * Ms, sum);
	}
	Check(stats.Add({}, 0, 90'000 * Ms, sum) && sum.frames == 59 && sum.parts[Read].middle == 58'000 && sum.order.read[static_cast<size_t>(ReadPlace::Old)] == 0,
	      "a slow PC has its number");
}

// "Faster controller reading": the same frames with reads every 8 ms and every 2 ms.
uint32_t ReadPart(uint64_t every_ms) {
	FrameCutter cutter;
	GameSide    game;
	uint32_t    sum = 0, frames = 0;
	uint64_t    read = 0;
	for (uint64_t frame = 1; frame <= 80; frame++) {
		const uint64_t start = frame * 17;
		while (read + every_ms <= start) {
			read += every_ms;
			game.NoteRead(read * Ms, Reader);
		}
		cutter.SuspendPoint(game.Take(At(start)));
		cutter.Commands(game.Take(At(start + 12)), At(start + 13));
		auto times    = cutter.Flip();
		times.done_ns = (start + 14) * Ms;
		if (Parts p {}; Split(times, (start + 15) * Ms, p)) {
			sum += p[Read];
			frames++;
		}
	}
	Check(frames == 79, "every frame but the first has a number");
	return sum;
}

void TestSamples() {
	Samples<8> s;
	Check(s.Percentile(50) == 0 && s.Worst() == 0 && s.Count() == 0, "an empty window");
	s.Add(7);
	Check(s.Percentile(50) == 7 && s.Percentile(95) == 7 && s.Worst() == 7, "one value");
	for (const uint32_t v: {3u, 9u, 1u}) s.Add(v); // 1 3 7 9
	Check(s.Percentile(50) == 3 && s.Percentile(95) == 7 && s.Worst() == 9, "four values");
	Samples<200> h;
	for (uint32_t i = 100; i >= 1; i--) h.Add(i);
	Check(h.Percentile(50) == 50 && h.Percentile(95) == 95 && h.Worst() == 100 && h.Count() == 100, "1 to 100");
	Samples<8> full;
	for (uint32_t i = 1; i <= 8; i++) full.Add(i);
	Check(full.Percentile(100) == 8, "exactly full");
	// Wrap-around: 100 (overwritten) then 1 to 10 in 8 places: 3 to 10 are left. The worst and the count keep all.
	Samples<8> w;
	w.Add(100);
	for (uint32_t i = 1; i <= 10; i++) w.Add(i);
	Check(w.Count() == 11 && w.Worst() == 100, "wrap-around keeps the count and the worst");
	Check(w.Percentile(0) == 3 && w.Percentile(100) == 10 && w.Percentile(50) == 6, "wrap-around keeps the newest values");
	w.Clear();
	Check(w.Count() == 0 && w.Worst() == 0 && w.Percentile(95) == 0, "cleared");
	w.Add(2);
	Check(w.Percentile(95) == 2 && w.Worst() == 2, "after clearing");
}

// Frame i of a steady game: every point known, one frame every 16 ms, `lag` ms in all.
FrameTimes Steady(uint64_t i, uint64_t lag = 40) {
	const uint64_t t = 1000 + i * 16;
	return Frame(t, t + 2, t + 14, t + 15, t + lag - 5);
}

void TestStatistics() {
	auto     stats = std::make_unique<Statistics>();
	Summary  sum;
	uint32_t middle = 1, worst = 1;
	Check(!stats->LastSecond(5000 * Ms, middle, worst), "nothing yet");
	uint64_t i      = 0;
	uint64_t first  = 0;
	int      lines  = 0;
	uint32_t frames = 0;
	for (; i < 400 && lines == 0; i++) {
		// Every tenth frame takes 60 ms, one takes 90.
		const uint64_t lag   = i == 77 ? 90 : i % 10 == 3 ? 60 : 40;
		const auto     times = Steady(i, lag);
		const uint64_t shown = times.read_ns + lag * Ms;
		if (i == 0) first = shown;
		if (stats->Add(times, shown, shown, sum)) {
			lines++;
			Check(shown - first >= Statistics::WindowNs && shown - first < Statistics::WindowNs + 100 * Ms, "a line every 5 s");
		} else {
			frames++;
		}
	}
	Check(lines == 1 && sum.frames == frames && sum.out == 0, "the line has the frames before it");
	Check(sum.parts[All].middle == 40'000 && sum.parts[All].p95 == 60'000 && sum.parts[All].worst == 90'000, "the whole");
	Check(sum.parts[Read].worst == 2'000 && sum.parts[Game].worst == 12'000 && sum.parts[Wait].worst == 1'000 &&
	          sum.parts[Card].middle == 20'000 && sum.parts[Card].worst == 70'000 && sum.parts[Show].worst == 5'000,
	      "the parts");
	// Hand-over of frame i: 14 after its read. The last frame was done at read + 35 - 16: 19 after it, so 1 ahead; the
	// 90 ms frame is done after 85 ms, so up to 5 frames behind it see it unfinished, and two of them.
	Check(sum.ahead.middle == 1 && sum.ahead.p95 == 2 && sum.ahead.worst == 2, "frames ahead");

	// An empty 5 seconds: the frame after a break closes the window with the frames before the break, and only once.
	auto late = Steady(2000);
	Check(stats->Add(late, late.read_ns + 40 * Ms, late.read_ns + 40 * Ms, sum) && sum.frames == 1,
	      "the frames before the break");
	late = Steady(4000);
	Check(stats->Add(late, late.read_ns + 40 * Ms, late.read_ns + 40 * Ms, sum) && sum.frames == 1, "one frame alone");

	// Never shown: counted apart, no value. Alone they make no line.
	auto lost = Steady(4001);
	Check(!stats->Add(lost, 0, lost.done_ns + 9 * Ms, sum), "a frame that is never shown");
	late = Steady(5000);
	Check(stats->Add(late, late.read_ns + 41 * Ms, late.read_ns + 41 * Ms, sum) && sum.frames == 1 && sum.out == 1 &&
	          sum.parts[All].worst == 40'000,
	      "the lost frame is counted apart and has no value");
	stats = std::make_unique<Statistics>();
	Check(!stats->Add(lost, 0, lost.done_ns, sum), "first frame lost");
	late = Steady(9000);
	Check(!stats->Add(late, late.read_ns + 40 * Ms, late.read_ns + 40 * Ms, sum), "no line for an interval without a number");
	late = Steady(9400);
	Check(stats->Add(late, late.read_ns + 40 * Ms, late.read_ns + 40 * Ms, sum) && sum.out == 0,
	      "and its lost frames are not counted later");
}

void TestDraws() {
	Statistics stats;
	Summary    sum;
	uint64_t   draws = 0;
	for (uint64_t i = 0; i < 1000; i++) { // 3 windows of 5 s: 4000 draws a frame, then 1000.
		const uint64_t shown = Steady(i).read_ns + 40 * Ms;
		if (stats.Add(Steady(i), shown, shown, sum, {0, 0, 0, draws})) {
			Check(sum.draws == (i < 320 ? 4'000 : 1'000), "draws per frame of the window: " + std::to_string(sum.draws));
		}
		draws += i < 313 ? 4'000 : 1'000;
	}
}

void TestLastSecond() {
	Statistics stats;
	Summary    sum;
	uint32_t   middle = 0, worst = 0;
	uint64_t   closed = 0;
	const auto start  = Steady(0).read_ns + 40 * Ms;
	for (uint64_t i = 0; closed == 0; i++) {
		const uint64_t lag   = i == 5 ? 70 : i % 2 != 0 ? 40 : 41;
		const auto     shown = Steady(i).read_ns + lag * Ms;
		(void)stats.Add(Steady(i), shown, shown, sum, {}, true);
		if (stats.LastSecond(shown, middle, worst)) closed = shown;
	}
	Check(closed - start >= Statistics::SecondNs && closed - start < Statistics::SecondNs + 17 * Ms, "once a second");
	Check(middle == 41'000 && worst == 70'000, "its middle and worst");
	Check(stats.LastSecond(closed + 2 * Statistics::SecondNs - 1, middle, worst), "shown until the next one is due");
	Check(!stats.LastSecond(closed + 2 * Statistics::SecondNs, middle, worst), "then it is old (loading, a pause)");
	// The next second starts empty.
	uint64_t i = 100;
	for (uint64_t at = closed; at < closed + Statistics::SecondNs + 20 * Ms; i++) {
		at = Steady(i).read_ns + 40 * Ms;
		(void)stats.Add(Steady(i), at, at, sum, {}, true);
	}
	Statistics hidden;
	for (i = 0; i < 200; i++) (void)hidden.Add(Steady(i), Steady(i).read_ns + 40 * Ms, Steady(i).read_ns + 40 * Ms, sum);
	uint32_t none = 0, no_worst = 0;
	Check(!hidden.LastSecond(Steady(200).read_ns, none, no_worst), "nothing kept for the overlay when it is off");
	Check(stats.LastSecond(closed + Statistics::SecondNs + 20 * Ms, middle, worst) && worst == 40'000, "the old worst is gone");
}

void TestTwoPresents() {
	// A swapchain made anew takes the picture again, and frame generation shows two pictures for one: one present call
	// of the engine, or two, but one number, from the first.
	FirstShown shown;
	Check(shown.Ns() == 0, "not shown yet");
	shown.Presented(false, At(10));
	Check(shown.Ns() == 0, "a refused present");
	shown.Presented(true, At(20));
	shown.Presented(true, At(30));
	Check(shown.Ns() == 20 * Ms, "the first of two presents");
	shown.Reset();
	Check(shown.Ns() == 0, "the next picture");
	shown.Presented(true, At(40));
	Check(shown.Ns() == 40 * Ms, "has its own");

	Statistics stats;
	Summary    sum;
	uint64_t   at = 0;
	for (uint64_t i = 0; i < 40; i++) {
		shown.Reset();
		at = Steady(i).read_ns + 40 * Ms;
		shown.Presented(true, [&] { return at; });
		shown.Presented(true, [&] { return at + 8 * Ms; });
		(void)stats.Add(Steady(i), shown.Ns(), shown.Ns(), sum);
	}
	Check(stats.Add(Steady(1000), at + 6000 * Ms, at + 6000 * Ms, sum) && sum.frames == 40 && sum.parts[All].worst == 40'000,
	      "one number per frame of the game");
}

void TestLine() {
	Summary s;
	s.parts[All]  = {62'400, 81'000, 140'200};
	s.parts[Read] = {4'000, 7'600, 8'049};
	s.parts[Game] = {9'949, 9'950, 99'949};
	s.parts[Wait] = {0, 1'000, 99'950};
	s.parts[Card] = {30'000, 40'000, 50'000};
	s.parts[Show] = {5'000, 9'000, 20'000};
	s.ahead       = {1, 1, 2};
	s.frames      = 285;
	s.draws       = 4012;
	char       line[LineMax + 1];
	const auto length = WriteLine(line, s);
	Check(std::strcmp(line, "latency: n 285, out 0, draws 4012, all 62/81/140, pad 4.0/7.6/8.0, game 9.9/10/100, wait 0.0/1.0/100, "
	                        "card 30/40/50, show 5.0/9.0/20, ahead 1/1/2") == 0,
	      std::string("the line: ") + line);
	Check(length == std::strlen(line), "its length");
	// Frame generation and frames left out, every part as wide as it can be in play: nothing is lost.
	for (auto& part: s.parts) part = {99'000, 99'000, 99'000};
	s.parts[All]  = {250'000, 250'000, 250'000};
	s.parts[Read] = {9'900, 9'900, 14'000};
	s.out         = 40;
	s.generated   = 300;
	s.draws       = 4012;
	s.frames      = 300;
	Check(WriteLine(line, s) <= 150 && std::strstr(line, "latency: n 300, out 40, fg 300, draws 4012, all 250/250/250, pad 9.9/9.9/14, ") == line &&
	          std::strstr(line, ", show 99/99/99, ahead 1/1/2") != nullptr,
	      std::string("a full line: ") + line);
	// Longer than there can be: what is cut is at the end, whole, and marked. n, out and fg never.
	for (const uint32_t wide: {9'900u, 999'999u, UINT32_MAX}) {
		for (auto& part: s.parts) part = {wide, wide, wide};
		s.out = s.generated = s.draws = s.frames = 1'234'567;
		const auto n = WriteLine(line, s);
		Check(n == std::strlen(line) && n <= 150 && std::strstr(line, "latency: n 1234567, out 1234567, fg 1234567, draws 1234567, all ") == line &&
		          line[n - 1] == '~', std::string("cut and marked: ") + line);
	}
}

void TestWaitWord() {
	const uint64_t now = 123'456'789'012'345;
	const auto     w   = Wait::Unpack(Wait::Pack(now - 30 * Ms, now - 10 * Ms, 7), now);
	Check(w.thread == 7 && w.to_ns >= now - 10 * Ms && w.to_ns < now - 10 * Ms + 1024 && w.from_ns <= now - 30 * Ms &&
	          w.from_ns > now - 30 * Ms - 2048, "a wait in one word");
	Check(Wait::Unpack(Wait::Pack(now, now, 255), now).to_ns == now, "a wait that ends now is not after now");
	Check(Wait::Unpack(0, now).to_ns == 0, "no wait");
	const auto far = Wait::Unpack(Wait::Pack(now - 9'000 * Ms, now, 1), now);
	Check(now - far.from_ns > 1'000 * Ms && now - far.from_ns < 1'100 * Ms, "a long wait is cut at a second");
	uint32_t other = 0;
	std::thread([&] { other = ThreadTag(); }).join();
	Check(ThreadTag() != 0 && other != 0 && ThreadTag() == ThreadTag() && ThreadTag() != other, "every thread has its number");
}

// The orders the game can have, one frame every 20 ms. Each has its own counts.
struct Played {
	OrderCounts counts;
	Summary     sum;
};
template <class Play>
Played PlayFrames(Play&& play, uint64_t frames = 101) {
	Statistics  stats;
	GameSide    game;
	FrameCutter cutter;
	Played      out;
	for (uint64_t frame = 0; frame < frames; frame++) {
		const uint64_t t     = 1000 + frame * 20;
		auto           times = play(game, cutter, t);
		times.done_ns        = (t + 30) * Ms;
		(void)stats.Add(times, (t + 31) * Ms, (t + 31) * Ms, out.sum, {game.Reads(), game.Interrupts(), 0, 4'000 + frame * 4'000});
	}
	Check(stats.Add({}, 0, 900'000 * Ms, out.sum, {game.Reads(), game.Interrupts(), 0, 404'000}), "the frames of the order");
	out.counts = out.sum.order;
	return out;
}
bool Is(const std::array<uint32_t, 4>& a, std::array<uint32_t, 4> b) { return a == b; }

constexpr uint32_t Drawing = 1, Logic = 2; // Threads.

void TestOrder() {
	const auto submit = [](GameSide& game, FrameCutter& cutter, uint64_t at) {
		cutter.Commands(game.Take(At(at), Drawing), At(at));
		return cutter.Flip();
	};
	// A: flip, a little work, suspend point (it blocks 3 ms), 12 ms of work, flip. The flip is out before the last frame's interrupt.
	auto a = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteWait(Suspend, t * Ms, (t + 3) * Ms, Drawing);
		cutter.SuspendPoint(game.Take(At(t + 3), Drawing));
		game.NoteRead((t + 4) * Ms, Drawing);
		cutter.Commands(game.Take(At(t + 15), Drawing), At(t + 25));
		game.NoteInterrupt((t + 36) * Ms); // Behind the next flip's submit at t + 35.
		cutter.ReachedFlip(At(t + 36));
		return cutter.Flip();
	});
	Check(a.counts.frames == 100 && Is(a.counts.waits[Suspend], {100, 0, 0, 0}) && a.counts.same[Suspend] == 100, "A: suspend point at the start");
	Check(Is(a.counts.waits[Interrupt], {0, 0, 0, 100}) && a.counts.same[Interrupt] == 0 && a.counts.early == 100, "A: the flip is out before the interrupt");
	Check(Is(a.counts.waits[Video], {0, 0, 0, 100}), "A: no video-out event");
	Check(a.counts.read == std::array<uint32_t, 5> {0, 100, 0, 0, 0} && a.counts.read_same == 100, "A: read after the suspend point");
	Check(a.counts.reads == 100 && a.counts.interrupts == 100, "A: how many reads and interrupts");
	Check(a.sum.draws == 3'960, "draws per frame: 400000 over 101");
	char line[LineMax + 1];
	WriteOrderLine(line, a.counts);
	Check(std::strcmp(line, "latency-order: n 100, sp 100/0/0/0 t100, irq 0/0/0/100 t0 early 100, vo 0/0/0/100 t0, pad 0/100/0/0/0 t100, reads 100, irqs 100") == 0,
	      std::string("the line: ") + line);

	// A with a slow game: the interrupt goes out before the flip, but the game never takes it.
	a = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteWait(Suspend, t * Ms, t * Ms, Drawing);
		cutter.SuspendPoint(game.Take(At(t), Drawing));
		game.NoteInterrupt((t + 5) * Ms);
		cutter.Commands(game.Take(At(t + 18), Drawing), At(t + 18));
		cutter.ReachedFlip(At(t + 25));
		return cutter.Flip();
	});
	Check(Is(a.counts.waits[Suspend], {100, 0, 0, 0}) && Is(a.counts.waits[Interrupt], {0, 0, 0, 100}) && a.counts.early == 0, "A, slow game: the interrupt is not taken");
	Check(a.counts.read == std::array<uint32_t, 5> {0, 0, 0, 0, 100} && a.sum.frames == 0, "no read at all: old");

	// B: 12 ms of work, suspend point (blocks 3 ms), flip.
	const auto b = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteRead((t + 1) * Ms, Logic);
		game.NoteWait(Suspend, (t + 12) * Ms, (t + 15) * Ms, Drawing);
		cutter.SuspendPoint(game.Take(At(t + 15), Drawing));
		return submit(game, cutter, t + 15);
	});
	Check(Is(b.counts.waits[Suspend], {0, 100, 0, 0}) && b.counts.same[Suspend] == 100, "B: suspend point at the end");
	Check(b.counts.read == std::array<uint32_t, 5> {0, 0, 0, 100, 0} && b.counts.read_same == 0, "B: read before both, on another thread");

	// C: as A, but the game takes the last frame's interrupt after the suspend point and works after that.
	const auto c = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteWait(Suspend, (t - 5) * Ms, (t - 4) * Ms, Drawing); // The last flip was at t - 5.
		cutter.SuspendPoint(game.Take(At(t - 4), Drawing));
		game.NoteInterrupt((t + 9) * Ms);
		game.NoteWait(Interrupt, (t - 4) * Ms, (t + 9) * Ms, Drawing);
		game.NoteRead((t + 10) * Ms, Drawing);
		cutter.Commands(game.Take(At(t + 15), Drawing), At(t + 15));
		cutter.ReachedFlip(At(t + 29));
		return cutter.Flip();
	});
	Check(c.counts.early == 0, "C: never before the interrupt");
	Check(Is(c.counts.waits[Suspend], {100, 0, 0, 0}) && Is(c.counts.waits[Interrupt], {100, 0, 0, 0}), "C: both at the start");
	Check(c.counts.same[Interrupt] == 100 && c.counts.read == std::array<uint32_t, 5> {100, 0, 0, 0, 0}, "C: same thread, read after both");

	// The game builds first and sends when the interrupt comes.
	const auto d = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteWait(Suspend, t * Ms, (t + 1) * Ms, Drawing);
		cutter.SuspendPoint(game.Take(At(t + 1), Drawing));
		game.NoteRead((t + 2) * Ms, Drawing);
		game.NoteInterrupt((t + 17) * Ms);
		game.NoteWait(Interrupt, (t + 9) * Ms, (t + 17) * Ms, Drawing);
		return submit(game, cutter, t + 17);
	});
	Check(Is(d.counts.waits[Suspend], {100, 0, 0, 0}) && Is(d.counts.waits[Interrupt], {0, 100, 0, 0}), "built first, sent at the interrupt");
	Check(d.counts.read == std::array<uint32_t, 5> {0, 100, 0, 0, 0}, "read before the interrupt");

	// The interrupt and a flip event taken by another thread, with waits that overlap; neither is work.
	const auto e = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteInterrupt((t + 6) * Ms);
		game.NoteWait(Interrupt, (t - 5) * Ms, (t + 6) * Ms, Logic); // The last flip was at t - 6.
		game.NoteWait(Video, (t + 2) * Ms, (t + 8) * Ms, Logic);
		game.NoteRead((t + 7) * Ms, Logic);
		game.NoteWait(Suspend, (t + 9) * Ms, (t + 10) * Ms, Drawing); // Before it 2 ms of work, behind it 4.
		cutter.SuspendPoint(game.Take(At(t + 10), Drawing));
		return submit(game, cutter, t + 14);
	});
	Check(Is(e.counts.waits[Suspend], {100, 0, 0, 0}), "time in the other waits is no work, and counts once where they overlap");
	Check(Is(e.counts.waits[Interrupt], {100, 0, 0, 0}) && Is(e.counts.waits[Video], {100, 0, 0, 0}) && e.counts.same[Interrupt] == 0 &&
	          e.counts.same[Video] == 0 && e.counts.read_same == 0, "waits of another thread");
	Check(e.counts.read == std::array<uint32_t, 5> {0, 0, 100, 0, 0}, "read after the interrupt only");

	// Not clear: in the middle; two suspend points; almost no work.
	const auto middle = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteWait(Suspend, (t + 6) * Ms, (t + 7) * Ms, Drawing);
		cutter.SuspendPoint(game.Take(At(t + 7), Drawing));
		return submit(game, cutter, t + 15);
	});
	const auto twice = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		cutter.SuspendPoint(game.Take(At(t), Drawing));
		game.NoteWait(Suspend, t * Ms, t * Ms, Drawing);
		cutter.SuspendPoint(game.Take(At(t), Drawing));
		return submit(game, cutter, t + 15);
	});
	const auto idle = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteWait(Suspend, (t - 5) * Ms, (t + 15) * Ms - 400'000, Drawing);
		cutter.SuspendPoint(game.Take(At(t + 14), Drawing));
		return submit(game, cutter, t + 15);
	});
	const auto near_middle = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteWait(Suspend, t * Ms, (t + 7) * Ms, Drawing); // 5 ms before it, 8 behind it.
		cutter.SuspendPoint(game.Take(At(t + 7), Drawing));
		return submit(game, cutter, t + 15);
	});
	for (const auto* counts: {&middle.counts, &near_middle.counts, &twice.counts, &idle.counts}) {
		Check(Is(counts->waits[Suspend], {0, 0, 100, 0}), "not clear");
	}

	// One wait long ago is not every frame's.
	const auto once = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		if (t == 1020) game.NoteWait(Suspend, t * Ms, (t + 1) * Ms, Drawing);
		return submit(game, cutter, t + 15);
	});
	Check(Is(once.counts.waits[Suspend], {1, 0, 0, 99}) && once.counts.same[Suspend] == 1, "a wait counts in its own frame only");

	// The wait for the frames-ahead limit, right behind the flip's submit, is before the frame.
	const auto limited = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteResumed(At(t + 8)); // The flip was at t - 5.
		game.NoteWait(Suspend, (t + 8) * Ms, (t + 8) * Ms, Drawing);
		cutter.SuspendPoint(game.Take(At(t + 8), Drawing));
		return submit(game, cutter, t + 15);
	});
	Check(Is(limited.counts.waits[Suspend], {100, 0, 0, 0}), "the wait for the limit is no work");

	// Two frames' commands: the read is held against the first of them.
	const auto parts = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteRead((t - 1) * Ms, Drawing);
		game.NoteWait(Suspend, t * Ms, t * Ms, Drawing);
		cutter.SuspendPoint(game.Take(At(t), Drawing));
		cutter.Commands(game.Take(At(t + 5), Drawing), At(t + 5));
		game.NoteRead((t + 9) * Ms, Drawing);
		return submit(game, cutter, t + 15);
	});
	Check(parts.counts.read == std::array<uint32_t, 5> {0, 0, 0, 100, 0}, "the read before the first commands");

	// Two frames ahead the interrupt that is out belongs to the frame before the last: a read behind it proves nothing.
	const auto stale = PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) {
		game.NoteWait(Suspend, t * Ms, t * Ms, Drawing);
		cutter.SuspendPoint(game.Take(At(t), Drawing));
		game.NoteInterrupt((t + 2) * Ms); // The frame before the last's.
		game.NoteRead((t + 3) * Ms, Drawing);
		cutter.Commands(game.Take(At(t + 15), Drawing), At(t + 15));
		cutter.ReachedFlip(At(t + 36));
		return cutter.Flip();
	});
	Check(stale.counts.read == std::array<uint32_t, 5> {0, 100, 0, 0, 0} && stale.counts.early == 100, "an older frame's interrupt");

	// The first frame has no order.
	Check(PlayFrames([&](GameSide& game, FrameCutter& cutter, uint64_t t) { return submit(game, cutter, t); }, 2).counts.frames == 1, "one of two");
}

// The game stops reading for 5 s while the frames go on (a scene without control): no made-up lag anywhere.
void TestStopsReading() {
	auto        stats = std::make_unique<Statistics>();
	GameSide    game;
	FrameCutter cutter;
	Summary     sum;
	uint32_t    middle = 0, worst = 0, most = 0, frames = 0, out = 0, old = 0;
	for (uint64_t frame = 0; frame < 700; frame++) {
		const uint64_t t = 1000 + frame * 17;
		if (frame < 100) game.NoteRead((t - 4) * Ms, Reader);
		cutter.SuspendPoint(game.Take(At(t)));
		cutter.Commands(game.Take(At(t + 10)), At(t + 11));
		auto times    = cutter.Flip();
		times.done_ns = (t + 30) * Ms;
		if (stats->Add(times, (t + 31) * Ms, (t + 31) * Ms, sum, {}, true)) {
			most = std::max(most, sum.parts[All].worst);
			frames += sum.frames;
			out += sum.out;
			old += sum.order.read[static_cast<size_t>(ReadPlace::Old)];
		}
		if (stats->LastSecond((t + 31) * Ms, middle, worst)) most = std::max(most, worst);
	}
	Check(most == 31'000 + 4'000 + 2 * 17'000 + 0, "the worst is the last frame within the limit: " + std::to_string(most));
	Check(frames == 101 && out + frames == 590 && old == out - 1, "the others are marked");
}

// A hand-over from one thread to the next, in order, as the engine's queues do it.
template <class T>
class Lane {
public:
	void Put(T value) {
		{
			std::lock_guard lock(m_mutex);
			m_items.push_back(std::move(value));
		}
		m_ready.notify_one();
	}
	T Get() {
		std::unique_lock lock(m_mutex);
		m_ready.wait(lock, [this] { return !m_items.empty(); });
		T value = std::move(m_items.front());
		m_items.pop_front();
		return value;
	}

private:
	std::mutex              m_mutex;
	std::condition_variable m_ready;
	std::deque<T>           m_items;
};

// One thread per writer, as in the engine: the game's controller thread, the thread that submits, the graphics thread,
// the scheduler's callback thread, the present thread; another one looks at the last second. Each frame's times follow
// from its number, and the lanes force the order, so the result is known.
void TestThreads(bool ordered) {
	constexpr uint64_t Frames = 1200; // 19.2 s: 3 lines.
	struct Submission {
		bool  suspend = false;
		bool  flip    = false;
		Stamp stamp;
	};
	struct Request {
		uint64_t   frame = 0;
		FrameTimes times;
	};
	GameSide          game;
	auto              stats = std::make_unique<Statistics>();
	std::atomic<bool> over {false};
	Lane<int>         may_read, has_read;
	Lane<Submission>  queue;
	Lane<Request>     card, ready;
	const auto        base = [](uint64_t frame) { return 1000 + frame * 16; };

	std::thread pad([&] {
		for (uint64_t frame = 0; frame < Frames; frame++) {
			if (ordered) may_read.Get();
			// (This thread plays the interrupt's, too: it goes out and another thread of the game takes it.)
			game.NoteInterrupt((base(frame) - 3) * Ms);
			game.NoteWait(Interrupt, (base(frame) - 4) * Ms, (base(frame) + 1) * Ms);
			game.NoteRead((base(frame) - 3) * Ms);
			if (ordered) has_read.Put(0);
		}
	});
	std::thread submit([&] {
		for (uint64_t frame = 0; frame < Frames; frame++) {
			if (ordered) {
				may_read.Put(0);
				has_read.Get();
			}
			game.NoteResumed(At(base(frame) - 1));
			game.NoteWait(Suspend, (base(frame) - 1) * Ms, base(frame) * Ms);
			queue.Put({true, false, game.Take(At(base(frame)))});
			queue.Put({false, false, game.Take(At(base(frame) + 4))});
			queue.Put({false, true, game.Take(At(base(frame) + 10))});
		}
	});
	std::thread graphics([&] {
		FrameCutter cutter;
		for (uint64_t frame = 0; frame < Frames;) {
			const auto work = queue.Get();
			if (work.suspend) {
				cutter.SuspendPoint(work.stamp);
				continue;
			}
			cutter.Commands(work.stamp, At(base(frame) + 12));
			if (work.flip) {
				card.Put({frame, cutter.Flip()});
				frame++;
			}
		}
	});
	std::thread callback([&] {
		for (uint64_t i = 0; i < Frames; i++) {
			auto request          = card.Get();
			request.times.done_ns = (base(request.frame) + 27) * Ms;
			ready.Put(request);
		}
	});
	uint32_t    lines = 0, counted = 0, wrong = 0, ordered_frames = 0;
	std::thread present([&] {
		FirstShown shown;
		for (uint64_t i = 0; i < Frames; i++) {
			const auto request = ready.Get();
			shown.Reset();
			if (request.frame % 100 != 50) shown.Presented(true, At(base(request.frame) + 30));
			Summary sum;
			if (stats->Add(request.times, shown.Ns(), (base(request.frame) + 30) * Ms, sum, {game.Reads(), game.Interrupts(), 0, 0}, true)) {
				lines++;
				counted += sum.frames + sum.out;
				ordered_frames += sum.order.frames;
				const auto& o = sum.order;
				wrong += ordered && (o.waits[Suspend][0] != o.frames || o.waits[Interrupt][0] != o.frames || o.waits[Video][3] != o.frames ||
				                     o.same[Suspend] != o.frames || o.same[Interrupt] != 0 || o.read_same != 0);
				const auto& p = sum.parts;
				wrong += ordered && (p[All].worst != 33'000 || p[Read].worst != 3'000 || p[Game].middle != 10'000 ||
				                     p[Wait].worst != 2'000 || p[Card].worst != 15'000 || p[Show].worst != 3'000 ||
				                     sum.ahead.middle != 1 || sum.ahead.worst != 1);
			}
		}
	});
	std::thread overlay([&] {
		uint32_t middle = 0, worst = 0;
		while (!over.load(std::memory_order_acquire)) {
			if (stats->LastSecond(0, middle, worst)) {
				Check(!ordered || (middle == 33'000 && worst == 33'000), "the overlay's values");
			}
			std::this_thread::yield();
		}
	});
	for (auto* thread: {&pad, &submit, &graphics, &callback, &present}) thread->join();
	over.store(true, std::memory_order_release);
	overlay.join();
	uint32_t middle = 0, worst = 0;
	Check(!ordered || stats->LastSecond(0, middle, worst), "the last second was published");
	if (ordered) {
		Check(lines == 3 && wrong == 0, "threads: the lines");
		Check(ordered_frames == 3 * 313 - 1, "threads: every frame but the first has an order");
		Check(counted == 3 * 313, "threads: every frame is counted once, also the ones that were never shown");
	}
}

} // namespace

int main(int argc, char** argv) {
	if (argc > 1 && std::strcmp(argv[1], "off") == 0) {
		Check(!Enabled(), "KYTY_LATENCY=0 turns it off");
		std::puts("LatencyMeterTests off: passed");
		return 0;
	}
	Check(Enabled(), "on by default");
	const auto now = NowNs();
	Check(now != 0 && NowNs() >= now, "the clock");
	TestParts();
	TestCutter();
	TestOwnRead();
	TestReadLimit();
	Check(ReadPart(8) == 279'000 && ReadPart(2) == 39'000, "faster controller reading: 3 ms less per frame (79 frames)");
	TestSamples();
	TestStatistics();
	TestDraws();
	TestLastSecond();
	TestTwoPresents();
	TestLine();
	TestWaitWord();
	TestOrder();
	TestStopsReading();
	TestThreads(true);
	TestThreads(false);
	std::puts("LatencyMeterTests: all passed");
	return 0;
}
