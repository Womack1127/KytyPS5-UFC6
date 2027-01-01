// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/guest_gpu/command_processor/drawSpeculator.h"
#include "graphics/guest_gpu/command_processor/drawForker.h"

#include "common/assert.h"
#include "common/debugCounters.h"
#include "common/profiler.h"
#include "common/switches.h"
#include "graphics/guest_gpu/command_processor/commandProcessor.h"
#include "graphics/guest_gpu/command_processor/pm4Dispatch.h"
#include "graphics/guest_gpu/pm4.h"
#include "graphics/host_gpu/renderer/cache/bufferCache.h"
#include "graphics/host_gpu/renderer/cache/textureCache.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/frameCensus.h"
#include "graphics/host_gpu/renderer/gtWhere.h"
#include "graphics/host_gpu/renderer/lastWork.h"
#include "graphics/host_gpu/renderer/hitchLine.h"
#include "graphics/host_gpu/renderer/hudDrawCounts.h"
#include "graphics/host_gpu/renderer/pipeline/pipelineCache.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/renderer/threadSampler.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include "kernel/memory.h"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <immintrin.h>
#include <string>
#include <utility>
#include <vector>

namespace Libs::Graphics {

namespace {

bool EnvIs(const char* name, const char* value) {
	const char* text = KYTY_GETENV(name);
	return text != nullptr && std::strcmp(text, value) == 0;
}

// KYTY_FORK_MIN_DRAWS=<n>: the shortest run (in draws) that is forked (default 24).
uint32_t MinDraws() {
	static const uint32_t value = [] {
		const char* text = KYTY_GETENV("KYTY_FORK_MIN_DRAWS");
		const auto  n    = text != nullptr ? std::strtoul(text, nullptr, 10) : 24u;
		return static_cast<uint32_t>(n < 2 ? 2 : n);
	}();
	return value;
}

// KYTY_FORK_WORKER_PERCENT=<n>: the share of a run's draws the worker gets with KYTY_FORK_DRAWS=3 (default 34).
uint32_t WorkerPercent() {
	static const uint32_t value = [] {
		const char* text = KYTY_GETENV("KYTY_FORK_WORKER_PERCENT");
		const auto  n    = text != nullptr ? std::strtoul(text, nullptr, 10) : 34u;
		return static_cast<uint32_t>(n < 5 ? 5 : n > 90 ? 90 : n);
	}();
	return value;
}

// Graphics thread: a worker's draws stand, so they count as the ones it does itself (CountCardDraw, HudCountDraw in
// renderDraw.cpp).
void CountKeptDraws(ForkDrawCounts& counts) {
	if (counts.Draws() != 0) {
		Common::DebugCounters::Add(Common::DebugCounters::Counter::Draws, counts.Draws());
		Common::DebugCounters::Add(Common::DebugCounters::Counter::DrawInstances, counts.Instances());
	}
	for (const auto& [size, draws]: counts.Sizes()) {
		g_hud_draws.Count(size, draws);
	}
	if (FrameCensus::Taking()) [[unlikely]] {
		FrameCensus::g_census.Now().Append(counts.Frame());
	}
	counts.Clear();
}

// KYTY_FORK_TABLE_CHECK=1 (off by default): a worker stops at a register table the card wrote and that is not in guest
// memory yet, so that the GPU thread reads it (and waits for it, as without workers), and it reads tables without a
// backing itself. Without the switch it uses the old bytes, and the log's "old-bytes:" line says how often that changed a
// draw (OldTables); with 0 it does not even ask.
bool TableCheck() {
	static const bool enabled = EnvIs("KYTY_FORK_TABLE_CHECK", "1");
	return enabled;
}
bool TableCount() {
	static const bool enabled = !EnvIs("KYTY_FORK_TABLE_CHECK", "0");
	return enabled;
}

uint64_t Nanoseconds(std::chrono::steady_clock::time_point time) {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count());
}

// What a hand-over copies to each worker, and once back (MaybeFork, Finish), without the few single numbers.
constexpr uint64_t RegisterBytes = sizeof(HW::Context) + sizeof(HW::UserConfig) + sizeof(HW::Shader);

// For the tables kept in OldTables: which registers a packet writes.
OldTables::Space SpaceOf(uint32_t opcode) {
	switch (opcode) {
		case Pm4::IT_SET_CONTEXT_REG:
		case Pm4::IT_SET_CONTEXT_REG_INDIRECT: return OldTables::Space::Context;
		case Pm4::IT_SET_SH_REG:
		case Pm4::IT_SET_SH_REG_INDIRECT: return OldTables::Space::Shader;
		default: return OldTables::Space::User; // (INDEX_TYPE and the like: some of them are user registers, too.)
	}
}
void NoteRegisters(OldTables::Lane& lane, uint32_t opcode, const uint32_t* packet, uint32_t dwords) {
	if (const auto space = SpaceOf(opcode); space == OldTables::Space::User) {
		lane.Doubt(space);
	} else {
		lane.Overwritten(space, packet[1] & 0xffffu, dwords - 2u);
	}
}

} // namespace

static DrawForker* g_forker = nullptr;

bool DrawForker::Enabled() {
	static const bool enabled = [] {
		if (!EnvIs("KYTY_FORK_DRAWS", "1") && !EnvIs("KYTY_FORK_DRAWS", "2") && !EnvIs("KYTY_FORK_DRAWS", "3")) {
			return false;
		}
		// The worker takes the last shader-resource scratch slot, which a third speculation worker uses.
		if (const char* threads = KYTY_GETENV("KYTY_SPECULATE_THREADS");
		    threads != nullptr && std::strtoul(threads, nullptr, 10) >= 3) {
			std::printf("fork-draws: off, needs KYTY_SPECULATE_THREADS <= 2\n");
			return false;
		}
		return true;
	}();
	return enabled;
}

bool DrawForker::Concurrent() {
	static const bool enabled = EnvIs("KYTY_FORK_DRAWS", "3");
	return enabled;
}

uint32_t DrawForker::WorkerCount() {
	static const uint32_t count = EnvIs("KYTY_FORK_WORKERS", "2") && EnvIs("KYTY_FORK_DRAWS", "3") ? 2u : 1u;
	return count;
}

DrawForker::DrawForker(RenderContext& renderer, int interrupt_event_id)
    : m_renderer(renderer), m_interrupt_event_id(interrupt_event_id), m_tail_fix(!EnvIs("KYTY_FORK_TAIL_FIX", "0")), m_count_runs(!EnvIs("KYTY_FORK_RUNS", "0")),
      m_tick_frame(g_game_frames.load(std::memory_order_relaxed)), m_runs_frame(m_tick_frame), m_runs(MinDraws()) {
	if (Enabled()) {
		g_fork_on        = true;
		g_fork_read_only = !EnvIs("KYTY_FORK_DRAWS", "1");
		g_forker         = this;
		m_count = WorkerCount();
		m_renderer.EnsureForkResources(m_count);
		for (uint32_t i = 0; i < m_count; i++) {
			m_workers[i].index      = i;
			m_workers[i].lane.index = i;
			m_workers[i].shadow     = std::make_unique<CommandProcessor>(m_renderer, m_interrupt_event_id);
		}
		if (m_count > 1) {
			std::printf("fork-draws: workers=%u\n", m_count);
		}
		if (const char* more = KYTY_GETENV("KYTY_FORK_MORE_PACKETS"); more != nullptr) {
			ForkRuns::s_more = static_cast<uint32_t>(std::strtoul(more, nullptr, 10)) & 3u;
			std::printf("fork-draws: more packets in a run=%u\n", ForkRuns::s_more);
		}
		// KYTY_FORK_FEED=<1..2> (off by default): the worker takes its draws' shader resources from
		// speculation workers of its own, as the GPU thread does, and no longer prepares them itself.
		if (const char* feed = KYTY_GETENV("KYTY_FORK_FEED"); feed != nullptr && g_fork_read_only) {
			// Scratch slots: the GPU thread 0, its speculation 1..2, the feeds 3..4 (one worker) or 3 and 5
			// (two workers, one feed thread each), the workers 7 and 6.
			if (const auto threads = std::min<uint32_t>(static_cast<uint32_t>(std::strtoul(feed, nullptr, 10)),
			                                            m_count > 1 ? 1u : 2u);
			    threads != 0) {
				m_workers[0].feed =
				    std::make_unique<DrawSpeculator>(m_renderer, m_interrupt_event_id, threads, 3u, "fork-feed");
				if (m_count > 1) {
					m_workers[1].feed =
					    std::make_unique<DrawSpeculator>(m_renderer, m_interrupt_event_id, threads, 5u, "fork-feed2");
				}
				std::printf("fork-draws: feed threads=%u\n", threads);
			}
		}
		for (uint32_t i = 0; i < m_count; i++) {
			m_workers[i].thread = std::thread([this, i] { Work(m_workers[i]); });
		}
	}
}

DrawForker::~DrawForker() {
	g_fork_stop.store(true, std::memory_order_release);
	for (auto& worker: m_workers) {
		if (worker.thread.joinable()) {
			worker.gate.Quit();
			if (worker.outcome == ForkWorkerGate::Outcome::Lost && worker.away) {
				worker.thread.detach(); // It would hold up the emulator's end.
			} else {
				worker.thread.join();
			}
		}
	}
}

void DrawForker::PrintStats() {
	const auto now = std::chrono::steady_clock::now();
	if (now - m_stats.window < std::chrono::seconds(5)) {
		return;
	}
	auto& s = m_stats;
	if (s.forks != 0) {
		char text[640];
		std::snprintf(text, sizeof(text), "fork-draws: forks=%" PRIu64 " worker-draws=%" PRIu64 " gpu-thread-draws=%" PRIu64 " whole-runs=%" PRIu64
		              " wait=%.1f ms stamps-moved=%" PRIu64 " dropped-forks=%" PRIu64 " dropped-draws=%" PRIu64 " fed=%" PRIu64 " left=%" PRIu64 " taken-back=%" PRIu64
		              " forks2=%" PRIu64 " worker2-draws=%" PRIu64 " dropped2=%" PRIu64 " | stops:",
		              s.forks, s.worker_draws, s.gpu_draws, s.full, static_cast<double>(s.wait_ns) / 1e6, s.stamps_moved,
		              s.discards, s.discarded_draws, m_fed.load(std::memory_order_relaxed), m_left, m_revoked, s.forks2, s.worker2_draws, s.discards2);
		std::string line = text;
		const auto  add  = [&line](const auto& counts) {
			for (const auto& [reason, count]: counts) {
				if (reason != nullptr) {
					line += std::string(" ") + reason + "=" + std::to_string(count);
				}
			}
		};
		add(s.reasons);
		line += " | not forked (draws in such runs " + std::to_string(s.skipped_draws) + "):";
		add(s.skips);
		line += "\n";
		// (Alone in the file's buffer, as the line below: the launcher copies it into its report.)
		std::fflush(stdout);
		std::fwrite(line.data(), 1, line.size(), stdout);
	}
	if (m_count_runs) {
		const auto frames = g_game_frames.load(std::memory_order_relaxed);
		const auto line   = ForkRuns::Line(
            m_runs.Get(),
            {.seconds = std::chrono::duration<double>(now - s.window).count(),
		       .frames  = frames - m_runs_frame,
		       .thrown  = s.discarded_draws,
		       .skips   = s.forks == 0 ? std::span<const std::pair<const char*, uint64_t>>(s.skips)
		                               : std::span<const std::pair<const char*, uint64_t>>(),
		       .tail_fix = m_tail_fix},
            MinDraws());
		// Alone in the file's buffer, so that it goes out as one write (stderr shares the log and is not buffered).
		std::fflush(stdout);
		std::fwrite(line.data(), 1, line.size(), stdout);
		m_runs_frame = frames;
		m_runs.Reset();
	}
	std::fflush(stdout);
	s        = {};
	s.window = now;
}

// GPU thread, at the start of each piece of a submission: the interval also ends when nothing is forked.
void DrawForker::Tick() {
	const auto frames = g_game_frames.load(std::memory_order_relaxed);
	if (m_count_runs && frames != m_tick_frame) {
		m_tick_frame = frames;
		if (GtWhere::t_on && m_gains == nullptr && Enabled()) [[unlikely]] {
			m_gains = &g_fork_gains;
			m_gains->Start({.min_draws = MinDraws(), .percent = WorkerPercent(), .workers = m_count, .concurrent = Concurrent()});
			m_runs.Watch(m_gains);
		}
		PrintStats();
	}
}

uint32_t DrawForker::MaybeFork(CommandProcessor& processor, std::span<const uint32_t> commands,
                               uint32_t offset, uint32_t& lane_end, bool from_lane, uint32_t& window_end) {
	lane_end   = 0;
	window_end = 0;
	// Inside the run scanned last: its start decided already.
	if (commands.data() == m_scanned_data && offset < m_scanned_end) {
		m_stats.gpu_draws++;
		return offset;
	}
	m_stats.gpu_draws++;
	// Right after a draw that changed shared state (a pass's first draws do) the next one often
	// does too: the run is looked at after the first draw that changed nothing.
	if (Enabled() && std::exchange(m_guard_hits, t_fork_guard_hits) != t_fork_guard_hits) {
		NoteSkip(std::exchange(t_fork_first_note, nullptr));
		return offset;
	}
	const GtWhere::Scope place(GtWhere::Fork);
	const auto run = Scan(commands, offset);
	m_scanned_data = commands.data();
	m_scanned_end  = run.end;
	if (m_count_runs) {
		m_runs.Looked(run.draws, ForkRuns::Share(run.draws, MinDraws(), WorkerPercent(), m_count, Concurrent()));
	}
	auto& scheduler = m_renderer.GetCommandScheduler();
	if (!Enabled()) {
		return offset;
	}
	if (run.draws < MinDraws() || processor.m_num_instances_address != 0 || !scheduler.ForkPossible() ||
	    !scheduler.Current().IsRendering()) {
		// (A short run counts once per draw it holds, as the others do.)
		NoteSkip(run.draws < MinDraws() ? "short run" : !scheduler.Current().IsRendering() ? "no pass" : processor.m_num_instances_address != 0 ? "instances in memory" : "other");
		m_stats.skipped_draws += run.draws;
		return offset;
	}
	if (m_off || !ReclaimWorkers()) {
		NoteSkip(m_off ? "off" : "worker still waits");
		m_stats.skipped_draws += run.draws;
		// The worker can be back for the rest of this run: looks again a quarter further on.
		m_scanned_end = m_off ? run.end : offset + (run.end - offset) / 4u;
		return offset;
	}
	if (g_fork_read_only && g_render_lock_waiters.load(std::memory_order_acquire) != 0) {
		// The presenter first: this draw's lock release let it in, the next draw looks again.
		NoteSkip("presenter waits");
		m_scanned_end = offset;
		return offset;
	}

	uint32_t skip_draws = 0;
	uint32_t split      = offset;
	// Two workers: where the second's part starts, and the draws before it.
	uint32_t split2      = run.end;
	uint32_t skip_draws2 = 0;
	uint32_t workers     = 1;
	if (Concurrent()) {
		// The worker's draws cost about twice the GPU thread's (it reads its shaders itself).
		const auto worker_draws = std::max<uint32_t>(run.draws * WorkerPercent() / 100u, 8u);
		if (run.draws < worker_draws + 8u) {
			return offset;
		}
		// A second worker takes as many again when that leaves the GPU thread a part of its own.
		workers    = m_count > 1 && run.draws >= worker_draws * 2u + 8u ? 2u : 1u;
		skip_draws = run.draws - worker_draws * workers;
		for (uint32_t draws = 0; draws < skip_draws;) {
			const auto packet = Classify(commands.data() + split, static_cast<uint32_t>(commands.size()) - split);
			draws += packet.kind == Kind::Draw ? 1u : 0u;
			split += packet.dw;
		}
		if (workers > 1) {
			skip_draws2 = skip_draws + worker_draws;
			split2      = split;
			for (uint32_t draws = skip_draws; draws < skip_draws2;) {
				const auto packet = Classify(commands.data() + split2, static_cast<uint32_t>(commands.size()) - split2);
				draws += packet.kind == Kind::Draw ? 1u : 0u;
				split2 += packet.dw;
			}
		}
		// Deferred operations run now and after the join, not between.
		scheduler.PopPendingOperations(false);
		if (!scheduler.Current().IsRendering()) {
			return offset;
		}
	}

	m_posted = workers;
	for (uint32_t i = 0; i < workers; i++) {
	// The worker's registers: the GPU thread's, as they are after the draw it just ran.
	auto& worker                          = m_workers[i];
	auto& shadow                          = *worker.shadow;
	shadow.m_ctx                          = processor.m_ctx;
	shadow.m_ucfg                         = processor.m_ucfg;
	shadow.m_sh_ctx                       = processor.m_sh_ctx;
	shadow.m_user_data_marker             = processor.m_user_data_marker;
	shadow.m_index_type_and_size          = processor.m_index_type_and_size;
	shadow.m_index_buffer_size            = processor.m_index_buffer_size;
	shadow.m_index_base_addr              = processor.m_index_base_addr;
	shadow.m_draw_indirect_args_base_addr = processor.m_draw_indirect_args_base_addr;
	shadow.m_num_instances                = processor.m_num_instances;
	shadow.m_num_instances_address        = 0;
	shadow.m_submit_id                    = processor.m_submit_id;

	(void)scheduler.PrepareForkCommand(i, shadow.m_ctx, shadow.m_ucfg, shadow.m_sh_ctx);
	worker.lane.gt_tables.Begin(g_gt_stops);
	m_renderer.GetForkExecutor(i).TakeStreamState(m_renderer.GetRenderExecutor());
	if (!(from_lane && i == m_tail_lane)) {
		// (After a draw on the lane, the lane's own memos are the newer ones.)
		m_renderer.GetForkExecutor(i).SeedForkTargets(m_renderer.GetRenderExecutor());
	}
	// The first of two workers stops where the second's part starts.
	worker.job = i == 0 ? Job {commands, offset, workers > 1 ? split2 : run.end, worker.lane_cx_writes, skip_draws}
	                    : Job {commands, offset, run.end, worker.lane_cx_writes, skip_draws2};
	}
	m_window = {.open = false, .quiesced = false, .dirty = nullptr, .data = commands.data(), .split = split,
	            .run_end = run.end, .stamps = Stamps()};
	g_fork_stop.store(false, std::memory_order_release);
	// The present thread reads the caches under this lock: the worker's draws do not take it.
	if (g_fork_read_only) {
		m_renderer.GetMutex().Lock();
	}
	m_wait_start = std::chrono::steady_clock::now();
	if (m_gains != nullptr) [[unlikely]] {
		m_window.draws = run.draws;
		m_window.given = run.draws - skip_draws;
		m_window.from  = m_runs.Done();
		m_gains->Handed(workers, m_window.given, RegisterBytes);
		for (uint32_t i = 0; i < workers; i++) {
			m_workers[i].job.timed   = true;
			m_workers[i].times       = {};
			m_workers[i].times.woken = Nanoseconds(m_wait_start);
		}
	}
	for (uint32_t i = 0; i < workers; i++) {
		m_workers[i].gate.Post();
	}
	m_stats.forks++;
	m_stats.forks2 += workers > 1 ? 1u : 0u;

	if (Concurrent()) {
		m_window.open  = true;
		t_fork_quiesce = &QuiesceThunk;
		window_end = split;
		return offset;
	}

	const bool finished = WaitWorkers(ForkWorkerGate::Wait::Join);
	if (!finished) {
		if (g_fork_read_only) {
			m_renderer.GetMutex().Unlock();
		}
		DropFork();
		return offset;
	}
	if (g_fork_read_only) {
		m_renderer.GetMutex().Unlock();
		// What the worker must leave alone (a moved stamp is a missing guard).
		const auto after = Stamps();
		for (uint32_t i = 0; i < after.size(); i++) {
			if (m_window.stamps[i] != after[i]) {
				m_stats.stamps_moved++;
				static uint32_t printed = 0;
				if (printed++ < 16) {
					std::printf("fork-draws verify: the worker moved stamp %u (stop: %s)\n", i,
					            m_workers[0].stop_reason != nullptr ? m_workers[0].stop_reason : "end");
				}
			}
		}
	}
	return Finish(processor, run.end, lane_end);
}

std::array<uint64_t, 5> DrawForker::Stamps() const {
	auto& buffers  = m_renderer.GetBufferCache();
	auto& textures = m_renderer.GetTextureCache();
	return {m_renderer.GetCommandScheduler().CurrentTick(), buffers.BufferSetGeneration(),
	        textures.ImageSetGeneration(), buffers.GpuDirtyGeneration(), textures.GpuModifiedGeneration()};
}

bool DrawForker::WaitWorkers(ForkWorkerGate::Wait mode) {
	using Outcome = ForkWorkerGate::Outcome;
	const GtWhere::Scope place(GtWhere::Workers);
	bool finished = true;
	for (uint32_t i = 0; i < m_posted; i++) {
		auto& worker   = m_workers[i];
		worker.outcome = worker.gate.WaitForWorker(mode, g_fork_stop, [this] {
			// A command of another thread: the worker may be waiting for that thread, or for the
			// command itself. (None runs here: inside a draw, often under a cache lock, it would
			// change the caches under the draw. A build that ran them here ended with a corrupted heap.)
			return m_window.dirty != nullptr || (m_commands_pending && m_commands_pending());
		});
		if (worker.outcome == Outcome::Finished) {
			continue;
		}
		finished = false;
		if (m_window.dirty == nullptr) {
			m_window.dirty = worker.outcome == Outcome::Revoked ? "worker not started"
			                 : worker.outcome == Outcome::Left  ? "worker waits"
			                                                    : "worker lost";
		}
		// (Also for the other worker: its draws do not stand either.)
		g_fork_stop.store(true, std::memory_order_release);
		if (worker.outcome == Outcome::Revoked) {
			m_revoked++;
			if (m_gains != nullptr) [[unlikely]] {
				m_gains->NeverBegan(i);
			}
			continue;
		}
		worker.away = true;
		if (worker.feed != nullptr) {
			// Its look-ahead must not read on: the game reuses the packets once this thread is past them.
			worker.feed->Halt();
		}
		if (worker.outcome == Outcome::Left) {
			m_left++;
		} else {
			GiveUp(worker);
		}
	}
	return finished;
}

bool DrawForker::ReclaimWorkers() {
	bool free = true;
	for (uint32_t i = 0; i < m_count; i++) {
		auto& worker = m_workers[i];
		if (!worker.away) {
			EXIT_IF(!worker.gate.Idle());
			continue;
		}
		if (const auto outcome = worker.gate.Reclaim(g_fork_stop); outcome != ForkWorkerGate::Outcome::Finished) {
			free = false;
			if (outcome == ForkWorkerGate::Outcome::Lost) {
				worker.outcome = outcome;
				GiveUp(worker);
			}
			continue;
		}
		worker.away = false;
		Discard(worker, true);
	}
	return free;
}

void DrawForker::GiveUp(const Worker& worker) {
	g_fork_abandoned.store(true, std::memory_order_release);
	m_off                   = true;
	if (m_gains != nullptr) [[unlikely]] {
		m_gains->Lost();
	}
	const char* const where = worker.gate.Where();
	std::printf("fork-draws: the second drawing thread does not come back (stopping for: %s; its last wait: %s). "
	            "The game goes on without it: Multi-thread rendering is off until the next start.\n",
	            m_window.dirty != nullptr ? m_window.dirty : "-", where != nullptr ? where : "none");
	LogThreadStacks("the second drawing thread is stuck");
	std::fflush(stdout);
}

void DrawForker::DropFork() {
	for (uint32_t i = 0; i < m_posted; i++) {
		if (m_workers[i].outcome == ForkWorkerGate::Outcome::Finished) {
			Discard(m_workers[i], true);
		}
	}
	m_stats.discards++;
	if (m_gains != nullptr) [[unlikely]] {
		CountDrop();
	}
	if (Hitch::g_on.load(std::memory_order_relaxed)) {
		Hitch::g_ledger.ForkDrop();
	}
	NoteStop(m_window.dirty);
	m_renderer.GetCommandScheduler().PopPendingOperations(false);
	PrintStats();
}

void DrawForker::Quiesce(const char* why) {
	auto& window = m_window;
	if (!window.open || window.quiesced) {
		return;
	}
	if (window.dirty == nullptr) {
		window.dirty = why;
		if (m_gains != nullptr) [[unlikely]] {
			window.noticed      = m_runs.Done();
			t_fork_dropped_at   = t_fork_guard_hits; // (For TextureCache::FindImage, see there.)
			t_fork_searched     = false;
		}
	}
	g_fork_stop.store(true, std::memory_order_release);
	// Never waits for a worker that is waiting itself: what that one waits for can need this thread,
	// or a lock this thread holds here. From here on no worker touches shared state in this window.
	if (m_gains != nullptr) [[unlikely]] { // (Two clocks for a window that is thrown away.)
		const auto start = std::chrono::steady_clock::now();
		(void)WaitWorkers(ForkWorkerGate::Wait::Stop);
		m_gains->WaitedAtGuard(Nanoseconds(std::chrono::steady_clock::now()) - Nanoseconds(start));
	} else {
		(void)WaitWorkers(ForkWorkerGate::Wait::Stop);
	}
	window.quiesced = true;
}

void DrawForker::QuiesceThunk(const char* why) {
	g_forker->Quiesce(why);
}

void DrawForker::NoteSkip(const char* reason) {
	for (auto& [name, count]: m_stats.skips) {
		if (name == nullptr || name == reason) {
			name = reason;
			count++;
			break;
		}
	}
}

void DrawForker::NoteStop(const char* reason) {
	for (auto& [name, count]: m_stats.reasons) {
		if (name == nullptr || name == reason) {
			name = reason;
			count++;
			break;
		}
	}
}

uint32_t DrawForker::JoinWindow(CommandProcessor& processor, std::span<const uint32_t> commands,
                                uint32_t offset, uint32_t& lane_end) {
	lane_end     = 0;
	auto& window = m_window;
	EXIT_IF(!window.open);
	const GtWhere::Scope place(GtWhere::Fork);
	const auto wait_start = std::chrono::steady_clock::now();
	if (!window.quiesced) {
		(void)WaitWorkers(ForkWorkerGate::Wait::Join);
	}
	const auto wait_end = std::chrono::steady_clock::now();
	const auto waited   = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(wait_end - wait_start).count());
	m_stats.wait_ns += waited;
	if (waited >= 1'000'000 && Hitch::g_on.load(std::memory_order_relaxed)) [[unlikely]] { // For the log's "hitch:" line.
		Hitch::g_ledger.OnGraphicsThread(
		    Hitch::Part::Worker, waited,
		    static_cast<uint64_t>(
		        std::chrono::duration_cast<std::chrono::nanoseconds>(wait_end.time_since_epoch()).count()));
	}
	window.open    = false;
	t_fork_quiesce = nullptr;
	m_renderer.GetMutex().Unlock();
	if (window.dirty == nullptr && Stamps() != window.stamps) {
		// A change of the GPU thread's that no guard announced: the worker may have read through it.
		window.dirty = "unguarded change";
		static uint32_t printed = 0;
		if (printed++ < 16) {
			const auto after = Stamps();
			std::printf("fork-draws verify: stamps moved without a guard:");
			for (uint32_t i = 0; i < after.size(); i++) {
				std::printf(" %u:%s", i, after[i] != window.stamps[i] ? "moved" : "-");
			}
			std::printf("\n");
		}
	}
	if (window.dirty == nullptr && !(commands.data() == window.data && offset == window.split)) {
		window.dirty = "left the run";
	}
	if (const auto& first = m_workers[0]; window.dirty == nullptr && first.stop < window.split) {
		// The first worker stopped while it walked this thread's own part of the run (a register table it
		// cannot read, although this thread can). This thread is at the split: going on where the worker
		// stopped would record its draws in between a second time. The registers here are its own.
		window.dirty = first.stop_reason;
		window.early = true;
	}
	auto& scheduler = m_renderer.GetCommandScheduler();
	if (m_gains != nullptr) [[unlikely]] {
		for (uint32_t i = 0; i < m_posted; i++) {
			if (m_workers[i].outcome == ForkWorkerGate::Outcome::Finished) {
				CountTimes(m_workers[i], Nanoseconds(wait_start));
			}
		}
		m_gains->Waited(waited, window.dirty == nullptr);
		if (window.dirty == nullptr) {
			const auto last = m_posted > 1 && m_workers[1].times.ended > m_workers[0].times.ended ? 1u : 0u;
			if (m_workers[last].times.ended > Nanoseconds(wait_start)) {
				m_gains->Last(last);
			}
		}
	}
	if (window.dirty != nullptr) {
		DropFork();
		return offset;
	}
	const auto resume = Finish(processor, window.run_end, lane_end);
	scheduler.PopPendingOperations(false);
	return resume;
}

void DrawForker::Discard(Worker& worker, bool dropped) {
	m_renderer.GetCommandScheduler().ForkCapture(worker.index).Rollback(worker.capture_begin);
	m_renderer.GetForkExecutor(worker.index).ForgetForkTemplates();
	auto& lane = worker.lane;
	lane.touched_buffers.clear();
	lane.touched_images.clear();
	lane.mip_counters = {};
	lane.mip_clamped  = {};
	lane.used_bda     = false;
	lane.draw_counts.Clear(); // The graphics thread does these draws, and counts them then.
	lane.old_tables.Clear();  // It reads their tables itself, too.
	lane.gt_tables.Clear();
	m_stats.discarded_draws += worker.draws_done;
	if (m_gains != nullptr) [[unlikely]] {
		m_gains->Redone(worker.draws_done, dropped);
	}
}

void DrawForker::CountTimes(const Worker& worker, uint64_t joined) {
	m_gains->Worked(worker.index, worker.times, joined);
	if (const auto& own = m_workers[0]; m_window.dirty == nullptr && &worker == &own && worker.stop == worker.job.end && joined != 0) {
		// The first worker's draws and this thread's stand in the same run. (A worker that stopped had a draw that was not finished.)
		m_gains->Compare(worker.times.first != 0 ? worker.times.ended - worker.times.first : 0u, worker.draws_done, ForkGains::Less(joined, worker.times.woken), worker.job.skip_draws);
	}
}

void DrawForker::CountDrop() {
	using Outcome     = ForkWorkerGate::Outcome;
	const auto& w     = m_window;
	auto        cause = w.early ? ForkGains::Early : ForkGains::ReasonOf(w.dirty);
	if (w.noticed != 0 && std::exchange(t_fork_searched, false) && cause == ForkGains::LookUp) {
		cause = ForkGains::Search;
	}
	// The draws that were left: when it was known, inside a draw of this thread; and where the workers' part began, behind one more.
	const auto done = w.noticed != 0 ? w.noticed - std::min(w.noticed, w.from) + 1u : 0u;
	const auto part = w.given - std::min(w.given, 1u);
	const bool left = std::strcmp(w.dirty, "left the run") == 0;
	const bool held = std::any_of(m_workers.begin(), m_workers.begin() + m_count, [](const Worker& worker) { return worker.away; }); // (As ReclaimWorkers.)
	m_gains->Dropped(w.given, cause, left ? 0u : done != 0 ? w.draws - std::min(w.draws, done) : part, left ? 0u : part, held);
	if (cause == ForkGains::NotStarted) {
		const auto missing = [this](uint32_t i) { return i < m_posted && m_workers[i].outcome == Outcome::Revoked; };
		m_gains->Missing(missing(0), missing(1), m_workers[0].outcome == Outcome::Finished ? m_workers[0].draws_done : 0u);
	}
}

void DrawForker::CountKept(const char* reason) {
	m_gains->Kept(m_window.given, m_joined, reason, RegisterBytes);
}

uint32_t DrawForker::Finish(CommandProcessor& processor, uint32_t run_end, uint32_t& lane_end) {
	auto& scheduler = m_renderer.GetCommandScheduler();
	if (!Concurrent()) {
		m_stats.wait_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
		                                             std::chrono::steady_clock::now() - m_wait_start)
		                                             .count());
	}
	// The workers' commands in the run's order. Behind a worker that stopped early nothing stands:
	// the GPU thread goes on from there on that worker's lane.
	uint32_t    last       = 0;
	const char* cut_reason = nullptr;
	m_joined               = 0;
	for (uint32_t w = 0; w < m_posted; w++) {
		auto& worker = m_workers[w];
		// (A second worker that stopped before its own part has only the first one's draws in front of it: they
		// are recorded already, and this thread goes on behind them.)
		if (w > 0 && std::min(m_workers[w - 1u].stop, worker.stop) < m_workers[w - 1u].job.end) {
			cut_reason = m_workers[w - 1u].stop < m_workers[w - 1u].job.end ? nullptr : worker.stop_reason;
			Discard(worker, false);
			m_stats.discards2++;
			continue;
		}
		last       = w;
		auto& lane = worker.lane;
		scheduler.SpliceFork(w, worker.capture_begin, worker.capture_end);
		LastWork::Splice(w, worker.noted_begin, worker.noted_end);
		m_joined += worker.draws_done;
		m_renderer.GetBufferCache().ApplyForkTouches(lane.touched_buffers);
		m_renderer.GetTextureCache().MarkImagesAccessed(lane.touched_images);
		lane.touched_buffers.clear();
		lane.touched_images.clear();
		for (uint32_t i = 0; i < 4; i++) {
			m_renderer.OrMipStats(i, lane.mip_counters[i], lane.mip_clamped[i]);
		}
		lane.mip_counters = {};
		lane.mip_clamped  = {};
		if (std::exchange(lane.used_bda, false)) {
			m_renderer.NoteForkUsedBda();
		}
		CountKeptDraws(lane.draw_counts);
		m_stats.worker_draws += worker.draws_done;
		m_stats.worker2_draws += w > 0 ? worker.draws_done : 0u;
	}
	for (uint32_t w = 0; w <= last; w++) {
		m_renderer.GetBufferCache().CommitOldTables(m_workers[w].lane.old_tables, w == last);
	}
	if (GtWhere::t_on) [[unlikely]] {
		// KYTY_GT_WHERE: the workers' draws are items like all others, and their tables tables.
		const auto& buffers = m_renderer.GetBufferCache();
		uint64_t    begun   = 0;
		for (uint32_t w = 0; w <= last; w++) {
			g_gt_stops.Commit(m_workers[w].lane.gt_tables, begun, [&buffers](auto table, uint64_t address, uint64_t bytes, uint64_t item) {
				buffers.LookForStop(table, address, bytes, item);
			});
			begun += m_workers[w].draws_done;
		}
		if (g_gt_stops.Due(begun)) {
			g_gt_stops.Items(buffers.GetWriteLog(), begun);
		}
	}
	m_tail_lane                 = last;
	auto&             shadow    = *m_workers[last].shadow;
	const auto        m_stop    = m_workers[last].stop;
	const auto        m_draws_done  = m_workers[last].draws_done;
	const char* const m_stop_reason = cut_reason != nullptr ? cut_reason : m_workers[last].stop_reason;
	if (m_count_runs) {
		m_runs.Joined(m_joined);
	}

	// The worker's registers are the GPU thread's now.
	processor.m_ctx                          = shadow.m_ctx;
	processor.m_ucfg                         = shadow.m_ucfg;
	processor.m_sh_ctx                       = shadow.m_sh_ctx;
	processor.m_user_data_marker             = shadow.m_user_data_marker;
	processor.m_index_type_and_size          = shadow.m_index_type_and_size;
	processor.m_index_buffer_size            = shadow.m_index_buffer_size;
	processor.m_index_base_addr              = shadow.m_index_base_addr;
	processor.m_draw_indirect_args_base_addr = shadow.m_draw_indirect_args_base_addr;
	processor.m_num_instances                = shadow.m_num_instances;
	HW::g_context_register_writes++;

	if (m_gains != nullptr) [[unlikely]] {
		CountKept(m_stop_reason);
	}
	m_stats.full += m_stop == run_end ? 1u : 0u;
	NoteStop(m_stop_reason != nullptr ? m_stop_reason : "end");
	PrintStats();
	if (m_stop < run_end) {
		lane_end = run_end;
		// The GPU thread does the draw the worker left, then the rest may fork again (not after a
		// fork that got nowhere: the next draws are likely the same kind).
		if (m_draws_done >= 4) {
			m_scanned_end = m_stop;
		}
	}
	return m_stop;
}

void DrawForker::BeginLaneTail(CommandProcessor& processor) {
	(void)processor;
	t_fork_executor   = &m_renderer.GetForkExecutor(m_tail_lane);
	t_image_lane      = m_tail_lane + 1u;
	// The lane's executor compares context-write counts across the threads that run it.
	m_saved_cx_writes = HW::g_context_register_writes;
	HW::g_context_register_writes = ++m_workers[m_tail_lane].lane_cx_writes;
}

void DrawForker::EndLaneTail(CommandProcessor& processor) {
	(void)processor;
	m_workers[m_tail_lane].lane_cx_writes = HW::g_context_register_writes + 1u;
	HW::g_context_register_writes         = m_saved_cx_writes + 1u;
	// First of all this thread is off the lane: GetRenderExecutor is the lane's executor as long as t_fork_executor is set, and what
	// the tail wrote (its pending shader writes) went from the lane to the lane. A draw behind it that reads such bytes in the same
	// pass, here or on the next workers, got no barrier. KYTY_FORK_TAIL_FIX=0: as it was.
	if (m_tail_fix) {
		t_fork_executor = nullptr;
	}
	m_renderer.GetRenderExecutor().TakeStreamState(m_renderer.GetForkExecutor(m_tail_lane));
	t_fork_executor = nullptr;
	t_image_lane    = 0;
}

static_assert(LastWork::Workers >= ForkLanes);

void DrawForker::Work(Worker& worker) {
	if (worker.index == 0) {
		KYTY_PROFILER_THREAD("Thread_ForkWorker");
		StartThreadSampler("fork");
		// KYTY_FORK_CORE=<physical core>: the worker gets that core to itself, as Thread_Gpu and the speculator do
		// (KYTY_GPU_CORE, KYTY_SPEC_CORE). In a fight the game threads share the unreserved cores with the worker and
		// Thread_Gpu waits at the join for what it lost there (fights 2026-12-18: 51.9 -> 53.7 fps, join wait 85-157
		// -> 38-51 ms per fight). Default 3 on 8+ physical cores (main.cpp).
		// Only the first worker: the second reserves no core (5 of 8 are left for the game threads already).
		ReserveCoreForCurrentThread(KYTY_GETENV("KYTY_FORK_CORE"), "fork");
	} else {
		KYTY_PROFILER_THREAD("Thread_ForkWorker2");
		StartThreadSampler("fork2");
	}
	// Thread_Gpu uses slot 0, the speculation workers and the feeds 1..5.
	ShaderRecompiler::IR::t_resource_scratch_slot = ShaderRecompiler::IR::ResourcePlan::ScratchSlots - 1u - worker.index;
	LastWork::Attach(1u + worker.index);
	worker.gate.SetNote(&worker.lane.bail);
	// The GPU thread forks every few hundred microseconds inside a pass: spin for the next job.
	while (worker.gate.TakeJob(std::chrono::microseconds(500))) {
		Common::t_stall_point = &worker.gate;
		RunJob(worker);
		Common::t_stall_point = nullptr;
		worker.gate.FinishJob();
	}
}

void DrawForker::RunJob(Worker& worker) {
	auto&      shadow    = *worker.shadow;
	auto&      scheduler = m_renderer.GetCommandScheduler();
	auto&      capture   = scheduler.ForkCapture(worker.index);
	auto&      pipelines = m_renderer.GetPipelineCache();
	auto&       tables   = m_renderer.GetBufferCache();
	const auto& buffers  = tables;
	const auto  job      = worker.job;
	const auto  total    = static_cast<uint32_t>(job.commands.size());
	auto&       m_lane          = worker.lane;
	auto&       m_draw          = worker.draw;
	auto&       m_feed          = worker.feed;
	auto&       m_stop          = worker.stop;
	auto&       m_draws_done    = worker.draws_done;
	auto&       m_capture_begin = worker.capture_begin;
	auto&       m_capture_end   = worker.capture_end;
	auto&       m_stop_reason   = worker.stop_reason;
	auto&       m_lane_cx_writes = worker.lane_cx_writes;

	t_fork          = &m_lane;
	t_fork_executor = &m_renderer.GetForkExecutor(worker.index);
	t_image_lane    = worker.index + 1u;
	HW::g_context_register_writes = job.cx_writes + 1u;
	m_lane.bail     = nullptr;
	m_stop_reason   = nullptr;
	m_draws_done    = 0;
	t_fork_executor->BeginForkTemplates();
	capture.Begin(static_cast<VkCommandBuffer>(scheduler.Current().Handle()));
	m_capture_begin = capture.Mark();
	worker.noted_begin = worker.noted_end = LastWork::Position();

	uint32_t offset     = job.begin;
	uint32_t skip_draws = job.skip_draws;
	bool     feeding    = false;
	if (job.timed) [[unlikely]] {
		worker.times.began = Nanoseconds(std::chrono::steady_clock::now());
	}
	while (offset < job.end) {
		if (m_lane.bail != nullptr || g_fork_abandoned.load(std::memory_order_acquire)) [[unlikely]] {
			// The GPU thread went on during a wait outside a draw, or gave this worker up: the packets may be
			// gone, too.
			m_stop_reason = m_lane.bail != nullptr ? std::exchange(m_lane.bail, nullptr) : "given up";
			break;
		}
		const auto* packet    = job.commands.data() + offset;
		const auto  remaining = total - offset;
		const auto  header    = packet[0];
		const auto  opcode    = (header >> 8u) & 0xffu;
		const auto  kind      = Classify(packet, remaining);
		if (job.timed && worker.times.first == 0) [[unlikely]] {
			if (kind.kind == Kind::Draw && skip_draws == 0) {
				worker.times.first = Nanoseconds(std::chrono::steady_clock::now());
			} else {
				worker.times.packets++;
			}
		}
		if (kind.kind == Kind::End) {
			m_stop_reason = skip_draws != 0 ? "packet before its part" : "packet";
			break;
		}
		if (kind.kind == Kind::Register || kind.kind == Kind::State) {
			const auto handled = g_cp_op_func[opcode](shadow, header, packet + 1, remaining, total) + 1;
			EXIT_IF(handled != kind.dw);
			if (m_lane.old_tables.Undrawn()) [[unlikely]] {
				NoteRegisters(m_lane.old_tables, opcode, packet, kind.dw);
			}
		} else if (kind.kind == Kind::RegisterIndirect) {
			// As the speculation walk reads the table: from the backing, and at its guest address only in memory
			// that has none and that the card does not hold (a fault on this thread would wait for the GPU thread,
			// which waits for this one). Bytes the card wrote are not in the backing yet: nothing else notices
			// the old ones, and they become the GPU thread's registers at the join (see TableCheck).
			const auto address = (static_cast<uint64_t>(packet[1]) & 0xfffffffcu) |
			                     (static_cast<uint64_t>(packet[2]) << 32u);
			const auto count   = packet[4] & 0x3fffu;
			if (count != 0) {
				thread_local std::vector<uint32_t> pairs;
				pairs.resize(size_t {count} * 2u);
				const auto bytes = pairs.size() * sizeof(uint32_t);
				// (In front of the worker's own part the GPU thread reads these tables, and counts them.)
				const auto gt_place = m_lane.gt_tables.Here();
				if (m_lane.gt_tables.On() && skip_draws == 0) [[unlikely]] {
					m_lane.gt_tables.Note(GtStops::Registers, address, bytes, m_draws_done);
				}
				using Newest     = BufferCache::NewestBytes;
				auto       newest = Newest::InMemory;
				OldTables::Use use {.kind = OldTables::Registers, .space = SpaceOf(opcode), .words = pairs.data(),
				                    .backing_writes = LibKernel::Memory::BackingWriteGeneration()};
				use.reads[0] = {address, static_cast<uint32_t>(pairs.size()), 0};
				if (address != 0 && TableCheck()) {
					newest = tables.FindNewestBytesForked(address, bytes);
				} else if (address != 0 && TableCount()) {
					newest = tables.LookAtTable(OldTables::Registers, &m_lane.old_tables, std::span(use.reads).first(1));
				}
				if (newest == Newest::OnTheCard && TableCheck()) {
					m_stop_reason = skip_draws != 0 ? "card-written table before its part" : "card-written table";
					m_lane.gt_tables.Rollback(gt_place); // (The GPU thread reads it.)
					break;
				}
				bool read = address != 0 && LibKernel::Memory::TryReadBacking(address, pairs.data(), bytes);
				if (!read && address != 0 && TableCheck() && newest == Newest::InMemory && m_lane.bail == nullptr &&
				    LibKernel::Memory::TryReadUnbacked(address, pairs.data(), bytes)) {
					tables.GetOldTables().Count(OldTables::Registers, OldTables::Unbacked);
					read = true;
				}
				if (!read || m_lane.bail != nullptr || !IndirectRegistersKnown(opcode, pairs)) {
					m_stop_reason = m_lane.bail != nullptr ? std::exchange(m_lane.bail, nullptr)
					                : skip_draws != 0      ? "register table before its part"
					                                       : "register table";
					m_lane.gt_tables.Rollback(gt_place);
					break;
				}
				m_lane.old_tables.Overwritten(use.space, pairs);
				if (newest == Newest::OnTheCard) [[unlikely]] {
					tables.KeepOldTable(use, &m_lane.old_tables);
				}
				const auto                    copy = reinterpret_cast<uint64_t>(pairs.data());
				const std::array<uint32_t, 4> body {static_cast<uint32_t>(copy), static_cast<uint32_t>(copy >> 32u),
				                                    packet[3], packet[4]};
				(void)g_cp_op_func[opcode](shadow, header, body.data(), kind.dw, kind.dw);
			}
		} else if (kind.kind == Kind::Draw && skip_draws != 0) {
			skip_draws--;
		} else if (kind.kind == Kind::Draw) {
			if (g_fork_stop.load(std::memory_order_acquire)) {
				m_stop_reason = "stopped";
				break;
			}
			const auto mark       = capture.Mark();
			const auto count_mark = m_lane.draw_counts.Here();
			const auto old_mark   = m_lane.old_tables.Here();
			const auto gt_mark    = m_lane.gt_tables.Here();
			if (m_feed != nullptr && !feeding) {
				// The feed walks from this draw to the end of the job, on the registers as they are here.
				const std::array<DrawSpeculator::Cursor, 1> stack {{{job.commands.first(job.end), offset}}};
				m_feed->Restart(shadow, stack);
				feeding = true;
			}
			auto* const fed = feeding ? m_feed->Take(packet) : nullptr;
			if (fed != nullptr) {
				m_fed.fetch_add(1, std::memory_order_relaxed);
				t_speculated_draw = fed;
			} else {
				m_draw.backing_writes = LibKernel::Memory::BackingWriteGeneration();
				m_draw.read_epoch     = m_renderer.CurrentBdaEpoch();
				m_draw.read_after     = 0;
				if (!pipelines.SpeculateGraphicsPrograms(shadow.m_ctx, shadow.m_sh_ctx, shadow.m_ucfg, buffers,
				                                         m_draw)) {
					if (feeding) {
						m_feed->Release(nullptr);
					}
					m_stop_reason = "program not ready";
					break;
				}
				// Read just now, for this very draw.
				m_draw.reads_current        = true;
				m_draw.global_reads_current = true;
				t_speculated_draw           = &m_draw;
			}
			const auto left = [&m_lane] {
				return m_lane.bail != nullptr || g_fork_abandoned.load(std::memory_order_acquire);
			};
			// Were its vertex tables read without the card's bytes, the draw would show wrong triangles: the GPU
			// thread, which reads them once the card is done, makes it (KYTY_FORK_VERTEX_CHECK=1).
			const bool old_tables = !left() && PipelineCache::VertexTableCheck() && PipelineCache::HasOldVertexTables(*t_speculated_draw);
			if (left() || old_tables) [[unlikely]] {
				// The GPU thread went on while this draw's programs were looked up. That lookup reads guest
				// memory and takes locks, so it can wait, and it runs before the draw's own guards. The game may
				// have reused the packet since: the handler below would read and check whatever is there now
				// (#50, test 3: "Not implemented ((flags & ~0x20u) != 0)" on this thread after a fight).
				t_speculated_draw = nullptr;
				if (feeding) {
					m_feed->Release(fed);
				}
				capture.Rollback(mark);
				m_stop_reason = m_lane.bail != nullptr ? std::exchange(m_lane.bail, nullptr)
				                : old_tables           ? "card-written vertex table"
				                                       : "given up";
				break;
			}
			if (m_lane.gt_tables.On()) [[unlikely]] {
				const auto& read = t_speculated_draw->prepared.vertex_tables;
				for (uint32_t i = 0; i < read.count; i++) {
					m_lane.gt_tables.Note(GtStops::Vertices, read.reads[i].address, read.reads[i].dwords * sizeof(uint32_t), m_draws_done);
				}
				const auto& shader = t_speculated_draw->read_set;
				for (uint32_t i = 0; i < shader.count; i++) {
					m_lane.gt_tables.Note(GtStops::Shaders, shader.ranges[i].address, shader.ranges[i].size, m_draws_done);
				}
			}
			try {
				const auto handled = g_cp_op_func[opcode](shadow, header, packet + 1, remaining, total) + 1;
				EXIT_IF(handled != kind.dw);
			} catch (const ForkBailSignal&) {
				m_renderer.GetForkExecutor(worker.index).AbortForkDraw();
			}
			t_speculated_draw = nullptr;
			if (feeding) {
				m_feed->Release(fed);
			}
			if (m_lane.bail != nullptr) {
				capture.Rollback(mark);
				m_lane.draw_counts.Rollback(count_mark);
				m_lane.old_tables.Rollback(old_mark);
				m_lane.gt_tables.Rollback(gt_mark);
				m_stop_reason = m_lane.bail;
				m_lane.bail   = nullptr;
				break;
			}
			m_draws_done++;
			m_lane.old_tables.Drawn();
			// (A draw given up above has left its note behind: the part ends before it.)
			worker.noted_end = LastWork::Position();
		}
		offset += kind.dw;
	}
	if (feeding) {
		m_feed->Halt();
	}
	m_stop        = offset;
	m_capture_end = capture.Mark();
	capture.End();
	m_lane_cx_writes = HW::g_context_register_writes + 1u;
	if (job.timed) [[unlikely]] {
		worker.times.ended = Nanoseconds(std::chrono::steady_clock::now());
	}
	t_fork          = nullptr;
	t_fork_executor = nullptr;
	t_image_lane    = 0;
}

} // namespace Libs::Graphics
