// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The log's "gt-time:" and "gt-threads:" lines (gtTime.h, gtThreads.h): frame times worked out by hand and against sorted ones, blocks and the fights'
// total, frames that are shown while another thread reads; threads with known times, their names, and this program's own threads.
#include "graphics/host_gpu/renderer/gtThreads.h"
#include "graphics/host_gpu/renderer/gtTime.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <random>
#include <thread>

namespace {

using namespace Libs::Graphics;

void Check(bool good, const std::string& text) {
	if (!good) {
		std::fprintf(stderr, "GtTimeTests: %s\n", text.c_str());
		std::exit(1);
	}
}
void Same(const std::string& got, const std::string& want, const char* text) { Check(got == want, std::string(text) + "\n  got:  " + got + "\n  want: " + want); }

double Value(const std::string& line, const std::string& name) {
	const auto at = line.find(" " + name + "=");
	return at == std::string::npos ? -1.0 : std::atof(line.c_str() + at + name.size() + 2u);
}

void TestTimes() {
	auto            frames = std::make_unique<GtTime::Frames>();
	GtTime::Report  report;
	uint64_t        now = 1'000'000;
	const auto      show = [&](double ms, uint32_t times = 1) {
		for (uint32_t i = 0; i < times; i++) {
			now += static_cast<uint64_t>(std::llround(ms * 10'000.0)); // A clock of 10 MHz, as Windows'.
			frames->Shown(now, 10'000'000);
		}
	};
	frames->Shown(now, 10'000'000); // The first has nothing in front of it.
	report.Begin(*frames, 7);
	Same(report.Line(*frames, 30, true, 7), "gt-time: n=0 | fights=0\n", "a block without a frame is no fight");
	show(16.7, 90);
	show(25.0, 9);
	show(70.0);
	// 90 x 16.7 + 9 x 25 + 70 = 1,798 ms.
	const std::string one = " n=100 fps=55.6 avg=18.0 p50=16.7 p95=25.0 p99=25.0 max=70.0";
	Same(report.Line(*frames, 1.798, true, 107), "gt-time:" + one + " shown=111 | fights=1" + one + "\n", "a hundred frames, and as many made ones");
	show(10.0, 50);
	Same(report.Line(*frames, 0.5, false, 107), "gt-time: n=50 fps=100.0 avg=10.0 p50=10.0 p95=10.0 p99=10.0 max=10.0 | fights=1" + one + "\n", "a menu is not in the total");
	show(30.0, 100);
	// Of all 200: 90 x 16.7, 9 x 25, 100 x 30, 70. 4,798 ms.
	Same(report.Line(*frames, 3.0, true, 107), "gt-time: n=100 fps=33.3 avg=30.0 p50=30.0 p95=30.0 p99=30.0 max=30.0 | fights=2 n=200 fps=41.7 avg=24.0 p50=30.0 p95=30.0 p99=30.0 max=70.0\n",
	     "two fights");
	show(10.0, 997);
	show(100.04);
	show(250.4);
	show(3000.0);
	Same(report.Line(*frames, 30, false, 107).substr(0, 81), "gt-time: n=1000 fps=75.1 avg=13.3 p50=10.0 p95=10.0 p99=10.0 p99.9=250.0 max=3000", "p99.9 from 1,000 frames on; milliseconds from 100 on");
	show(5000.0);
	Check(Value(report.Line(*frames, 30, false, 107), "p99") == 5000.0, "in the last place the longest stands for all");
	frames->Shown(now, 10'000'000);
	frames->Shown(now - 5, 10'000'000);
	frames->Shown(now, 0);
	Check(report.Line(*frames, 30, false, 107).starts_with("gt-time: n=0 "), "a clock that stands or goes back gives no time");
	// Against sorted times.
	std::mt19937 random(5);
	for (uint32_t round = 0; round < 50; round++) {
		std::vector<double> all;
		for (uint32_t i = 1u + random() % 3000u; i != 0; i--) {
			const double ms = 5.0 + static_cast<double>(random() % 20'000u) / 1000.0 + (random() % 50u == 0 ? 60.0 : 0.0);
			all.push_back(ms);
			show(ms);
		}
		std::sort(all.begin(), all.end());
		const auto line = report.Line(*frames, 30, false, 107);
		for (const auto& [name, part]: {std::pair {"p50", 0.5}, {"p95", 0.95}, {"p99", 0.99}, {"max", 1.0}}) {
			const auto want = all[static_cast<size_t>(std::ceil(part * static_cast<double>(all.size()) - 1e-9)) - 1u];
			Check(std::abs(Value(line, name) - want) <= 0.1001, std::string(name) + " should be " + std::to_string(want) + ": " + line);
		}
	}
}

void TestBesides() { // Frames are shown while the other thread reads: none is lost, none counted twice.
	auto              frames = std::make_unique<GtTime::Frames>();
	std::atomic<bool> stop {false};
	std::thread       shows([&] {
		for (uint64_t i = 1; i <= 200'000; i++) {
			frames->Shown(i * 1000u, 100'000); // 10 ms each.
		}
		stop = true;
	});
	GtTime::Report report;
	double         n = 0;
	std::string    line;
	for (bool last = false; !last;) {
		last = stop;
		line = report.Line(*frames, 1, true, 0);
		n += Value(line, "n");
	}
	shows.join();
	Check(n == 199'999 && line.find(" n=199999 fps=100.0 avg=10.0 p50=10.0 p95=10.0 p99=10.0 p99.9=10.0 max=10.0\n") != std::string::npos, "frames lost: " + line);
}

void TestNames() {
	for (const auto& [name, role]: GtThreads::Roles) {
		Same(GtThreads::RoleOf(name, false), std::string(role), "a known name");
		Check(role.size() <= 9 && role.find_first_not_of("abcdefghijklmnopqrstuvwxyzJ0123456789") == std::string::npos, "a role is a short word");
	}
	Same(GtThreads::RoleOf("", false), "unnamed", "no name");
	Same(GtThreads::RoleOf("", true), "game", "no name, but the game's");
	Same(GtThreads::RoleOf("x", false), "other", "not the game's: no number from its name");
	Same(GtThreads::RoleOf("Thread_ForkWork", false), "worker", "a name that Linux has cut");
	const auto one = GtThreads::RoleOf("Sim Main", true), other = GtThreads::RoleOf("Sim Main 2", true);
	Check(one.size() == 11 && one.starts_with("game-") && one.find_first_not_of("0123456789", 5) == std::string::npos && one != other, "a number for a name: " + one);
	Same(one, "game-964865", "the number is the same in every version");
}

void TestThreads() {
	GtThreads::Report   report;
	Common::ThreadTimes t;
	std::string         names;
	t.logical_cores = 12;
	t.process_ns    = 5'000;
	t.threads       = {{1, "Thread_Gpu", 1'000'000}, {2, "Sim", 500'000, true}, {3, "", 7}, {4, "gone", 100}, {5, "Thread_ForkWorker2", 0}};
	Same(report.Line(t, 0, 0, names), "", "the first only remembers");
	Check(names.empty(), "a name too early");
	t.process_ns += 2'500'000'000;
	const auto sim = GtThreads::RoleOf("Sim", true);
	// (4 has ended. 3 is another thread by now: its time went down. 6 is new.)
	t.threads = {{1, "Thread_Gpu", 1'000'000 + 890'000'000}, {2, "Sim", 500'000 + 712'000'000, true}, {3, "Thread_Present", 5}, {5, "Thread_ForkWorker2", 300'000'000}, {6, "", 20'000'000}};
	Same(report.Line(t, 1'000'000'000, 111.6, names), "gt-threads: threads=5 cores=2.5/12 speed=112 | gpu=89 " + sim + "=71 worker2=30 unnamed=2 rest=58\n", "shares of a block");
	Same(names, "gt-thread-name: " + sim.substr(5) + " Sim\n", "which name the number is");
	names.clear();
	t.process_ns += 1'000'000'000;
	t.threads[1].cpu_ns += 1'000'000'000;
	t.threads[1].name = "Sim";
	Same(report.Line(t, 1'000'000'000, 0, names), "gt-threads: threads=5 cores=1.0/12 | " + sim + "=100 rest=0\n", "without a speed; threads that stood still are not there");
	Check(names.empty(), "a name twice");
	// Many threads with long numbers: the line stays short. A name with letters of any kind does no harm.
	for (uint64_t i = 0; i < 300; i++) {
		t.threads.push_back({100 + i, "\n\xC3\xA9 name " + std::to_string(i), 999'000'000'000, true});
	}
	t.process_ns += 300u * 999'000'000'000u;
	const auto line = report.Line(t, 1'000'000'000, 999, names);
	Check(std::count(line.begin(), line.end(), '=') == 3 + 9 + 1 && line.size() < 260, "too many threads in the line: " + line);
	Check(std::count(names.begin(), names.end(), '\n') == 199 && names.find('\xC3') == std::string::npos, "the lines with names have an end");
}

void TestThisProgram() { // By the engine's own list of threads: one works, one sleeps.
	GtThreads::Report report;
	std::string       names;
	std::atomic<bool> stop {false};
	std::atomic<int>  ready {0};
	std::thread       works([&] {
		ready++;
		std::atomic<uint64_t> n {0};
		while (!stop) {
			n++;
		}
	});
	std::thread sleeps([&] {
		ready++;
		while (!stop) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
	});
	while (ready != 2) {
		std::this_thread::yield();
	}
	auto before = Common::ReadThreadTimes();
	Check(before.threads.size() >= 3 && std::none_of(before.threads.begin(), before.threads.end(), [](const auto& t) { return t.game; }), "a thread of the game");
	Common::NoteGameThread(before.threads[0].id, true);
	Check(Common::ReadThreadTimes().threads[0].game || before.threads[0].id != Common::ReadThreadTimes().threads[0].id, "not the game's");
	Common::NoteGameThread(before.threads[0].id, false);
	(void)report.Line(Common::ReadThreadTimes(), 0, 0, names);
	const auto from = std::chrono::steady_clock::now();
	std::this_thread::sleep_for(std::chrono::milliseconds(500));
	const auto times = Common::ReadThreadTimes();
	const auto wall  = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - from).count());
	stop             = true;
	works.join();
	sleeps.join();
	const auto line = report.Line(times, wall, 0, names);
	// (On a busy computer the thread that works gets less than a whole core.)
	Check(Value(line, "threads") >= 3 && line.find("/" + std::to_string(std::max(std::thread::hardware_concurrency(), 1u)) + " ") != std::string::npos, "this program's threads: " + line);
	const auto at = line.find("| ");
	Check(at != std::string::npos && std::atof(line.c_str() + line.find('=', at) + 1u) >= 5.0, "the busy thread is not in front: " + line);
	Common::CpuSpeed speed;
	const auto       percent = speed.Percent();
	Check(percent >= 0 && percent < 1000, "the processor's speed: " + std::to_string(percent));
	std::printf("GtTimeTests: this program: %s", line.c_str());
}

} // namespace

int main() {
	TestTimes();
	TestBesides();
	TestNames();
	TestThreads();
	TestThisProgram();
	std::printf("GtTimeTests: ok\n");
	return 0;
}
