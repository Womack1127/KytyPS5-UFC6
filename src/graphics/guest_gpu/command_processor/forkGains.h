// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_FORK_GAINS_H
#define GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_FORK_GAINS_H

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>

// With KYTY_GT_WHERE and Multi-thread rendering: what would each change to the draw workers bring at most? Nothing changes: this only
// counts what DrawForker does anyway, and what it would do with other limits. The log's lines "gt-fork: " and "gt-fork2: ", in
// the block of gtWhere.cpp. All numbers are whole numbers for the time that s= gives, not for each frame, so that rare things stay
// visible. ufc6/lab/tools/forkwhat.py makes the ceilings out of them.
//   A "run": draws with nothing between them that stops a worker (forkRuns.h). Its "rest": the draws behind the first one that the forker
//   looked at. A "hand-over": one time that the graphics thread (Thread_Gpu) gave draws to the workers. Each a/b is explained below.
// gt-fork: how runs could be shared out
//   workers=  those that are there at the end of the 30 seconds. off=1  one did not come back, in these 30 seconds or before: nothing is handed over any more, and what
//             these lines say about it is of the time before.
//   draws=    all draws, with those of the workers. given= of them, those that hand-overs gave to workers (thrown away ones, too).
//   now= third= quarter= fifth=   WHAT IF: draws that the workers would be given if every rest of a run were shared out and no hand-over
//             were thrown away. now: today's shares. third: 2 workers, and Thread_Gpu keeps as much as each of them gets
//             (KYTY_FORK_OWN_SHARE=equal). quarter: 3 workers. fifth: 4 workers. a: at most 256 draws at a time (as today), b: at most 512. No part has fewer
//             than 8 draws. These are the draws that such a rule hands over, before any loss: no promise, and no limit for other rules.
//   short=a/b draws in runs that are too short today: a: 2 to 16 draws (too few for two parts of 8), b: from 17 on. (Runs of one draw: fork-runs.)
//   label= .. rest=   a: how often such a packet ended a run. b: WHAT IF it did not: draws of short runs that would then be in a run that is long
//             enough. label: events with an address behind them and RELEASE_MEM. flush: cache flushes, ACQUIRE_MEM. compute: compute steps.
//             other-draws: indirect draws and the like (b has these draws, too). wait: waits and counters. write: copies and writes by packets.
//             buffer: another command buffer begins or ends. state: resets, predicates, markers. rest: flips and the end of a submission:
//             nothing goes on behind them (b is not there). (A long run that would grow, too, is not in b.)
//   sync=     b for labels, flushes, waits and writes at once. sync-compute= with compute steps. all= with everything but "rest".
// gt-fork2: what became of the hand-overs
//   handed=a/b    hand-overs, and their draws. kept=a/b  those that stood, and the draws that workers did. b of handed= is b of kept=, dropped= and stopped=.
//   dropped=a/b   hand-overs that were thrown away, and their draws. Thread_Gpu does all of these itself: no second hand-over follows in that
//                 stretch today. drop-NAME=a/b: the same by the first reason. (Only the first: the same draw may change
//                 something else right behind it, which would have thrown the hand-over away as well. So a reason's number is a ceiling for its repair, not the gain.)
//                 not-started: a worker had not begun when Thread_Gpu needed the result. waits: it stood in a wait (or never came back). early: it stopped in
//                 front of its own part. unguarded: something had changed and nobody had said so, or the run was left. All others: Thread_Gpu
//                 itself was about to change something that workers read:
//                 look-up: looking for a picture, and the small memory had it. search: it did not, a real search. view: a picture's view. create: pictures and
//                 buffers made or freed. upload, clear: of pictures and buffers. write: a write of the card marked. prune: dropping finished read-backs.
//                 pass: a render pass, or a picture's layout. program: programs and pipelines. submit: sending the commands, waiting for the card, read-backs.
//                 And one that is not Thread_Gpu's: command: another thread wants something done.
//   stopped=a/b   hand-overs that stood but were cut short, and the draws that the workers left. stop-NAME=a/b: by the reason of the worker, with the
//                 same names. For a worker "search" is a picture that the small memory did not have. More: texel: a buffer with a picture on the same
//                 memory. texel-start: a picture only begins there: Thread_Gpu would find nothing to do and go on, so the worker could, too. table: a table of registers or vertices that a worker cannot read. kind: a kind of draw that workers do not do. held: it was told to stop.
//   runs-short=a/b runs-middle=a/b runs-long=a/b   hand-overs, and how many of them were thrown away, in runs of 25 to 63 draws, 64 to 127, and more. By the whole
//                 run, from its first draw to its end, however many hand-overs it had; they are booked when it ends.
//   late-short=a/b ...   the same runs, not-started only: hand-overs, and their draws.
//   again=a/b     WHAT IF Thread_Gpu had handed over again: draws that the workers would have been given, with today's shares. a: right when the hand-over
//                 was thrown away. b: at the point where the workers' part began.
//   again-times=a/b   and so many second hand-overs that would be, each with a join (join-ms) of its own.
//                 Both only where a worker was free for it: it had finished, or its job was taken back. Not said: the forker looks again only behind a
//                 draw that changed nothing the workers read, and the second hand-over can be thrown away like the first.
//   again-held=a/b    thrown away while a worker still waited or was lost: no second hand-over is possible there. Hand-overs, and the draws it would have given.
//   redone=a/b    draws that a worker had finished and that came to nothing: done twice. a: all, b: of hand-overs that were thrown away. The rest stood behind a draw
//                 that the first worker left.
//   no-first= no-second= no-both=   which worker had not started, of not-started. ready= b of no-second: draws the first one had finished by then.
//   never-began=a/b   parts of the first and of the second worker that were taken back before it began, whatever the reason. They are in none of the times below.
//   began=a/b first=a/b   microseconds from the wake-up to the first worker's start, and to its first draw: a: half of them were quicker, b: 90 of 100 were.
//   began-second= first-second=   the second worker's.
//   cost-ns=a/b   for one draw, in hand-overs that ended well: a: on a worker, b: on Thread_Gpu, in the same runs. With all that the draw brings with it.
//   join-ms=a/b   Thread_Gpu's wait for the workers where their part begins: a: for hand-overs that stood, b: for thrown away ones. guard-ms= its wait for them to stop,
//                 inside a draw that changes something they read. last=a/b  hand-overs with a wait whose last worker was the first one (a) or the second (b).
//   work-ms= replay-ms=a/b ahead-ms=   both workers together: their own draws; reading the packets in front of them (a: the first worker, b: the second); done, and
//                 Thread_Gpu not there yet.
//                 The rest of s= times workers= they had nothing to do.
//   replayed=a/b  packets that the first and the second worker read in front of their first draw, only for the registers. copyKiB= registers copied to workers and back.
//   both-prepared= draws that the main helper prepared, too, though a worker did them.
//
// Thread_Gpu writes all counters but `both-prepared` alone: a load, an add and a store, no lock on the memory; the thread that prints only reads.
// They are added at the end of a run, at a hand-over and at its end: nothing for each draw. The workers read the clock three times in a hand-over.
namespace Libs::Graphics {

class ForkGains {
public:
	// What ends a run.
	enum Ender : uint32_t { Label, Flush, Compute, OtherDraws, Wait, Write, NextBuffer, State, Rest, Enders };
	static constexpr std::array<const char*, Enders> EnderNames {"label", "flush", "compute", "other-draws", "wait", "write", "buffer", "state", "rest"};

	// How runs are cut. (Set by the forker before it counts.)
	struct Split {
		uint32_t min_draws = 24, percent = 25, workers = 2;
		bool     concurrent = true;
	};
	static constexpr uint32_t MinPart = 8;
	// Today's shares: how many of the `draws` that follow the one just done the workers are given (DrawForker::MaybeFork splits a run this way when nothing
	// else speaks against it).
	[[nodiscard]] static constexpr uint32_t Today(uint32_t draws, const Split& split) noexcept {
		if (draws < split.min_draws) {
			return 0;
		}
		if (!split.concurrent) {
			return draws;
		}
		const auto worker_draws = std::max<uint32_t>(draws * split.percent / 100u, MinPart);
		if (draws < worker_draws + MinPart) {
			return 0;
		}
		return worker_draws * (split.workers > 1 && draws >= worker_draws * 2u + MinPart ? 2u : 1u);
	}
	// The draws of a stretch that the workers get when Thread_Gpu keeps as much as each of `workers` gets (KYTY_FORK_OWN_SHARE=equal). No part is
	// smaller than MinPart, so a short stretch has fewer workers; what does not divide goes to them.
	[[nodiscard]] static constexpr uint32_t Even(uint32_t draws, uint32_t min_draws, uint32_t workers) noexcept {
		if (draws < min_draws) {
			return 0;
		}
		const auto parts = draws / std::clamp(min_draws / 3u, 1u, MinPart); // Thread_Gpu's and the workers'.
		const auto used  = std::min(workers, parts - std::min(parts, 1u));
		return used != 0 ? draws - draws / (used + 1u) : 0u;
	}
	// The same for a whole rest that is handed over in stretches of at most `cut` draws. Behind each stretch Thread_Gpu does one draw before it
	// looks again. `part(draws)`: what the workers get of one stretch, 0: too short.
	template <class Part>
	[[nodiscard]] static constexpr uint64_t OfRest(uint64_t rest, uint32_t cut, Part&& part) {
		uint64_t given = 0;
		for (;;) {
			const auto piece = static_cast<uint32_t>(std::min<uint64_t>(rest, cut));
			const auto of    = part(piece);
			given += of;
			if (of == 0 || rest <= uint64_t {piece} + 1u) {
				return given;
			}
			rest -= uint64_t {piece} + 1u;
		}
	}

	// Why a hand-over was thrown away or cut short.
	enum Reason : uint8_t {
		NotStarted, Waits, Early, Unguarded, LookUp, Search, View, Create, Upload, Clear, CardWrite, Prune, Pass, Program, Submit, Command, Texel, TexelStart, Table, DrawKind, Held, Other, Reasons
	};
	static constexpr std::array<const char*, Reasons> ReasonNames {"not-started", "waits", "early", "unguarded", "look-up", "search", "view", "create", "upload", "clear",
	                                                               "write", "prune", "pass", "program", "submit", "command", "texel", "texel-start", "table", "kind", "held", "other"};
	// From the words that the engine uses (ForkNote, ForkGuard, ForkBail, DrawForker). ForkRunsTests.cpp looks through the engine's files for words that are
	// not here.
	[[nodiscard]] static Reason ReasonOf(const char* why) noexcept {
		struct Word {
			const char* text;
			Reason      reason;
		};
		static constexpr Word Words[] = {
		    {"worker not started", NotStarted}, {"worker waits", Waits}, {"worker lost", Waits}, {"unguarded change", Unguarded}, {"left the run", Unguarded},
		    {"image lookup", LookUp}, {"target lookup", LookUp}, {"depth lookup", LookUp}, {"storage lookup", LookUp},
		    {"texture view", View}, {"target view", View}, {"depth view", View},
		    {"image create", Create}, {"image gc", Create}, {"image unmap", Create}, {"buffer create", Create}, {"buffer delete", Create},
		    {"image upload", Upload}, {"image refresh", Upload}, {"image update", Upload}, {"buffer upload", Upload}, {"address sync", Upload}, {"stream full", Upload},
		    {"image clear", Clear}, {"image clear state", Clear}, {"meta clear", Clear}, {"meta touch", Clear}, {"stencil", Clear},
		    {"gpu write", CardWrite}, {"image gpu write", CardWrite}, {"written buffer", CardWrite}, {"written range", CardWrite}, {"shader write", CardWrite},
		    {"label write", CardWrite}, {"in-flight prune", Prune},
		    {"new pass", Pass}, {"pass end", Pass}, {"image layout", Pass},
		    {"new program", Program}, {"pipeline create", Program}, {"pipeline install", Program}, {"program lookup", Program}, {"program not ready", Program}, {"stage inputs", Program},
		    {"submit", Submit}, {"tick wait", Submit}, {"deferred operation", Submit}, {"readback", Submit},
		    {"gpu command", Command},
		    {"texel buffer", Texel}, {"texel start", TexelStart},
		    {"register table", Table}, {"register table before its part", Table}, {"card-written table", Table}, {"card-written table before its part", Table},
		    {"card-written vertex table", Table},
		    {"special draw", DrawKind}, {"mesh draw", DrawKind}, {"8-bit indices", DrawKind}, {"restart scan", DrawKind}, {"packet", DrawKind}, {"packet before its part", DrawKind},
		    {"stopped", Held}, {"stopped at a lock", Held}, {"left behind", Held}, {"given up", Held}};
		if (why != nullptr) {
			for (const auto& word: Words) {
				if (std::strcmp(word.text, why) == 0) {
					return word.reason;
				}
			}
		}
		return Other;
	}

	// ---- Thread_Gpu.
	void Start(const Split& split) noexcept {
		if (!On()) { // (Once: the thread that prints reads m_split from then on.)
			m_split = split;
			m_on.store(true, std::memory_order_release);
		}
	}
	[[nodiscard]] bool On() const noexcept { return m_on.load(std::memory_order_acquire); }

	// A run of `draws` is over. `first`: its draws in front of the first look, that one included, 0: nobody looked.
	void RunEnds(uint32_t draws, uint32_t first, Ender ender) noexcept {
		const bool shorter = draws <= m_split.min_draws;
		if (shorter && draws > 1u) {
			Add(draws <= 2u * MinPart ? Short : Shorter, draws);
		}
		if (first != 0 && draws - first >= m_split.min_draws) {
			const auto rest = draws - first;
			if (rest < Rests) {
				Bump(m_rests[rest], 1u);
			} else {
				Bump(m_rests[0], 1u); // (0: a place that no other rest needs.)
				Add(LongRests, rest);
			}
		}
		if (m_run.hands != 0) {
			const auto length = Length(draws);
			Add(At(LengthHands, length), m_run.hands);
			Add(At(LengthDrops, length), m_run.drops);
			Add(At(LateCount, length), m_run.late);
			Add(At(LateDraws, length), m_run.late_draws);
			m_run = {};
		}
		Add(At(Ended, ender), 1u);
		m_sum += (uint64_t {draws} << 32u) | (shorter ? draws : 0u);
		m_joined = AllChains;
		Between(ender);
	}
	// Such a packet comes, and no run is open. Only asked while Joining(): what would the runs around it be together?
	void Between(Ender ender) noexcept {
		// A "chain": the runs that would be one if this chain's enders ended nothing. m_sum: the draws so far (upper half), and those of short runs (lower
		// half). m_from: the same where the chain began.
		const auto ended = m_joined & ~Passes[ender];
		if (ended == 0) {
			return;
		}
		for (auto over = ended; over != 0; over &= over - 1u) {
			const auto chain = static_cast<uint32_t>(std::countr_zero(over));
			const auto draws = m_sum - m_from[chain];
			if ((draws >> 32u) > m_split.min_draws && static_cast<uint32_t>(draws) != 0) {
				Add(At(Gain, chain), static_cast<uint32_t>(draws));
			}
			m_from[chain] = m_sum;
		}
		m_joined &= ~ended;
		if (m_joined == 0) { // (So the halves of m_sum never run over: "rest" comes with every submission.)
			m_sum = 0;
			m_from.fill(0);
		}
	}
	[[nodiscard]] bool Joining() const noexcept { return m_joined != 0; }
	// A draw of another kind: with "other-draws" gone it would be a draw of the run. (Behind RunEnds or Between, which it ended the run with.)
	void OtherDraw() noexcept {
		m_joined |= Passes[OtherDraws];
		for (auto chains = Passes[OtherDraws]; chains != 0; chains &= chains - 1u) {
			m_from[static_cast<uint32_t>(std::countr_zero(chains))] -= One;
		}
	}

	void Handed(uint32_t workers, uint32_t draws, uint64_t copied) noexcept {
		m_run.hands++;
		Add(Hands, 1u);
		Add(HandedDraws, draws);
		Add(Copied, copied * workers);
	}
	// It stands. `done` of its `draws`; `why`: the reason of the worker that stopped.
	void Kept(uint32_t draws, uint32_t done, const char* why, uint64_t copied) noexcept {
		Add(Keeps, 1u);
		Add(KeptDraws, done);
		Add(Copied, copied);
		if (done < draws) {
			const auto reason = ReasonOf(why);
			// (A worker looks into the small memory first and says "image lookup" only when it is not there.)
			const auto place  = reason == LookUp && std::strcmp(why, "image lookup") == 0 ? Search : reason;
			Add(At(StopCount, place), 1u);
			Add(At(StopDraws, place), draws - done);
		}
	}
	// It is thrown away. `at_once`, `at_part`: the draws that were left when that was known, and where the workers' part began (see again=).
	// `held`: a worker still waits for something or is lost, so the next hand-over cannot be made now.
	void Dropped(uint32_t draws, Reason reason, uint32_t at_once, uint32_t at_part, bool held) noexcept {
		m_run.drops++;
		if (reason == NotStarted) {
			m_run.late++;
			m_run.late_draws += draws;
		}
		Add(At(DropCount, reason), 1u);
		Add(At(DropDraws, reason), draws);
		if (held) {
			Add(HeldCount, 1u);
			Add(HeldDraws, Today(at_part, m_split));
			return;
		}
		Add(AgainTimesAtOnce, Today(at_once, m_split) != 0 ? 1u : 0u);
		Add(AgainTimesAtPart, Today(at_part, m_split) != 0 ? 1u : 0u);
		Add(AgainAtOnce, Today(at_once, m_split));
		Add(AgainAtPart, Today(at_part, m_split));
	}
	// Of the two workers, who had not started? `ready`: draws the first one had finished.
	void Missing(bool first, bool second, uint32_t ready) noexcept {
		Add(first ? (second ? NoBoth : NoFirst) : NoSecond, 1u);
		Add(Ready, first ? 0u : ready);
	}
	// `dropped`: with the whole hand-over. (Else it stood, and only what the second worker did behind a gap was worth nothing.)
	void Redone(uint32_t draws, bool dropped) noexcept {
		Add(RedoneDraws, draws);
		Add(RedoneDropped, dropped ? draws : 0u);
	}
	// Its part was taken back before it began, for whatever reason.
	void NeverBegan(uint32_t worker) noexcept { Add(At(Never, worker), 1u); }
	// A worker did not come back: DrawForker hands nothing over any more in this run of the game.
	void Lost() noexcept {
		Bump(m_lost, 1u);
	}

	// What one worker did in one hand-over, in nanoseconds of the steady clock. Written by the worker, read when it has finished.
	struct Times {
		uint64_t woken = 0; // By Thread_Gpu, before the hand-over.
		uint64_t began = 0, first = 0, ended = 0; // first: its first own draw, 0: it had none.
		uint64_t packets = 0;                     // In front of that.
	};
	// `worker`: 0 or 1. `joined`: when Thread_Gpu came for the result, 0: not known.
	void Worked(uint32_t worker, const Times& t, uint64_t joined) noexcept {
		const auto own = t.first != 0 ? t.first : t.ended;
		Bump(m_began[worker][Bucket(Less(t.began, t.woken))], 1u);
		if (t.first != 0) {
			Bump(m_first[worker][Bucket(Less(t.first, t.woken))], 1u);
		}
		Add(At(ReplayNs, worker), Less(own, t.began));
		Add(WorkNs, Less(t.ended, own));
		Add(AheadNs, Less(joined, t.ended));
		Add(At(Replayed, worker), t.packets);
	}
	// Thread_Gpu waited so long for the workers where their part begins; and in a draw of its own, before it changed something they read.
	void Waited(uint64_t ns, bool stands) noexcept { Add(stands ? JoinKept : JoinDropped, ns); }
	void WaitedAtGuard(uint64_t ns) noexcept { Add(GuardWait, ns); }
	// It had to wait, and this worker was the last.
	void Last(uint32_t worker) noexcept { Add(At(LastWorker, worker), 1u); }
	// A hand-over in which all went well: the workers' time for `worker_draws`, Thread_Gpu's for `own_draws` of the same run.
	void Compare(uint64_t worker_ns, uint32_t worker_draws, uint64_t own_ns, uint32_t own_draws) noexcept {
		Add(WorkerCost, worker_ns);
		Add(WorkerCostDraws, worker_draws);
		Add(OwnCost, own_ns);
		Add(OwnCostDraws, own_draws);
	}
	// ---- The threads that prepare draws ahead. (A real atomic addition: there can be two.)
	void PreparedTwice() noexcept { m_twice.fetch_add(1u, std::memory_order_relaxed); }

	// Of a run: up to 63 draws, 64 to 127, and more.
	[[nodiscard]] static constexpr uint32_t Length(uint32_t draws) noexcept { return draws < 64u ? 0u : draws < 128u ? 1u : 2u; }
	[[nodiscard]] static uint64_t Less(uint64_t a, uint64_t b) noexcept { return a > b ? a - b : 0u; }

	// ---- The thread that prints: what was counted, as plain numbers.
	static constexpr uint32_t Rests = 2049, Buckets = 252;
	enum Chain : uint32_t { Sync = State + 1u, SyncCompute, All, Chains }; // (In front of these: one for each ender but Rest.)
	enum Counter : uint32_t {
		Short, Shorter, LongRests, Hands, HandedDraws, Keeps, KeptDraws, AgainAtOnce, AgainAtPart, RedoneDraws, RedoneDropped, HeldCount, HeldDraws, NoFirst, NoSecond, NoBoth, Ready, WorkNs, AheadNs,
		AgainTimesAtOnce, AgainTimesAtPart, JoinKept, JoinDropped, GuardWait,
		ReplayNs,                      // One for each worker, as the next three.
		Replayed    = ReplayNs + 2,
		LastWorker  = Replayed + 2,
		Never       = LastWorker + 2,
		LengthHands = Never + 2,       // One for each Length, as the next three.
		LengthDrops = LengthHands + 3,
		LateCount   = LengthDrops + 3,
		LateDraws   = LateCount + 3,
		WorkerCost  = LateDraws + 3, WorkerCostDraws, OwnCost, OwnCostDraws, Copied,
		Ended, // One for each Ender.
		Gain      = Ended + uint32_t {Enders}, // One for each Chain.
		DropCount = Gain + uint32_t {Chains},  // One for each Reason, as those below.
		DropDraws = DropCount + uint32_t {Reasons},
		StopCount = DropDraws + uint32_t {Reasons},
		StopDraws = StopCount + uint32_t {Reasons},
		Counters  = StopDraws + uint32_t {Reasons}
	};
	[[nodiscard]] static constexpr uint32_t At(Counter first, uint32_t which) noexcept { return static_cast<uint32_t>(first) + which; }
	struct Counts {
		std::array<uint64_t, Counters> n {};
		std::array<uint64_t, Rests>    rests {}; // How many rests had so many draws. (Rests or more: in place 0, their draws in LongRests.)
		std::array<std::array<uint64_t, Buckets>, 2> began {}, first {}; // For each worker.
		uint64_t                       twice = 0;
		uint64_t                       lost  = 0; // Since the start.
	};
	[[nodiscard]] Counts Read() const noexcept {
		Counts     c;
		const auto copy = [](const auto& from, auto& to) {
			for (size_t i = 0; i < to.size(); i++) {
				to[i] = from[i].load(std::memory_order_relaxed);
			}
		};
		copy(m_n, c.n);
		copy(m_rests, c.rests);
		for (size_t worker = 0; worker < 2; worker++) {
			copy(m_began[worker], c.began[worker]);
			copy(m_first[worker], c.first[worker]);
		}
		c.twice = m_twice.load(std::memory_order_relaxed);
		c.lost  = m_lost.load(std::memory_order_relaxed);
		return c;
	}
	// WHAT IF every rest were handed over in stretches of at most `cut` draws, and the workers got part(draws) of each?
	template <class Part>
	[[nodiscard]] static uint64_t WhatIf(const Counts& c, uint32_t cut, Part&& part) {
		uint64_t given = 0;
		for (uint32_t rest = 1; rest < Rests; rest++) {
			given += c.rests[rest] != 0 ? c.rests[rest] * OfRest(rest, cut, part) : 0u;
		}
		// (Longer ones as if all had their mean length.)
		return given + (c.rests[0] != 0 ? c.rests[0] * OfRest(c.n[LongRests] / c.rests[0], cut, part) : 0u);
	}
	struct Interval {
		double   seconds = 0;
		uint64_t frames = 0, draws = 0;
	};
	[[nodiscard]] static std::string Line(const Counts& c, const Split& split, const Interval& interval) {
		char head[64];
		std::snprintf(head, sizeof(head), "gt-fork: s=%.1f frames=", interval.seconds);
		std::string line = head + std::to_string(interval.frames) + " draws=" + std::to_string(interval.draws) + " workers=" + std::to_string(split.workers - std::min<uint64_t>(split.workers, c.lost)) + " off=" + (c.lost != 0 ? "1" : "0") +
		                   " given=" + std::to_string(c.n[HandedDraws]) + " |";
		const auto what_if = [&](const char* name, auto&& part) { line += name + Two(WhatIf(c, 256, part), WhatIf(c, 512, part)); };
		what_if(" now=", [&](uint32_t draws) { return Today(draws, split); });
		what_if(" third=", [&](uint32_t draws) { return Even(draws, split.min_draws, 2); });
		what_if(" quarter=", [&](uint32_t draws) { return Even(draws, split.min_draws, 3); });
		what_if(" fifth=", [&](uint32_t draws) { return Even(draws, split.min_draws, 4); });
		line += " | short=" + Two(c.n[Short], c.n[Shorter]);
		for (uint32_t i = 0; i < Rest; i++) {
			line += Name(" ", EnderNames[i]) + Two(c.n[Ended + i], c.n[Gain + i]);
		}
		return line + " rest=" + std::to_string(c.n[At(Ended, Rest)]) + " | sync=" + std::to_string(c.n[At(Gain, Sync)]) + " sync-compute=" + std::to_string(c.n[At(Gain, SyncCompute)]) +
		       " all=" + std::to_string(c.n[At(Gain, All)]) + "\n";
	}
	[[nodiscard]] static std::string SecondLine(const Counts& c, const Split&) {
		const auto sum = [&c](uint32_t from) {
			uint64_t n = 0;
			for (uint32_t i = 0; i < Reasons; i++) {
				n += c.n[from + i];
			}
			return n;
		};
		std::string line = "gt-fork2: handed=" + Two(c.n[Hands], c.n[HandedDraws]) + " kept=" + Two(c.n[Keeps], c.n[KeptDraws]);
		// (Only the reasons that there were.)
		const auto reasons = [&](const char* all, const char* each, uint32_t count, uint32_t draws) {
			line += all + Two(sum(count), sum(draws));
			for (uint32_t i = 0; i < Reasons; i++) {
				if (c.n[count + i] != 0) {
					line += Name(each, ReasonNames[i]) + Two(c.n[count + i], c.n[draws + i]);
				}
			}
		};
		reasons(" | dropped=", " drop-", DropCount, DropDraws);
		static constexpr std::array<const char*, 3> Lengths {"short", "middle", "long"};
		line += " |";
		for (uint32_t i = 0; i < Lengths.size(); i++) {
			line += Name(" runs-", Lengths[i]) + Two(c.n[At(LengthHands, i)], c.n[At(LengthDrops, i)]) + Name(" late-", Lengths[i]) + Two(c.n[At(LateCount, i)], c.n[At(LateDraws, i)]);
		}
		line += " | again=" + Two(c.n[AgainAtOnce], c.n[AgainAtPart]) + " again-times=" + Two(c.n[AgainTimesAtOnce], c.n[AgainTimesAtPart]) + " again-held=" + Two(c.n[HeldCount], c.n[HeldDraws]) +
		        " redone=" + Two(c.n[RedoneDraws], c.n[RedoneDropped]) + " no-first=" + std::to_string(c.n[NoFirst]) +
		        " no-second=" + std::to_string(c.n[NoSecond]) + " no-both=" + std::to_string(c.n[NoBoth]) + " ready=" + std::to_string(c.n[Ready]);
		reasons(" | stopped=", " stop-", StopCount, StopDraws);
		const auto per_draw = [&c](Counter ns, Counter draws) { return c.n[draws] != 0 ? std::to_string(c.n[ns] / c.n[draws]) : "?"; };
		const auto ms       = [&c](uint32_t ns) { return std::to_string((c.n[ns] + 500'000u) / 1'000'000u); };
		return line + " | never-began=" + Two(c.n[Never], c.n[At(Never, 1)]) + " began=" + Quantiles(c.began[0]) + " began-second=" + Quantiles(c.began[1]) + " first=" + Quantiles(c.first[0]) + " first-second=" + Quantiles(c.first[1]) + " cost-ns=" + per_draw(WorkerCost, WorkerCostDraws) + "/" + per_draw(OwnCost, OwnCostDraws) +
		       " | join-ms=" + ms(JoinKept) + "/" + ms(JoinDropped) + " guard-ms=" + ms(GuardWait) + " last=" + Two(c.n[LastWorker], c.n[At(LastWorker, 1)]) + " | work-ms=" + ms(WorkNs) +
		       " replay-ms=" + ms(ReplayNs) + "/" + ms(At(ReplayNs, 1)) + " ahead-ms=" + ms(AheadNs) + " replayed=" + Two(c.n[Replayed], c.n[At(Replayed, 1)]) +
		       " copyKiB=" + std::to_string(c.n[Copied] / 1024u) + " both-prepared=" + std::to_string(c.twice) + "\n";
	}
	class Report {
	public:
		// The two lines for what came since the last call; empty: no draw workers in this run. (Counters are read while they are written: a hand-over that
		// ends just now can have its parts in two reports.)
		[[nodiscard]] std::string Lines(const ForkGains& gains, const Interval& interval) {
			if (!gains.On()) {
				return {};
			}
			auto       since = gains.Read();
			const auto less  = [](auto& now, auto& last) {
                for (size_t i = 0; i < now.size(); i++) {
                    now[i] -= std::exchange(last[i], now[i]);
                }
			};
			less(since.n, m_last.n);
			less(since.rests, m_last.rests);
			for (size_t worker = 0; worker < 2; worker++) {
				less(since.began[worker], m_last.began[worker]);
				less(since.first[worker], m_last.first[worker]);
			}
			since.twice -= std::exchange(m_last.twice, since.twice);
			return Line(since, gains.m_split, interval) + SecondLine(since, gains.m_split);
		}

	private:
		Counts m_last;
	};

	// Four buckets for each doubling.
	[[nodiscard]] static uint32_t Bucket(uint64_t ns) noexcept {
		const auto width = static_cast<uint32_t>(std::bit_width(ns));
		return width < 3u ? static_cast<uint32_t>(ns) : (width - 2u) * 4u + static_cast<uint32_t>((ns >> (width - 3u)) & 3u);
	}
	[[nodiscard]] static double BucketFrom(uint32_t bucket) noexcept {
		return bucket < 4u ? bucket : static_cast<double>(4u + (bucket & 3u)) * static_cast<double>(uint64_t {1} << (bucket / 4u - 1u));
	}

private:
	static constexpr uint64_t One       = (uint64_t {1} << 32u) | 1u;
	static constexpr uint32_t AllChains = (1u << Chains) - 1u;
	// The chains that go on behind such a packet.
	static constexpr std::array<uint32_t, Enders> Passes = [] {
		std::array<uint32_t, Enders> passes {};
		for (uint32_t i = 0; i < Rest; i++) {
			const bool sync = i == Label || i == Flush || i == Wait || i == Write;
			passes[i]       = (1u << i) | (sync ? 1u << Sync : 0u) | (sync || i == Compute ? 1u << SyncCompute : 0u) | (1u << All);
		}
		return passes;
	}();

	static void Bump(std::atomic<uint64_t>& count, uint64_t n) noexcept { count.store(count.load(std::memory_order_relaxed) + n, std::memory_order_relaxed); }
	void        Add(uint32_t counter, uint64_t n) noexcept { Bump(m_n[counter], n); }

	static std::string Name(const char* front, const char* name) { return std::string(front) + name + "="; }
	static std::string Two(uint64_t a, uint64_t b) { return std::to_string(a) + "/" + std::to_string(b); }
	// "half/90 of 100", in microseconds: the middle of the bucket.
	static std::string Quantiles(const std::array<uint64_t, Buckets>& buckets) {
		uint64_t all = 0;
		for (const auto n: buckets) {
			all += n;
		}
		if (all == 0) {
			return "?/?";
		}
		const auto below = [&](uint64_t percent) {
			uint64_t n = 0;
			uint32_t i = 0;
			while (i + 1u < Buckets && (n += buckets[i]) * 100u < all * percent) {
				i++;
			}
			const auto us = (BucketFrom(i) + BucketFrom(i + 1u)) / 2000.0;
			char       text[32];
			std::snprintf(text, sizeof(text), us < 9.95 ? "%.1f" : "%.0f", us);
			return std::string(text);
		};
		return below(50) + "/" + below(90);
	}

	std::atomic<bool>     m_on {false};
	std::atomic<uint64_t> m_lost {0}; // Workers that did not come back.
	Split             m_split;
	// The open chains (see Between). Thread_Gpu only.
	uint32_t                     m_joined = 0;
	// The hand-overs of the run that is open: its length is only known at its end.
	struct {
		uint32_t hands = 0, drops = 0, late = 0, late_draws = 0;
	} m_run;
	uint64_t                     m_sum    = 0;
	std::array<uint64_t, Chains> m_from {};

	alignas(128) std::array<std::atomic<uint64_t>, Counters> m_n {};
	std::array<std::atomic<uint64_t>, Rests>                 m_rests {};
	std::array<std::array<std::atomic<uint64_t>, Buckets>, 2> m_began {}, m_first {};
	alignas(128) std::atomic<uint64_t> m_twice {0}; // (Written by other threads.)
};
inline constinit ForkGains g_fork_gains;

// Which draws of Thread_Gpu's numbering workers did instead, the last eight hand-overs: for a thread that prepared one of them ahead. Thread_Gpu
// notes, others ask. (A range that is just being replaced can give a wrong answer for one draw. It is only counted.)
class SkippedDraws {
public:
	void Note(uint64_t from, uint64_t draws) noexcept {
		auto& range = m_ranges[m_next++ % m_ranges.size()];
		range.from.store(from, std::memory_order_relaxed);
		range.behind.store(from + draws, std::memory_order_relaxed);
		m_on.store(true, std::memory_order_relaxed);
	}
	[[nodiscard]] bool Has(uint64_t draw) const noexcept {
		return m_on.load(std::memory_order_relaxed) && std::ranges::any_of(m_ranges, [draw](const Range& range) {
			       return draw >= range.from.load(std::memory_order_relaxed) && draw < range.behind.load(std::memory_order_relaxed);
		       });
	}

private:
	struct Range {
		std::atomic<uint64_t> from {0}, behind {0};
	};
	std::array<Range, 8> m_ranges {};
	uint32_t             m_next = 0;
	std::atomic<bool>    m_on {false};
};

} // namespace Libs::Graphics

#endif // GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_FORK_GAINS_H
