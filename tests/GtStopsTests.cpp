// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The dry run behind the log's "gt-stops:" line (gtStops.h), and what KYTY_GT_WHERE costs a draw: tables that a write in the pretended queue, or one that is still
// on the card, would change. The engine's own code runs: the packet loop, the packet tables, the fork (drawForker.cpp), what
// the loop does around each handler, the read of register tables, and what BufferCache knows of the card's writes, cut out
// of its files at build time (gtWhere/cut.cmake, forkHooks/cut.cmake, forkTables/cut.cmake). Guest memory and the card are the
// model of fork_tables_tests. What the dry run counts is held against a count made here from the stream alone, table by table.
//   gt_stops_tests        with KYTY_GT_WHERE on (its thread-local, as GtWhere::Attach sets it)
//   gt_stops_tests off    the same streams without it: the byte is never written, and nothing is counted
// A draw and a compute step also run what the engine runs for the switch on their way (gt_draw_lines_cut.inc): in all of it nothing
// may be allocated and no lock taken.
#define FORK_HOOKS_OWN_MEMORY "cardMemory.h"
#define FORK_HOOKS_OWN_GT_WHERE
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>
#include <cstdlib>
#include <new>
#include <span>
#if defined(__x86_64__) || defined(_M_X64)
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
#endif
#define private public // The test reads the dry run's and the forker's numbers.
#include "graphics/host_gpu/renderer/gtStops.h"
#undef private
#include "engine.h"

#include <cinttypes>
#include <deque>
#include <random>
#include <set>
#include <utility>
#define private public
#include "graphics/guest_gpu/command_processor/drawForker.cpp"
#undef private

namespace Libs::Graphics {

#if defined(__SANITIZE_THREAD__)
#elif defined(__has_feature)
#if !__has_feature(thread_sanitizer)
#define GT_COUNT_ALLOCATIONS
#endif
#else
#define GT_COUNT_ALLOCATIONS
#endif
static thread_local uint64_t t_allocations = 0; // (Of this thread.)
static uint64_t              g_draw_repeats = 0;
static thread_local uint64_t t_steps       = 0; // Something between two marks: see DrawLines.

CommandProcessor::~CommandProcessor() = default;
using LibKernel::Memory::g_memory;
using LibKernel::Memory::GuestMemory;

#define FORK_TABLES_CACHE
#include "fork_tables_cut.inc"
#undef FORK_TABLES_CACHE
#include "cardMemory.inc"

inline thread_local VertexTableReads* t_vertex_table_reads = nullptr;
static RenderContext*                 g_renderer           = nullptr;

} // namespace Libs::Graphics

// kernel/memory.cpp: the reads of the GPU thread that must wait for the card.
namespace Libs::LibKernel::Memory {
static void* g_gpu_resources = &g_memory;
static bool  IsGpuAddressRange(uint64_t address, uint64_t) { return address - g_memory.Address(0) < g_memory.words.size() * 4u; }
static Graphics::RenderContext& GetGpuResources() { return *Graphics::g_renderer; }
#define GT_STOPS_MEMORY
#include "gt_stops_cut.inc"
#undef GT_STOPS_MEMORY
static void ReadGuestOnGpuThread(uint64_t address, void* data, uint64_t size) {
	if (IsGpuAddressRange(address, size) && Graphics::GuestGpu::IsGpuThread()) {
		if (!g_memory.AllPages(address, size, [](uint32_t page) { return !g_memory.held[page]; }) && TryReadGpuCleanBacking(address, data, size)) {
			return;
		}
		Graphics::g_renderer->buffers.ReadOnGpuThread(address, static_cast<uint32_t*>(data), size);
		return;
	}
	std::memcpy(data, reinterpret_cast<const void*>(address), size); // (A worker gives the handler its own copy.)
}
} // namespace Libs::LibKernel::Memory

namespace Libs::Graphics {

bool GtWhere::On() noexcept { return t_on; }
// The engine's lines in a draw's and a compute step's way (its DrawPhaseTimer, too).
namespace DrawLines {
static void NoteDrawRepeat(const HW::Shader&) { g_draw_repeats++; } // KYTY_DEBUG_DRAW_REPEAT's lock and hash sets.
#ifndef STEP
#define STEP t_steps++;
#endif
#include "gt_draw_lines_cut.inc"
#undef STEP
uint64_t DrawPhaseTimer::Hash() { return 0; }
} // namespace DrawLines
// pipelineCache.cpp: a stage's reads of its shader tables on this thread.
namespace ShaderRecompiler::IR {
struct SrtRuntime {
	using Read = bool (*)(void*, uint64_t, std::span<uint32_t>);
	Read read_memory = nullptr, read_specialization_memory = nullptr, read_memory_block = nullptr;
};
} // namespace ShaderRecompiler::IR
constexpr uint64_t NullGuestRegionEnd = 0x100000;
static bool        GuestRangeMapped(uint64_t address, uint64_t) { return address >= g_memory.Address(0); }
static bool        ReadShaderGuestMemoryOnGpuThread(void*, uint64_t address, std::span<uint32_t> values) {
    if (address < NullGuestRegionEnd) {
        std::fill(values.begin(), values.end(), 0u);
        return true;
    }
    LibKernel::Memory::ReadGuestOnGpuThread(address, values.data(), values.size_bytes());
    return true;
}
static bool ReadShaderGuestMemory(void*, uint64_t address, std::span<uint32_t> values) {
	return LibKernel::Memory::TryReadGpuCleanBacking(address, values.data(), values.size_bytes());
}
static bool ReadShaderGuestBlockOnGpuThread(void*, uint64_t address, std::span<uint32_t> values) {
	if (!g_memory.AllPages(address, values.size_bytes(), [](uint32_t page) { return !g_memory.held[page]; })) {
		return false;
	}
	std::memcpy(values.data(), reinterpret_cast<const void*>(address), values.size_bytes());
	return true;
}
#define GT_STOPS_SHADER
#include "gt_stops_cut.inc"
#undef GT_STOPS_SHADER
// A draw or compute step whose shader tables nobody read ahead: as ProgramCache::Get, twice (two stages with the same table).
static void ReadShaderTables(uint64_t address, uint32_t words) {
	ShaderRecompiler::IR::SrtRuntime runtime {ReadShaderGuestMemoryOnGpuThread, ReadShaderGuestMemory, ReadShaderGuestBlockOnGpuThread};
	if (t_gt_shader_reads != nullptr) {
		GtWatchShaderReads(runtime);
	}
	std::array<uint32_t, 16> values {};
	for (uint32_t i = 0; i < 2; i++) {
		const auto table = std::span(values).first(words);
		if (!runtime.read_memory_block(nullptr, address, table)) {
			(void)runtime.read_memory(nullptr, address, table);
		}
		(void)runtime.read_memory(nullptr, 64, table); // (A null base: no table.)
	}
}
static bool IsDrawOpcode(uint32_t opcode);
#define KYTY_PM4_NOINLINE
#define GT_STOPS_PLACES
#include "gt_stops_cut.inc"
#undef GT_STOPS_PLACES
#undef KYTY_PM4_NOINLINE

namespace FrameCapture {
static bool IsActive() { return false; }
static void NoteEopWrite(uint64_t, uint64_t, uint64_t) {}
} // namespace FrameCapture
namespace FrameReplay = FrameCapture;
static void AddAddrWatchRange(uint64_t, uint64_t) {}
struct CommandSchedulerLabels {
	static void NoteGuestLabel(uint64_t, uint64_t, uint64_t) {}
};
// (ReadIndirectPairs asks these of a processor with a split worker, which there is none of here.)
#define GetSplitWorker() m_split_worker
#define IsRangeGpuDirtyHint(...) m_fork_busy
#define CommandScheduler CommandSchedulerLabels
#include "gt_stops_cut.inc"
#undef CommandScheduler
#undef GetSplitWorker
#undef IsRangeGpuDirtyHint

namespace {

void Check(bool condition, const char* text, uint64_t got = 0, uint64_t want = 0) {
	if (!condition) {
		std::fprintf(stderr, "GtStopsTests: %s (got %llu, want %llu)\n", text, static_cast<unsigned long long>(got),
		             static_cast<unsigned long long>(want));
		std::fflush(stderr);
		std::_Exit(1);
	}
}
void Same(uint64_t got, uint64_t want, const char* text) { Check(got == want, text, got, want); }

// --- Streams -------------------------------------------------------------------------------------------------------

constexpr uint32_t Page = GuestMemory::PageWords;
struct Op {
	enum What : uint32_t {
		Registers, // A register table: `words` words at `word`.
		Draw,      // With its vertex tables: `words` words at `word`, and as many a page and 16 words behind. (words 0: none.)
		CardWrite, // A compute step writes there.
		ByAddress, // A compute step writes wherever it likes (there, but nobody knows).
		Label,     // The packet loop writes there.
		Flush,     // Any other item.
		Download,  // Not in the stream: a download of that page begins,
		Arrive,    //   and what is on its way arrives.
		Frame,     // The frame ends.
	} what = Flush;
	uint32_t word = 0, words = 0;
	bool     ahead = false; // Draw: its tables were read ahead (else when the draw is made).
	bool     writes = false; // Draw: its shader writes its own first table.
	uint32_t shader = 0;     // Draw, CardWrite, ByAddress: its shader table, ShaderWords there. (0: none.)
};
constexpr uint32_t SecondTable = Page + 16u, ShaderWords = 6u;

struct Stream {
	std::vector<Op>                       ops;
	std::vector<uint32_t>                 packets;
	std::vector<std::pair<uint32_t, uint32_t>> draws; // Where a draw's packet is, and which op it is.
	std::vector<std::pair<uint32_t, uint32_t>> steps; // And a compute step's.

	void Make() {
		const auto header = [](uint32_t opcode, uint32_t dwords) { return 0xc0000000u | ((dwords - 2u) << 16u) | (opcode << 8u); };
		const auto put    = [this](std::initializer_list<uint32_t> packet) { packets.insert(packets.end(), packet); };
		packets.clear();
		draws.clear();
		steps.clear();
		for (uint32_t i = 0; i < ops.size(); i++) {
			const auto& op      = ops[i];
			const auto  address = g_memory.Address(op.word);
			switch (op.what) {
				case Op::Registers:
					put({header(Pm4::IT_SET_SH_REG_INDIRECT, 5), static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32u), 0, op.words / 2u});
					break;
				case Op::Draw:
					put({header(Pm4::IT_SET_SH_REG, 5), 5u, op.shader, op.words != 0 ? op.word : 0u, op.words});
					draws.emplace_back(static_cast<uint32_t>(packets.size()), i);
					put({header(Pm4::IT_DRAW_INDEX_2, 6), 0xffffffffu, 0u, 0u, static_cast<uint32_t>(draws.size()), 0u});
					break;
				case Op::CardWrite:
				case Op::ByAddress:
					steps.emplace_back(static_cast<uint32_t>(packets.size()), i);
					put({header(Pm4::IT_DISPATCH_DIRECT, 5), i, 0, 0, 0});
					break;
				case Op::Label: put({header(Pm4::IT_WRITE_DATA, 5), i, 0, 0, 0}); break;
				case Op::Flush: put({header(Pm4::IT_EVENT_WRITE, 2), 0x407u}); break;
				default: put({header(Pm4::IT_SET_BASE, 4), i, 0, 0}); break; // (A packet that is no item, and ends a run.)
			}
		}
	}
};
const Stream* g_stream = nullptr;

// --- What the engine's handlers find ---------------------------------------------------------------------------------

std::array<uint64_t, GtWhere::Kinds> g_seen {}; // Places of the handlers, as they begin.
void See() {
	if (t_fork == nullptr) {
		g_seen[GtWhere::g_place.kind.load(std::memory_order_relaxed) % GtWhere::Kinds]++;
	}
}
bool g_expect_places = true;
void At(GtWhere::Kind kind, const char* text) {
	See();
	if (g_expect_places && t_fork == nullptr) {
		Same(GtWhere::g_place.kind.load(std::memory_order_relaxed), kind, text);
	}
}

bool g_usual = false; // Marks of one way only, for a measurement: a draw and a compute step as Parts has them.
DrawLines::Parts::DrawCase UsualDraw() {
	using DrawLines::Parts::ShaderType;
	return {.stages = {{ShaderType::Vertex, 4, 0, false, 3}, {ShaderType::Pixel, 3, 5, true, 3}}, .vertex = {3}, .index = {&g_usual}, .state = {4, {true}}, .targets_kept = true, .pipeline_found = true};
}
DrawLines::Parts::DrawCase g_usual_draw = UsualDraw();
DrawLines::Parts::Stage    g_usual_step {DrawLines::Parts::ShaderType::Compute, 5, 2, false, 2};
void                       UsualDrawMarks() {
    DrawLines::Parts::Draw(g_usual_draw, [](GtWhere::Kind) { t_steps++; });
}
void UsualStepMarks() {
	DrawLines::Parts::Step(g_usual_step, false, false, [](GtWhere::Kind) { t_steps++; }, [] { t_steps++; });
}
uint32_t Length(uint32_t header) { return KYTY_PM4_LEN(header) - 1u; }
uint32_t SetSh(CommandProcessor& cp, uint32_t header, const uint32_t* b, uint32_t, uint32_t) {
	for (uint32_t i = 1; i < Length(header); i++) {
		cp.m_sh_ctx.reg[(b[0] + i - 1u) % 8u] = b[i];
	}
	return Length(header);
}
uint32_t SetShTable(CommandProcessor& cp, uint32_t header, const uint32_t* b, uint32_t, uint32_t) {
	At(GtWhere::Registers, "a register table is read in another place");
	(void)ReadIndirectPairs(cp, reinterpret_cast<uint32_t*>(b[0] | (uint64_t {b[1]} << 32u)), b[3] & 0x3fffu);
	return Length(header);
}
uint32_t Compute(CommandProcessor& cp, uint32_t header, const uint32_t* b, uint32_t, uint32_t) {
	At(GtWhere::Start, "a compute step begins in another place");
	(g_usual ? UsualStepMarks : DrawLines::ComputeMarks)();
	auto&       buffers = cp.m_renderer.buffers;
	const auto& op      = g_stream->ops[b[0]];
	if (op.shader != 0 && t_speculated_draw == nullptr) {
		ReadShaderTables(g_memory.Address(op.shader), ShaderWords);
	}
	cp.CurrentBuffer().rendering = false;
	if (op.what == Op::ByAddress) {
		buffers.CardStores(g_memory.Address(op.word), 1);
	} else {
		const std::vector<uint32_t> values(op.words, 7u);
		buffers.CardWrites(g_memory.Address(op.word), values);
	}
	return Length(header);
}
uint32_t WriteLabel(CommandProcessor& cp, uint32_t header, const uint32_t* b, uint32_t, uint32_t) {
	At(GtWhere::Events, "a label is written in another place");
	const auto& op               = g_stream->ops[b[0]];
	cp.CurrentBuffer().rendering = false;
	for (uint32_t i = 0; i < op.words; i++) {
		cp.m_renderer.buffers.LabelWrite(g_memory.Address(op.word + i), 9u);
	}
	QueueSyncWrite("wd", reinterpret_cast<const void*>(g_memory.Address(op.word)), op.words * 4u, 9u);
	return Length(header);
}
uint32_t Outside(CommandProcessor& cp, uint32_t header, const uint32_t* b, uint32_t, uint32_t) {
	auto&       buffers = cp.m_renderer.buffers;
	const auto& op      = g_stream->ops[b[0]];
	switch (op.what) {
		case Op::Download: buffers.StartDownload(g_memory.Address(op.word), 4u, true); break;
		case Op::Arrive:
			while (buffers.Arrives()) {
			}
			break;
		case Op::Frame:
			buffers.EndTick();
			buffers.TickFrame();
			break;
		default: break;
	}
	return Length(header);
}
uint32_t Pass(CommandProcessor&, uint32_t header, const uint32_t*, uint32_t, uint32_t) { return Length(header); }

constexpr auto CpOpSetShaderReg = SetSh;
constexpr auto CpOpIndirectShRegs = SetShTable;
constexpr auto CpOpDispatchDirect = Compute;
constexpr auto CpOpWriteData = WriteLabel;
constexpr auto CpOpSetBase = Outside;
constexpr auto CpOpSetContextReg = Pass, CpOpSetUconfigReg = Pass, CpOpIndirectCxRegs = Pass, CpOpIndirectUcRegs = Pass, CpOpIndexType = Pass,
               CpOpIndexBufferSize = Pass, CpOpNumInstances = Pass, CpOpDispatchIndirect = Pass, CpOpWaitRegMem32 = Pass, CpOpWaitRegMem64 = Pass,
               CpOpIndirectBuffer = Pass, CpOpIndexBase = Pass, CpOpClearState = Pass, CpOpDrawIndirect = Pass, CpOpDrawIndirectMulti = Pass,
               CpOpPfpSyncMe = Pass, CpOpDrawIndexAuto = Pass, CpOpCondExec = Pass, CpOpSetPredication = Pass, CpOpCopyData = Pass,
               CpOpEventWriteEop = Pass, CpOpEventWriteEos = Pass, CpOpDmaData = Pass, CpOpRewind = Pass, CpOpWriteConstRam = Pass,
               CpOpDumpConstRam = Pass, CpOpIncrementCeCounter = Pass, CpOpIncrementDeCounter = Pass, CpOpWaitOnCeCounter = Pass,
               CpOpWaitOnDeCounterDiff = Pass, CpOpGetLodStats = Pass, CpOpDispatchReset = Pass, CpOpWaitFlipDone = Pass, CpOpPushMarker = Pass,
               CpOpPopMarker = Pass, CpOpFlip = Pass, CpOpReleaseMem = Pass, CpOpContextState = Pass, CpOpPssr = Pass;

} // namespace

uint32_t CpSetShaderReg(CommandProcessor& cp, uint32_t header, const uint32_t* b, uint32_t, uint32_t, bool) { return SetSh(cp, header, b, 0, 0); }
#include "fork_hooks_cut.inc"
constinit const std::array<cp_op_parser_func_t, 256>        g_cp_op_func        = MakeOpcodeDispatchTable();
constinit const std::array<cp_op_parser_func_t, Pm4::R_NUM> g_cp_op_custom_func = MakeCustomOpcodeDispatchTable();

void CommandProcessor::EmitGlobalBarrier(uint32_t) {
	At(GtWhere::Events, "a flush in another place");
	CurrentBuffer().rendering = false;
}
void GuestGpu::ProcessCommands() {}

// The vertex tables of a draw, from its registers.
static void Tables(const HW::Shader& sh, VertexTableReads& reads) {
	reads.count    = sh.reg[7] != 0 ? 2u : 0u;
	reads.reads[0] = {g_memory.Address(sh.reg[6]), sh.reg[7]};
	reads.reads[1] = {g_memory.Address(sh.reg[6] + SecondTable), sh.reg[7]};
	reads.complete = true;
}
static void Prepare(const HW::Shader& sh, SpeculatedDraw& draw) {
	Tables(sh, draw.prepared.vertex_tables);
	draw.prepared.valid     = true;
	draw.read_set.count     = sh.reg[5] != 0 ? 1u : 0u;
	draw.read_set.ranges[0] = {g_memory.Address(sh.reg[5]), ShaderWords * 4u};
}
static DrawForker*       g_running = nullptr; // The forker of the run with workers.
static std::atomic<bool> g_hold_worker {false}, g_join_seen {false}; // A worker stays until the GPU thread waits for it.

void RenderExecutor::DrawIndex(uint64_t, CommandBuffer& buffer, const DrawIndexArgs& args) {
	auto&      scheduler = context->scheduler;
	const bool worker    = t_fork != nullptr;
	if (worker) {
		if (g_hold_worker.load(std::memory_order_acquire)) {
			const auto last = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (!g_join_seen && std::chrono::steady_clock::now() < last) {
				g_join_seen = GtWhere::g_place.kind.load(std::memory_order_relaxed) == GtWhere::Workers;
				std::this_thread::yield();
			}
			g_hold_worker = false;
		}
	} else {
		At(GtWhere::Registers, "a draw begins in another place");
		DrawLines::g_draw_phases.Begin();
		(args.index_count % 2u == 0 ? DrawLines::DrawIndexTests : DrawLines::DrawAutoTests)(*buffer.sh);
		At(g_expect_places ? GtWhere::Tests : GtWhere::Events, "a draw behind the caches' tests is in another place");
		if (g_usual) {
			UsualDrawMarks();
		} else {
			DrawLines::DrawMarks();
		}
		At(g_expect_places ? GtWhere::Record : GtWhere::Events, "a draw that is recorded is in another place");
		DrawLines::g_draw_phases.End(1);
		// (A worker that has not begun at the join is sent home, and with it what this test is about.)
		while (t_fork_quiesce != nullptr && !g_running->m_window.quiesced && scheduler.begun.load(std::memory_order_acquire) < scheduler.posted) {
			std::this_thread::yield();
		}
		if (t_speculated_draw != nullptr) {
			t_speculated_draw->prepared.valid = false; // Taken, as GetGraphicsPrograms does.
		} else {
			VertexTableReads reads;
			Tables(*buffer.sh, reads);
			for (uint32_t i = 0; i < reads.count; i++) { // As ShaderApplyAttribSemantics.
				std::array<uint32_t, 16> words {};
				LibKernel::Memory::ReadGuestOnGpuThread(reads.reads[i].address, words.data(), reads.reads[i].dwords * 4u);
				if (auto* log = t_vertex_table_reads; log != nullptr) {
					log->reads[log->count++] = reads.reads[i];
				}
			}
			if (buffer.sh->reg[5] != 0) {
				ReadShaderTables(g_memory.Address(buffer.sh->reg[5]), ShaderWords);
			}
		}
	}
	if (!worker) {
		if (const auto& draw = g_stream->ops[g_stream->draws.at(args.index_count - 1u).second]; draw.writes) {
			const std::vector<uint32_t> values(draw.words, 7u);
			context->buffers.CardWrites(g_memory.Address(draw.word), values);
		}
	}
	if (!buffer.rendering) {
		if (ForkBail("new pass")) {
			return;
		}
		ForkNote("new pass");
		buffer.rendering = true;
	}
	Recorded draw;
	draw.args   = args;
	draw.worker = worker;
	(worker ? scheduler.capture[t_fork->index].draws : scheduler.stream).push_back(draw);
}

namespace {

// --- The count to hold it against ----------------------------------------------------------------------------------

struct Truth {
	GtStops::Count                    count;
	std::vector<GtStops::Hit>         each;  // Of all tables, in the stream's order (a draw's shader table comes first).
	std::vector<bool>                 stops; // Whether it is a stop.
	std::vector<uint64_t>             items; // For which item.
};
// Of all items, from the first on.
Truth CountHere(const Stream& stream) {
	struct Write {
		uint32_t word = 0, words = 0;
		uint64_t item = 0;
	};
	std::vector<Write> writes;
	std::set<uint32_t> on_card; // Words.
	struct Load {               // A download: its words, and the pages that it lets go when it arrives.
		std::set<uint32_t> words, pages;
	};
	std::deque<Load>   on_way;
	std::set<uint32_t> held;
	std::set<uint32_t> brought;       // Words that a stop of the first stage brought, and that the card did not write since.
	uint64_t           last_stop = 1; // The item it stopped for.
	uint64_t           item      = 0;
	Truth              truth;
	const auto page = [](uint32_t word) { return word / GuestMemory::PageWords; };
	const auto on   = [&](const std::set<uint32_t>& set, uint32_t word, uint32_t words) {
        const auto it = set.lower_bound(word);
        return it != set.end() && *it < word + words;
	};
	const auto coming   = [&](uint32_t word, uint32_t words) { return std::any_of(on_way.begin(), on_way.end(), [&](const auto& l) { return on(l.words, word, words); }); };
	const auto download = [&](uint32_t word, uint32_t words) { // The whole pages.
		const auto first = page(word), last = page(word + words - 1u);
		Load       load;
		for (auto it = on_card.lower_bound(first * Page); it != on_card.end() && page(*it) <= last; it = on_card.erase(it)) {
			load.words.insert(*it);
		}
		if (load.words.empty()) {
			return;
		}
		for (auto p = first; p <= last; p++) {
			if (held.contains(p)) {
				for (auto& earlier: on_way) {
					earlier.pages.erase(p);
				}
				load.pages.insert(p);
			}
		}
		on_way.push_back(std::move(load));
	};
	const auto arrive = [&] {
		for (const auto p: on_way.front().pages) {
			held.erase(p);
		}
		on_way.pop_front();
	};
	struct Card {
		bool bytes = false, page = false;
	};
	const auto card = [&](uint32_t word, uint32_t words) {
		Card c {on(on_card, word, words) || coming(word, words)};
		for (auto p = page(word); p <= page(word + words - 1u); p++) {
			c.page = c.page || held.contains(p);
		}
		return c;
	};
	const auto look = [&](GtStops::Table table, uint32_t word, uint32_t words, uint64_t for_item, const Card& now) {
		truth.count.read[table]++;
		bool bytes = false, pages = false, stop = false;
		for (const auto& w: writes) {
			if (w.item >= for_item || w.item + GtStops::Queue < for_item) {
				continue;
			}
			const bool here = w.word < word + words && word < w.word + w.words;
			bytes           = bytes || here;
			stop            = stop || (here && w.item >= last_stop);
			pages           = pages || (page(w.word) <= page(word + words - 1u) && page(word) <= page(w.word + w.words - 1u));
		}
		const auto hit = bytes        ? GtStops::QueueBytes
		                 : now.bytes ? GtStops::CardBytes
		                 : pages     ? GtStops::QueuePage
		                 : now.page  ? GtStops::CardPage
		                              : GtStops::InMemory;
		if (now.bytes) { // On the card: a stop, unless an earlier one brought it.
			for (auto w = word; w < word + words; w++) {
				stop = stop || !brought.contains(w);
			}
		}
		if (stop) {
			last_stop = for_item;
			for (auto w = page(word) * Page; w < (page(word + words - 1u) + 1u) * Page; w++) {
				brought.insert(w);
			}
			truth.count.stops[table]++;
		}
		if (hit != GtStops::InMemory) {
			truth.count.hits[table][hit]++;
		}
		truth.each.push_back(hit);
		truth.stops.push_back(stop);
		truth.items.push_back(for_item);
	};
	std::set<uint32_t> waited; // Pages of the reads that did, in this draw.
	const auto read = [&](uint32_t word, uint32_t words) { // The GPU thread waits for bytes that are not there.
		if (on(on_card, word, words) || coming(word, words)) {
			waited.insert(page(word));
			waited.insert(page(word + words - 1u));
			download(word, words);
			while (coming(word, words)) {
				arrive();
			}
		}
	};
	const auto write = [&](uint32_t word, uint32_t words) {
		writes.push_back({word, words, item});
		for (uint32_t w = word; w < word + words; w++) {
			on_card.insert(w);
			brought.erase(w);
			held.insert(page(w));
			for (auto& load: on_way) {
				load.pages.erase(page(w));
			}
		}
		truth.count.writes++;
	};
	const auto shader = [&](const Op& op) {
		if (op.shader != 0) {
			look(GtStops::Shaders, op.shader, ShaderWords, item, card(op.shader, ShaderWords));
			if (!op.ahead) {
				read(op.shader, ShaderWords);
			}
		}
	};
	for (const auto& op: stream.ops) {
		if (writes.size() > 4000u) { // (What has left the queue.)
			std::erase_if(writes, [&](const Write& w) { return w.item + GtStops::Queue + 2u < item; });
		}
		switch (op.what) {
			case Op::Registers:
				look(GtStops::Registers, op.word, op.words, item + 1u, card(op.word, op.words));
				read(op.word, op.words);
				break;
			case Op::Draw: {
				item++;
				waited.clear();
				std::array<Card, 2>           found {};
				const std::array<uint32_t, 2> words {op.word, op.word + SecondTable};
				for (uint32_t i = 0; i < 2 && op.words != 0; i++) {
					found[i] = card(words[i], op.words);
					if (!op.ahead) {
						read(words[i], op.words);
					}
				}
				shader(op);
				for (uint32_t i = 0; i < 2 && op.words != 0; i++) {
					if (!op.ahead) { // (The engine tells it behind the draw: a page that a wait for others freed is not seen.)
						found[i].page = card(words[i], op.words).page || waited.contains(page(words[i])) || waited.contains(page(words[i] + op.words - 1u));
					}
					look(GtStops::Vertices, words[i], op.words, item, found[i]);
				}
				if (op.writes) {
					write(op.word, op.words);
				}
				break;
			}
			case Op::CardWrite:
				item++;
				shader(op);
				write(op.word, op.words);
				break;
			case Op::ByAddress:
				item++;
				shader(op);
				truth.count.by_address++;
				break;
			case Op::Label:
				item++;
				writes.push_back({op.word, op.words, item});
				for (uint32_t w = op.word; w < op.word + op.words; w++) {
					while (coming(w, 1)) {
						arrive();
					}
					on_card.erase(w);
					if (!on(on_card, page(w) * Page, Page) && !coming(page(w) * Page, Page)) {
						held.erase(page(w));
					}
				}
				break;
			case Op::Flush: item++; break;
			case Op::Download: download(op.word, 1); break;
			case Op::Arrive:
				while (!on_way.empty()) {
					arrive();
				}
				break;
			case Op::Frame: truth.count.frames++; break;
		}
	}
	truth.count.items = truth.count.all_items = item;
	return truth;
}

// --- A run -----------------------------------------------------------------------------------------------------------

struct Run {
	GtStops::Count now;
	std::string    line;
	uint64_t       worker_draws = 0, dropped = 0, draws = 0;
	bool           late = false;
};
std::map<const uint32_t*, uint32_t> g_ahead; // The draws whose tables were read ahead: packet, op.
SpeculatedDraw                      g_prepared;

// `gap`: items between two stretches, on average; 0: all items count (KYTY_GT_WHERE=2).
Run Play(Stream& stream, uint32_t workers, uint64_t gap = 0, bool on = true, uint32_t seed = 1) {
	g_memory.Reset();
	stream.Make();
	g_stream      = &stream;
	auto renderer = std::make_unique<RenderContext>();
	g_renderer    = renderer.get();
	g_ahead.clear();
	for (const auto* list: {&stream.draws, &stream.steps}) {
		for (const auto& [at, op]: *list) {
			if (stream.ops[op].ahead) {
				g_ahead[stream.packets.data() + at] = op;
			}
		}
	}
	DrawSpeculator::s_take = [](const uint32_t* packet) -> SpeculatedDraw* {
		const auto found = g_ahead.find(packet);
		if (found == g_ahead.end()) {
			return nullptr;
		}
		HW::Shader sh;
		const auto& op = g_stream->ops[found->second];
		sh.reg[5]      = op.shader;
		sh.reg[6]      = op.word;
		sh.reg[7]      = op.what == Op::Draw ? op.words : 0u;
		Prepare(sh, g_prepared);
		return &g_prepared;
	};
	PipelineCache::s_prepare = Prepare;
	GuestGpu gpu;
	gpu.context = renderer.get();
	g_gpu_state = &gpu;
	g_gt_stops.~GtStops();
	new (&g_gt_stops) GtStops();
	if (on) {
		g_gt_stops.m_gap = gap;
		g_gt_stops.Start(gap == 0, seed);
	}
	CommandProcessor cp(*renderer, 0);
	renderer->scheduler.cmd.cx = &cp.m_ctx;
	renderer->scheduler.cmd.sh = &cp.m_sh_ctx;
	renderer->scheduler.cmd.uc = &cp.m_ucfg;
	cp.m_speculator            = std::make_unique<DrawSpeculator>();
	if (workers != 0) {
		cp.m_forker          = std::make_unique<DrawForker>(*renderer, 0);
		cp.m_forker->m_count = workers;
	}
	g_running = cp.m_forker.get();
	Pm4Execution execution;
	execution.m_buffer_stack.push_back({std::span<const uint32_t>(stream.packets), 0});
	{
		const GtWhere::Scope place(GtWhere::Registers); // As CommandProcessor::Process.
		cp.ProcessPm4(execution);
		if (on) {
			Same(GtWhere::g_place.kind.load(), GtWhere::Registers, "the place behind the last packet");
		}
	}
	Run run {.now = g_gt_stops.Now(), .draws = renderer->scheduler.stream.size()};
	GtStops::Report report;
	run.line = report.Line(g_gt_stops);
	if (cp.m_forker != nullptr) {
		const auto& stats = cp.m_forker->m_stats;
		run.worker_draws  = stats.worker_draws;
		run.dropped       = stats.discards;
		run.late          = cp.m_forker->m_left != 0 || cp.m_forker->m_revoked != 0 || cp.m_forker->m_off;
		for (const auto& [name, count]: stats.reasons) {
			run.late = run.late || (name != nullptr && std::string_view(name) == "stopped");
		}
		cp.m_forker.reset();
	}
	g_gpu_state = nullptr;
	Same(run.draws, stream.draws.size(), "draws");
	return run;
}

// (What an item writes is noted when the next one begins.)
void End(Stream& stream) {
	stream.ops.push_back({Op::Flush});
	stream.ops.push_back({Op::Frame});
}

const char* const TableNames[] = {"register tables", "vertex tables", "shader tables"};
const char* const HitNames[]   = {"bytes in the queue", "bytes on the card", "page in the queue", "page on the card"};
void Compare(const GtStops::Count& got, const GtStops::Count& want, const std::string& text) {
	for (uint32_t t = 0; t < GtStops::Tables; t++) {
		Same(got.read[t], want.read[t], (text + ": " + TableNames[t]).c_str());
		for (uint32_t h = 0; h < GtStops::Hits; h++) {
			Same(got.hits[t][h], want.hits[t][h], (text + ": " + TableNames[t] + ", " + HitNames[h]).c_str());
		}
		Same(got.stops[t], want.stops[t], (text + ": stops at " + TableNames[t]).c_str());
	}
	Same(got.items, want.items, (text + ": items").c_str());
	Same(got.all_items, want.all_items, (text + ": all items").c_str());
	Same(got.frames, want.frames, (text + ": frames").c_str());
	Same(got.writes, want.writes, (text + ": writes").c_str());
	Same(got.by_address, want.by_address, (text + ": writes by address").c_str());
}

// --- One table each ------------------------------------------------------------------------------------------------

struct Case {
	const char*     name;
	std::vector<Op> before; // The table: 8 words at 5 * Page + 64 (a draw: and 8 on the next page).
	GtStops::Hit    want;
	uint32_t        items = 0; // Then so many other items.
};
constexpr uint32_t T = 5u * Page + 64u;
const Case Cases[] = {
    {"nothing", {}, GtStops::InMemory},
    {"written, in the queue", {{Op::CardWrite, T, 8}}, GtStops::QueueBytes},
    {"its last word", {{Op::CardWrite, T + 5u, 1}}, GtStops::QueueBytes},
    {"its first word", {{Op::CardWrite, T - 3u, 4}}, GtStops::QueueBytes},
    {"a write that ends in front of it", {{Op::CardWrite, T - 4u, 4}}, GtStops::QueuePage},
    {"a write that begins behind it", {{Op::CardWrite, T + 40u, 4}}, GtStops::QueuePage},
    {"a write around all of it", {{Op::CardWrite, 4u * Page, 2u * Page}}, GtStops::QueueBytes},
    {"a write around many pages", {{Op::CardWrite, Page, 40u * Page}}, GtStops::QueueBytes},
    {"another page", {{Op::CardWrite, 7u * Page, 8}}, GtStops::InMemory},
    {"the page in front", {{Op::CardWrite, 5u * Page - 8u, 8}}, GtStops::InMemory},
    {"the last item of the queue", {{Op::CardWrite, T, 8}}, GtStops::QueueBytes, 255},
    {"out of the queue, on the card", {{Op::CardWrite, T, 8}}, GtStops::CardBytes, 256},
    {"long out of the queue, on the card", {{Op::CardWrite, T, 8}}, GtStops::CardBytes, 2000},
    {"out of the queue, on its way", {{Op::CardWrite, T, 8}, {Op::Download, T}}, GtStops::CardBytes, 256},
    {"out of the queue, in memory", {{Op::CardWrite, T, 8}, {Op::Download, T}, {Op::Arrive}}, GtStops::InMemory, 256},
    {"in the queue, in memory by now", {{Op::CardWrite, T, 8}, {Op::Download, T}, {Op::Arrive}}, GtStops::QueueBytes, 10},
    {"the page is on the card", {{Op::CardWrite, T + 100u, 8}}, GtStops::CardPage, 256},
    {"arrived, and the page written again", {{Op::CardWrite, T, 8}, {Op::Download, T}, {Op::Arrive}, {Op::CardWrite, T + 100u, 8}}, GtStops::CardPage, 256},
    {"on the card, and the page in the queue", {{Op::CardWrite, T, 8}, {Op::Flush}, {Op::CardWrite, T + 100u, 8}}, GtStops::CardBytes, 254},
    {"a label in the queue", {{Op::Label, T + 2u, 2}}, GtStops::QueueBytes, 255},
    {"a label out of the queue", {{Op::Label, T + 2u, 2}}, GtStops::InMemory, 256},
    {"a label on the page", {{Op::Label, T + 200u, 2}}, GtStops::QueuePage, 3},
    {"written by address", {{Op::ByAddress, T}}, GtStops::InMemory},
    {"by address, behind one that is known", {{Op::CardWrite, T, 8}, {Op::ByAddress, T}}, GtStops::QueueBytes, 9},
};

void TestCases() {
	const std::pair<const char*, Op> readers[] = {{"registers", {Op::Registers, T, 8}},
	                                              {"a draw", {Op::Draw, T, 8}},
	                                              {"a draw read ahead", {Op::Draw, T, 8, true}},
	                                              {"a draw's shader", {Op::Draw, 0, 0, false, false, T}},
	                                              {"a draw's shader read ahead", {Op::Draw, 0, 0, true, false, T}},
	                                              {"a step's shader", {Op::CardWrite, 50u * Page, 8, false, false, T}},
	                                              {"a step's shader read ahead", {Op::CardWrite, 50u * Page, 8, true, false, T}},
	                                              {"a step by address, its shader", {Op::ByAddress, 50u * Page, 0, false, false, T}}};
	for (const auto& c: Cases) {
		for (const auto& [name, op]: readers) {
			for (const uint32_t around: {0u, 77u, 255u}) { // (At other places of the queue's halves.)
				Stream stream;
				stream.ops.insert(stream.ops.end(), around, Op {Op::Flush});
				stream.ops.insert(stream.ops.end(), c.before.begin(), c.before.end());
				stream.ops.insert(stream.ops.end(), c.items, Op {Op::Flush});
				stream.ops.push_back(op);
				End(stream);
				const auto truth = CountHere(stream);
				const auto text  = std::string(c.name) + ", " + name;
				Same(truth.each.at(0), c.want, ("this test's own count: " + text).c_str());
				Same(truth.stops.at(0) ? 1u : 0u, c.want == GtStops::QueueBytes || c.want == GtStops::CardBytes ? 1u : 0u, ("this test's own stops: " + text).c_str());
				Compare(Play(stream, 0).now, truth.count, text);
			}
		}
	}
}

// Stops, not hits: what one stop covers is no second one.
void TestStops() {
	constexpr uint32_t U = 8u * Page + 32u;
	const Op           read {Op::Registers, T, 8}, other {Op::Registers, U, 8}, write {Op::CardWrite, T, 8}, write_other {Op::CardWrite, U, 8};
	const Op           ahead {Op::Draw, 0, 0, true, false, T}; // (Nobody reads it for real, so it stays on the card.)
	const Op           wait {Op::Flush};
	struct {
		const char*     name;
		std::vector<Op> ops;
		uint64_t        stops, hits; // Hits: bytes, in the queue or on the card.
	} const cases[] = {
	    {"the same table twice", {write, read, read}, 1, 2},
	    {"written again in between", {write, read, write, read}, 2, 2},
	    {"two tables, both on the card behind the first stop", {write, write_other, read, other}, 2, 2},
	    {"two labels: the first stop empties the queue", {{Op::Label, T, 2}, {Op::Label, U, 2}, read, other}, 1, 2},
	    {"a label behind the stop", {{Op::Label, T, 2}, read, {Op::Label, U, 2}, other}, 2, 2},
	    {"a table that stays on the card was brought by the stop", {write, ahead, ahead, ahead}, 1, 3},
	    {"brought, and other bytes of its page written", {write, ahead, {Op::CardWrite, T + 100u, 8}, ahead}, 1, 2},
	    {"brought, and written again", {write, ahead, write, ahead}, 2, 2},
	    {"another table on the page that was brought", {{Op::CardWrite, T, 40}, ahead, {Op::Draw, 0, 0, true, false, T + 20u}}, 1, 2},
	    {"a draw stops once for two tables of the queue", {{Op::Label, T, 2}, {Op::Label, T + SecondTable, 2}, wait, {Op::Draw, T, 8, true}}, 1, 2},
	};
	for (const auto& c: cases) {
		Stream stream;
		stream.ops = c.ops;
		End(stream);
		const auto truth = CountHere(stream);
		uint64_t   stops = 0, hits = 0;
		for (uint32_t t = 0; t < GtStops::Tables; t++) {
			stops += truth.count.stops[t];
			hits += truth.count.hits[t][GtStops::QueueBytes] + truth.count.hits[t][GtStops::CardBytes];
		}
		Same(stops, c.stops, (std::string("this test's own stops: ") + c.name).c_str());
		Same(hits, c.hits, (std::string("this test's own hits: ") + c.name).c_str());
		Compare(Play(stream, 0).now, truth.count, c.name);
	}
}

// What a draw or compute step writes itself is no reason for it to stop, but one for the next.
void TestEdges() {
	for (const bool ahead: {false, true}) {
		Stream own;
		own.ops.push_back({Op::Draw, T, 8, ahead, true});
		own.ops.push_back({Op::Draw, T, 8, true});
		own.ops.push_back({Op::CardWrite, 9u * Page, 8, ahead, false, 9u * Page});
		own.ops.push_back({Op::Draw, 0, 0, true, false, 9u * Page});
		End(own);
		const auto want = CountHere(own);
		Check(want.each.at(0) == GtStops::InMemory && want.each.at(2) == GtStops::QueueBytes && want.each.at(4) == GtStops::InMemory &&
		          want.each.at(5) == GtStops::QueueBytes,
		      "this test's own count of a draw that writes");
		Compare(Play(own, 0).now, want.count, "a draw that writes its own table");
	}
}

// --- By chance -----------------------------------------------------------------------------------------------------

Stream RandomStream(uint32_t seed, uint32_t count, bool runs) {
	std::mt19937 rng(seed);
	const auto   r = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
	const uint32_t pages = 2u + r(12);
	const auto     place = [&](uint32_t) { return r(pages) * Page + r(60) * 16u + (r(4) == 0 ? r(16) : 0u); };
	const auto     shader = [&] { return r(3) == 0 ? 0u : place(8) + 1u; };
	Stream         stream;
	uint32_t in_run = 0;
	for (uint32_t i = 0; i < count; i++) {
		if (in_run != 0) { // (A run for the workers: draws, with tables in between.)
			in_run--;
			if (r(3) == 0) {
				stream.ops.push_back({Op::Registers, place(8), 2u * (1u + r(8))});
			}
			stream.ops.push_back({Op::Draw, place(8), 1u + r(8), true, false, shader()});
			continue;
		}
		switch (const auto what = r(100); what) {
			case 0: End(stream); break;
			case 1: stream.ops.push_back({Op::Arrive}); break;
			case 2: stream.ops.push_back({Op::Download, place(8)}); break;
			case 3: stream.ops.push_back({Op::ByAddress, place(8), 0, false, false, shader()}); break;
			case 4: stream.ops.insert(stream.ops.end(), r(500), Op {Op::Flush}); break;
			default:
				if (what < 15) {
					stream.ops.push_back({Op::CardWrite, place(8), r(5) == 0 ? 1u + r(2000) : 1u + r(16), r(2) == 0, false, shader()});
				} else if (what < 18) {
					stream.ops.push_back({Op::Label, place(8), 1u + r(2)});
				} else if (what < 30) {
					stream.ops.push_back({Op::Flush});
				} else if (what < 60) {
					stream.ops.push_back({Op::Registers, place(8), 2u * (1u + r(8))});
				} else if (runs) {
					in_run = 30u + r(60);
				} else {
					stream.ops.push_back({Op::Draw, place(8), r(5) == 0 ? 0u : 1u + r(8), r(2) == 0, false, shader()});
				}
		}
	}
	End(stream);
	return stream;
}

void TestRandom(uint32_t streams) {
	std::array<uint64_t, GtStops::Hits + 1u> found {};
	uint64_t                                 stops = 0;
	for (uint32_t seed = 1; seed <= streams; seed++) {
		auto       stream = RandomStream(seed, 3000, false);
		const auto truth  = CountHere(stream);
		Compare(Play(stream, 0).now, truth.count, "random stream " + std::to_string(seed));
		for (const auto hit: truth.each) {
			found[hit]++;
		}
		stops += static_cast<uint64_t>(std::count(truth.stops.begin(), truth.stops.end(), true));
	}
	for (const auto n: found) {
		Check(n > 200, "the random streams have too few of a kind", n, 200);
	}
	const auto hits = found[GtStops::QueueBytes] + found[GtStops::CardBytes];
	Check(stops > 1000 && stops * 5u < hits * 4u, "the random streams have too few stops, or none that covers a second hit", stops, hits);
	std::fprintf(stderr, "GtStopsTests: %u random streams, tables: %llu bytes in the queue, %llu on the card, %llu/%llu page only, %llu in memory; %llu stops\n",
	             streams, static_cast<unsigned long long>(found[0]), static_cast<unsigned long long>(found[1]),
	             static_cast<unsigned long long>(found[2]), static_cast<unsigned long long>(found[3]), static_cast<unsigned long long>(found[4]),
	             static_cast<unsigned long long>(stops));
}

// With draw workers: the tables they read are counted as if this thread had read them, in the same order. A window that is
// dropped is done again by this thread, and counts once.
void TestWorkers(uint32_t streams) {
	uint64_t worker_draws = 0, dropped = 0, late = 0;
	for (uint32_t seed = 1; seed <= streams; seed++) {
		auto       stream = RandomStream(1000u + seed, 200, true);
		const auto truth  = CountHere(stream);
		for (const uint32_t workers: {1u, 2u}) {
			const auto run = Play(stream, workers);
			Compare(run.now, truth.count, "stream " + std::to_string(seed) + " with " + std::to_string(workers) + " workers");
			worker_draws += run.worker_draws;
			dropped += run.dropped;
			late += run.late ? 1u : 0u;
		}
	}
	Check(worker_draws > 1000, "the workers did too few draws", worker_draws, 1000);
	std::fprintf(stderr, "GtStopsTests: %u streams with workers: %llu draws of workers, %llu windows dropped, %llu streams with a late worker\n",
	             streams, static_cast<unsigned long long>(worker_draws), static_cast<unsigned long long>(dropped),
	             static_cast<unsigned long long>(late));
}

// A write leaves the queue 256 items later, also when the items are draws of the first or the second worker: their tables
// around that point, one by one.
void TestWorkersQueue() {
	for (uint32_t items = 160; items <= 260; items += 7) {
		Stream stream;
		stream.ops.push_back({Op::CardWrite, T, 8});
		stream.ops.insert(stream.ops.end(), items, Op {Op::Flush});
		for (uint32_t i = 0; i < 100; i++) {
			stream.ops.push_back({Op::Draw, T, 4, true});
		}
		stream.ops.push_back({Op::Flush});
		stream.ops.push_back({Op::Draw, T, 4, true});
		End(stream);
		const auto truth = CountHere(stream);
		for (const uint32_t workers: {0u, 1u, 2u}) {
			Compare(Play(stream, workers).now, truth.count, "a write that leaves the queue, " + std::to_string(workers) + " workers");
		}
	}
}

// While this thread waits for a worker it is in Workers.
void TestJoin() {
	Stream stream;
	stream.ops.insert(stream.ops.end(), 60, Op {Op::Draw, T, 4, true});
	End(stream);
	g_join_seen   = false;
	g_hold_worker = true;
	const auto run = Play(stream, 1);
	Check(run.worker_draws != 0 || run.late, "no draw of a worker");
	Check(g_join_seen, "the wait for a worker is not in its place");
	g_hold_worker = false;
}

// As players run it: stretches of the stream, by chance. The line's numbers for each frame come out near the truth, also for work
// that comes only in every second or every 16th frame, and a stretch counts what the same items have when all are counted.
void TestSampled() {
	Stream stream;
	for (uint32_t f = 0; f < 1600; f++) {
		for (uint32_t i = 0; i < 200; i++) {
			stream.ops.push_back({Op::Registers, 6u * Page, 8});                      // Never written.
			stream.ops.push_back({Op::Registers, T, 8});                              // Written 20 times in each second frame.
			stream.ops.push_back({Op::Draw, 9u * Page + 512u, 8, true, false, 9u * Page}); // Vertex: the page on the card. Shader: in each 16th.
			if (f % 2u == 0 && i % 10u == 5) {
				stream.ops.push_back({Op::Label, T, 2});
			}
			if (f % 16u == 3 && i % 2u == 0) {
				stream.ops.push_back({Op::CardWrite, 9u * Page, 8});
			}
		}
		stream.ops.push_back({Op::Frame});
	}
	const auto truth = CountHere(stream);
	double     want[4] {}, got[4] {};
	const auto add = [](double* to, const GtStops::Count& c) {
		const auto scale = static_cast<double>(c.all_items) / static_cast<double>(c.items) / static_cast<double>(c.frames);
		to[0] += static_cast<double>(c.stops[GtStops::Registers]) * scale;
		to[1] += static_cast<double>(c.stops[GtStops::Shaders]) * scale;
		to[2] += static_cast<double>(c.hits[GtStops::Vertices][GtStops::CardPage] + c.hits[GtStops::Vertices][GtStops::QueuePage]) * scale;
		to[3] += static_cast<double>(c.read[GtStops::Shaders]) * scale;
	};
	add(want, truth.count);
	Check(want[0] > 9.5 && want[0] < 10.5 && want[1] > 6.0 && want[1] < 6.5, "this test's own stops of each frame", static_cast<uint64_t>(want[1]), 6);
	constexpr uint32_t Runs = 12;
	std::string        line;
	for (uint32_t seed = 1; seed <= Runs; seed++) {
		const auto run = Play(stream, 0, 3000, true, seed * 7919u);
		add(got, run.now);
		const auto part = static_cast<double>(run.now.items) / static_cast<double>(run.now.all_items);
		Check(part > 0.12 && part < 0.26, "the part that is looked at", static_cast<uint64_t>(part * 1000.0), 180);
		Same(run.now.all_items, truth.count.all_items, "all items");
		line = run.line;
	}
	for (uint32_t i = 0; i < 4; i++) {
		got[i] /= Runs;
		Check(got[i] > want[i] * 0.85 && got[i] < want[i] * 1.15, ("by chance, number " + std::to_string(i) + ": " + line).c_str(),
		      static_cast<uint64_t>(got[i] * 100.0), static_cast<uint64_t>(want[i] * 100.0));
	}
	std::fprintf(stderr, "GtStopsTests: a frame: stops %.2f %.2f (%.2f %.2f by chance), %s", want[0], want[1], got[0], got[1], line.c_str());

	// One stretch against the count of all: from its first item that counts on, stops too (one item earlier or later at its ends).
	auto       random = RandomStream(77, 9000, false);
	const auto all    = CountHere(random);
	const auto run    = Play(random, 0, 2000, true, 5);
	Check(run.now.items >= GtStops::Stretch, "no stretch");
	uint64_t near_to = UINT64_MAX;
	for (uint64_t from = 1; from + run.now.items <= all.count.items + 1u && run.now.items == GtStops::Stretch; from++) {
		uint64_t off = 0;
		std::array<uint64_t, GtStops::Tables> stops {}, read {};
		for (size_t i = 0; i < all.items.size(); i++) {
			const auto table = i; // (By place in the stream.)
			if (all.items[table] >= from && all.items[table] < from + GtStops::Stretch) {
				read[0]++;
				stops[0] += all.stops[table] ? 1u : 0u;
			}
		}
		const auto sum = [](const auto& a) { return a[0] + a[1] + a[2]; };
		off            = (sum(stops) > sum(run.now.stops) ? sum(stops) - sum(run.now.stops) : sum(run.now.stops) - sum(stops)) +
		      (sum(read) > sum(run.now.read) ? sum(read) - sum(run.now.read) : sum(run.now.read) - sum(read));
		near_to = std::min(near_to, off);
	}
	Check(run.now.items != GtStops::Stretch || near_to <= 3, "a stretch has other stops than its items", near_to, 3);
}

// The gaps: what is looked at, and that they differ. (A log without writes.)
struct EmptyLog {
	struct Write {
		uint64_t begin = 0, end = 0;
	};
	static uint64_t From() { return 0; }
	static uint64_t End() { return 0; }
	static Write    At(uint64_t) { return {}; }
};
void TestGaps() {
	auto               stops = std::make_unique<GtStops>();
	std::set<uint64_t> gaps;
	uint64_t           items = 0, idle = 0;
	stops->Start(false, 12345);
	constexpr uint64_t Items = 14'000'000; // (30 seconds.)
	for (; items < Items; items++) {
		if (stops->Due()) {
			stops->Items(EmptyLog {});
		}
		if (stops->Logging()) {
			if (idle != 0) {
				gaps.insert(idle);
			}
			idle = 0;
		} else {
			idle++;
		}
	}
	t_gt_looking    = false;
	const auto part = static_cast<double>(stops->Now().items) / static_cast<double>(Items), want = static_cast<double>(GtStops::Stretch) / static_cast<double>(GtStops::MeanGap);
	Check(part > want * 0.75 && part < want * 1.25, "the part of the items that counts", static_cast<uint64_t>(part * 1e6), static_cast<uint64_t>(want * 1e6));
	Check(gaps.size() > 30 && *gaps.begin() < GtStops::MeanGap / 10u && *gaps.rbegin() > GtStops::MeanGap * 19u / 10u, "gaps of one length", gaps.size(), 47);
	std::fprintf(stderr, "GtStopsTests: %zu stretches in 30 seconds, %.2f%% of all items\n", gaps.size(), part * 100.0);
}

// A line of the largest numbers.
void TestLine() {
	auto stops = std::make_unique<GtStops>();
	stops->HasLog(true);
	GtStops::Each(stops->m_now, [](size_t, uint64_t& n) { n = 99'999; });
	for (auto& hits: stops->m_now.hits) { // (A table is one hit at most.)
		hits = {24'999, 24'999, 24'999, 24'999};
	}
	stops->m_now.frames = 0;
	stops->m_started    = true;
	stops->NextFrame();
	GtStops::Report report;
	const auto      line = report.Line(*stops);
	Check(line.size() <= 221u && line.back() == '\n', ("a line of 220 characters: " + line).c_str(), line.size(), 221);
	Check(line.starts_with("gt-stops: stops=300k | regs=100k stops=100k queue=25k/25k card="), ("thousands: " + line).c_str());
	Check(report.Line(*stops).find("regs=0.0 ") != std::string::npos, "a second line counts from the first");
	stops->HasLog(false);
	Check(report.Line(*stops).starts_with("gt-stops: stops=? | regs=0.0 stops=? queue=?/? card=0.0/0.0 | vertex="), "without the engine's log");
	// By hand: 2 frames of 1000 items, 100 of them looked at.
	auto        hand = std::make_unique<GtStops>();
	auto&       n    = hand->m_now;
	hand->HasLog(true);
	hand->m_started = true;
	n.read          = {10, 20, 30};
	n.stops         = {1, 2, 3};
	n.hits          = {{{4, 5, 6, 7}, {0, 0, 0, 0}, {8, 9, 10, 11}}};
	n.items         = 100;
	n.all_items     = 2000;
	n.writes        = 12;
	n.by_address    = 1;
	n.frames        = 1;
	hand->NextFrame();
	GtStops::Report other;
	const auto      by_hand = other.Line(*hand);
	Check(by_hand == "gt-stops: stops=60 | regs=100 stops=10 queue=40/60 card=50/70 | vertex=200 stops=20 queue=0.0/0.0 card=0.0/0.0 | shader=300 stops=30 "
	                 "queue=80/100 card=90/110 | writes=120 by-address=10 looked=5.00\n",
	      ("a line by hand: " + by_hand).c_str());
}

// --- What a draw pays ----------------------------------------------------------------------------------------------

// The engine's lines for the switch run in every draw and compute step of the streams here. With KYTY_GT_WHERE alone they take no
// lock and allocate nothing, and KYTY_DEBUG_DRAW_REPEAT's counter (a lock, hash sets) stays out.
void TestDrawPath() {
	Same(static_cast<uint64_t>(DrawLines::Asks), 3, "renderDraw.cpp asks DrawTestsWatched in another place, too: add it to gtWhere/cut.cmake");
	Same(static_cast<uint64_t>(DrawLines::AsksOn), 20, "renderDraw.cpp uses GtWhere in another place, too: add it to gtWhere/cut.cmake (see parts.h), then count again");
	Check(DrawLines::Marks > 20 && DrawLines::StepMarks == 7, "too few marks were cut out", DrawLines::Marks, 20);
	for (uint32_t opcode = 0; opcode < 256; opcode++) {
		Check((GtPlaces[opcode] == GtDraw) == IsDrawOpcode(opcode), "GtPlaces does not know a draw's packet, or takes another for one", opcode);
	}
	HW::Shader sh;
	GtWhere::Set(GtWhere::Registers);
	const auto before = t_allocations, repeats = g_draw_repeats;
	g_gt_stops.~GtStops();
	new (&g_gt_stops) GtStops();
	g_gt_stops.Start(false, 1);
	RenderContext* const none = g_renderer;
	for (uint32_t i = 0; i < 2000; i++) { // (Between two stretches, as nearly always.)
		(void)GtEnterPacket(none->buffers, GtPlaces[Pm4::IT_DRAW_INDEX_2], 0);
		DrawLines::g_draw_phases.Begin(i % 2u == 0);
		DrawLines::DrawIndexTests(sh);
		DrawLines::DrawAutoTests(sh);
		DrawLines::DrawMarks();
		UsualDrawMarks();
		DrawLines::g_draw_phases.End(1);
		GtLeavePacket(none->buffers);
		(void)GtEnterPacket(none->buffers, GtPlaces[Pm4::IT_DISPATCH_DIRECT], 0);
		DrawLines::ComputeMarks();
		UsualStepMarks();
		GtLeavePacket(none->buffers);
	}
	g_gt_stops.NextFrame();
	Same(g_gt_stops.Now().all_items, 4000, "items of the draws");
	Same(t_allocations - before, 0, "a draw allocates memory for KYTY_GT_WHERE");
	Same(g_draw_repeats - repeats, 0, "a draw runs KYTY_DEBUG_DRAW_REPEAT's counter for KYTY_GT_WHERE");
	Check(g_draw_repeats == 0, "a draw of the streams ran KYTY_DEBUG_DRAW_REPEAT's counter", g_draw_repeats);
#ifdef GT_COUNT_ALLOCATIONS
	const auto count_me = std::make_unique<volatile int>(3); // (That the count works.)
	Check(t_allocations != before && *count_me == 3, "allocations are not seen");
#endif
}

// Without KYTY_GT_WHERE. (KYTY_DEBUG_DRAW_REPEAT is on here: its counter runs for each draw, as ever.)
void TestOff() {
	constexpr uint8_t Untouched = 77;
	GtWhere::g_place.kind       = Untouched;
	g_expect_places             = false;
	for (uint32_t seed = 1; seed <= 6; seed++) {
		auto       stream = RandomStream(seed, 1500, seed > 3);
		const auto run    = Play(stream, seed > 3 ? 2 : 0, 0, false);
		Compare(run.now, {}, "without the switch");
		Check(run.now.all_items == 0 && g_gt_stops.m_item == 0 && !g_gt_stops.Logging() && g_gt_stops.m_own_count == 0, "something was noted");
		Same(GtWhere::g_place.kind.load(), Untouched, "the byte was written");
		for (uint32_t i = 0; i < 3000; i++) { // (Asked all the same.)
			g_gt_stops.NextFrame();
			Check(!g_gt_stops.Due() && !g_gt_stops.Logging() && !g_gt_stops.Looking() && !t_gt_looking, "a dry run that was not started");
		}
		Same(g_gt_stops.Published().frames, 0, "a frame of a dry run that was not started");
		Check(t_vertex_table_reads == nullptr && t_gt_waited_reads == nullptr && t_gt_shader_reads == nullptr, "a thread-local stayed");
	}
	Check(g_draw_repeats > 1000, "KYTY_DEBUG_DRAW_REPEAT's counter does not run with its own switch", g_draw_repeats, 1000);
	for (uint32_t kind = 0; kind < GtWhere::Kinds; kind++) {
		Check(kind == Untouched % GtWhere::Kinds || g_seen[kind] == 0, "a handler saw another byte", kind);
	}
}

} // namespace
} // namespace Libs::Graphics

// Every allocation of this program, by thread. (The thread checker has its own.)
#ifdef GT_COUNT_ALLOCATIONS
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete" // (It is their match.)
#endif
void* operator new(size_t bytes) {
	Libs::Graphics::t_allocations++;
	if (void* p = std::malloc(bytes != 0 ? bytes : 1u); p != nullptr) {
		return p;
	}
	throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
#endif

int main(int argc, char** argv) {
	using namespace Libs::Graphics;
	const bool off = argc > 1 && std::strcmp(argv[1], "off") == 0;
	// As the launcher and the title's profile set them; the workers leave tables on the card to the GPU thread, which waits.
	for (const auto& [name, value]: {std::pair {"KYTY_FORK_DRAWS", "3"}, {"KYTY_PM4_FAST_REGS", "2"}, {"KYTY_INDIRECT_REGS_BACKING", "1"},
	                                 {"KYTY_FORK_TABLE_CHECK", "1"}, {"KYTY_FORK_WORKERS", "2"}, {"KYTY_FORK_WORKER_PERCENT", "25"}}) {
#ifdef _WIN32
		_putenv_s(name, value);
#else
		setenv(name, value, 1);
#endif
	}
	if (off) {
#ifdef _WIN32
		_putenv_s("KYTY_DEBUG_DRAW_REPEAT", "1");
#else
		setenv("KYTY_DEBUG_DRAW_REPEAT", "1", 1);
#endif
	}
	GtWhere::t_on = !off;
	if (off) {
		TestOff();
	} else {
		TestCases();
		TestStops();
		TestEdges();
		TestRandom(40);
		TestSampled();
		TestGaps();
		TestLine();
		TestWorkers(40);
		TestWorkersQueue();
		TestJoin();
		TestDrawPath();
	}
	std::fprintf(stderr, "GtStopsTests: ok%s\n", off ? " (off)" : "");
	return 0;
}
