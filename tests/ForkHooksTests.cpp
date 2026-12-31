// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Multi-thread rendering on made-up command streams, with the engine's own code: drawForker.cpp as it is, and the packet
// loop, the fork's part of it, TriggerEvent, the table of the packet handlers and the handlers of indexed draws, NOPs and
// events cut out of graphicsRun.cpp, pm4Dispatch.cpp and pm4Handlers.cpp at build time (forkHooks/cut.cmake). Around them stands forkHooks/engine.h in place of the renderer. Each stream is
// run without the fork first: the same draws must come out, with the same arguments and registers, in the same order.
// The counters behind the log's "fork-runs:" line are held against what the stream was made of, and the notes of the last
// work (lastWork.h) against the draws that came out: each once, in the card's order, and none that a worker did for nothing.
// All of it once more with KYTY_GT_WHERE on: then the "gt-fork:" and "gt-fork2:" lines count (forkGains.h), and nothing else may change.
//   fork_hooks_tests [<KYTY_FORK_DRAWS value, default 3>] [<random streams, default 150>] [<KYTY_FORK_MORE_PACKETS value>]
//   fork_hooks_tests bench <draws a run> <register packets a draw> <0: only the first draw changes state, 1: every one,
//                          2: as 1, and each draw has a debug marker and an event the engine ignores in front>
//   fork_hooks_tests bench <draws a run> <register packets a draw> <other packets a draw> <nop|data|push|event|index|auto>
//                          those between the registers: plain NOPs, user-data markers, debug markers, ignored events,
//                          SET_UCONFIG_REG_INDEX, draws without an index buffer (they end a run)
#include "engine.h"

#include <condition_variable>
#include <random>
#include <set>
#include <utility>
#define private public // The test reads the forker's counters.
#include "graphics/guest_gpu/command_processor/drawForker.cpp"
#undef private

namespace Libs::Graphics {

CommandProcessor::~CommandProcessor() = default;
static thread_local Pm4Execution* g_current_execution = nullptr;
static std::set<const uint32_t*>  g_waited;

// The handlers of the packets whose own work does not matter here.
uint32_t CpSetShaderReg(CommandProcessor& cp, uint32_t header, const uint32_t* b, uint32_t, uint32_t, bool) {
	cp.m_sh_ctx.reg[b[0] % 8u] = b[1];
	return KYTY_PM4_LEN(header) - 1u;
}

uint32_t Length(uint32_t header) { return KYTY_PM4_LEN(header) - 1u; }
void     EndPass(CommandProcessor& cp) {
    auto& buffer = cp.CurrentBuffer();
    EXIT_IF(t_fork != nullptr);
    if (buffer.rendering) {
        ForkNote("pass end");
        buffer.rendering = false;
    }
}
uint32_t SetSh(CommandProcessor& cp, uint32_t h, const uint32_t* b, uint32_t, uint32_t) { return CpSetShaderReg(cp, h, b, 0, 0, false); }
uint32_t SetCx(CommandProcessor& cp, uint32_t h, const uint32_t* b, uint32_t, uint32_t) {
	cp.m_ctx.reg[b[0] % 8u] = b[1];
	HW::g_context_register_writes++;
	return Length(h);
}
uint32_t SetUc(CommandProcessor& cp, uint32_t h, const uint32_t* b, uint32_t, uint32_t) {
	cp.m_ucfg.value = b[1];
	return Length(h);
}
uint32_t SetShTable(CommandProcessor& cp, uint32_t h, const uint32_t* b, uint32_t, uint32_t) {
	const auto* pairs = reinterpret_cast<const uint32_t*>(b[0] | (uint64_t {b[1]} << 32u));
	for (uint32_t i = 0; i < (b[3] & 0x3fffu); i++) {
		cp.m_sh_ctx.reg[pairs[i * 2u] % 8u] = pairs[i * 2u + 1u];
	}
	return Length(h);
}
uint32_t IndexType(CommandProcessor& cp, uint32_t h, const uint32_t* b, uint32_t, uint32_t) {
	cp.m_index_type_and_size = b[0];
	return Length(h);
}
uint32_t IndexBase(CommandProcessor& cp, uint32_t h, const uint32_t* b, uint32_t, uint32_t) {
	cp.m_index_base_addr = b[0] | (uint64_t {b[1]} << 32u);
	return Length(h);
}
uint32_t Instances(CommandProcessor& cp, uint32_t h, const uint32_t* b, uint32_t, uint32_t) {
	cp.m_num_instances = b[0];
	return Length(h);
}
uint32_t Pass(CommandProcessor&, uint32_t h, const uint32_t*, uint32_t, uint32_t) { return Length(h); }
uint32_t Breaks(CommandProcessor& cp, uint32_t h, const uint32_t*, uint32_t, uint32_t) {
	EndPass(cp);
	return Length(h);
}
// Stops the execution the first time, as a wait for a value that is not there yet.
uint32_t Wait(CommandProcessor&, uint32_t h, const uint32_t* b, uint32_t, uint32_t) {
	if (g_waited.insert(b).second) {
		g_current_execution->m_suspended = true;
	}
	return Length(h);
}
uint32_t CallBuffer(CommandProcessor&, uint32_t h, const uint32_t* b, uint32_t, uint32_t) {
	g_current_execution->m_next_buffer = {reinterpret_cast<const uint32_t*>(b[0] | (uint64_t {b[1]} << 32u)), b[2] >> 1u};
	g_current_execution->m_chain       = (b[2] & 1u) != 0;
	return Length(h);
}

// (constexpr: the engine makes its tables at compile time.)
constexpr auto CpOpSetShaderReg = SetSh;
constexpr auto CpOpSetContextReg = SetCx;
constexpr auto CpOpSetUconfigReg = SetUc;
constexpr auto CpOpIndirectShRegs = SetShTable;
constexpr auto CpOpIndirectCxRegs = Pass;
constexpr auto CpOpIndirectUcRegs = Pass;
constexpr auto CpOpIndexType = IndexType;
constexpr auto CpOpIndexBase = IndexBase;
constexpr auto CpOpIndexBufferSize = Pass;
constexpr auto CpOpNumInstances = Instances;
constexpr auto CpOpDispatchDirect = Breaks;
constexpr auto CpOpDispatchIndirect = Breaks;
constexpr auto CpOpWaitRegMem32 = Wait;
constexpr auto CpOpWaitRegMem64 = Pass;
constexpr auto CpOpIndirectBuffer = CallBuffer;
constexpr auto CpOpSetBase = Pass;
constexpr auto CpOpClearState = Pass;
constexpr auto CpOpDrawIndirect = Pass;
constexpr auto CpOpDrawIndirectMulti = Pass;
constexpr auto CpOpPfpSyncMe = Pass;
constexpr auto CpOpDrawIndexAuto = Pass;
constexpr auto CpOpCondExec = Pass;
constexpr auto CpOpSetPredication = Pass;
constexpr auto CpOpWriteData = Pass;
constexpr auto CpOpCopyData = Pass;
constexpr auto CpOpEventWriteEop = Pass;
constexpr auto CpOpEventWriteEos = Pass;
constexpr auto CpOpDmaData = Pass;
constexpr auto CpOpRewind = Pass;
constexpr auto CpOpWriteConstRam = Pass;
constexpr auto CpOpDumpConstRam = Pass;
constexpr auto CpOpIncrementCeCounter = Pass;
constexpr auto CpOpIncrementDeCounter = Pass;
constexpr auto CpOpWaitOnCeCounter = Pass;
constexpr auto CpOpWaitOnDeCounterDiff = Pass;
constexpr auto CpOpGetLodStats = Pass;
constexpr auto CpOpDispatchReset = Pass;
constexpr auto CpOpWaitFlipDone = Pass;
constexpr auto CpOpPushMarker = Pass;
constexpr auto CpOpPopMarker = Pass;
constexpr auto CpOpFlip = Pass;
constexpr auto CpOpReleaseMem = Pass;
constexpr auto CpOpContextState = Pass;
constexpr auto CpOpPssr = Pass;


// What the engine's look-ahead keeps its prepared draws in (drawSpeculator.h), for its two functions below. (Everywhere else in this test stands engine.h's.)
struct SpeculatorRing {
	enum SlotState : uint32_t { Free, Writing, Ready, Taken };
	struct Slot {
		std::atomic<uint32_t> state {Free};
		uint64_t              epoch = 0, seq = 0;
	};
	static constexpr uint32_t RingSize = 64;
	Slot* AcquireSlot(uint64_t seq, uint64_t epoch, uint32_t worker);
	void  Skip(uint64_t draws);
	bool  Interrupted(uint64_t epoch) const { return epoch != m_epoch.load(); }
	void  Signal() {
        m_signal.fetch_add(1);
        m_signal.notify_all();
	}
	std::array<Slot, RingSize>           m_ring;
	uint64_t                             m_gpu_seq = 0;
	std::atomic<uint64_t>                m_gpu_next {0}, m_epoch {0}, m_signal {0};
	SkippedDraws                         m_skipped;
	std::array<std::atomic<bool>, 3>     m_waiting {};
	std::array<std::atomic<uint64_t>, 3> m_wake_at {};
};
bool AbFeatureOff() { return false; }
#define FORK_HOOKS_SPECULATOR_RING
#include "fork_hooks_cut.inc"
constinit const std::array<cp_op_parser_func_t, 256>        g_cp_op_func        = MakeOpcodeDispatchTable();
constinit const std::array<cp_op_parser_func_t, Pm4::R_NUM> g_cp_op_custom_func = MakeCustomOpcodeDispatchTable();

// A flush. (TriggerEvent asks for it: the forker must have seen such an event as the end of its run.)
void CommandProcessor::EmitGlobalBarrier(uint32_t) {
	EXIT_IF(m_forker != nullptr && m_forker->m_count_runs && m_forker->RunOpen());
	EndPass(*this);
}

namespace {

void Check(bool condition, const char* text, uint64_t got = 0, uint64_t want = 0) {
	if (!condition) {
		std::fprintf(stderr, "ForkHooksTests: %s (got %llu, want %llu)\n", text, static_cast<unsigned long long>(got),
		             static_cast<unsigned long long>(want));
		std::fflush(stderr);
		std::_Exit(1);
	}
}
void Same(uint64_t got, uint64_t want, const char* text) { Check(got == want, text, got, want); }

uint32_t         g_more = 0;    // KYTY_FORK_MORE_PACKETS: which more packets the runs of the streams hold.
uint64_t         g_worker_multi = 0; // Draws with object ids that stand and that a worker recorded.
bool             g_calm = true; // The GPU thread waits until the workers of a fork have started.
uint32_t         g_gone = 0;    // Of these, so many never start (TestGains).
std::mutex       g_game_lock;   // A lock another thread holds for long.
GuestGpu         g_gpu;
std::atomic<uint64_t> g_unknown_writes {0}; // Draws whose executor did not know the last write (DrawForker::EndLaneTail).
uint64_t         g_gpu_draws = 0; // Draws the GPU thread itself did.
bool             g_measure = false; // KYTY_GT_WHERE

// What a draw does to the state all draws share. Its number is its index count, all else is in its index address.
enum Action : uint32_t { Plain, FirstUse, Write, WorkerCannot, Waits, Actions, Finds = Actions, Searches, Slow, Stuck, Lost, StuckThenLost }; // (The last six: TestGains.)
constexpr uint64_t Address(uint32_t action, uint32_t slot, uint32_t reason, uint32_t arg) {
	return (uint64_t {arg} << 18u) | (uint64_t {reason} << 16u) | (uint64_t {slot} << 8u) | (uint64_t {action} << 4u);
}

template <class T>
uint32_t Hash(const T& regs) {
	uint32_t h = 2166136261u;
	for (const auto r: regs) {
		h = (h ^ r) * 16777619u;
	}
	return h;
}

} // namespace

// As the renderer's: who holds the lock, what only the GPU thread may do, where a worker gives a draw up.
void RenderExecutor::DrawIndex(uint64_t submit_id, CommandBuffer& buffer, const DrawIndexArgs& args) {
	static const char* const Reasons[] = {"image upload", "texture view", "address sync", "written buffer"};
	auto&                    r         = *context;
	const bool               worker    = t_fork != nullptr;
	if (!worker && g_calm && t_fork_quiesce != nullptr) {
		while (r.scheduler.begun.load(std::memory_order_acquire) + g_gone < r.scheduler.posted) {
			std::this_thread::yield();
		}
	}
	const std::unique_lock lock(r.mutex.m, std::defer_lock);
	auto& mutex = const_cast<std::unique_lock<std::recursive_mutex>&>(lock);
	if (!worker && t_fork_quiesce == nullptr) {
		mutex.lock();
	}
	if (!g_calm && args.index_count % 17u == 0) {
		std::this_thread::sleep_for(std::chrono::microseconds(worker ? args.index_count % 40u : args.index_count % 9u));
	}
	// Whoever draws has to know the shader writes in front of it that no barrier stands behind yet: else its own reading gets none.
	auto& own = r.GetRenderExecutor();
	if (g_fork_read_only && own.pending != (worker ? r.scheduler.written_at_fork[t_fork->index] : r.scheduler.written)) {
		g_unknown_writes++;
	}
	const auto     address = reinterpret_cast<uint64_t>(args.index_addr);
	// (In front of every place where a worker gives a draw up: the note is there then and the draw is not.)
	LastWork::Add(LastWork::Draw, args.index_count, address);
	const uint32_t slot    = (address >> 8u) & 63u;
	const auto*    why     = Reasons[(address >> 16u) & 3u];
	const uint32_t arg     = (address >> 18u) & 0x3fffu;
	switch ((address >> 4u) & 15u) {
		case FirstUse:
			if (r.shared.value[slot] == 0) {
				ForkGuard(why);
				r.shared.value[slot] = 1;
			}
			break;
		case Write:
			ForkGuard(why);
			r.shared.value[slot] += arg + 1u;
			own.pending = ++r.scheduler.written;
			break;
		case WorkerCannot:
			if (ForkBailHard("8-bit indices")) {
				return;
			}
			break;
		case Waits:
			if (worker && !g_calm) {
				Common::LockContended("game lock", [] { g_game_lock.lock(); }, [] { g_game_lock.unlock(); });
				g_game_lock.unlock();
				ForkCheckpoint();
			}
			break;
		case Lost: // Longer than ForkWorkerGate::LostAfter, and nobody says that it waits.
			if (worker) {
				std::this_thread::sleep_for(ForkWorkerGate::LostAfter + std::chrono::milliseconds(1500));
			}
			break;
		case StuckThenLost: // At a lock that the test holds, and behind it as Lost, without a look at whether Thread_Gpu went on.
			if (worker) {
				Common::LockContended("game lock", [] { g_game_lock.lock(); }, [] { g_game_lock.unlock(); });
				g_game_lock.unlock();
				std::this_thread::sleep_for(ForkWorkerGate::LostAfter + std::chrono::milliseconds(1500));
			}
			break;
		case Stuck: // At a lock that the test holds.
			if (worker) {
				Common::LockContended("game lock", [] { g_game_lock.lock(); }, [] { g_game_lock.unlock(); });
				g_game_lock.unlock();
				ForkCheckpoint();
			}
			break;
		case Slow:
			if (worker) {
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
			break;
		case Finds:
		case Searches: // As TextureCache::FindImage: the small memory has the picture, or not.
			if (!worker) {
				ForkGuard("image lookup");
				if (((address >> 4u) & 15u) == Searches) {
					ForkSearches();
				}
			}
			break;
		default: break;
	}
	if (!buffer.rendering || buffer.pass != buffer.cx->reg[0]) {
		if (ForkBail("new pass")) {
			return;
		}
		ForkNote("new pass");
		buffer.rendering = true;
		buffer.pass      = buffer.cx->reg[0];
	}
	auto& out = worker ? r.scheduler.capture[t_fork->index].draws : r.scheduler.stream;
	out.push_back({args, submit_id, r.shared.value[slot] + (*static_cast<const volatile uint64_t*>(&r.shared.other) & 0u),
	               Hash(buffer.sh->reg), Hash(buffer.cx->reg), buffer.uc->value, worker});
	if (worker) {
		t_fork->touched_buffers.push_back(&r.shared);
	} else {
		g_gpu_draws++;
	}
}

void GuestGpu::ProcessCommands() {
	m_pending_commands = 0;
	context->shared.other++; // (Under a worker's eyes, were the window not dropped before.)
}

namespace {

// The newest draws of the card's command stream are the newest notes, as far back as both go.
uint64_t g_notes_compared = 0, g_notes_of_workers = 0;
void CompareNotes(const std::vector<Recorded>& stream) {
	const auto& lane  = LastWork::g_lanes[0];
	const auto  next  = lane.next.load(std::memory_order_relaxed);
	size_t      left  = stream.size();
	const auto  equal = [&](const LastWork::Note& note) {
        const auto& draw = stream[--left];
        Same(note.key.load(std::memory_order_relaxed), draw.args.index_count, "the note of another draw");
        Same(note.vertex.load(std::memory_order_relaxed), reinterpret_cast<uint64_t>(draw.args.index_addr), "a note's second key");
        Same(note.what.load(std::memory_order_relaxed), LastWork::Draw, "a note's kind");
        g_notes_compared++;
	};
	for (auto i = next; i-- > 0 && i + LastWork::RingSize > next && left != 0;) {
		const auto& note = lane.notes[i % LastWork::RingSize];
		if ((note.what.load(std::memory_order_relaxed) & 0xffu) != LastWork::Spliced) {
			equal(note);
			continue;
		}
		const auto  part   = note.vertex.load(std::memory_order_relaxed);
		const auto& worker = LastWork::g_lanes[1u + (part >> 32u)];
		for (auto k = static_cast<uint32_t>(part); k-- > 0;) {
			const auto at = note.key.load(std::memory_order_relaxed) + k;
			if (at + LastWork::RingSize <= worker.next.load(std::memory_order_relaxed)) {
				return; // Written over since.
			}
			Check(left != 0, "more notes than draws");
			equal(worker.notes[at % LastWork::RingSize]);
			g_notes_of_workers++;
		}
	}
	Check(left == 0 || next >= LastWork::RingSize, "draws without a note", left);
}

// What a stream was made of.
struct Truth {
	std::map<std::string, ForkRuns::Pair> ends;  // Draws: of runs under 25.
	std::array<ForkRuns::Pair, 6>         buckets {};
	std::map<std::string, uint64_t>       other;
	uint64_t                              draws = 0, from25 = 0;

	void Run(uint32_t length, const char* end) {
		if (length == 0) {
			return;
		}
		const uint32_t b = length < 2 ? 0u : length < 8 ? 1u : length < 24 ? 2u : length < 32 ? 3u : length < 64 ? 4u : 5u;
		buckets[b].runs++;
		buckets[b].draws += length;
		ends[end].runs++;
		(length > 24 ? from25 : ends[end].draws) += length;
		draws += length;
	}
	void Add(const Truth& t) {
		for (const auto& [name, pair]: t.ends) {
			ends[name].runs += pair.runs;
			ends[name].draws += pair.draws;
		}
		for (size_t i = 0; i < buckets.size(); i++) {
			buckets[i].runs += t.buckets[i].runs;
			buckets[i].draws += t.buckets[i].draws;
		}
		for (const auto& [name, n]: t.other) {
			other[name] += n;
		}
		draws += t.draws;
		from25 += t.from25;
	}
};

struct Stream {
	std::vector<uint32_t>                w;
	Truth                                truth;
	std::vector<std::unique_ptr<Stream>> called;
	uint32_t                             open = 0; // Draws of the run that is being written.

	void Put(uint32_t header, std::initializer_list<uint32_t> body = {}) {
		w.push_back(header);
		w.insert(w.end(), body);
		w.resize(w.size() + KYTY_PM4_LEN(header) - 1u - body.size(), 0u);
	}
	void Draw(uint32_t action, uint32_t slot, uint32_t reason, uint32_t arg) {
		static uint32_t number  = 0;
		const auto      address = Address(action, slot, reason, arg);
		number++;
		if (number % 5u == 0) {
			Put(0xc0002a00u, {1u});
			Put(0xc0033500u, {0xffffffffu, static_cast<uint32_t>(address / 4u), number, 0u});
		} else {
			Put(0xc0042700u, {0xffffffffu, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32u), number, 0u});
		}
		open++;
	}
	void MultiInstanced(uint32_t action, uint32_t slot, uint32_t instances) {
		static uint32_t number  = 1u << 24u;
		const auto      address = Address(action, slot, 0, number % 1000u);
		Put(0xc0073a00u, {number++, static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32u),
		                  std::max(instances, 1u), 0x1000u, 0x2u, instances, 0x80u});
	}
	void EndRun(const char* name) {
		truth.Run(open, name);
		open = 0;
	}
};

struct Ender {
	const char*             name;
	uint32_t                header;
	std::array<uint32_t, 3> body {};
};
alignas(8) uint64_t g_occlusion[32]; // Where the game wants an occlusion counter.
const uint64_t OcclusionAt = reinterpret_cast<uint64_t>(g_occlusion);
constexpr uint32_t H(uint32_t length, uint32_t opcode, uint32_t r = 0) { return KYTY_PM4(length, opcode, r); }
// Every packet that ends a run, but for a call of another buffer (TestBuffers).
const Ender Enders[] = {
    {"dispatch", H(5, Pm4::IT_DISPATCH_DIRECT), {1}},
    {"dispatch-indirect", H(3, Pm4::IT_DISPATCH_INDIRECT), {1}},
    {"cs-flush", H(2, Pm4::IT_EVENT_WRITE), {0x407}},
    {"gs-flush", H(2, Pm4::IT_EVENT_WRITE), {0x40f}},
    {"ps-flush", H(2, Pm4::IT_EVENT_WRITE), {0x410}},
    {"cbdb-flush", H(2, Pm4::IT_EVENT_WRITE), {0x716}},
    {"cb-flush", H(2, Pm4::IT_EVENT_WRITE), {0x031}},
    {"db-flush", H(2, Pm4::IT_EVENT_WRITE), {0x72a}},
    {"db-meta-flush", H(2, Pm4::IT_EVENT_WRITE), {0x72c}},
    {"cb-meta-flush", H(2, Pm4::IT_EVENT_WRITE), {0x72e}},
    {"occlusion-query", H(4, Pm4::IT_EVENT_WRITE), {0x139, static_cast<uint32_t>(OcclusionAt), static_cast<uint32_t>(OcclusionAt >> 32u)}},
    {"event-eop", 0xc0044700u},
    {"event-eos", 0xc0034802u},
    {"release-mem", 0xc0061060u},
    {"acquire-mem", 0xc0055800u},
    {"draw-auto", 0xc0012d00u, {3}},
    {"draw-indirect", 0xc0032400u},
    {"draw-index-indirect", 0xc0032500u},
    {"draw-indirect-multi", 0xc0082c00u},
    {"draw-index-indirect-multi", 0xc0083800u},
    {"set-base", H(4, Pm4::IT_SET_BASE), {1}},
    {"clear-state", 0xc0001200u},
    {"context-state", H(3, Pm4::IT_NOP, Pm4::R_CONTEXT_STATE)},
    {"reset", H(2, Pm4::IT_NOP, Pm4::R_DISPATCH_RESET)},
    {"write-data", H(5, Pm4::IT_WRITE_DATA)},
    {"copy-data", H(6, Pm4::IT_COPY_DATA)},
    {"dma-data", H(7, Pm4::IT_DMA_DATA)},
    {"lod-stats", H(5, Pm4::IT_GET_LOD_STATS)},
    {"write-const-ram", H(4, Pm4::IT_WRITE_CONST_RAM)},
    {"dump-const-ram", H(5, Pm4::IT_DUMP_CONST_RAM)},
    {"wait-reg", H(7, Pm4::IT_WAIT_REG_MEM)},
    {"wait-reg-64", H(9, Pm4::IT_WAIT_REG_MEM_64)},
    {"wait-ce", H(2, Pm4::IT_WAIT_ON_CE_COUNTER)},
    {"wait-de", H(2, Pm4::IT_WAIT_ON_DE_COUNTER_DIFF)},
    {"count-ce", H(2, Pm4::IT_INCREMENT_CE_COUNTER)},
    {"count-de", H(2, Pm4::IT_INCREMENT_DE_COUNTER)},
    {"wait-flip", 0xc0051018u},
    {"pfp-sync", 0xc0004200u},
    {"rewind", 0xc0005900u},
    {"cond-exec", H(5, Pm4::IT_COND_EXEC)},
    {"set-predication", H(4, Pm4::IT_SET_PREDICATION)},
    {"predicated", H(5, Pm4::IT_DISPATCH_DIRECT) | 1u},
    {"predicated", 0xc0042701u},
    {"flip", 0xc004105cu},
    {"flip-marker", H(6, Pm4::IT_NOP), {0x68750777u}},
    {"flip-marker", H(6, Pm4::IT_NOP), {0x68750778u}},
    {"flip-marker", H(8, Pm4::IT_NOP), {0x68750781u}},
    {"unknown-marker", H(4, Pm4::IT_NOP), {0x68750010u}},
    {"pssr", H(20, Pm4::IT_NOP, Pm4::R_PSSR)},
};
const Ender& Named(const char* name) {
	return *std::find_if(std::begin(Enders), std::end(Enders), [name](const Ender& e) { return std::strcmp(e.name, name) == 0; });
}

const uint32_t Table[2] = {3, 77};

void PutEnder(Stream& s, const Ender& ender) {
	s.EndRun(ender.name);
	s.w.push_back(ender.header);
	for (uint32_t i = 0; i + 1u < KYTY_PM4_LEN(ender.header); i++) {
		s.w.push_back(i < ender.body.size() ? ender.body[i] : 0u);
	}
	if (std::strncmp(ender.name, "draw-", 5) == 0) {
		s.truth.other[ender.name]++;
	}
}

// `rate`: one draw in so many does something to the shared state (0: none).
void PutRun(Stream& s, std::mt19937& random, uint32_t draws, uint32_t rate, bool first_changes) {
	const auto pick = [&random](uint32_t n) { return static_cast<uint32_t>(random() % n); };
	for (uint32_t i = 0; i < draws; i++) {
		for (auto n = pick(3); n != 0; n--) {
			s.Put(KYTY_PM4(3, Pm4::IT_SET_SH_REG, 0u), {pick(8), static_cast<uint32_t>(random())});
		}
		switch (pick(24)) {
			case 0: s.Put(KYTY_PM4(3, Pm4::IT_SET_CONTEXT_REG, 0u), {1u + pick(7), pick(4)}); break;
			case 1: s.Put(0xc0002f00u, {1u + pick(5)}); break;
			case 2: s.Put(0xc0012600u, {0u, pick(4) << 8u}); break;
			case 3: s.Put(KYTY_PM4(3, Pm4::IT_SET_UCONFIG_REG_INDEX, 0u), {0u, pick(9)}); break;
			case 4: s.Put(KYTY_PM4(2, Pm4::IT_EVENT_WRITE, 0u), {0x0eu}); break;
			case 5: s.Put(0xc0061050u); break;
			case 6: s.Put(KYTY_PM4(4, Pm4::IT_NOP, 0u), {0x68750004u}); break;
			case 7: s.w.push_back(0x80000000u); break;
			case 9: s.Put(H(4, Pm4::IT_NOP), {0x1234u}); break;
			case 10: s.Put(H(4, Pm4::IT_NOP), {0x6875000du}); break;
			case 11: s.Put(H(6, Pm4::IT_NOP, Pm4::R_PUSH_MARKER)); break;
			case 12: s.Put(H(2, Pm4::IT_EVENT_WRITE), {std::array {0x0du, 0x12u, 0x17u, 0x18u, 0x19u, 0x1au, 0x1bu, 0x38u, 0x3au}[pick(9)]}); break;
			case 8: {
				const auto at = reinterpret_cast<uint64_t>(Table);
				s.Put(KYTY_PM4(5, Pm4::IT_SET_SH_REG_INDIRECT, 0u), {static_cast<uint32_t>(at), static_cast<uint32_t>(at >> 32u), 0u, 1u});
				break;
			}
			default: break;
		}
		if (rate != 0 && pick(150) == 0) {
			s.Put(KYTY_PM4(3, Pm4::IT_SET_CONTEXT_REG, 0u), {0u, pick(3)}); // Another pass, inside the run.
		}
		if ((g_more & 2u) != 0 && pick(6) == 0) {
			s.Put(0xc0055800u);
		}
		if ((g_more & 1u) != 0 && pick(4) == 0) {
			s.MultiInstanced(i == 0 && first_changes ? Write : rate != 0 && pick(rate) == 0 ? 1u + pick(Actions - 1u) : Plain,
			                 pick(64), pick(4));
			s.open++;
			continue;
		}
		const auto action = i == 0 && first_changes ? Write : rate != 0 && pick(rate) == 0 ? 1u + pick(Actions - 1u) : Plain;
		s.Draw(action, pick(64), pick(4), pick(1000));
	}
}

struct Player {
	RenderContext                                                context;
	CommandProcessor                                             cp {context, 0};
	Truth                                                        truth;
	std::vector<std::pair<const uint32_t*, uint32_t>>            unused;
	uint64_t                                                     numbered = 0;
	std::unique_ptr<ForkGains::Counts>                           before; // The counters of the "gt-fork:" lines when this player began.

	explicit Player(bool fork) {
		GtWhere::t_on = g_measure && fork;
		t_fork_dropped_at = 0;
		before        = std::make_unique<ForkGains::Counts>(g_fork_gains.Read());
		if (fork) {
			cp.m_forker = std::make_unique<DrawForker>(context, 0);
		}
		cp.m_speculator       = std::make_unique<DrawSpeculator>();
		context.scheduler.cmd = {&cp.m_ctx, &cp.m_sh_ctx, &cp.m_ucfg, false, 0};
	}
	// The place of each draw and dispatch packet in the stream, as the look-ahead walk numbers them.
	void Number(std::span<const uint32_t> commands) {
		for (uint32_t offset = 0; offset < commands.size();) {
			const auto header = commands[offset];
			if (header == 0x80000000u) {
				offset++;
				continue;
			}
			const auto opcode = (header >> 8u) & 0xffu;
			if ((header & 1u) == 0 && (IsDrawOpcode(opcode) || IsDispatchOpcode(opcode))) {
				cp.m_speculator->number[commands.data() + offset] = numbered++;
			} else if (opcode == Pm4::IT_INDIRECT_BUFFER) {
				const auto* b = commands.data() + offset + 1u;
				Number({reinterpret_cast<const uint32_t*>(b[0] | (uint64_t {b[1]} << 32u)), b[2] >> 1u});
			}
			offset += KYTY_PM4_LEN(header);
		}
	}
	void Play(std::span<const uint32_t> commands, const Truth& t) {
		g_gpu.context = &context;
		cp.m_speculator->next = numbered;
		cp.m_speculator->number.clear();
		Number(commands);
		g_waited.clear();
		cp.m_submit_id++;
		cp.m_predicate_skip = true;
		g_game_frames++;
		Pm4Execution execution;
		execution.m_buffer_stack.push_back({commands});
		g_current_execution = &execution;
		while (!execution.m_buffer_stack.empty()) {
			execution.m_suspended = false;
			cp.ProcessPm4(execution);
			Check(!cp.m_fork_busy, "the fork outlasts the packet loop");
		}
		Same(cp.m_speculator->next, numbered, "the numbering of the draws");
		truth.Add(t);
		if (cp.m_forker != nullptr) {
			Check(!cp.m_forker->RunOpen() && !cp.m_forker->m_runs.Open(), "a run is open behind a submission");
		}
	}
	[[nodiscard]] uint64_t Gained(ForkGains::Counter counter, uint32_t which = 0) const {
		const auto at = ForkGains::At(counter, which);
		return g_fork_gains.Read().n[at] - before->n[at];
	}
	[[nodiscard]] uint64_t Gained(ForkGains::Counter first, ForkGains::Reason) const { // For all reasons.
		uint64_t sum = 0;
		for (uint32_t i = 0; i < ForkGains::Reasons; i++) {
			sum += Gained(first, i);
		}
		return sum;
	}
	// The "gt-fork:" lines' counters against what the forker counts itself, and against the stream.
	void CompareGains() {
		const auto& stats = cp.m_forker->m_stats;
		using G           = ForkGains;
		if (!g_measure) {
			const auto now = g_fork_gains.Read();
			Check(now.n == before->n && now.rests == before->rests && now.began == before->began && now.first == before->first, "counts although KYTY_GT_WHERE is off");
			Check(cp.m_forker->m_gains == nullptr && t_fork_dropped_at == 0, "KYTY_GT_WHERE is off");
			return;
		}
		Check(cp.m_forker->m_gains != nullptr, "KYTY_GT_WHERE is on");
		Same(Gained(G::Hands), stats.forks, "hand-overs");
		Same(Gained(G::KeptDraws), stats.worker_draws, "kept draws");
		Same(Gained(G::RedoneDraws), stats.discarded_draws, "draws done twice");
		Same(Gained(G::DropCount, G::Other), stats.discards, "hand-overs thrown away");
		Same(Gained(G::Keeps) + Gained(G::DropCount, G::Other), stats.forks, "hand-overs that ended");
		const auto lengths = [this](G::Counter first) { return Gained(first) + Gained(first, 1) + Gained(first, 2); };
		Same(lengths(G::LengthHands), stats.forks, "hand-overs by length");
		Same(lengths(G::LengthDrops), stats.discards, "hand-overs thrown away by length");
		Same(lengths(G::LateCount), Gained(G::DropCount, static_cast<uint32_t>(G::NotStarted)), "not started by length");
		Same(lengths(G::LateDraws), Gained(G::DropDraws, static_cast<uint32_t>(G::NotStarted)), "not started by length: draws");
		Check(!DrawForker::Concurrent() || Gained(G::JoinKept) + Gained(G::JoinDropped) == stats.wait_ns, "the waits at the join", Gained(G::JoinKept) + Gained(G::JoinDropped), stats.wait_ns);
		Check(Gained(G::LastWorker) + Gained(G::LastWorker, 1) <= Gained(G::Keeps), "the last worker");
		Same(Gained(G::KeptDraws) + Gained(G::DropDraws, G::Other) + Gained(G::StopDraws, G::Other), Gained(G::HandedDraws), "where the handed draws are");
		Same(Gained(G::DropCount, static_cast<uint32_t>(G::Other)) + Gained(G::StopCount, static_cast<uint32_t>(G::Other)), 0, "a reason without a name");
		Same(Gained(G::NoFirst) + Gained(G::NoSecond) + Gained(G::NoBoth), Gained(G::DropCount, static_cast<uint32_t>(G::NotStarted)), "workers that had not started");
		Check(Gained(G::Ready) <= Gained(G::RedoneDropped) && Gained(G::RedoneDropped) <= Gained(G::RedoneDraws), "ready draws");
		Check(stats.discards2 != 0 || Gained(G::RedoneDropped) == Gained(G::RedoneDraws), "draws done twice without a drop");
		Same(Gained(G::Never) + Gained(G::Never, 1), cp.m_forker->m_revoked, "parts that never began");
		Check(Gained(G::HeldCount) <= Gained(G::DropCount, G::Other), "drops with a worker that is held");
		Check(Gained(G::HeldCount) + Gained(G::AgainTimesAtPart) <= Gained(G::DropCount, G::Other), "second hand-overs");
		std::array<uint64_t, G::Enders> ends {};
		uint64_t                        short_draws = 0;
		for (size_t i = 0; i < ForkRuns::EndNames.size(); i++) {
			const auto& end = truth.ends[ForkRuns::EndNames[i]];
			ends[ForkRuns::EnderOf(static_cast<ForkRuns::End>(i))] += end.runs;
			short_draws += end.draws;
		}
		for (uint32_t i = 0; i < G::Enders; i++) {
			Same(Gained(G::Ended, i), ends[i], G::EnderNames[i]);
		}
		Same(Gained(G::Short) + Gained(G::Shorter) + truth.buckets[0].draws, short_draws, "draws in short runs");
	}
	void Compare(uint64_t gpu_draws) {
		CompareGains();
		const auto& c     = cp.m_forker->m_runs.Get();
		uint64_t    draws = 0, runs = 0;
		for (size_t i = 0; i < c.buckets.size(); i++) {
			Same(c.buckets[i].runs, truth.buckets[i].runs, ForkRuns::BucketNames[i]);
			Same(c.buckets[i].draws, truth.buckets[i].draws, ForkRuns::BucketNames[i]);
			draws += c.buckets[i].draws;
			runs += c.buckets[i].runs;
		}
		uint64_t short_draws = 0;
		for (size_t i = 0; i < c.ends.size(); i++) {
			Same(c.ends[i].runs, truth.ends[ForkRuns::EndNames[i]].runs, ForkRuns::EndNames[i]);
			Same(c.ends[i].draws, truth.ends[ForkRuns::EndNames[i]].draws, ForkRuns::EndNames[i]);
			Same(c.other[i], truth.other[ForkRuns::EndNames[i]], ForkRuns::EndNames[i]);
			short_draws += c.ends[i].draws;
			runs -= c.ends[i].runs;
		}
		Same(runs, 0, "runs by length and by end");
		Same(draws, truth.draws, "draws in runs");
		Same(c.long_draws + c.long_missed, truth.from25, "draws in runs of 25 or more");
		Same(short_draws + c.long_draws + c.long_missed, draws, "the parts of the draws in runs");
		Same(c.kept, cp.m_forker->m_stats.worker_draws, "draws kept from workers");
		Check(c.could_fork <= c.long_draws, "could-fork", c.could_fork, c.long_draws);
		// (Draws of the kinds this executor does not model are not in gpu_draws.)
		Same(draws - c.kept + truth.other["draw-multi-instanced"], gpu_draws, "draws the GPU thread did");
	}
};

// Runs the streams in that order, without the fork and with it.
void TestStreams(const std::vector<Stream>& streams, const std::vector<uint32_t>& order, bool same_address = false) {
	static std::vector<uint32_t> buffer(200000);
	Player                       alone(false);
	Player                       player(true);
	for (auto* p: {&alone, &player}) {
		g_gpu_draws = 0;
		for (const auto i: order) {
			std::span<const uint32_t> commands(streams[i].w);
			if (same_address) {
				std::copy(commands.begin(), commands.end(), buffer.begin());
				commands = std::span<const uint32_t>(buffer).first(commands.size());
			}
			if (p == &player) {
				// The counters start anew every 5 seconds (TestInterval). Compare wants them for all of the streams, which
				// take longer than that where a sleep of microseconds lasts milliseconds (Windows).
				player.cp.m_forker->m_stats.window = std::chrono::steady_clock::now();
			}
			p->Play(commands, streams[i].truth);
		}
	}
	const auto gpu_draws = g_gpu_draws;
	for (const auto& draw: player.context.scheduler.stream) {
		g_worker_multi += draw.worker && draw.args.index_count >= 1u << 24u ? 1u : 0u;
	}
	const auto &a = alone.context.scheduler.stream, &b = player.context.scheduler.stream;
	for (size_t i = 0; i < std::min(a.size(), b.size()); i++) {
		Check(a[i] == b[i], "a draw differs from the run without the fork", b[i].args.index_count, a[i].args.index_count);
	}
	Same(b.size(), a.size(), "draws recorded");
	CompareNotes(b);
	player.Compare(gpu_draws);
}

Stream Single(uint32_t draws, std::initializer_list<uint32_t> changing, const Ender& ender) {
	Stream s;
	for (uint32_t i = 1; i <= draws; i++) {
		s.Draw(std::find(changing.begin(), changing.end(), i) != changing.end() ? Write : Plain, 1, 0, 1);
	}
	PutEnder(s, ender);
	return s;
}

struct Expected {
	uint64_t kept, long_enough, missed, could;
};
// `again`: a join that takes 50 ms on a busy computer makes the workers stop early (ForkWorkerGate::StopAfter).
void TestOne(const Stream& s, Expected want, const char* text, uint32_t again = 20) {
	Player player(true);
	player.context.scheduler.cmd.rendering = true; // The pass is open, and nothing changed.
	player.cp.m_forker->m_guard_hits       = t_fork_guard_hits;
	g_gpu_draws                            = 0;
	player.Play(s.w, s.truth);
	CompareNotes(player.context.scheduler.stream);
	player.Compare(g_gpu_draws);
	const auto& c = player.cp.m_forker->m_runs.Get();
	Same(c.long_draws, want.long_enough, text);
	Same(c.long_missed, want.missed, text);
	Same(c.could_fork, want.could, text);
	if (c.kept < want.kept && again != 0) {
		return TestOne(s, want, text, again - 1u);
	}
	Same(c.kept, want.kept, text);
}

// One run each, with what becomes of it worked out by hand (two workers with 25 % each, KYTY_FORK_DRAWS=3).
void TestFixed() {
	const auto& dispatch = Enders[0];
	TestOne(Single(24, {}, dispatch), {0, 0, 0, 0}, "24 draws");
	TestOne(Single(25, {}, dispatch), {16, 25, 0, 16}, "25 draws");
	// The run's first draw opened the pass again: the look comes one draw later, and 25 are one too few.
	TestOne(Single(25, {1}, dispatch), {0, 0, 25, 0}, "25 draws, the first changes state");
	TestOne(Single(26, {1}, dispatch), {16, 26, 0, 16}, "26 draws, the first changes state");
	Stream all;
	for (uint32_t i = 0; i < 30; i++) {
		all.Draw(Write, 1, 0, 1);
	}
	PutEnder(all, dispatch);
	TestOne(all, {0, 0, 30, 0}, "every draw changes state");
	// A window is dropped at the 10th draw: 29 behind the first, two workers with 8. Nobody looks again.
	TestOne(Single(30, {10}, dispatch), {0, 30, 0, 16}, "a dropped window");
	// More than one piece of 256: 1 + 256 with 128 for the workers, then 1 + 42 with 20.
	TestOne(Single(300, {}, dispatch), {148, 300, 0, 148}, "300 draws");
	// Each end by itself: its place in the handler table.
	for (const auto& ender: Enders) {
		if ((g_more & 2u) != 0 && std::strcmp(ender.name, "acquire-mem") == 0) {
			continue; // (It ends no run then.)
		}
		TestOne(Single(3, {}, ender), {0, 0, 0, 0}, ender.name);
	}
}

// Packets that end no run have their own handler in the table and no word to the counters in front: they cost nothing.
// (The counts would be right with one, too.)
void TestFree() {
	const std::pair<uint32_t, cp_op_parser_func_t> free[] = {
	    {Pm4::IT_NOP, CpOpNop},
	    {Pm4::IT_SET_CONTEXT_REG, CpOpSetContextReg},
	    {Pm4::IT_SET_SH_REG, CpOpSetShaderReg},
	    {Pm4::IT_SET_UCONFIG_REG, CpOpSetUconfigReg},
	    {Pm4::IT_SET_UCONFIG_REG_INDEX, CpOpSetUconfigReg},
	    {Pm4::IT_SET_CONTEXT_REG_INDIRECT, CpOpIndirectCxRegs},
	    {Pm4::IT_SET_SH_REG_INDIRECT, CpOpIndirectShRegs},
	    {Pm4::IT_SET_UCONFIG_REG_INDIRECT, CpOpIndirectUcRegs},
	    {Pm4::IT_INDEX_TYPE, CpOpIndexType},
	    {Pm4::IT_INDEX_BUFFER_SIZE, CpOpIndexBufferSize},
	    {Pm4::IT_INDEX_BASE, CpOpIndexBase},
	    {Pm4::IT_NUM_INSTANCES, CpOpNumInstances},
	    {Pm4::IT_DRAW_INDEX_2, CpOpDrawIndex},
	    {Pm4::IT_DRAW_INDEX_OFFSET_2, CpOpDrawIndexOffset}};
	for (const auto& [opcode, handler]: free) {
		Check(g_cp_op_func[opcode] == handler, "a packet that ends no run pays for the counters", opcode);
	}
	Check(g_cp_op_custom_func[Pm4::R_PUSH_MARKER] == CpOpPushMarker && g_cp_op_custom_func[Pm4::R_POP_MARKER] == CpOpPopMarker &&
	          g_cp_op_custom_func[Pm4::R_ACQUIRE_MEM] == CpOpAcquireMem,
	      "a NOP that ends no run pays for the counters");
}

// The same buffer address twice in a row, other contents (critic-u4/stale.cpp): 1 draw and a long tail of registers, then 40.
void TestSameAddress() {
	std::vector<Stream> streams(2);
	streams[0].Draw(Plain, 1, 0, 1);
	for (uint32_t i = 0; i < 200; i++) {
		streams[0].Put(KYTY_PM4(5, Pm4::IT_SET_SH_REG, 0u), {1u, i});
	}
	PutEnder(streams[0], Enders[0]);
	streams[1].Put(KYTY_PM4(5, Pm4::IT_SET_SH_REG, 0u), {1u, 7u});
	for (uint32_t i = 0; i < 40; i++) {
		streams[1].Draw(Plain, 1, 0, 1);
	}
	PutEnder(streams[1], Enders[0]);
	TestStreams(streams, {0, 1, 0, 1, 1}, true);
}

// "gt-fork:" and "gt-fork2:": single windows, with every number worked out by hand.
void TestGains() {
	using G              = ForkGains;
	const auto& dispatch = Enders[0];
	const auto  start    = [](Player& player) {
        player.context.scheduler.cmd.rendering = true; // As TestOne: the look comes behind the first draw.
        player.cp.m_forker->m_guard_hits       = t_fork_guard_hits;
        g_gpu_draws                            = 0;
	};
	// 100 draws: 99 behind the first, each worker gets 24, this thread does 51 more. The ninth draw does something to what the workers read. (The
	// twelfth, too: that changes nothing any more, whatever it is.)
	const std::array<uint32_t, 3> changes[] = {{Write, Searches, G::Upload}, {Finds, Plain, G::LookUp}, {Finds, Searches, G::LookUp}, {Searches, Finds, G::Search}};
	for (const auto& [action, later, reason]: changes) {
		Stream s;
		for (uint32_t i = 1; i <= 100; i++) {
			s.Draw(i == 9 ? action : i == 12 ? later : Plain, 1, 0, 1);
		}
		PutEnder(s, dispatch);
		Player player(true);
		start(player);
		player.Play(s.w, s.truth);
		player.Compare(g_gpu_draws);
		Same(player.Gained(G::HandedDraws), 48, "48 handed over");
		Same(player.Gained(G::DropCount, reason), 1, G::ReasonNames[reason]);
		Same(player.Gained(G::DropDraws, reason), 48, G::ReasonNames[reason]);
		Same(player.Gained(G::AgainAtOnce), 44, "again at once: 91 are left behind the ninth, 22 for each");
		Same(player.Gained(G::AgainAtPart), 22, "again where the part began: 47 behind its first draw, 11 for each");
		const auto now = g_fork_gains.Read();
		Same(now.rests[99] - player.before->rests[99], 1, "the run's rest");
	}
	// The 57th draw is one that no worker does: the first worker has done 4 of its 24 (53 to 56). This thread does it, and hands over the 43 behind it: 10 each.
	for (uint32_t again = 0;; again++) {
		Stream s;
		for (uint32_t i = 1; i <= 100; i++) {
			s.Draw(i == 57 ? WorkerCannot : Plain, 1, 0, 1);
		}
		PutEnder(s, dispatch);
		Player player(true);
		start(player);
		player.Play(s.w, s.truth);
		player.Compare(g_gpu_draws);
		if (player.Gained(G::KeptDraws) != 24 && again < 20) { // (See TestOne.)
			continue;
		}
		Same(player.Gained(G::Hands), 2, "two hand-overs");
		Same(player.Gained(G::HandedDraws), 48 + 20, "draws of two hand-overs");
		Same(player.Gained(G::KeptDraws), 4 + 20, "kept of two hand-overs");
		Same(player.Gained(G::StopCount, static_cast<uint32_t>(G::DrawKind)), 1, "stopped at a kind of draw");
		Same(player.Gained(G::StopDraws, static_cast<uint32_t>(G::DrawKind)), 44, "draws that were left");
		// The second worker's 24 stand behind a draw that is missing: done for nothing, but nothing was thrown away. Both hand-overs are of a run of 100.
		Same(player.Gained(G::RedoneDraws), 24, "done by the second worker for nothing");
		Same(player.Gained(G::RedoneDropped), 0, "nothing thrown away");
		Same(player.Gained(G::LengthHands, 1), 2, "two hand-overs in a run of 100");
		Same(player.Gained(G::LengthHands), 0, "none in a short run");
		// Clocks: two workers in each. The second one's 24 draws came to nothing, the first one's do not stand for the usual price: it stopped.
		Same(player.Gained(G::WorkerCostDraws), 10, "the worker's draws with a price");
		Same(player.Gained(G::OwnCostDraws), 23, "this thread's draws with a price"); // 43 - 20
		Check(player.Gained(G::WorkerCost) != 0 && player.Gained(G::OwnCost) != 0 && player.Gained(G::WorkNs) >= player.Gained(G::WorkerCost), "prices");
		std::array<uint64_t, 2> began {}, first {};
		const auto now = g_fork_gains.Read();
		for (uint32_t i = 0; i < G::Buckets; i++) {
			for (uint32_t worker = 0; worker < 2; worker++) {
				began[worker] += now.began[worker][i] - player.before->began[worker][i];
				first[worker] += now.first[worker][i] - player.before->first[worker][i];
			}
		}
		Check(began[0] == 2 && began[1] == 2 && first[0] == 2 && first[1] == 2, "times from the wake-up", began[0], first[1]);
		// Packets in front of the first own draw: this thread's 51 draws and the first worker's 24, then 23 and 10. One draw in five has INDEX_TYPE in front.
		const auto packets = player.Gained(G::Replayed) + player.Gained(G::Replayed, 1);
		Check(player.Gained(G::Replayed) >= 51 + 23 && player.Gained(G::Replayed) <= (51 + 23) * 6 / 5 + 2, "packets read by the first", player.Gained(G::Replayed));
		Check(packets >= 51 + 75 + 23 + 33 && packets <= (51 + 75 + 23 + 33) * 6 / 5 + 4, "packets read for the registers", packets);
		constexpr auto Bytes = sizeof(HW::Context) + sizeof(HW::UserConfig) + sizeof(HW::Shader);
		Same(player.Gained(G::Copied), Bytes * 6, "copied to two workers and back, twice");
		break;
	}
	// Who was last, where this thread had to wait: the last draw of the first worker (76) or of the second (100) takes 5 ms.
	for (uint32_t last = 0, again = 0; last < 2;) {
		Stream s;
		for (uint32_t i = 1; i <= 100; i++) {
			s.Draw(i == (last == 0 ? 76 : 100) ? Slow : Plain, 1, 0, 1);
		}
		PutEnder(s, dispatch);
		Player player(true);
		start(player);
		const auto     before = std::chrono::steady_clock::now();
		player.Play(s.w, s.truth);
		const uint64_t took = static_cast<uint64_t>(std::chrono::nanoseconds(std::chrono::steady_clock::now() - before).count());
		player.Compare(g_gpu_draws);
		if (player.Gained(G::LastWorker, last) != 1 && again++ < 20) { // (See TestOne.)
			continue;
		}
		Same(player.Gained(G::LastWorker, last), 1, "who was last");
		Same(player.Gained(G::LastWorker, 1 - last), 0, "who was not last");
		Check(player.Gained(G::JoinKept) > 1'000'000, "the wait for it", player.Gained(G::JoinKept));
		// The worker's 5 ms are in its work, and not in the price of this thread's own draws.
		Check(player.Gained(G::WorkNs) >= 5'000'000, "the time of a slow draw is work", player.Gained(G::WorkNs));
		Check(player.Gained(G::OwnCost) + player.Gained(G::JoinKept) <= took, "this thread's price has its wait in it", player.Gained(G::OwnCost), took);
		last++;
	}
	// A worker that has not started when this thread needs its draws: here one that is gone.
	for (uint32_t gone = 1; gone < 4; gone++) {
		const Stream s = Single(100, {}, dispatch);
		Player       player(true);
		start(player);
		for (uint32_t i = 0; i < 2; i++) {
			if ((gone >> i & 1u) != 0) {
				auto& worker = player.cp.m_forker->m_workers[i];
				worker.gate.Quit();
				worker.thread.join();
				worker.gate.m_job = ForkWorkerGate::JobIdle;
			}
		}
		g_gone = gone == 3 ? 2 : 1;
		player.Play(s.w, s.truth);
		g_gone = 0;
		player.Compare(g_gpu_draws);
		Same(player.Gained(G::DropCount, static_cast<uint32_t>(G::NotStarted)), 1, "not started");
		Same(player.Gained(G::DropDraws, static_cast<uint32_t>(G::NotStarted)), 48, "not started: the draws of both");
		Same(player.Gained(gone == 1 ? G::NoFirst : gone == 2 ? G::NoSecond : G::NoBoth), 1, "who had not started");
		Same(player.Gained(G::Ready), gone == 2 ? 24 : 0, "draws that were ready");
		Same(player.Gained(G::Never), gone & 1u, "the first one's parts that never began");
		Same(player.Gained(G::Never, 1), gone >> 1u, "the second one's parts that never began");
		Same(player.Gained(G::HeldCount), 0, "nobody is held");
		Same(player.Gained(G::AgainAtOnce), 22, "again: known at the join only");
		Same(player.Gained(G::AgainTimesAtOnce), 1, "one more hand-over");
		Same(player.Gained(G::LateCount, 1), 1, "in a run of 100 draws");
		Same(player.Gained(G::LateDraws, 1), 48, "in a run of 100 draws: the draws");
		Same(player.Gained(G::AgainAtPart), 22, "again where the part began");
	}
	// A worker that stops in front of its part: TestUnreadableTable, here for its name.
	{
		Stream s;
		for (uint32_t i = 1; i <= 60; i++) {
			if (i == 10) {
				const auto at = reinterpret_cast<uint64_t>(Table);
				s.Put(KYTY_PM4(5, Pm4::IT_SET_SH_REG_INDIRECT, 0u), {static_cast<uint32_t>(at), static_cast<uint32_t>(at >> 32u), 0u, 1u});
			}
			s.Draw(Plain, 1, 0, 1);
		}
		PutEnder(s, dispatch);
		Player player(true);
		start(player);
		LibKernel::Memory::g_readable = false;
		player.Play(s.w, s.truth);
		LibKernel::Memory::g_readable = true;
		Same(player.Gained(G::DropCount, static_cast<uint32_t>(G::Early)), 1, "stopped in front of its part");
		Same(player.Gained(G::DropDraws, static_cast<uint32_t>(G::Early)), 28, "14 of 59 for each");
	}
	// The length of a run is that of all of it, not what is left when it is handed over: 300 draws in two hand-overs, and 80 whose first 20 change something.
	{
		const Stream long_run = Single(300, {}, dispatch);
		Stream       late;
		for (uint32_t i = 1; i <= 80; i++) {
			late.Draw(i <= 20 ? Write : Plain, 1, 0, 1);
		}
		PutEnder(late, dispatch);
		Player player(true);
		start(player);
		player.Play(long_run.w, long_run.truth);
		Same(player.Gained(G::LengthHands, 2), 2, "a run of 300 draws is long both times");
		player.Play(late.w, late.truth);
		Same(player.Gained(G::LengthHands, 1), 1, "a run of 80 draws, looked at behind the 21st");
		player.Compare(g_gpu_draws);
	}
	// A worker that waits for a lock of the game's and is left behind, the first one (draw 55) or the second (80). A second hand-over is not possible, and the next
	// run has none.
	for (const uint32_t at: {55u, 80u}) {
		Stream s;
		for (uint32_t i = 1; i <= 100; i++) {
			s.Draw(i == at ? Stuck : Plain, 1, 0, 1);
		}
		PutEnder(s, dispatch);
		const Stream next = Single(100, {}, dispatch), other = Single(100, {}, dispatch);
		Player       player(true);
		start(player);
		g_game_lock.lock();
		player.Play(s.w, s.truth);
		Same(player.Gained(G::DropDraws, static_cast<uint32_t>(G::Waits)), 48, "a worker waits");
		Same(player.Gained(G::HeldCount), 1, "a worker is held");
		Same(player.Gained(G::HeldDraws), 22, "what it could have given: 47 behind the first of its part, 11 for each");
		Same(player.Gained(G::AgainTimesAtOnce) + player.Gained(G::AgainTimesAtPart) + player.Gained(G::AgainAtOnce) + player.Gained(G::AgainAtPart), 0, "no second hand-over");
		player.Play(next.w, next.truth);
		Same(player.Gained(G::Hands), 1, "nothing is handed over while a worker is held");
		g_game_lock.unlock();
		for (uint32_t i = 0; i < 1000 && player.Gained(G::Hands) < 2; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			player.Play(i % 2 == 0 ? other.w : next.w, next.truth); // (The same packets at the same place are the run that was looked at last.)
		}
		Check(player.Gained(G::Hands) >= 2, "the worker does not come back");
		player.Compare(g_gpu_draws);
	}
	// Chains through the engine's own table of handlers: 20 draws, a packet, a compute step, 20 draws. No run is open at the second of the two.
	for (const auto& ender: Enders) {
		if ((g_more & 2u) != 0 && std::strcmp(ender.name, "acquire-mem") == 0) {
			continue;
		}
		Stream s;
		for (uint32_t i = 0; i < 40; i++) {
			if (i == 20) {
				PutEnder(s, ender);
				PutEnder(s, dispatch);
			}
			s.Draw(Plain, 1, 0, 1);
		}
		s.EndRun("end-of-submission");
		Player player(true);
		start(player);
		player.Play(s.w, s.truth);
		player.Compare(g_gpu_draws);
		size_t end = 0;
		while (std::strcmp(ForkRuns::EndNames[end], ender.name) != 0) {
			end++;
		}
		const auto kind = ForkRuns::EnderOf(static_cast<ForkRuns::End>(end));
		const bool sync = kind == G::Label || kind == G::Flush || kind == G::Wait || kind == G::Write;
		for (uint32_t chain = 0; chain < G::Chains; chain++) {
			const bool     passes = chain == G::All ? kind != G::Rest : chain == G::SyncCompute ? sync || kind == G::Compute : chain == G::Compute && kind == G::Compute;
			const uint32_t draws  = kind == G::OtherDraws ? 41 : 40;
			Same(player.Gained(G::Gain, chain), passes ? draws : 0, (std::string(ender.name) + " and a step, chain " + std::to_string(chain)).c_str());
		}
	}
	// On or off, the workers are given the same draws.
	std::vector<bool> by_worker[2];
	for (uint32_t again = 0;; again++) {
		std::mt19937        random(77);
		std::vector<Stream> streams(6);
		for (auto& s: streams) {
			for (const uint32_t length: {40u, 300u, 3u, 90u, 700u}) {
				PutRun(s, random, length, 60, true);
				PutEnder(s, Enders[random() % 14u]); // (Up to RELEASE_MEM: ACQUIRE_MEM ends no run with KYTY_FORK_MORE_PACKETS=2.)
			}
		}
		bool late = false; // A worker was held up for longer than the forker waits.
		for (const bool on: {false, true}) {
			g_measure = on;
			Player player(true);
			for (const auto& s: streams) {
				player.Play(s.w, s.truth);
			}
			player.CompareGains();
			for (const auto& [reason, count]: player.cp.m_forker->m_stats.reasons) {
				late |= reason != nullptr && (std::strncmp(reason, "worker ", 7) == 0 || std::strncmp(reason, "stopped", 7) == 0 || std::strcmp(reason, "left behind") == 0);
			}
			by_worker[on].clear();
			for (const auto& draw: player.context.scheduler.stream) {
				by_worker[on].push_back(draw.worker);
			}
		}
		if (by_worker[0] != by_worker[1] && late && again < 20) { // (See TestOne. Without such a reason both have to be the same at the first try.)
			continue;
		}
		Check(by_worker[0] == by_worker[1], "with KYTY_GT_WHERE other draws are handed over", by_worker[1].size());
		Check(std::ranges::count(by_worker[0], true) > 500, "hardly any draw was handed over", static_cast<uint64_t>(std::ranges::count(by_worker[0], true)));
		break;
	}
}

// A worker that never comes back: from then on the lines say that nothing is handed over. (10 seconds.)
void TestLost() {
	ForkGains::Report report;
	(void)report.Lines(g_fork_gains, {.seconds = 1, .frames = 1, .draws = 1});
	Stream s;
	for (uint32_t i = 1; i <= 100; i++) {
		s.Draw(i == 55 ? Lost : Plain, 1, 0, 1);
	}
	PutEnder(s, Enders[0]);
	Player player(true);
	player.context.scheduler.cmd.rendering = true;
	player.cp.m_forker->m_guard_hits       = t_fork_guard_hits;
	Check(report.Lines(g_fork_gains, {.seconds = 1, .frames = 1, .draws = 1}).find(" workers=2 off=0 ") != std::string::npos, "two workers");
	player.Play(s.w, s.truth);
	const auto lines = report.Lines(g_fork_gains, {.seconds = 1, .frames = 1, .draws = 100});
	Check(lines.find(" workers=1 off=1 ") != std::string::npos && lines.find(" drop-waits=1/48 ") != std::string::npos && lines.find(" again-held=1/22 ") != std::string::npos, lines.c_str());
	player.Play(s.w, s.truth);
	Same(player.Gained(ForkGains::Hands), 1, "handed over behind a lost worker");
	Check(report.Lines(g_fork_gains, {.seconds = 1, .frames = 1, .draws = 100}).find(" workers=1 off=1 ") != std::string::npos, "it stays off");
	// (It is only slow. The forker would leave its thread to itself, and this test goes on.)
	for (auto& worker: player.cp.m_forker->m_workers) {
		worker.away = false;
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(2500));
	player.cp.m_forker.reset();
	g_fork_abandoned = false;

	// The same for a worker that was left behind in a wait, comes back, and is lost while it is reclaimed.
	const auto lost = g_fork_gains.Read().lost;
	Stream     t;
	for (uint32_t i = 1; i <= 100; i++) {
		t.Draw(i == 55 ? StuckThenLost : Plain, 1, 0, 1);
	}
	PutEnder(t, Enders[0]);
	const Stream next = Single(100, {}, Enders[0]), other = Single(100, {}, Enders[0]);
	Player       second(true);
	second.context.scheduler.cmd.rendering = true;
	second.cp.m_forker->m_guard_hits       = t_fork_guard_hits;
	g_game_lock.lock();
	second.Play(t.w, t.truth);
	Check(second.cp.m_forker->m_workers[0].away && !second.cp.m_forker->m_off, "a worker waits");
	Same(g_fork_gains.Read().lost, lost, "it waits, it is not lost");
	g_game_lock.unlock();
	for (uint32_t i = 0; i < 1000 && !second.cp.m_forker->m_off; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
		second.Play(i % 2 == 0 ? other.w : next.w, next.truth);
	}
	Check(second.cp.m_forker->m_off, "the worker was not lost");
	Same(g_fork_gains.Read().lost, lost + 1u, "lost while it was reclaimed");
	for (auto& worker: second.cp.m_forker->m_workers) {
		worker.away = false;
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(2500));
	second.cp.m_forker.reset();
	g_fork_abandoned = false;
}

// Draws that the look-ahead prepared although a worker did them: 40 are ready, this thread does 10 (which takes them), workers 20, this thread 10.
void TestPreparedTwice() {
	for (const bool on: {false, true}) {
		GtWhere::t_on       = on;
		auto       ring     = std::make_unique<SpeculatorRing>();
		const auto before   = g_fork_gains.Read().twice;
		const auto prepare  = [&ring](uint64_t seq) {
            auto* const slot = ring->AcquireSlot(seq, 0, 0);
            Check(slot != nullptr, "no slot");
            slot->seq   = seq;
            slot->epoch = 0;
            slot->state = SpeculatorRing::Ready;
		};
		const auto take = [&ring](uint32_t draws) {
			for (; draws != 0; draws--, ring->m_gpu_next = ++ring->m_gpu_seq) {
				ring->m_ring[ring->m_gpu_seq % SpeculatorRing::RingSize].state = SpeculatorRing::Free;
			}
		};
		for (uint64_t seq = 0; seq < 40; seq++) {
			prepare(seq);
		}
		take(10);
		ring->Skip(20);
		take(9);
		ring->Skip(0);
		ring->m_gpu_next = ++ring->m_gpu_seq; // (Its slot stays: this thread did the draw itself, before it was ready.)
		for (uint64_t seq = 40; seq < 104; seq++) {
			ring->m_gpu_seq = std::max<uint64_t>(ring->m_gpu_seq, seq >= 64 ? seq - 63 : 0);
			ring->m_gpu_next = ring->m_gpu_seq;
			prepare(seq);
		}
		Same(g_fork_gains.Read().twice - before, on ? 20 : 0, "draws prepared by both");
	}
	GtWhere::t_on = false;
}

// Every end a buffer can have: the submission's, a called buffer's, and a buffer that goes on in another one.
void TestBuffers() {
	std::vector<Stream> streams(1);
	auto&               s = streams[0];
	std::mt19937        random(9);
	for (const bool chain: {false, true}) {
		s.called.push_back(std::make_unique<Stream>());
		auto& inner = *s.called.back();
		PutRun(inner, random, 40, 0, true);
		inner.EndRun("end-of-buffer");
		if (chain) { // (It takes the outermost buffer's place.)
			inner.truth.ends["end-of-submission"] = std::exchange(inner.truth.ends["end-of-buffer"], {});
		}
		PutRun(s, random, 30, 0, false);
		s.EndRun("indirect-buffer");
		const auto at = reinterpret_cast<uint64_t>(inner.w.data());
		s.Put(KYTY_PM4(4, Pm4::IT_INDIRECT_BUFFER, 0u), {static_cast<uint32_t>(at), static_cast<uint32_t>(at >> 32u),
		                                                 (static_cast<uint32_t>(inner.w.size()) << 1u) | (chain ? 1u : 0u)});
		s.truth.Add(inner.truth);
	}
	TestStreams(streams, {0, 0});
}

// A register table no worker can read, in the GPU thread's part of the run. Since 3c602f6b the window is dropped, for that
// reason, and each draw is recorded once (before, the GPU thread went back and did 23 of these 60 again).
void TestUnreadableTable() {
	Stream s;
	for (uint32_t i = 1; i <= 60; i++) {
		if (i == 10) {
			const auto at = reinterpret_cast<uint64_t>(Table);
			s.Put(KYTY_PM4(5, Pm4::IT_SET_SH_REG_INDIRECT, 0u), {static_cast<uint32_t>(at), static_cast<uint32_t>(at >> 32u), 0u, 1u});
		}
		s.Draw(Plain, 1, 0, 1);
	}
	PutEnder(s, Enders[0]);
	Player player(true);
	player.cp.m_speculator->number.clear();
	g_gpu_draws                         = 0;
	LibKernel::Memory::g_readable       = false;
	g_gpu.context = &player.context;
	Pm4Execution execution;
	execution.m_buffer_stack.push_back({s.w});
	g_current_execution = &execution;
	player.cp.ProcessPm4(execution);
	LibKernel::Memory::g_readable = true;
	const auto& c    = player.cp.m_forker->m_runs.Get();
	const auto  done = player.context.scheduler.stream.size();
	Same(done, 60, "a table no worker reads: each draw once");
	Same(g_gpu_draws, 60, "a table no worker reads: the GPU thread does them all");
	Same(player.cp.m_forker->m_stats.discards, 1, "a table no worker reads: the window is dropped");
	Check(std::strcmp(player.cp.m_forker->m_stats.reasons[0].first, "register table before its part") == 0, "the reason of the drop");
	Same(c.kept, 0, "a table no worker reads: nothing kept");
	Same(c.ends[0].runs, 1, "a table no worker reads: one run");
	Same(c.buckets[4].draws, 60, "a table no worker reads: the run's length");
	Same(c.long_draws, 60, "a table no worker reads: long-enough");
}

// The interval's end: at a frame, without a fork, one line with everything in it, and then from nothing.
void TestInterval() {
	Player player(true);
	auto&  forker = *player.cp.m_forker;
	Stream s      = Single(5, {}, Enders[0]);
	player.Play(s.w, s.truth);
	forker.m_stats.window -= std::chrono::seconds(6);
	forker.m_stats.discarded_draws = 1234; // Draws of workers thrown away, in
	forker.m_stats.discards        = 7;    // so many windows.
	std::fflush(stdout);
	const auto        file_name = "fork_hooks_tests_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".txt";
	const char* const name      = file_name.c_str();
	Check(std::freopen(name, "w", stdout) != nullptr, "freopen");
	player.Play(s.w, {}); // Prints at its start.
	std::fflush(stdout);
	FILE* file       = std::fopen(name, "r");
	char  text[4096] = {};
	Check(file != nullptr && std::fgets(text, sizeof(text), file) != nullptr, "no line");
	double      seconds = 0;
	Check(std::sscanf(text, "fork-runs: s=%lf frames=", &seconds) == 1 && seconds > 5.9 && seconds < 60.0, text);
	const char* want = "frames=2 draws=5 gpu-thread=5 workers-kept=0 thrown-away=1234 | min-run=25 long-enough=0 long-missed=0 "
	                   "could-fork=0 | not-forkable: | runs(count/draws): 1=0/0 2-7=1/5 8-23=0/0 24-31=0/0 32-63=0/0 "
	                   "64+=0/0 | ended-by(runs/draws-in-short-runs): dispatch=1/5 | not-forked(looks):";
	Check(std::strstr(text, want) != nullptr, text);
	Check(std::fgets(text, sizeof(text), file) == nullptr, "more than one line");
	std::fclose(file);
	std::remove(name);
	Same(forker.m_runs.Get().buckets[1].runs, 1, "the next interval holds what came after the line");
	Same(forker.m_runs_frame, g_game_frames, "the next interval's frames");
	Same(forker.m_stats.discarded_draws, 0, "the next interval's draws thrown away");
}

void TestOff() {
#if defined(_WIN32)
	_putenv_s("KYTY_FORK_RUNS", "0");
#else
	setenv("KYTY_FORK_RUNS", "0", 1);
#endif
	Player player(true);
	Stream s = Single(60, {}, Enders[0]);
	PutEnder(s, Named("draw-auto"));
	player.Play(s.w, s.truth);
	const auto& c = player.cp.m_forker->m_runs.Get();
	Same(c.buckets[5].runs + c.other[static_cast<size_t>(ForkRuns::End::DrawAuto)], 0, "counts although it is off");
	const auto window = player.cp.m_forker->m_stats.window -= std::chrono::seconds(6);
	g_game_frames++;
	player.cp.m_forker->Tick();
	Check(player.cp.m_forker->m_stats.window == window, "ends an interval although it is off");
#if defined(_WIN32)
	_putenv_s("KYTY_FORK_RUNS", "");
#else
	unsetenv("KYTY_FORK_RUNS");
#endif
}

// KYTY_FORK_MORE_PACKETS=1: runs of nothing but draws with object ids, by hand: every field the packet has, instance counts
// from the packet and (0) from NUM_INSTANCES, both index types. The workers do 16 of 25, with the same arguments.
void TestMultiInstanced(uint32_t again = 20) {
	Stream s;
	for (const uint32_t type: {0u, 1u}) {
		s.Put(0xc0002a00u, {type});
		for (uint32_t i = 0; i < 25; i++) {
			s.Put(0xc0002f00u, {1u + i % 7u});
			s.MultiInstanced(Plain, i, i % 4u);
			s.open++;
		}
		PutEnder(s, Named("write-data"));
	}
	Player alone(false), player(true);
	for (auto* p: {&alone, &player}) {
		p->context.scheduler.cmd.rendering = true;
		if (p == &player) {
			player.cp.m_forker->m_guard_hits = t_fork_guard_hits;
		}
		g_gpu_draws = 0;
		p->Play(s.w, s.truth);
	}
	player.Compare(g_gpu_draws);
	const auto &a = alone.context.scheduler.stream, &b = player.context.scheduler.stream;
	Same(b.size(), 50, "draws with object ids");
	uint32_t by_workers = 0;
	for (size_t i = 0; i < b.size(); i++) {
		Check(a[i] == b[i], "a draw with object ids differs from the GPU thread's", i);
		Same(b[i].args.instance_count, i % 25u % 4u != 0 ? i % 25u % 4u : 1u + i % 25u % 7u, "instances");
		Same(b[i].args.index_type_and_size, i / 25u, "index type");
		Same(b[i].args.first_instance + static_cast<uint32_t>(b[i].args.base_vertex), 0, "offsets");
		by_workers += b[i].worker ? 1u : 0u;
	}
	if (by_workers < 32 && again != 0) { // (See TestOne.)
		return TestMultiInstanced(again - 1u);
	}
	Same(by_workers, 32, "draws with object ids done by workers");
	Same(player.cp.m_forker->m_runs.Get().kept, 32, "kept");
}

// A run in which draws write. A worker leaves such a draw, and the GPU thread does it on that worker's lane (the lane's tail). Behind
// the tail it draws with its own executor again, and hands out the rest: both have to know of the write.
void TestTail(bool off, uint32_t again = 20) {
	Stream s;
	for (uint32_t i = 0; i < 200; i++) {
		s.Draw(i == 120 || i == 180 ? Write : Plain, i % 64u, 3, i);
	}
	PutEnder(s, Enders[0]);
	Player alone(false), player(true);
	g_unknown_writes = 0;
	for (auto* p: {&alone, &player}) {
		p->context.scheduler.cmd.rendering = true;
		if (p == &player) {
			player.cp.m_forker->m_guard_hits = t_fork_guard_hits;
		}
		g_gpu_draws = 0;
		p->Play(s.w, s.truth);
		Same(p->context.scheduler.written, 2, "writes");
	}
	player.Compare(g_gpu_draws);
	const auto &a = alone.context.scheduler.stream, &b = player.context.scheduler.stream;
	Same(b.size(), a.size(), "draws of a run that writes");
	for (size_t i = 0; i < a.size(); i++) {
		Check(a[i] == b[i], "a draw differs from the GPU thread's", i);
	}
	if (player.cp.m_forker->m_stats.discards != 0 && again != 0) { // (A worker began too late: no tail. See TestOne.)
		return TestTail(off, again - 1u);
	}
	Check(player.cp.m_forker->m_stats.forks >= 2, "the run is shared again behind a tail", player.cp.m_forker->m_stats.forks);
	if (off) {
		Check(g_unknown_writes.load() != 0 && player.context.executor.pending != 2, "KYTY_FORK_TAIL_FIX=0: the writes of a tail are lost");
	} else {
		Same(g_unknown_writes.load(), 0, "draws behind a lane's tail that do not know what it wrote");
		Same(player.context.executor.pending, 2, "the GPU thread's executor behind a lane's tail");
	}
}

void TestRandom(uint32_t rounds, bool calm) {
	static constexpr uint32_t Lengths[] = {1, 2, 5, 7, 8, 23, 24, 25, 26, 31, 32, 40, 63, 64, 100, 256, 257, 258, 300, 513, 700};
	g_calm = calm;
	std::atomic<bool>        quit {false};
	std::vector<std::thread> others;
	if (!calm) {
		others.emplace_back([&quit] { // Commands for the GPU thread.
			std::mt19937 random(7);
			while (!quit) {
				std::this_thread::sleep_for(std::chrono::microseconds(300 + random() % 4000));
				g_gpu.m_pending_commands++;
			}
		});
		others.emplace_back([&quit] {
			std::mt19937 random(8);
			while (!quit) {
				{
					const std::lock_guard lock(g_game_lock);
					std::this_thread::sleep_for(std::chrono::microseconds(random() % 400));
				}
				std::this_thread::sleep_for(std::chrono::microseconds(500));
			}
		});
	}
	if (!calm) {
		others.emplace_back([&quit] { // The presenter: no window opens while it waits.
			while (!quit) {
				{
					const RenderLockWaiter waiter;
					std::this_thread::sleep_for(std::chrono::microseconds(50));
				}
				std::this_thread::sleep_for(std::chrono::microseconds(900));
			}
		});
	}
	// The thread that prints reads the counters while they are written. What its reports say adds up to what was counted.
	std::vector<std::string> reports;
	if (g_measure) {
		others.emplace_back([&quit, &reports] {
			ForkGains::Report report;
			while (!g_fork_gains.On() && !quit) {
				std::this_thread::yield();
			}
			for (bool last = false; !last;) {
				last = quit; // (Once more behind the end.)
				reports.push_back(report.Lines(g_fork_gains, {.seconds = 1, .frames = 1, .draws = 1}));
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
		});
	}
	// (The rounds with sleeps take 2 s in all, and minutes where each sleep lasts 16 ms: there, as many as fit in one.)
	const auto start = std::chrono::steady_clock::now();
	for (uint32_t round = 0; round < rounds && (calm || std::chrono::steady_clock::now() - start < std::chrono::minutes(1)); round++) {
		std::mt19937        random(round);
		std::vector<Stream> streams(1 + random() % 3);
		for (auto& s: streams) {
			const auto runs = 1 + random() % 8;
			for (uint32_t i = 0; i < runs; i++) {
				PutRun(s, random, Lengths[random() % std::size(Lengths)], random() % 3 == 0 ? 0 : 5 + random() % 80, random() % 2 == 0);
				if (i + 1 == runs && random() % 2 == 0) {
					s.EndRun("end-of-submission");
				} else if (random() % 9 == 0 && (g_more & 1u) == 0) {
					s.EndRun("draw-multi-instanced");
					s.truth.other["draw-multi-instanced"]++;
					s.MultiInstanced(random() % 2 == 0 ? Plain : Write, random() % 64, random() % 4);
				} else {
					const Ender* ender = nullptr;
					do {
						ender = &Enders[random() % std::size(Enders)];
					} while ((g_more & 2u) != 0 && std::strcmp(ender->name, "acquire-mem") == 0);
					PutEnder(s, *ender);
				}
			}
			s.EndRun("end-of-submission");
		}
		std::vector<uint32_t> order;
		for (uint32_t i = 0; i < streams.size() * 2u; i++) {
			order.push_back(random() % streams.size());
		}
		TestStreams(streams, order, round % 3u == 0);
	}
	quit = true;
	for (auto& thread: others) {
		thread.join();
	}
	if (g_measure) {
		uint64_t handed = 0;
		for (const auto& report: reports) {
			unsigned long long hands = 0, draws = 0;
			Check(std::sscanf(report.c_str() + report.find("gt-fork2:"), "gt-fork2: handed=%llu/%llu ", &hands, &draws) == 2, report.c_str());
			handed += draws;
		}
		Same(handed, g_fork_gains.Read().n[ForkGains::HandedDraws], "draws handed over, by the reports");
	}
	g_calm = true;
}

// Time of the packet loop per frame of 3,900 draws with nothing in the handlers: with the counters off and on by turns.
void Bench(uint32_t length, uint32_t registers, int every, const char* others) {
	std::mt19937 random(1);
	Stream       s;
	uint32_t     draws = 0;
	while (draws < 3900) {
		for (uint32_t i = 0; i < length; i++, draws++) {
			const auto count = others != nullptr ? static_cast<uint32_t>(every) : 0u;
			for (uint32_t k = 0; k < std::max(registers, count); k++) {
				if (k < count) {
					switch (others[0]) {
						case 'n': s.Put(H(3, Pm4::IT_NOP), {k}); break;
						case 'd': s.Put(H(4, Pm4::IT_NOP), {k % 2u == 0 ? 0x6875000du : 0x68750004u}); break;
						case 'p': s.Put(H(6, Pm4::IT_NOP, Pm4::R_PUSH_MARKER)); break;
						case 'e': s.Put(H(2, Pm4::IT_EVENT_WRITE), {0x0eu}); break;
						case 'a': s.Put(0xc0012d00u, {3u}); break;
						default: s.Put(H(3, Pm4::IT_SET_UCONFIG_REG_INDEX), {0u, k}); break;
					}
				}
				if (k < registers) {
					s.Put(KYTY_PM4(5, Pm4::IT_SET_SH_REG, 0u), {k, i});
				}
			}
			if (every == 2 && others == nullptr) {
				s.Put(KYTY_PM4(6, Pm4::IT_NOP, Pm4::R_PUSH_MARKER));
				s.Put(KYTY_PM4(2, Pm4::IT_EVENT_WRITE, 0u), {0x0eu});
			}
			s.Draw((every != 0 && others == nullptr) || i == 0 ? Write : Plain, 1, 0, 1);
		}
		s.Put(KYTY_PM4(5, Pm4::IT_DISPATCH_DIRECT, 0u));
	}
	g_calm = true;
	std::array<std::unique_ptr<Player>, 2> players;
	std::array<std::vector<double>, 2>     times;
	for (uint32_t on = 0; on < 2; on++) {
#if defined(_WIN32)
		_putenv_s("KYTY_FORK_RUNS", on != 0 ? "1" : "0");
#else
		setenv("KYTY_FORK_RUNS", on != 0 ? "1" : "0", 1);
#endif
		players[on] = std::make_unique<Player>(true);
		players[on]->cp.m_speculator.reset();
	}
	for (uint32_t round = 0; round < 6000; round++) {
		auto& p = *players[round % 2u];
		p.context.scheduler.stream.clear();
		Pm4Execution execution;
		execution.m_buffer_stack.push_back({s.w});
		g_current_execution = &execution;
		const auto start    = std::chrono::steady_clock::now();
		p.cp.ProcessPm4(execution);
		times[round % 2u].push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count());
	}
	for (auto& t: times) {
		std::ranges::sort(t);
	}
	const auto at = [&times](uint32_t on, double part) { return times[on][static_cast<size_t>(part * static_cast<double>(times[on].size()))]; };
	std::fprintf(stderr, "runs of %4u, %2u register packets and %2d %s a draw, %s: %6.0f us a frame, counters add %5.1f (fastest) %5.1f (median)\n",
	             length, registers, others != nullptr ? every : 0, others != nullptr ? others : "others",
	             others != nullptr ? "each run's first draw changes state" : every == 2 ? "every draw, with markers" : every != 0 ? "every draw changes state" : "each run's first draw changes state", at(0, 0.0),
	             at(1, 0.0) - at(0, 0.0), at(1, 0.5) - at(0, 0.5));
}

} // namespace
} // namespace Libs::Graphics

int main(int argc, char** argv) {
	using namespace Libs::Graphics;
	const bool        bench = argc >= 5 && std::strcmp(argv[1], "bench") == 0;
	const char* const mode  = argc > 1 && !bench ? argv[1] : "3";
	const auto        set   = [](const char* name, const char* value) {
#if defined(_WIN32)
        _putenv_s(name, value);
#else
        setenv(name, value, 1);
#endif
	};
	set("KYTY_FORK_DRAWS", mode);
	set("KYTY_FORK_WORKERS", "2");
	set("KYTY_FORK_WORKER_PERCENT", "25");
	set("KYTY_PM4_FAST_REGS", "2"); // As the launcher.
	g_gpu_state = &g_gpu;
	if (bench) {
		set("KYTY_FORK_MIN_DRAWS", "1000000"); // The packet loop alone, no workers.
		Bench(static_cast<uint32_t>(std::atoi(argv[2])), static_cast<uint32_t>(std::atoi(argv[3])), std::atoi(argv[4]), argc > 5 ? argv[5] : nullptr);
		return 0;
	}
	LastWork::g_on = true; // (As Start: without the report, which this test does not hold.)
	LastWork::Attach(0);
	// "3 <rounds> <more> tail-off": KYTY_FORK_TAIL_FIX=0, and what a tail has written is lost again.
	const bool tail_off = argc > 4 && std::strcmp(argv[4], "tail-off") == 0;
	set("KYTY_FORK_TAIL_FIX", tail_off ? "0" : "1");
	const auto rounds = static_cast<uint32_t>(argc > 2 ? std::atoi(argv[2]) : 150);
	// "3 <rounds> <more> split <percent> <workers>": the random streams alone, with another split. (By hand.)
	const bool split = argc > 6 && std::strcmp(argv[4], "split") == 0;
	if (split) {
		set("KYTY_FORK_WORKER_PERCENT", argv[5]);
		set("KYTY_FORK_WORKERS", argv[6]);
		set("KYTY_FORK_MORE_PACKETS", argv[3]);
		g_more = static_cast<uint32_t>(std::atoi(argv[3]));
		TestRandom(rounds, true);
		TestRandom(rounds, false);
		Same(g_unknown_writes.load(), 0, "draws that did not know of a shader write in front of them");
		std::printf("ForkHooksTests: percent=%s workers=%s: %llu draws of workers\n", argv[5], argv[6], static_cast<unsigned long long>(g_notes_of_workers));
		return 0;
	}
	if (argc > 3) {
		set("KYTY_FORK_MORE_PACKETS", argv[3]);
		g_more = static_cast<uint32_t>(std::atoi(argv[3]));
		if ((g_more & 1u) != 0 && std::strcmp(mode, "3") == 0) {
			TestMultiInstanced();
		}
	}
	if (std::strcmp(mode, "3") == 0) {
		TestTail(tail_off);
		TestFixed();
		TestUnreadableTable();
	}
	TestFree();
	TestSameAddress();
	TestBuffers();
	TestInterval();
	TestOff();
	for (const bool measure: {false, true}) {
		g_measure = measure;
		if (measure && std::strcmp(mode, "3") == 0) {
			TestFixed();
			TestBuffers();
			TestGains();
			TestPreparedTwice();
			TestLost();
			g_measure = true;
		}
		TestRandom(rounds, true);
		if (std::strcmp(mode, "1") != 0) {
			// (With 1 a worker writes what draws share, so one that is left behind in a wait has done so twice by the end.
			// That mode is a step of the forker's making; nobody plays with it.)
			TestRandom(rounds / 3u, false);
		}
	}
	Check(((g_more & 1u) != 0) == (g_worker_multi != 0), "draws with object ids done by workers", g_worker_multi);
	Check((g_unknown_writes.load() != 0) == tail_off, "draws that did not know of a shader write in front of them", g_unknown_writes.load());
	Check(g_notes_compared > 1000 && g_notes_of_workers > 100, "hardly any note was compared", g_notes_of_workers);
	return 0;
}
