#ifndef GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_DRAW_FORKER_H
#define GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_DRAW_FORKER_H

#include "common/common.h"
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
	// Runs the GPU thread's pending commands while it waits for the worker (a guest memory fault on
	// the worker needs them); returns whether any ran.
	void SetPump(std::function<bool()> pump) { m_pump = std::move(pump); }
	// GPU thread, around the lane's packets it runs itself.
	void BeginLaneTail(CommandProcessor& processor);
	void EndLaneTail(CommandProcessor& processor);

private:
	enum class Kind : uint8_t { End, Skip, Register, RegisterIndirect, State, Draw };
	struct Packet {
		Kind     kind = Kind::End;
		uint32_t dw   = 0;
	};
	[[nodiscard]] static Packet Classify(const uint32_t* packet, uint32_t remaining) noexcept;
	struct Run {
		uint32_t end   = 0; // Offset of the first packet that is not part of the run.
		uint32_t draws = 0;
	};
	[[nodiscard]] static Run Scan(std::span<const uint32_t> commands, uint32_t offset) noexcept;
	[[nodiscard]] static bool Concurrent();
	[[nodiscard]] std::array<uint64_t, 5> Stamps() const;
	// `pump`: only between packets (the join). Inside a draw the GPU thread must not run its commands.
	struct Worker;
	void WaitWorker(Worker& worker, bool pump = true);
	void WaitWorkers(bool pump = true);
	void Quiesce(const char* why);
	static void QuiesceThunk(const char* why);
	// After the worker is done and its draws stand: takes its commands and registers.
	[[nodiscard]] uint32_t Finish(CommandProcessor& processor, uint32_t run_end, uint32_t& lane_end);
	void Discard(Worker& worker); // GPU thread: drops what a worker did.
	void NoteStop(const char* reason);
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
	};
	Window                m_window;
	std::function<bool()> m_pump;
	enum State : uint32_t { Idle, Posted, Done, Quit };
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
		const char* stop_reason   = nullptr;
		uint64_t    lane_cx_writes = 1; // The lane's context-write clock (see BeginLaneTail).
		std::atomic<uint32_t> state {Idle};
		std::thread           thread;
	};
	std::array<Worker, ForkLanes>     m_workers;
	uint32_t                          m_count     = 1; // Workers in use.
	uint32_t                          m_posted    = 0; // Workers the open fork posted a job to.
	uint32_t                          m_tail_lane = 0; // The lane the GPU thread finishes a run on.
	std::atomic<uint64_t>             m_fed {0}; // Worker draws that took a fed speculation.
	uint64_t                          m_pumped = 0; // Waits at a join in which the GPU thread ran commands.
	uint32_t    m_joined      = 0; // Worker draws the last join kept, until TakeJoinedDraws.
	uint64_t    m_saved_cx_writes = 0;
	uint64_t    m_guard_hits      = 0;
	std::chrono::steady_clock::time_point m_wait_start {};

	std::atomic<bool>     m_quit {false};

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
};

} // namespace Libs::Graphics

#endif // GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_DRAW_FORKER_H
