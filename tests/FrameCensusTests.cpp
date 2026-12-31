// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// KYTY_GT_WHERE: one frame in 30 seconds is taken apart (frameCensus.h). The kinds of draw, the numbers of a made-up frame worked out by hand, the
// lines letter by letter, a frame without draws, more sizes and shaders than a line has room for, when a frame is taken and when not, the draws
// of workers (as ForkDrawCounts keeps them), two threads, and what it costs.
// With "sample" as the only argument it prints the lines of the made-up frame (for ufc6/lab/tools/framewhat.py and the launcher's test).
#include "graphics/host_gpu/renderer/crowd.h"
#include "graphics/host_gpu/renderer/forkDrawCounts.h"
#include "graphics/host_gpu/renderer/frameCensus.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <thread>

namespace {

using namespace Libs::Graphics;
using namespace Libs::Graphics::FrameCensus;

void Check(bool good, const std::string& text) {
	if (!good) {
		std::fprintf(stderr, "FrameCensusTests: %s\n", text.c_str());
		std::exit(1);
	}
}
void Same(const std::string& got, const std::string& want, const char* text) { Check(got == want, std::string(text) + "\n  got:  " + got + "\n  want: " + want); }
void Same(uint64_t got, uint64_t want, const char* text) { Same(std::to_string(got), std::to_string(want), text); }

constexpr uint64_t CrowdPeople = 0x52b4cf2e00000001ull;

// A frame as a fight could have it, small enough to count by hand.
void MakeFight(Frame& frame) {
	const auto draw = [&frame](Draw d, uint32_t times, std::vector<uint64_t> colors, uint64_t buffers = 1) {
		for (uint32_t i = 0; i < times; i++) {
			std::vector<uint64_t> vertex;
			for (uint64_t b = 0; b < buffers; b++) {
				vertex.push_back(d.vertex + 0x1000 * i + b);
			}
			d.index = d.index != 0 ? d.index + 0x100 : 0;
			frame.Add(d, colors, vertex);
		}
	};
	// Two lights in one atlas of 8192x8192, one of them drawn in two goes, and a map of its own.
	Draw shadow {.vertex = 0xa100000000000001ull, .pipeline = 1, .depth = 0x51, .index = 0x10000, .indices = 300, .width = 8192, .height = 8192, .view_width = 2048, .view_height = 2048, .tested = true};
	draw(shadow, 3, {});
	shadow.view_x = 2048;
	draw(shadow, 2, {});
	shadow.view_x = 0;
	draw(shadow, 1, {});
	Draw people  = shadow;
	people.vertex = CrowdPeople, people.instances = 20, people.pipeline = 2;
	draw(people, 2, {});
	shadow.depth = 0x52, shadow.width = shadow.height = shadow.view_width = shadow.view_height = 1024;
	shadow.pixel = 0xb1;
	draw(shadow, 1, {});
	// The picture: a depth pass, then five color targets.
	Draw scene {.vertex = 0xa200000000000002ull, .pipeline = 3, .depth = 0x60, .index = 0x90000, .indices = 600, .width = 2560, .height = 1440, .view_width = 2560, .view_height = 1440, .tested = true};
	draw(scene, 4, {});
	scene.pixel = 0xb200000000000002ull;
	draw(scene, 5, {0x70, 0x71, 0x72, 0x73, 0x74}, 2);
	people.width = 2560, people.height = 1440, people.view_width = 2560, people.view_height = 1440, people.depth = 0x60, people.pixel = 0xb3;
	draw(people, 1, {0x70, 0x71, 0x72, 0x73, 0x74});
	// Full-screen steps, something flat in front of the last thing with a depth test, and the menu behind it.
	const Draw screen {.vertex = 0xa3, .pixel = 0xb4, .pipeline = 4, .indices = 3, .width = 1280, .height = 720, .view_width = 1280, .view_height = 720};
	draw(screen, 1, {0x80}, 0);
	draw(screen, 1, {0x81}, 0);
	Draw flat {.vertex = 0xa4, .pixel = 0xb5, .pipeline = 5, .indices = 6, .width = 2560, .height = 1440, .view_width = 2560, .view_height = 1440};
	draw(flat, 1, {0x70});
	scene.indirect = true;
	draw(scene, 1, {0x70}, 0);
	flat.instances = 7;
	draw(flat, 2, {0x90});
	draw({.vertex = 0xa5, .pipeline = 6, .indices = 12, .width = 64, .height = 64}, 1, {}, 0); // Writes memory only.
	frame.Add({.shader = 0xc100000000000001ull, .groups = 100});
	frame.Add({.shader = 0xc200000000000002ull, .indirect = true});
	frame.Add({.shader = 0xc100000000000001ull, .groups = 50, .ring = true});
	frame.Add({.shader = 0xc200000000000002ull, .groups = 7});
	frame.Add({.shader = 0xc100000000000001ull, .groups = 1});
	frame.all_draws = 26;
	frame.all_steps = 5;
}

constexpr const char* Fight =
    "gt-frame: draws=26/26 steps=5/5 passes=12 indices=26208 instanced=5/74 indirect=1 vertex=17 index=8 pipes=6 targets=11 rings=1 lost=0 | shadow=3/4/9/14100 depth=1/1/4/2400 "
    "scene=2/2/7/9600 screen=2/2/2/6 flat=1/1/1/6 ui=1/1/2/84 none=1/1/1/12 | crowd=3/60 crowd-shadow=2\n"
    "gt-frame-passes: shadow 8192x8192:2048x2048=2/3/8/13800 1024x1024=1/1/1/300 | depth 2560x1440=1/1/4/2400 | scene 2560x1440x5=1/1/6/9000 2560x1440x1=1/1/1/600 | screen 1280x720x1=2/2/2/6 | "
    "flat 2560x1440x1=1/1/1/6 | ui 2560x1440x1=1/1/2/84 | none 64x64=1/1/1/12\n"
    "gt-frame-shaders: kinds=10 | shadow-a100000000000001=6/6 scene-a200000000000002-b200000000000002=6/6 depth-a200000000000002=4/4 shadow-52b4cf2e00000001=2/40 screen-00000000000000a3-00000000000000b4=2/2 "
    "ui-00000000000000a4-00000000000000b5=2/14 shadow-a100000000000001-00000000000000b1=1/1 scene-52b4cf2e00000001-00000000000000b3=1/20 flat-00000000000000a4-00000000000000b5=1/1 none-00000000000000a5=1/1\n"
    "gt-frame-steps: kinds=2 groups=158 | c100000000000001=3/0/151 c200000000000002=2/1/7\n";

std::vector<std::string> Split(const std::string& text) {
	std::vector<std::string> lines;
	for (size_t at = 0, end; (end = text.find('\n', at)) != std::string::npos; at = end + 1) {
		lines.push_back(text.substr(at, end - at));
	}
	return lines;
}

void TestKinds() {
	const Draw map {.depth = 1, .indices = 3, .width = 2048, .height = 1024, .view_width = 2048, .view_height = 1024};
	Check(KindOf(map, false) == Depth, "a depth target that is not square");
	Draw d = map;
	d.view_width = 1024;
	Check(KindOf(d, false) == Shadow, "a square viewport in it");
	d = map, d.width = 1024, d.view_width = 512;
	Check(KindOf(d, false) == Shadow, "a square target");
	d = map, d.view_width = d.view_height = 0;
	Check(KindOf(d, false) == Depth, "a viewport that is not known is no square");
	d = map, d.colors = 1;
	Check(KindOf(d, false) == Screen, "three vertices");
	d.instances = 2;
	Check(KindOf(d, false) == Flat && KindOf(d, true) == Ui, "three vertices, more than once");
	d.instances = 1, d.indices = 4;
	Check(KindOf(d, true) == Screen, "four vertices");
	d.indirect = true;
	Check(KindOf(d, true) == Ui, "as many as the card says");
	d.indirect = false, d.indices = 5;
	Check(KindOf(d, true) == Ui, "five vertices");
	d.tested = true;
	Check(KindOf(d, true) == Scene && KindOf(d, false) == Scene, "with a depth test");
	Check(KindOf({}, false) == None, "no target");
}

void TestLines() {
	Frame frame;
	frame.Room();
	MakeFight(frame);
	Same(frame.lost, 0, "a small frame has room");
	const auto text = Lines(frame, Crowd::IsCrowd);
	Same(text, Fight, "the made-up frame");
	// The kinds add up to the frame.
	unsigned long long all = 0, draws[Kinds] = {}, maps = 0, passes = 0, indices = 0;
	Check(std::sscanf(text.c_str(), "gt-frame: draws=%llu/", &all) == 1, "the first number");
	uint64_t sum = 0;
	for (uint32_t kind = 0; kind < Kinds; kind++) {
		const auto at = text.find(std::string(" ") + KindNames[kind] + "=");
		Check(at != std::string::npos && std::sscanf(text.c_str() + text.find('=', at), "=%llu/%llu/%llu/%llu", &maps, &passes, &draws[kind], &indices) == 4, "a kind's numbers");
		sum += draws[kind];
	}
	Same(sum, all, "all kinds together");
	// A frame without draws and steps, and one with steps only.
	frame.Clear();
	const std::string nothing = " passes=0 indices=0 instanced=0/0 indirect=0 vertex=0 index=0 pipes=0 targets=0 rings=0 lost=0 | shadow=0/0/0/0 depth=0/0/0/0 scene=0/0/0/0 screen=0/0/0/0 flat=0/0/0/0 "
	                            "ui=0/0/0/0 none=0/0/0/0 | crowd=0/0 crowd-shadow=0\n";
	Same(Lines(frame, Crowd::IsCrowd), "gt-frame: draws=0/0 steps=0/0" + nothing, "a frame with zero draws");
	frame.Add({.shader = 5, .groups = 2});
	frame.all_steps = 3;
	Same(Lines(frame, Crowd::IsCrowd), "gt-frame: draws=0/0 steps=1/3" + nothing + "gt-frame-steps: kinds=1 groups=2 | 0000000000000005=1/0/2\n", "a frame with steps only");
}

// More sizes, shaders and steps than there are places, and the longest numbers there can be: the rest is counted, and no line is too long.
void TestTooMany() {
	Frame frame;
	frame.Room();
	const uint32_t most = 0xffffffffu;
	uint64_t       hash = 0xfffffffffffff000ull;
	for (uint32_t i = 0; i < 1000; i++) {
		Draw d {.vertex = hash - i, .pixel = hash - i, .pipeline = i, .depth = 1 + i % 3, .indices = most, .instances = most, .width = 16384 - i % 50, .height = 16384 - i % 50};
		d.view_width = 10000 + i % 7, d.view_height = d.view_width + (i % 2);
		const uint64_t colors[8] {1, 2, 3, 4, 5, 6, 7, i % 40};
		const auto     type = i % 7;
		if (type == Depth || type == Shadow) {
			d.width -= type;
			d.view_height = d.view_width + type;
		} else if (type == None) {
			d.depth = 0;
		} else if (type == Screen) {
			d.indices = 4, d.instances = 1;
		}
		d.tested = type == Scene && i < 900;
		frame.Add(d, type == Depth || type == Shadow || type == None ? std::span<const uint64_t> {} : std::span<const uint64_t>(colors), {});
		frame.Add({.shader = hash - i * 3, .groups = UINT64_MAX / 1000, .indirect = i % 2 == 0});
	}
	frame.lost = frame.all_draws = frame.all_steps = UINT64_MAX;
	const auto lines = Split(Lines(frame, [](uint64_t) { return true; }));
	Same(lines.size(), 4, "four lines");
	for (const auto& line: lines) {
		Check(line.size() < 1990, "too long for the launcher (MLINE): " + std::to_string(line.size()) + " " + line);
		for (const char c: line) {
			Check(std::isalnum(static_cast<unsigned char>(c)) || std::strchr(" :=|/-", c) != nullptr, "a letter that the launcher does not take: " + line);
		}
	}
	Check(lines[1].find(" rest=") != std::string::npos, "sizes without a place: " + lines[1]);
	Check(lines[2].ends_with(" rest=" + std::to_string(1000 - TopShaders) + "/" + std::to_string(1000 - TopShaders)), "shaders without a place: " + lines[2]);
	Check(lines[3].ends_with(" rest=" + std::to_string(1000 - TopSteps) + "/" + std::to_string(1000 - TopSteps)), "steps without a place: " + lines[3]);
	std::printf("FrameCensusTests: the longest lines have %zu, %zu, %zu and %zu letters\n", lines[0].size(), lines[1].size(), lines[2].size(), lines[3].size());
	// More draws than a frame may have: they are counted, and no memory is asked for.
	frame.Clear();
	const auto* const before = frame.list.Draws().data();
	for (size_t i = 0; i < Frame::MostDraws + 5; i++) {
		frame.Add(Draw {.vertex = 1}, {}, {});
	}
	Check(frame.lost == 5 && frame.list.Draws().size() == Frame::MostDraws && frame.list.Draws().data() == before, "more draws than there is room for");
	List worker;
	worker.Add({.vertex = 2}, {}, {});
	frame.Append(worker);
	Same(frame.lost, 6, "a worker's draws without room");
	for (size_t i = 0; i < Frame::MostSteps + 2; i++) {
		frame.Add(Step {.shader = 1});
	}
	Same(frame.lost, 8, "steps without room");
}

// When: a flip begins a frame and the next one ends it; not behind a menu's frame; once for each question.
void TestWhen() {
	Census     census;
	uint32_t   read = 0;
	const auto take = [&] { return census.Take([&read](const Frame&) { read++; }); };
	census.Flip(100, 10);
	Check(!census.Busy() && !Taking() && !take(), "nobody asked");
	Check(census.Want(900) && census.Busy(), "asked");
	Check(!census.Want(900), "asked twice");
	census.Flip(5000, 10); // The first flip: what the frame in front had is not known.
	Check(!Taking(), "a frame behind one that nobody counted");
	census.Flip(5899, 20);
	Check(!Taking(), "a frame behind a light one");
	census.Flip(6799, 30);
	Check(Taking(), "a frame behind a heavy one");
	census.Now().Add({.vertex = 7}, {}, {});
	census.Cancel();
	Check(Taking() && !take(), "a frame that has begun is finished");
	census.Flip(7800, 45);
	Check(!Taking() && census.Busy() && !census.Want(1), "finished, and not read yet");
	census.Flip(8800, 50);
	Check(!Taking(), "one frame, not two");
	Check(census.Take([&](const Frame& frame) {
		Same(frame.list.Draws().size(), 1, "its draws");
		Same(frame.all_draws, 1001, "the engine's draws of that frame");
		Same(frame.all_steps, 15, "the engine's steps of that frame");
	}) && !take() && !census.Busy(), "read once");
	// The next question starts again from nothing.
	Check(census.Want(900), "the next one");
	census.Flip(90'000, 0);
	Check(!Taking(), "the number from the last question is not used");
	census.Cancel();
	Check(!census.Busy(), "not any more");
	Check(census.Want(900), "asked again");
	census.TakeAny();
	census.Flip(90'001, 0);
	Check(Taking(), "any frame will do now");
	Same(census.Now().list.Draws().size(), 0, "nothing of the last frame is left");
	census.Reset();
	Check(!Taking() && !census.Busy(), "the end");
}

// What a worker keeps back: as DrawForker uses it.
void TestWorker() {
	ForkDrawCounts counts;
	const auto     draw = [&counts](uint64_t name) {
		counts.Draw(1);
		const uint64_t colors[] {name, name + 100}, buffers[] {name + 200};
		counts.Frame().Add({.vertex = name}, colors, buffers);
	};
	Frame frame;
	frame.Room();
	draw(1);
	draw(2);
	const auto mark = counts.Here();
	draw(3); // Given up when it was recorded already.
	counts.Rollback(mark);
	draw(4);
	const uint64_t own[] {50};
	frame.Add({.vertex = 9}, own, own);
	frame.Append(counts.Frame());
	counts.Clear();
	Check(counts.Frame().Empty() && counts.Frame().Names() == 0, "a worker's list is empty behind the hand-over");
	draw(5);
	counts.Clear(); // Thrown away.
	const auto& draws = frame.list.Draws();
	Same(draws.size(), 4, "each draw once");
	for (size_t i = 0; i < 4; i++) {
		const uint64_t name = std::array<uint64_t, 4> {9, 1, 2, 4}[i];
		Same(draws[i].vertex, name, "the game's order");
		if (i != 0) {
			const auto colors = frame.list.Colors(draws[i]), buffers = frame.list.Buffers(draws[i]);
			Check(colors.size() == 2 && colors[0] == name && colors[1] == name + 100 && buffers.size() == 1 && buffers[0] == name + 200, "its names go with it");
		}
	}
}

// The graphics thread draws and flips, the other asks and reads, for the thread checker. No frame may be read twice or half.
void TestThreads() {
	std::atomic<bool> stop {false};
	uint64_t          read = 0;
	std::thread       prints([&] {
        for (uint32_t i = 0; read < 300; i++) {
            (void)g_census.Want(i % 3 == 0 ? 1000 : 10);
            if (i % 2 == 0) {
                g_census.TakeAny();
            }
            std::this_thread::yield();
            if (i % 5 == 0) {
                g_census.Cancel();
            }
            g_census.Take([&read](const Frame& frame) {
                Check(frame.all_draws == frame.list.Draws().size() && frame.all_steps == frame.steps.size() && !frame.list.Empty(), "half a frame");
                for (const auto& draw: frame.list.Draws()) {
                    Check(draw.vertex == frame.list.Draws()[0].vertex, "draws of two frames");
                }
                read++;
            });
        }
        stop = true;
    });
	uint64_t draws = 0, steps = 0;
	for (uint64_t frame = 1; !stop; frame++) {
		for (uint64_t i = 0; i < 5 + frame % 13; i++) {
			draws++;
			if (Taking()) {
				g_census.Now().Add(Draw {.vertex = frame}, {}, {});
			}
		}
		steps++;
		if (Taking()) {
			g_census.Now().Add(Step {.shader = frame});
		}
		if (g_census.Busy()) {
			g_census.Flip(draws, steps);
		}
	}
	prints.join();
	g_census.Reset();
}

// What it costs the graphics thread: a frame of 4,000 draws and 1,000 steps that is taken, and one that is not. (The engine's own function that
// fills a Draw reads what is at hand; that copy is in this, the state it is copied from is not.)
void Cost() {
	using Clock = std::chrono::steady_clock;
	const std::array<uint64_t, 5> colors {1, 2, 3, 4, 5};
	const std::array<uint64_t, 4> buffers {1, 2, 3, 4};
	const auto                    run = [&](uint32_t frames) {
		const auto        start = Clock::now();
		volatile uint32_t with  = 5;
		for (uint32_t frame = 0; frame < frames; frame++) {
			if (Taking()) {
				g_census.Now().Clear();
			}
			for (uint32_t i = 0; i < 4000; i++) {
				if (Taking()) [[unlikely]] {
					Draw d;
					d.vertex = i, d.pixel = i, d.pipeline = i, d.depth = i, d.width = i;
					g_census.Now().Add(d, {colors.data(), with}, buffers);
				}
			}
			for (uint32_t i = 0; i < 1000; i++) {
				if (Taking()) [[unlikely]] {
					g_census.Now().Add(Step {.shader = i});
				}
			}
		}
		return std::chrono::duration<double, std::micro>(Clock::now() - start).count() / frames;
	};
	(void)run(10);
	const auto off = run(1000);
	Check(g_census.Want(0), "asked");
	g_census.TakeAny();
	g_census.Flip(0, 0);
	const auto first = run(1), on = run(500);
	Same(g_census.Now().list.Draws().size(), 4000, "taken");
	const auto start = Clock::now();
	const auto text  = Lines(g_census.Now(), Crowd::IsCrowd);
	const auto lines = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
	Check(!text.empty(), "lines");
	g_census.Reset();
	std::printf("FrameCensusTests: 4,000 draws and 1,000 steps: not taken %.1f us, taken %.1f us (the first time %.1f us); the lines, on the other thread: %.0f us\n", off, on, first, lines);
}

} // namespace

int main(int argc, char** argv) {
	if (argc > 1 && std::string_view(argv[1]) == "sample") {
		Frame frame;
		frame.Room();
		MakeFight(frame);
		const auto text = Lines(frame, Crowd::IsCrowd);
		std::fwrite(text.data(), 1, text.size(), stdout);
		return 0;
	}
	TestKinds();
	TestLines();
	TestTooMany();
	TestWhen();
	TestWorker();
	TestThreads();
	Cost();
	std::printf("FrameCensusTests: ok\n");
	return 0;
}
