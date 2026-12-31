// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_DRAW_FORKER_H
#define GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_DRAW_FORKER_H

#include "common/common.h"
#include "graphics/guest_gpu/command_processor/forkRuns.h"
#include "graphics/guest_gpu/command_processor/forkWorkerGate.h"
#include "graphics/host_gpu/renderer/forkJoin.h"
#include "graphics/host_gpu/renderer/pipeline/drawSpeculation.h"

#include <utility>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <thread>

namespace Libs::Graphics {

class CommandProcessor;
class DrawSpeculator;
class RenderContext;

// KYTY_FORK_DRAWS=1 (off by default; see forkJoin.h): hands the rest of a run of draws to a worker
// thread. A run is what follows a draw packet in its command span while the packets are only
// register writes, index and instance state, markers, harmless events and plain indexed draws.
// The worker replays the registers on a shadow command processor and prepares and records each
// draw with the fork lane's executor, reading the caches only; it stops before the first draw
// that needs more (a "bail"). The GPU thread then takes the worker's commands in order, takes
// over its registers and goes on at the packet the worker stopped at, with the lane's executor
// up to the run's end (so that the lane's caches learn what the worker could not do).
// Stage FJ-2 (this code): the GPU thread waits while the worker runs (no concurrency yet).
class DrawForker {
public:
	DrawForker(RenderContext& renderer, int interrupt_event_id);
	~DrawForker();
	KYTY_CLASS_NO_COPY(DrawForker);

	[[nodiscard]] static bool Enabled();
	// GPU thread, after a join: the draws the worker did and the join kept (once).
	[[nodiscard]] uint32_t TakeJoinedDraws() { return std::exchange(m_joined, 0u); }

	// GPU thread, after it ran the indexed draw packet that ends at `offset` of `commands`: forks
	// the run that starts there, if it is long enough, and waits for the worker. Returns the offset
	// to go on at (`offset`: nothing was forked) and sets `lane_end` to the run's end offset when
	// the packets from the returned offset up to it belong to the fork lane's executor.
	[[nodiscard]] uint32_t MaybeFork(CommandProcessor& processor, std::span<const uint32_t> commands,
	                                 uint32_t offset, uint32_t& lane_end, bool from_lane,
	                                 uint32_t& window_end);
	// Whether MaybeFork would look at the run from `offset` (it does not inside a run it decided).
	[[nodiscard]] bool WouldScan(std::span<const uint32_t> commands, uint32_t offset) const noexcept {
		return !(commands.data() == m_scanned_data && offset < m_scanned_end);
	}
	// KYTY_FORK_DRAWS=3: the GPU thread goes on with the first part of a run while the worker does
	// the last part. MaybeFork then returns `offset` and sets `window_end` to the offset where the
	// worker's part starts; the caller calls JoinWindow when it gets there (or leaves the span).
	// Returns the offset to go on at and `lane_end` as MaybeFork does.
	[[nodiscard]] uint32_t JoinWindow(CommandProcessor& processor, std::span<const uint32_t> commands,
	                                  uint32_t offset, uint32_t& lane_end);
	[[nodiscard]] bool WindowOpen() const noexcept { return m_window.open; }
	// Whether commands of other threads wait for the GPU thread. At a join it then gives up a worker
	// that waits (often for one of them) and gets to them between the next two packets.
	void SetCommandsPending(std::function<bool()> pending) { m_commands_pending = std::move(pending); }
	// GPU thread, around the lane's packets it runs itself.
	void BeginLaneTail(CommandProcessor& processor);
	void EndLaneTail(CommandProcessor& processor);

	// The log's "fork-runs:" line (see ForkRuns): counters of the GPU thread's own, on by default, off with
	// KYTY_FORK_RUNS=0. CountDraw stands behind each draw of a run. The other calls stand only where a packet can end
	// a run: in the handler table (EndsRun, pm4Dispatch.cpp), so that packets which never do cost nothing.
	void CountDraw() noexcept {
		if (m_count_runs) {
			m_runs.Draw();
		}
	}
	// In front of a packet that ends a run, or can, and of a draw of a kind that runs are not made of.
	void Meets(const uint32_t* packet, uint32_t remaining) noexcept {
		if (m_runs.Open()) {
			m_runs.Next(packet, remaining);
		}
	}
	void MeetsOtherDraw(const uint32_t* packet, uint32_t remaining) noexcept {
		Meets(packet, remaining);
		if (const auto opcode = (packet[0] >> 8u) & 0xffu; m_count_runs && !ForkRuns::RunDraw(opcode)) {
			m_runs.OtherDraw(opcode);
		}
	}
	void BufferEnds(bool nested) noexcept {
		if (m_runs.Open()) {
			m_runs.BufferEnds(nested);
		}
	}
	[[nodiscard]] bool RunOpen() const noexcept { return m_runs.Done() != 0; }
	void Tick();

private:
	using Kind   = ForkRuns::Kind;
	using Packet = ForkRuns::Packet;
	using Run    = ForkRuns::Run;
	[[nodiscard]] static Packet Classify(const uint32_t* packet, uint32_t remaining) noexcept {
		return ForkRuns::Classify(packet, remaining);
	}
	[[nodiscard]] static Run Scan(std::span<const uint32_t> commands, uint32_t offset) noexcept {
		return ForkRuns::Scan(commands, offset);
	}
	[[nodiscard]] static bool Concurrent();
	[[nodiscard]] std::array<uint64_t, 5> Stamps() const;
	struct Worker;
	// Until no worker of the open fork touches shared state (see ForkWorkerGate). True: all of them
	// finished; false: the fork is dropped.
	[[nodiscard]] bool WaitWorkers(ForkWorkerGate::Wait mode);
	// GPU thread, between two draws: whether every worker can take a job again (one that was left
	// waiting comes back here).
	[[nodiscard]] bool ReclaimWorkers();
	void GiveUp(const Worker& worker); // A lost one: no more forks, and a report.
	void DropFork(); // The workers' draws do not stand: the GPU thread does them itself.
	void Quiesce(const char* why);
	static void QuiesceThunk(const char* why);
	// After the worker is done and its draws stand: takes its commands and registers.
	[[nodiscard]] uint32_t Finish(CommandProcessor& processor, uint32_t run_end, uint32_t& lane_end);
	void Discard(Worker& worker, bool dropped); // GPU thread: drops what a worker did. `dropped`: with its whole fork.
	void NoteStop(const char* reason);
	// KYTY_GT_WHERE, for the "gt-fork2: " line: a hand-over ends; a worker's times (`joined`: see ForkGains::Worked).
	void CountDrop();
	void CountKept(const char* reason);
	void CountTimes(const Worker& worker, uint64_t joined);
	void NoteSkip(const char* reason);
	void Work(Worker& worker);
	void RunJob(Worker& worker);
	// KYTY_FORK_WORKERS=<1..2> (default 1; 2 needs KYTY_FORK_DRAWS=3): how many workers share a run.
	[[nodiscard]] static uint32_t WorkerCount();
	void PrintStats();

	RenderContext& m_renderer;
	const int      m_interrupt_event_id;

	// The run scanned last: draws inside it do not scan again.
	const uint32_t* m_scanned_data = nullptr;
	uint32_t        m_scanned_end  = 0;

	// The job: written by the GPU thread while the worker is parked, read by the worker.
	struct Job {
		std::span<const uint32_t> commands;
		uint32_t                  begin = 0;
		uint32_t                  end   = 0;
		uint64_t                  cx_writes = 0;
		uint32_t                  skip_draws = 0; // The GPU thread's draws: only their registers are walked.
		bool                      timed      = false; // KYTY_GT_WHERE: the worker notes its times.
	};
	// The open window (KYTY_FORK_DRAWS=3): GPU thread only.
	struct Window {
		bool                    open     = false;
		bool                    quiesced = false;
		const char*             dirty    = nullptr; // Why the worker's draws do not stand.
		const uint32_t*         data     = nullptr;
		uint32_t                split    = 0;
		uint32_t                run_end  = 0;
		std::array<uint64_t, 5> stamps {};
		// For the "gt-fork2: " line (only with KYTY_GT_WHERE, m_gains):
		uint32_t given   = 0; // The workers' draws,
		uint32_t draws   = 0; // and those of the whole stretch.
		uint32_t from    = 0; // The run's draws (ForkRuns::Done) when it was handed over,
		uint32_t noticed = 0; // and when it was thrown away (0: not before the join).
		bool     early   = false; // A worker stopped in front of its part.
	};
	Window                m_window;
	std::function<bool()> m_commands_pending;
	// A worker with its lane. With two, the first does the part of a run before the second's.
	struct Worker {
		uint32_t                          index = 0;
		Job                               job;
		std::unique_ptr<CommandProcessor> shadow;
		ForkLane                          lane;
		SpeculatedDraw                    draw;
		// KYTY_FORK_FEED=<1..2>: speculation workers of the fork worker's own (it is their "GPU thread").
		std::unique_ptr<DrawSpeculator>   feed;
		// The result: written by the worker, read by the GPU thread once `state` is Done.
		uint32_t    stop          = 0; // Offset of the first packet the worker did not run.
		uint32_t    draws_done    = 0;
		uint64_t    capture_begin = 0;
		uint64_t    capture_end   = 0;
		uint64_t    noted_begin   = 0; // The same two in the lane's notes (LastWork).
		uint64_t    noted_end     = 0;
		const char* stop_reason   = nullptr;
		uint64_t    lane_cx_writes = 1; // The lane's context-write clock (see BeginLaneTail).
		ForkWorkerGate        gate;
		ForkWorkerGate::Outcome outcome = ForkWorkerGate::Outcome::Revoked; // Of the last wait; GPU thread.
		bool                  away = false; // Left or lost: the worker still uses its lane. GPU thread.
		std::thread           thread;
		ForkGains::Times      times; // Of the last job, with KYTY_GT_WHERE. As the result above.
	};
	std::array<Worker, ForkLanes>     m_workers;
	uint32_t                          m_count     = 1; // Workers in use.
	uint32_t                          m_posted    = 0; // Workers the open fork posted a job to.
	uint32_t                          m_tail_lane = 0; // The lane the GPU thread finishes a run on.
	std::atomic<uint64_t>             m_fed {0}; // Worker draws that took a fed speculation.
	uint64_t                          m_left    = 0; // Workers left waiting, since the start.
	uint64_t                          m_revoked = 0; // Jobs taken back before their worker started.
	bool                              m_off     = false; // After a lost worker: no more forks.
	uint32_t    m_joined      = 0; // Worker draws the last join kept, until TakeJoinedDraws.
	uint64_t    m_saved_cx_writes = 0;
	uint64_t    m_guard_hits      = 0;
	std::chrono::steady_clock::time_point m_wait_start {};

	struct Stats {
		uint64_t forks2 = 0, worker2_draws = 0, discards2 = 0; // Forks with two workers, the second's draws and drops.
		uint64_t forks = 0, worker_draws = 0, gpu_draws = 0, full = 0, stamps_moved = 0, discards = 0, discarded_draws = 0;
		std::array<std::pair<const char*, uint64_t>, 24> reasons {};
		std::array<std::pair<const char*, uint64_t>, 24> skips {};
		uint64_t skipped_draws = 0;
		uint64_t wait_ns = 0;
		std::chrono::steady_clock::time_point window = std::chrono::steady_clock::now();
	};
	Stats m_stats;

	// "fork-runs:". GPU thread only; behind m_stats, so no line of it is one a worker writes.
	const bool m_tail_fix; // KYTY_FORK_TAIL_FIX (on; 0: off), see EndLaneTail.
	const bool m_count_runs;
	uint64_t   m_tick_frame = 0; // g_game_frames at the last Tick,
	uint64_t   m_runs_frame = 0; // and at the start of the interval.
	ForkRuns   m_runs;
	ForkGains* m_gains = nullptr; // With KYTY_GT_WHERE, from the first frame's end on.
};

} // namespace Libs::Graphics

#endif // GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_DRAW_FORKER_H
