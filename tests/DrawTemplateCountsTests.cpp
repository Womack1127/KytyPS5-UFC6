// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The counts behind the log's "draw-template: " line (KYTY_DRAW_TEMPLATE, drawTemplateCounts.h): the line itself, and
// several drawing threads that count while others print. Every count has to be in exactly one line, whoever prints when.
// To be run with -fsanitize=thread as well. What the check mode compares: shader_recompiler_compute_tests --draw-template-only.
#include "graphics/host_gpu/renderer/drawTemplateCounts.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <latch>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace Libs::Graphics::DrawTemplateCounts;

namespace {

void Check(bool ok, const char* what) {
	if (!ok) {
		std::fprintf(stderr, "failed: %s\n", what);
		std::exit(1);
	}
}

void Same(const std::string& is, const std::string& wanted, const char* what) {
	if (is != wanted) {
		std::fprintf(stderr, "failed: %s\nis:     %swanted: %s", what, is.c_str(), wanted.c_str());
		std::exit(1);
	}
}

// The number behind "name" in a line, 0: it is not there.
uint64_t Number(const std::string& line, std::string_view name) {
	const auto at = line.find(name);
	return at == std::string::npos ? 0 : std::strtoull(line.c_str() + at + name.size(), nullptr, 10);
}

// The fields that were there before are as they were: letter for letter what the engine printed for these numbers.
void TestLine() {
	Sums window {}, all {};
	const auto both = [&](uint32_t field, uint64_t value) { window[field] = all[field] = value; };
	Same(Line(window, all, 0.0, 0, 0, 1, 1048576),
	     "draw-template: hits=0/0 (0.0%) entries=0 us/hit=0.00 us/miss=0.00 submits/f=0.0 patch-buf=0.00 patch-img=0 "
	     "verify-diff=0/0 | miss: | drawn=0 given-up=0 of=0 | tables=1 MiB=1.0 mt=-\n", "an empty line");
	both(Reasons + uint32_t {Hit}, 600);
	all[Reasons + uint32_t {Hit}] = 5600; // since the start
	all[Drawn]                    = 5590;
	all[GivenUp]                  = 9;
	both(Reasons + uint32_t {NoEntry}, 300);
	both(Reasons + uint32_t {TargetsMeta}, 100);
	both(Entries, 77);
	both(HitTsc, 600 * 3000);
	both(HitTimed, 600);
	both(MissTsc, 300 * 9000);
	both(MissTimed, 300);
	both(PatchedBuffers, 900);
	both(PatchedImages, 5);
	both(MetaReasons + 26u, 100);
	both(NewParts + 0u, 150);
	both(NewParts + 4u, 30);
	both(NewCombo, 3);
	const std::string old = "draw-template: hits=600/1000 (60.0%) entries=77 us/hit=1.00 us/miss=3.00 submits/f=8.0 "
	                        "patch-buf=1.50 patch-img=5 verify-diff=0/0 | miss: no-entry=300 rt-meta=100";
	const std::string new_parts = " | rt-meta: d-pfill=100 | new: cx=50.0% prog=0.0% topo=0.0% vtx=0.0% img=10.0% smp=0.0% "
	                              "combo=1.0%";
	Same(Line(window, all, 1.0 / 3000.0, 80, 10, 2, 124781824), old + new_parts + " | drawn=5590 given-up=9 of=5600 | tables=2 MiB=119.0 mt=-\n", "without the check mode");
	both(BufKept, 10);
	both(BufSame, 20);
	both(BufFull, 7);
	both(BufReasons + 0u, 3);
	both(BufReasons + 6u, 4);
	const std::string buffers = " | buf: kept=10 same=20 full=7 (vsharp=3 cpu-dirty=4)";
	Same(Line(window, all, 1.0 / 3000.0, 80, 10, 2, 124781824), old + buffers + new_parts + " | drawn=5590 given-up=9 of=5600 | tables=2 MiB=119.0 mt=-\n", "with buffers");

	// A line that was made between two counts of one draw: the second one comes in the next line, without the first.
	Sums late {};
	late[BufReasons + 6u]  = 1;
	late[MetaReasons + 26u] = 1;
	Same(Line(late, late, 0.0, 0, 0, 1, 1048576),
	     "draw-template: hits=0/0 (0.0%) entries=0 us/hit=0.00 us/miss=0.00 submits/f=0.0 patch-buf=0.00 patch-img=0 "
	     "verify-diff=0/0 | miss: | buf: kept=0 same=0 full=0 (cpu-dirty=1) | rt-meta: d-pfill=1 | drawn=0 given-up=0 of=0 | tables=1 MiB=1.0 mt=-\n",
	     "a count that came late");

	// The check mode: since the start, and the names add up to verify-diff.
	both(Checked, 600);
	auto text = Line(window, all, 1.0 / 3000.0, 80, 10, 2, 124781824);
	Check(text.find(" verify-diff=0/600 ") != std::string::npos, "checked, no difference");
	Check(text.find(" combo=1.0% | diff: none | drawn=5590 given-up=9 of=5600 | tables=2 ") != std::string::npos, "no difference has a word of its own");
	uint64_t sum = 0;
	for (uint32_t i = 0; i < DiffCount; i++) {
		all[Diffs + i] = 1000u + i; // (Not in the window: they are older than it.)
		sum += 1000u + i;
	}
	text = Line(window, all, 1.0 / 3000.0, 80, 10, 2, 124781824);
	Check(text.find(" | diff: pipe=1000 target=1001 state=1002 bias=1003 stencil=1004 mask=1005 push=1006 desc=1007 buf=1008 "
	                "image=1009 write=1010 after=1011 | drawn=5590 given-up=9 of=5600 | tables=2 MiB=119.0 mt=-\n") != std::string::npos, "each difference by its name");
	Check(Number(text, "verify-diff=") == sum, "verify-diff is the sum of the names");
	// With what the first one of a kind was, without blanks.
	DiffWhat first {};
	first[DiffDesc]  = "descriptor-bytes-set0";
	first[DiffAfter] = "marks of the dynamic state";
	text = Line(window, all, 1.0 / 3000.0, 80, 10, 2, 124781824, {}, first);
	Check(text.find(" push=1006 desc=1007(descriptor-bytes-set0) buf=1008 image=1009 write=1010 after=1011(marks-of-the-dynamic-state) | drawn=") != std::string::npos,
	      "what the first difference of a kind was");
	Check(Number(text, "verify-diff=") == sum, "verify-diff is the sum, with names behind it");
	// Multi-thread rendering: the workers' hits and draws in this window. Quiet windows after that say so, too.
	Check(Line({}, {}, 0.0, 0, 0, 1, 1048576, {5, 12, 34}).ends_with(" | tables=1 MiB=1.0 mt=worker-hits:5/12\n"),
	      "worker draws");
	Check(Line({}, {}, 0.0, 0, 0, 1, 1048576, {0, 0, 34}).ends_with(" mt=worker-hits:0/0\n"),
	      "no worker draw in this window");
	// The longest line there can be is whole.
	window.fill(UINT64_MAX / 64);
	all.fill(UINT64_MAX / 64);
	text = Line(window, all, 1.0, 1, 1, UINT32_MAX, UINT64_MAX);
	Check(text.ends_with("\n") && text.find("d-clear=") != std::string::npos && text.find("after=") != std::string::npos &&
	          text.find("smp=100.0%") != std::string::npos, "a line of long numbers is cut off");
}

// What one thread counted, and what all lines said.
struct Said {
	uint64_t hits = 0, asked = 0, no_entry = 0, kept = 0, full = 0, patched = 0, clamped = 0;
	uint64_t differ = 0, checked = 0, stencil = 0, lines = 0;
	uint64_t of = 0, drawn = 0, given_up = 0; // since the start
	int64_t  most_open = 0;                   // hits that a line had without their end, at most
	void Take(const std::string& line) {
		hits += Number(line, "hits=");
		asked += Number(line, "/");
		no_entry += Number(line, "no-entry=");
		kept += Number(line, "kept=");
		full += Number(line, "full=");
		patched += Number(line, "patch-img=");
		clamped += Number(line, "clamped0=");
		differ  = Number(line, "verify-diff="); // since the start
		checked = Number(line, "verify-diff=" + std::to_string(differ) + "/");
		stencil = Number(line, "stencil=");
		of = Number(line, " of="), drawn = Number(line, " drawn="), given_up = Number(line, " given-up=");
		most_open = std::max(most_open, static_cast<int64_t>(of - drawn - given_up));
		lines++;
	}
};

constexpr uint64_t Draws = 200'000;
void OneDraw(Thread& counts, uint64_t i) { // (As DrawTemplateLookup, ExecuteDrawTemplateHit and FinishDrawTemplate do.)
	if (i % 4u == 0) {
		counts.AddAt(Reasons, NoEntry);
		counts.NoteNoEntryParts({i, 1, 2, 3, 4, 5}, static_cast<uint32_t>(i / 1000u) + 1u);
	} else {
		counts.AddAt(Reasons, Hit);
		counts.Add(BufKept, 3);
		counts.Add(BufFull);
		counts.AddAt(BufReasons, 7);
		counts.Add(PatchedImages, 2);
		counts.Add(Checked);
		if (i % 5u == 0) {
			counts.AddAt(Diffs, DiffStencil);
		}
		counts.Add(i % 7u == 0 ? GivenUp : Drawn);
	}
}
void Exact(const Said& said, uint64_t threads) {
	uint64_t misses = 0, hits = 0, stencil = 0;
	for (uint64_t i = 0; i < Draws; i++) {
		misses += i % 4u == 0 ? 1u : 0u;
		hits += i % 4u != 0 ? 1u : 0u;
		stencil += i % 4u != 0 && i % 5u == 0 ? 1u : 0u;
	}
	Check(said.asked == threads * Draws, "draws that asked");
	Check(said.hits == threads * hits && said.no_entry == threads * misses, "hits and misses");
	Check(said.kept == threads * hits * 3u && said.full == threads * hits && said.clamped == threads * hits &&
	          said.patched == threads * hits * 2u, "buffers");
	Check(said.checked == threads * hits && said.differ == threads * stencil && said.stencil == threads * stencil,
	      "the check mode's counts");
	// Every hit has its end, exactly. While the threads count, a line may be short of one for each of them, never of more.
	Check(said.of == threads * hits && said.drawn + said.given_up == said.of && said.given_up != 0, "each hit is drawn or given up");
	Check(said.most_open <= static_cast<int64_t>(threads), "more hits without an end than there are threads");
}

// Four tables count at once, a fifth thread takes lines all the time, and two tables end while the others go on.
void TestThreads() {
	constexpr uint32_t Threads = 4;
	Book               book;
	Said               said;
	std::atomic<bool>  stop {false};
	std::latch         start {Threads + 1};
	std::atomic<int>   taken {0};
	std::thread        printer([&] {
        start.arrive_and_wait();
        while (!stop.load()) {
            said.Take(book.TakeLine({}));
            taken++;
        }
    });
	std::vector<std::thread> threads;
	for (uint32_t t = 0; t < Threads; t++) {
		threads.emplace_back([&, t] {
			auto* const counts = book.Open(1u << 20u, {});
			start.arrive_and_wait();
			counts->Add(Entries, 10);
			for (uint64_t i = 0; i < Draws; i++) {
				OneDraw(*counts, i);
				while (i == Draws / 2 && taken.load() < 3) { // (On a busy computer the lines could all come before or behind.)
					std::this_thread::yield();
				}
			}
			counts->Add(Entries, ~uint64_t {0}); // one less
			if (t < 2) {
				book.Close(counts);
			}
		});
	}
	for (auto& thread: threads) {
		thread.join();
	}
	stop = true;
	printer.join();
	const auto last = book.TakeLine({});
	said.Take(last);
	Exact(said, Threads);
	Check(said.lines > 2, "no line while the threads counted");
	Check(Number(last, "entries=") == 2 * 9, "entries of the tables that are there");
	Check(Number(last, "tables=") == 2, "tables that are there");
	const double mib = std::strtod(last.c_str() + last.find("MiB=") + 4, nullptr);
	Check(std::abs(mib - 2.0 * (1.0 + sizeof(Thread) / 1048576.0)) < 0.051, "memory of the tables that are there");
}

// The way the engine prints: every drawing thread looks at the clock once in 4,096 draws, whoever is first prints.
void TestPrinting() {
	const auto path = std::filesystem::temp_directory_path() /
	                  ("draw-template-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	Check(std::freopen(path.string().c_str(), "w", stdout) != nullptr, "no temporary file");
	Book                     book(200'000); // a line every 0.2 ms
	std::vector<std::thread> threads;
	std::latch               start {3};
	for (uint32_t t = 0; t < 3; t++) {
		threads.emplace_back([&] {
			auto* const counts = book.Open(0, {});
			start.arrive_and_wait();
			uint32_t looks = 0;
			for (uint64_t i = 0; i < Draws; i++) {
				if (counts->LookAtClock()) {
					looks++;
					book.PrintIfDue({});
				}
				OneDraw(*counts, i);
			}
			Check(looks == Draws / 4096u, "how often a thread looks at the clock");
		});
	}
	for (auto& thread: threads) {
		thread.join();
	}
	Said said;
	{
		std::ifstream in(path);
		for (std::string line; std::getline(in, line);) {
			Check(line.starts_with("draw-template: hits=") && line.find(" | tables=3 MiB=") != std::string::npos,
			      "a printed line is not whole");
			said.Take(line);
		}
	}
	Check(said.lines != 0, "nothing was printed");
	said.Take(book.TakeLine({}));
	Exact(said, 3);
	std::error_code error;
	std::filesystem::remove(path, error);
	std::fprintf(stderr, "printed %llu lines\n", static_cast<unsigned long long>(said.lines - 1));
}

// Two workers note their draws, each on its own lane, while the lines are made.
void TestWorkers() {
	Book              book;
	uint64_t          hits = 0, asked = 0;
	std::atomic<bool> stop {false};
	const auto        take = [&] {
		const auto line = book.TakeLine({});
		const auto more = Number(line, "mt=worker-hits:");
		hits += more;
		asked += Number(line, "mt=worker-hits:" + std::to_string(more) + "/");
	};
	std::thread printer([&] {
		while (!stop.load()) {
			take();
		}
	});
	std::vector<std::thread> workers;
	for (uint32_t lane = 0; lane < WorkerLanes; lane++) {
		workers.emplace_back([&book, lane] {
			for (uint64_t i = 0; i < Draws; i++) {
				book.NoteWorkerDraw(lane);
				if (i % 4u != 0) {
					book.NoteWorkerHit(lane);
				}
			}
		});
	}
	for (auto& worker: workers) {
		worker.join();
	}
	stop = true;
	printer.join();
	take();
	Check(asked == WorkerLanes * Draws && hits == WorkerLanes * Draws / 4u * 3u, "worker draws in all lines");
}

void TestRest() {
	// Nothing that a drawing thread writes shares a cache line with another thread's.
	Check(alignof(Thread) >= 64 && sizeof(Thread) % 64 == 0, "a table's counts share a cache line");
	// 128 lines that name a difference, then no more.
	Book book;
	for (uint32_t i = 1; i <= 128; i++) {
		Check(book.TakeDiffLine() == i, "number of a line that names a difference");
	}
	Check(book.TakeDiffLine() == 0 && book.TakeDiffLine() == 0, "more than 128 lines");
	// New parts of the key: seen in the last 4 frames, or not.
	auto* const counts = book.Open(0, {});
	// The first name of a kind stays, in every line, and each kind has its own.
	const auto differ = [&](Diff diff, const char* what) {
		book.NameDiff(diff, what);
		counts->AddAt(Diffs, diff);
	};
	differ(DiffBuf, "pre-sync-kept-cpu-dirty");
	differ(DiffBuf, "resolved-buf-range");
	differ(DiffDesc, "descriptor hash");
	Check(book.TakeLine({}).find(" | diff: desc=1(descriptor-hash) buf=2(pre-sync-kept-cpu-dirty) | ") != std::string::npos, "the first name of each kind");
	Check(book.TakeLine({}).find(" | diff: desc=1(descriptor-hash) buf=2(pre-sync-kept-cpu-dirty) | ") != std::string::npos, "the names in the next line");
	counts->NoteNoEntryParts({1, 2, 3, 4, 5, 6}, 10);
	counts->NoteNoEntryParts({9, 2, 3, 4, 5, 6}, 11);
	counts->NoteNoEntryParts({9, 2, 3, 4, 5, 6}, 15);
	counts->NoteNoEntryParts({9, 2, 3, 4, 5, 6}, 20);
	Check(counts->counts[NewParts].Get() == 3 && counts->counts[NewParts + 1].Get() == 2 &&
	          counts->counts[NewCombo].Get() == 1, "new parts of a key");
	// Times: 3,000 ticks for each hit, and the clock ran 1,000 ticks for each microsecond or so.
	Book        timed;
	auto* const one = timed.Open(0, {.tick = 5, .frame = 2, .tsc = 1000});
	one->AddAt(Reasons, Hit);
	one->Add(HitTimed);
	one->Add(HitTsc, 1'000'000);
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	const auto line = timed.TakeLine({.tick = 25, .frame = 6, .tsc = 1001000}); // the whole window was one hit
	Check(line.find("submits/f=5.0") != std::string::npos, "submissions for each frame");
	const double us = std::strtod(line.c_str() + line.find("us/hit=") + 7, nullptr);
	Check(us >= 20'000.0 && us < 20'000'000.0, "microseconds for each hit");
}

} // namespace

int main() {
	TestLine();
	TestThreads();
	TestWorkers();
	TestRest();
	TestPrinting();
	std::fprintf(stderr, "draw template counts: ok\n");
	return 0;
}
