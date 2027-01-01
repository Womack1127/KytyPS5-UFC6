// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// What the streams of fork_tables_tests and fork_vertex_tests have in common (included behind cardMemory.inc, in a namespace
// without a name): the steps of the card and the game between two runs, workers that are held up, and the counts.

struct Step { // Of a compute step in front of a run.
	enum What : uint32_t { Write, Download, DownloadWithCommands, Arrive, Store, Label, GameWrites } what = Write;
	uint32_t              word = 0;
	std::vector<uint32_t> values {}; // What is written. (The others: the page of `word`.)
	uint32_t              before = 0, after = 0; // Write: words around them that its binding covers, too.
};
// Behind the last step of a frame: the commands are submitted, and the next frame begins.
void DoSteps(BufferCache& buffers, const std::vector<Step>& steps) {
	for (const auto& step: steps) {
		const auto address = g_memory.Address(step.word);
		switch (step.what) {
			case Step::Write: buffers.CardWrites(address, step.values, step.before, step.after); break;
			case Step::Store: buffers.CardStores(address, step.values.at(0)); break;
			case Step::Label: buffers.LabelWrite(address, step.values.at(0)); break;
			case Step::GameWrites: buffers.GameWrites(address, step.values.at(0)); break;
			case Step::Download: buffers.StartDownload(address, 4u, true); break;
			case Step::DownloadWithCommands: buffers.StartDownload(address, 4u, false); break;
			case Step::Arrive:
				(void)buffers.Arrives();
				buffers.PruneInFlight(); // (As the next question for any bytes does. In a window it would drop the workers.)
				break;
		}
	}
	buffers.EndTick();
	buffers.TickFrame();
}
// The frames behind a stream, until nothing kept can still be waiting.
void FramesBehind(BufferCache& buffers, bool read_later) {
	if (read_later) {
		buffers.DownloadAll();
	}
	while (buffers.Arrives()) {
	}
	for (uint32_t frame = 0; frame < 64; frame++) {
		buffers.TickFrame();
	}
}

// As the emulator: the values of these registers are thrown away (HwShIgnoreShaderRegister in pm4Handlers.cpp), and compute
// registers are no part of a draw. (Every test register below 8 but these two is.)
constexpr bool NoDrawLooksAt(uint32_t reg) {
	return reg == Pm4::SPI_SHADER_PACE_ID_PS || reg == Pm4::SPI_GRAPHICS_SHADER_CONTROL_PS || (reg >= 0x200u && reg < 0x280u);
}

uint32_t          g_hold_ms = 0;        // "hold": for how long,
std::atomic<int>  g_hold_at {-1};       // and at which look at this a worker is held up. Counts down; below 0: none.

void MaybeHold() {
	if (g_hold_at.load(std::memory_order_relaxed) >= 0 && g_hold_at.fetch_sub(1) == 0) {
		std::this_thread::sleep_for(std::chrono::milliseconds(g_hold_ms));
	}
}

// The counts of the log's "old-bytes:" line (OldTables::Result), for one kind of table.
struct Counts {
	uint64_t changed = 0, same = 0, never_arrived = 0, unsure = 0, not_kept = 0, looked_at = 0, not_looked_at = 0;

	static Counts Of(const BufferCache& buffers, uint32_t kind) {
		return {.changed       = buffers.Counted(kind, 0),
		        .same          = buffers.Counted(kind, 1),
		        .never_arrived = buffers.Counted(kind, 2),
		        .unsure        = buffers.Counted(kind, 3),
		        .not_kept      = buffers.Counted(kind, 4),
		        .looked_at     = buffers.Counted(kind, 5),
		        .not_looked_at = buffers.Counted(kind, 6)};
	}
	[[nodiscard]] uint64_t Known() const { return changed + never_arrived; }
	[[nodiscard]] uint64_t NotKnown() const { return never_arrived + unsure + not_kept + not_looked_at; }
	[[nodiscard]] uint64_t All() const { return changed + same + NotKnown() + looked_at; }
	void                   Add(const Counts& o) {
        changed += o.changed;
        same += o.same;
        never_arrived += o.never_arrived;
        unsure += o.unsure;
        not_kept += o.not_kept;
        looked_at += o.looked_at;
        not_looked_at += o.not_looked_at;
	}
	[[nodiscard]] std::string Text() const {
		return "changed=" + std::to_string(changed) + " same=" + std::to_string(same) + " never-arrived=" + std::to_string(never_arrived) +
		       " unsure=" + std::to_string(unsure) + " not-kept=" + std::to_string(not_kept) + " not-looked-at=" + std::to_string(not_looked_at);
	}
};

// Behind a stream: whether a worker was held up (by the computer, or by "hold"), so that a join did not wait for all of its
// draws. One that a join gave up is waited for: it still uses this stream.
bool WaitForLateWorkers(DrawForker& forker) {
	bool late = forker.m_left != 0 || forker.m_revoked != 0 || forker.m_off;
	for (const auto& [name, count]: forker.m_stats.reasons) {
		late = late || (name != nullptr && (std::string_view(name) == "stopped" || std::string_view(name) == "given up"));
	}
	for (auto& worker: forker.m_workers) {
		while (worker.away && worker.outcome == ForkWorkerGate::Outcome::Lost) {
			if (worker.gate.m_job.load(std::memory_order_acquire) == ForkWorkerGate::JobDone) {
				worker.outcome = ForkWorkerGate::Outcome::Left; // (Its thread ends as any other.)
			}
			std::this_thread::yield();
		}
	}
	// (A worker that was lost turns the fork off until the game ends. Here it is back, and the next stream is another game.)
	g_fork_abandoned = false;
	return late;
}
