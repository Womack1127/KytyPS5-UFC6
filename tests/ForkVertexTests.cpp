// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Multi-thread rendering and vertex tables that the card writes: the list of a draw's attributes, and the addresses, strides
// and record counts of its vertex buffers. Workers and look-ahead threads read them long before the draw. While the card's
// bytes are on their way they find the old ones, and a draw made from those shows triangles between wrong vertices.
// Each stream here is run by the graphics thread alone first, without workers and without a look-ahead: it reads each table
// when it gets there, and waits for the card if it must. All other runs have to issue the same draws, with the same vertex
// buffers and the same index buffer.
// The engine's code runs as it is: drawForker.cpp (included below), and from the table in guest memory to the prepared draw
// the functions listed in forkVertex/cut.cmake (and, for BufferCache and the fork functions, forkTables/cut.cmake). Guest memory is the model of fork_tables_tests (forkTables/cardMemory.h),
// the renderer that of fork_hooks_tests (forkHooks/engine.h), the look-ahead reads all at once (forkVertex/lookAhead.h).
// Where the order of two threads matters the streams force it. A join asks a worker to stop when it is held up for 50 ms, by a
// busy computer for example. The draws have to be right then, too, but how far the workers got says nothing: such a stream is
// played again.
// Results go to stderr (the engine's own lines go to stdout).
//   fork_vertex_tests                  all checks, with KYTY_FORK_VERTEX_CHECK=1, KYTY_AHEAD_VERTEX_CHECK=1 and
//                                      KYTY_FORK_TABLE_CHECK=1
//   fork_vertex_tests off              without them, as players run it: the fault is there, and the log's "old-bytes:" line tells
//                                      the truth about each stream (OldTables): "changed" stays 0 where all draws are right, and a
//                                      wrong stream is counted somewhere
//   fork_vertex_tests workers|ahead    with KYTY_FORK_VERTEX_CHECK=1 alone (and that for register tables), or
//                                      KYTY_AHEAD_VERTEX_CHECK=1 alone: each cures its own side
//   fork_vertex_tests as-before        all three 0: the fault is there, and nothing is counted
//   fork_vertex_tests trace <draws> <table of draw> <case> [<mode>]     one stream: who made each draw, and the stops
//   fork_vertex_tests trace-off ...    the same without the checks
//   ... hold <ms>                      behind each of these: some streams hold a worker up for so long
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <memory>
#include <optional>
#include <random>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#define FORK_HOOKS_OWN_MEMORY "cardMemory.h"
#define FORK_HOOKS_OWN_DRAWS "draws.h"
#define FORK_HOOKS_OWN_SPECULATOR "lookAhead.h"
#include "engine.h"

#define private public // The test reads the forker's counters and picks the number of workers.
#include "graphics/guest_gpu/command_processor/drawForker.cpp"
#undef private

// --- The engine's functions, and what they ask of it that has no part in this ---------------------------------------

namespace Common {
inline std::string HostInlineChain(uint64_t) { return {}; }
} // namespace Common
namespace Libs::Graphics::Config {
constexpr bool GraphicsDebugDumpEnabled() { return false; }
} // namespace Libs::Graphics::Config

namespace Libs::LibKernel::Memory {
namespace {
Graphics::RenderContext* g_gpu_resources = nullptr;
Graphics::RenderContext& GetGpuResources() { return *g_gpu_resources; }
bool                     IsGpuAddressRange(uint64_t, uint64_t) { return true; }
void                     NoteFieldReader(uint64_t, uint64_t) {}
thread_local uint64_t    t_debug_reading_shader = 0;
thread_local uint32_t    t_debug_reading_stage  = 0;
// Windows' function, for a debug switch of ReadGuestOnGpuThread that this test never sets.
[[maybe_unused]] int CaptureStackBackTrace(uint32_t, uint32_t, void**, void*) { return 0; }
// A read at a guest address. On a held page it faults: the graphics thread then downloads the page and waits.
void CopyFromGuest(void* data, const void* from, uint64_t size) {
	const auto address = reinterpret_cast<uint64_t>(from);
	if (Graphics::GuestGpu::IsGpuThread()) {
		g_gpu_resources->buffers.ReadOnGpuThread(address, static_cast<uint32_t*>(data), size);
		return;
	}
	if (!g_memory.AllPages(address, size, [](uint32_t page) { return !g_memory.held[page]; })) {
		g_memory.faults++;
	}
	const std::shared_lock lock(g_memory.lock);
	std::memcpy(data, from, size);
}
} // namespace
#define FORK_VERTEX_MEMORY
#include "fork_vertex_cut.inc"
#undef FORK_VERTEX_MEMORY
} // namespace Libs::LibKernel::Memory

namespace Libs::Graphics {

CommandProcessor::~CommandProcessor() = default;
using LibKernel::Memory::g_memory;
using LibKernel::Memory::GuestMemory;
using MemoryKind = LibKernel::Memory::Kind;
#include "fork_tables_cut.inc"
#define FORK_TABLES_CACHE
#include "fork_tables_cut.inc"
#undef FORK_TABLES_CACHE

#include "cardMemory.inc"

#define FORK_VERTEX_SHADER
#include "fork_vertex_cut.inc"
#undef FORK_VERTEX_SHADER

static bool EnvEnabled(const char* text) { return text != nullptr && text[0] == '1'; }
static int  CarryMode() { return 0; }
static uint64_t ShaderMapVersion() { return 1; }

// Three attributes, as an AGC shader header lists them.
constexpr uint32_t Attributes = 3;
static constexpr std::array<ShaderSemantic, Attributes> g_semantics {
    {{.semantic = 0, .hardware_mapping = 8, .size_in_elements = 3}, {.semantic = 1, .hardware_mapping = 11, .size_in_elements = 3},
     {.semantic = 2, .hardware_mapping = 14, .size_in_elements = 2}}};

// PrepareGraphicsStages for a vertex shader whose user registers 0..3 point to the two tables.
static std::array<ShaderParams, 3> PrepareGraphicsStages(const GraphicContext&, const HW::VertexShaderInfo& vertex,
                                                         const HW::PixelShaderInfo&, const HW::ShaderRegisters&,
                                                         const HW::Context&, const HW::UserConfig&,
                                                         std::span<const Prospero::ColorComponentMapping, 8>, bool,
                                                         std::array<ShaderVertexInputInfo, 3>& info, ShaderPixelInputInfo&,
                                                         ShaderParams&) {
	ResetVertexInputInfo(info[0]);
	const auto table = [&vertex](uint32_t reg) {
		return reinterpret_cast<const uint32_t*>(vertex.user[reg] | (uint64_t {vertex.user[reg + 1u]} << 32u));
	};
	ShaderApplyAttribSemantics(info[0], g_semantics, table(0), table(2));
	ShaderDetectBuffers(info[0]);
	return {};
}
static bool PredictGraphicsDraw(const HW::Context&, const HW::Shader&, const HW::UserConfig&, bool& ps_active,
                                std::array<Prospero::ColorComponentMapping, RENDER_COLOR_ATTACHMENTS_MAX>&) {
	ps_active = false;
	return true;
}
static void CaptureGraphicsStageRegisters(GraphicsStageRegisters& to, const HW::VertexShaderInfo& vertex, const HW::PixelShaderInfo&,
                                          const HW::ShaderRegisters&, const HW::Context&, const HW::UserConfig&,
                                          std::span<const Prospero::ColorComponentMapping, 8>, bool) {
	to.vertex = vertex.user;
}
static bool SameGraphicsStageRegisters(const GraphicsStageRegisters& a, const HW::VertexShaderInfo& vertex, const HW::PixelShaderInfo&,
                                       const HW::ShaderRegisters&, const HW::Context&, const HW::UserConfig&,
                                       std::span<const Prospero::ColorComponentMapping, 8>, bool) {
	return a.vertex == vertex.user;
}
static bool SameVertexInputInfo(const ShaderVertexInputInfo&, const ShaderVertexInputInfo&) { return true; }
static bool SamePixelInputInfo(const ShaderPixelInputInfo&, const ShaderPixelInputInfo&) { return true; }
static constexpr bool RefreshFastEnabled() { return true; } // (As the launcher sets it, KYTY_REFRESH_FAST=1.)
static constexpr bool VerifyRefreshFast() { return false; }
static struct {
	std::atomic<uint64_t> draws {0}, vt_skipped {0}, verify_diff {0};
	void                  MaybePrint() {}
} g_refresh_fast_stats;

#define FORK_VERTEX_PREPARE
#include "fork_vertex_cut.inc"
#undef FORK_VERTEX_PREPARE
#define FORK_VERTEX_CURRENT
#include "fork_vertex_cut.inc"
#undef FORK_VERTEX_CURRENT

// (The cut part returns null where a worker gives the draw up.)
const ShaderVertexInputInfo* PipelineCache::VertexInputs(const HW::Context& context, const HW::Shader& shaders,
                                                         const HW::UserConfig& user_config,
                                                         std::array<ShaderVertexInputInfo, 3>& vertex_info) {
	enum class ProgramWait { Wait, Prefetch };
	constexpr auto                                       wait        = ProgramWait::Wait;
	constexpr bool                                       tess_active = false, pixel_active = false, can_inplace = true;
	const auto&                                          vertex_regs = shaders.GetVs();
	const auto&                                          pixel_regs  = shaders.GetPs();
	const HW::ShaderRegisters                            sh;
	const std::array<Prospero::ColorComponentMapping, 8> mapping {};
	const std::span<const Prospero::ColorComponentMapping, 8> target_export_mapping(mapping);
	ShaderPixelInputInfo                                 pixel_info;
	std::optional<ShaderParams>                          miss_pixel_params;
	std::optional<std::array<ShaderParams, 3>>           miss_vertex_params;
#define FORK_VERTEX_TAKE
#include "fork_vertex_cut.inc"
#undef FORK_VERTEX_TAKE
	if ((prepared == nullptr || !prepared->reads_current) && ForkBailHard("program lookup")) {
		return nullptr;
	}
	return use_inplace ? &prepared->prepared.vertex_info : vertex_info.data();
}

// --- The look-ahead -------------------------------------------------------------------------------------------------

void DrawSpeculator::Restart(CommandProcessor& registers, std::span<const Cursor> stack) {
	struct OtherThread { // For what is asked about this thread, it is one that prepares draws ahead.
		ForkLane* const fork = std::exchange(t_fork, nullptr);
		OtherThread() { t_look_ahead = true; }
		~OtherThread() {
			t_look_ahead = false;
			t_fork       = fork;
		}
	};
	m_draws.clear();
	const auto commands = stack.back().commands;
	const auto epoch    = m_renderer.CurrentBdaEpoch();
	const auto writes   = HW::g_context_register_writes;
	CommandProcessor shadow(m_renderer, 0);
	shadow.m_ctx    = registers.m_ctx;
	shadow.m_sh_ctx = registers.m_sh_ctx;
	shadow.m_ucfg   = registers.m_ucfg;
	const OtherThread identity;
	for (uint32_t offset = stack.back().offset_dw; offset < commands.size();) {
		const auto* packet = commands.data() + offset;
		const auto  opcode = (packet[0] >> 8u) & 0xffu;
		if (opcode == Pm4::IT_WRITE_DATA) {
			break;
		}
		if (opcode == Pm4::IT_DRAW_INDEX_2 || opcode == Pm4::IT_DRAW_INDEX_OFFSET_2) {
			auto draw            = std::make_unique<SpeculatedDraw>();
			draw->backing_writes = LibKernel::Memory::BackingWriteGeneration();
			draw->read_epoch     = epoch;
			draw->read_after     = m_gpu_next.load(std::memory_order_acquire);
			if (m_renderer.pipelines.SpeculateGraphicsPrograms(shadow.m_ctx, shadow.m_sh_ctx, shadow.m_ucfg, m_renderer.buffers,
			                                                   *draw)) {
				m_draws[packet] = std::move(draw);
			}
		} else {
			(void)g_cp_op_func[opcode](shadow, packet[0], packet + 1, 0, 0);
		}
		offset += KYTY_PM4_LEN(packet[0]);
	}
	HW::g_context_register_writes = writes;
}
SpeculatedDraw* DrawSpeculator::Take(const uint32_t* packet) {
	const auto found = m_draws.find(packet);
	if (found == m_draws.end()) {
		return nullptr;
	}
	m_taken = std::move(found->second);
	m_draws.erase(found);
	m_taken->reads_current = ReadsCurrent(*m_taken, m_taken->global_reads_current);
	return m_taken.get();
}
void DrawSpeculator::Release(SpeculatedDraw*) { // (The engine's, without its ring.)
	if (const auto writes = m_renderer.GetBufferCache().GpuDirtyGeneration(); writes != m_seen_buffer_writes) {
		m_seen_buffer_writes    = writes;
		m_last_buffer_write_seq = m_gpu_seq;
	}
	m_gpu_seq++;
	m_gpu_next.store(m_gpu_seq, std::memory_order_release);
}

namespace {

#include "streams.inc"

// --- Streams --------------------------------------------------------------------------------------------------------

struct Tables { // Words in guest memory: a list of attributes, and the buffers it names.
	uint32_t attributes = 0, buffers = 0;
	bool     operator==(const Tables&) const = default;
};
struct Stream {
	std::vector<uint32_t>                         packets;
	uint32_t                                      draws = 0;
	std::vector<std::pair<uint32_t, uint32_t>>    memory; // Word, value: guest memory at the start (else 0).
	std::vector<std::pair<uint32_t, MemoryKind>>  kinds;  // Page, kind (else Backed).
	std::vector<std::vector<Step>>                steps;
	uint32_t late_table = UINT32_MAX; // What is on its way arrives right behind the first look ahead (or a worker's) at this word.
	Tables   set; // The tables the registers point to.
	uint32_t gives_up   = UINT32_MAX; // A worker leaves this draw behind the look at its tables, for a reason of its own.
	bool     read_later = true; // Behind the stream somebody downloads all that the card has. (Else nobody ever does.)

	static constexpr uint32_t Header(uint32_t opcode, uint32_t dwords) {
		return 0xc0000000u | ((dwords - 2u) << 16u) | (opcode << 8u);
	}
	void Add(std::initializer_list<uint32_t> packet) { packets.insert(packets.end(), packet); }
	void Sh(uint32_t reg, uint32_t value) { Add({Header(Pm4::IT_SET_SH_REG, 3), reg, value}); }
	void Cx(uint32_t reg, uint32_t value) { Add({Header(Pm4::IT_SET_CONTEXT_REG, 3), reg, value}); }
	void Use(const Tables& tables) {
		if (tables == set) {
			return;
		}
		const auto attributes = g_memory.Address(tables.attributes), buffers = g_memory.Address(tables.buffers);
		Sh(0, static_cast<uint32_t>(attributes));
		Sh(1, static_cast<uint32_t>(attributes >> 32u));
		Sh(2, static_cast<uint32_t>(buffers));
		Sh(3, static_cast<uint32_t>(buffers >> 32u));
		set = tables;
	}
	void Draw() {
		const uint32_t id = draws++;
		if (id % 4u == 3u) { // From the index base.
			Add({Header(Pm4::IT_INDEX_BASE, 3), 0x10000000u + id * 0x100u, 0x2u});
			Add({Header(Pm4::IT_DRAW_INDEX_OFFSET_2, 5), 0xffffffffu, id * 3u, 36u + id, 0});
		} else {
			Add({Header(Pm4::IT_DRAW_INDEX_2, 6), 0xffffffffu, 0x20000000u + id * 0x40u, 0x3u, 36u + id, 0});
		}
	}
	void RegisterTable(uint32_t word, uint32_t pairs) {
		const auto address = g_memory.Address(word);
		Add({Header(Pm4::IT_SET_SH_REG_INDIRECT, 5), static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32u), 0,
		     pairs});
		set = {};
	}
	void Compute(std::vector<Step> what) { // Ends the run and the pass.
		Add({Header(Pm4::IT_WRITE_DATA, 3), static_cast<uint32_t>(steps.size()), 0});
		steps.push_back(std::move(what));
	}
	void Put(uint32_t word, std::span<const uint32_t> values) {
		for (const auto value: values) {
			memory.emplace_back(word++, value);
		}
	}
};

std::vector<uint32_t> Words(const std::array<uint32_t, 4>& words) { return {words.begin(), words.end()}; }
// A vertex buffer as a shader's table holds it, and an attribute: which buffer, format, offset.
std::array<uint32_t, 4> VertexBuffer(uint32_t address, uint32_t stride, uint32_t records) {
	return {address, 0x5u | (stride << 16u), records, 0x00000facu};
}
constexpr uint32_t Attribute(uint32_t buffer, uint32_t offset, uint32_t format = 0x1du) {
	return buffer | (format << 5u) | (offset << 14u);
}

const Stream*     g_stream = nullptr;
DrawForker*       g_running = nullptr;
std::atomic<bool> g_arrived {false}; // What was on its way when the late table was read first.

uint32_t Draw(CommandProcessor& cp, uint32_t header, const uint32_t* body, uint32_t, uint32_t) {
	auto&      renderer  = cp.m_renderer;
	auto&      scheduler = renderer.scheduler;
	const bool worker    = t_fork != nullptr;
	const auto length    = KYTY_PM4_LEN(header) - 1u;
	if (!worker && t_fork_quiesce != nullptr && !g_running->m_window.quiesced) {
		// (A worker that has not begun at the join is sent home, and with it what this test is about.)
		while (scheduler.begun.load(std::memory_order_acquire) < scheduler.posted) {
			std::this_thread::yield();
		}
	}
	if (worker) {
		MaybeHold();
	}
	thread_local std::array<ShaderVertexInputInfo, 3> vertex_info;
	const auto* const inputs = renderer.pipelines.VertexInputs(cp.m_ctx, cp.m_sh_ctx, cp.m_ucfg, vertex_info);
	if (inputs == nullptr) {
		return length;
	}
	if (worker && (((header >> 8u) & 0xffu) == Pm4::IT_DRAW_INDEX_2 ? body[3] : body[2]) == 36u + g_stream->gives_up && ForkBail("a reason")) {
		return length;
	}
	auto& buffer = scheduler.Current();
	if (!buffer.rendering) {
		if (ForkBail("new pass")) {
			return length;
		}
		ForkNote("new pass");
		buffer.rendering = true;
	}
	const auto mix = [](uint64_t& hash, uint64_t value) { hash = (hash ^ value) * 0x100000001b3ull; };
	Recorded   draw;
	draw.args.index_type_and_size = cp.m_index_type_and_size;
	if (((header >> 8u) & 0xffu) == Pm4::IT_DRAW_INDEX_2) {
		draw.args.index_addr  = reinterpret_cast<const void*>(body[1] | (uint64_t {body[2]} << 32u));
		draw.args.index_count = body[3];
	} else {
		draw.args.index_addr  = reinterpret_cast<const void*>(cp.m_index_base_addr + uint64_t {body[1]} * 2u);
		draw.args.index_count = body[2];
	}
	uint64_t hash = 0xcbf29ce484222325ull; // Everything the vertex buffers and the pipeline's vertex input are made from.
	for (int i = 0; i < inputs->buffers_num; i++) {
		const auto& bound = inputs->buffers[i];
		for (const uint64_t value: {bound.addr, uint64_t {bound.stride}, uint64_t {bound.num_records}, uint64_t {bound.fetch_index}}) {
			mix(hash, value);
		}
	}
	for (int i = 0; i < inputs->resources_num; i++) {
		for (const auto field: inputs->resources[i].fields) {
			mix(hash, field);
		}
		mix(hash, static_cast<uint64_t>(inputs->resources_dst[i].buffer_index));
	}
	uint64_t other = 0;
	for (const auto r: cp.m_sh_ctx.reg) {
		mix(other, r);
	}
	draw.value     = hash;
	draw.sh        = static_cast<uint32_t>(other ^ (other >> 32u));
	draw.submit_id = inputs->buffers_num != 0 ? inputs->buffers[0].addr : 0; // (These three for the trace.)
	draw.cx        = inputs->buffers_num != 0 ? inputs->buffers[0].stride : 0;
	draw.uc        = inputs->buffers_num != 0 ? inputs->buffers[0].num_records : 0;
	draw.worker    = worker;
	(worker ? scheduler.capture[t_fork->index].draws : scheduler.stream).push_back(draw);
	return length;
}
void SetRegister(CommandProcessor& cp, uint32_t reg, uint32_t value) {
	if (NoDrawLooksAt(reg)) {
		return;
	}
	cp.m_sh_ctx.reg.at(reg) = value;
	if (reg < cp.m_sh_ctx.vs.user.size()) {
		cp.m_sh_ctx.vs.user[reg] = value;
	}
}
uint32_t SetSh(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	SetRegister(cp, body[0], body[1]);
	return 2;
}
uint32_t SetCx(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	cp.m_ctx.reg[body[0]] = body[1];
	HW::g_context_register_writes++;
	return 2;
}
uint32_t SetIndexBase(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	cp.m_index_base_addr = body[0] | (uint64_t {body[1]} << 32u);
	return 2;
}
uint32_t SetShTable(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	const auto            address = body[0] | (uint64_t {body[1]} << 32u);
	const auto            count   = body[3] & 0x3fffu;
	std::vector<uint32_t> copy;
	const auto*           pairs = reinterpret_cast<const uint32_t*>(address);
	if (t_fork == nullptr) { // (A worker hands over a copy. The look-ahead takes the backing, as the engine's does.)
		copy.resize(size_t {count} * 2u);
		if (t_look_ahead) {
			EXIT_IF(!LibKernel::Memory::TryReadBacking(address, copy.data(), copy.size() * 4u));
		} else {
			cp.m_renderer.buffers.ReadOnGpuThread(address, copy.data(), copy.size() * 4u);
		}
		pairs = copy.data();
	}
	for (uint32_t i = 0; i < count; i++) {
		SetRegister(cp, pairs[i * 2u], pairs[i * 2u + 1u]);
	}
	return 4;
}
uint32_t Compute(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	EXIT_IF(t_fork != nullptr);
	ForkNote("pass end");
	cp.m_renderer.scheduler.cmd.rendering = false;
	DoSteps(cp.m_renderer.buffers, g_stream->steps[body[0]]);
	return 2;
}

constexpr std::array<cp_op_parser_func_t, 256> Handlers() {
	std::array<cp_op_parser_func_t, 256> table {};
	table[Pm4::IT_DRAW_INDEX_2]        = Draw;
	table[Pm4::IT_DRAW_INDEX_OFFSET_2] = Draw;
	table[Pm4::IT_INDEX_BASE]          = SetIndexBase;
	table[Pm4::IT_SET_SH_REG]          = SetSh;
	table[Pm4::IT_SET_CONTEXT_REG]     = SetCx;
	table[Pm4::IT_SET_SH_REG_INDIRECT] = SetShTable;
	table[Pm4::IT_WRITE_DATA]          = Compute;
	return table;
}

} // namespace
constinit const std::array<cp_op_parser_func_t, 256> g_cp_op_func = Handlers();
namespace {

struct Mode {
	uint32_t    workers;
	bool        feed;  // The workers have a look-ahead of their own (KYTY_FORK_FEED), as players have.
	bool        ahead; // The graphics thread has one (KYTY_SPECULATE_THREADS), as players have.
	const char* name;
};
constexpr std::array<Mode, 6> Modes {{{1, false, false, "1 worker"},
                                      {2, false, false, "2 workers"},
                                      {2, true, false, "2 workers with a look-ahead"},
                                      {1, true, true, "1 worker, both sides with a look-ahead"},
                                      {2, true, true, "2 workers, both sides with a look-ahead"},
                                      {0, false, true, "no workers, the graphics thread with its look-ahead"}}};

struct Result {
	std::vector<Recorded>           draws;
	uint64_t                        kept = 0, forks = 0, dropped = 0, faults = 0;
	Counts                          registers, workers, ahead; // Register tables; vertex tables of the workers; of the graphics thread.
	bool                            late = false; // A worker was held up: how far they got depends on the computer.
	std::map<std::string, uint64_t> stops;

	[[nodiscard]] uint64_t Stops(const char* name) const {
		const auto found = stops.find(name);
		return found != stops.end() ? found->second : 0;
	}
	[[nodiscard]] Counts Old() const {
		Counts all = registers;
		all.Add(workers);
		all.Add(ahead);
		return all;
	}
};

// As CommandProcessor::ProcessPm4 runs the packets of one submission. `other_thread`: downloads arrive at any time.
Result Play(const Stream& stream, const Mode& mode, bool other_thread = false) {
	g_memory.Reset();
	for (const auto& [word, value]: stream.memory) {
		g_memory.words[word] = value;
	}
	for (const auto& [page, kind]: stream.kinds) {
		g_memory.kind[page] = kind;
	}
	g_memory.look_ahead = [] { return t_look_ahead; };
	g_arrived           = false;
	Result           result;
	auto             renderer = std::make_unique<RenderContext>();
	auto&            buffers  = renderer->buffers;
	CommandProcessor cp(*renderer, 0);
	g_stream                           = &stream;
	LibKernel::Memory::g_gpu_resources = renderer.get();
	g_memory.read_done                 = nullptr;
	if (stream.late_table != UINT32_MAX) {
		g_memory.read_done = [&stream, &buffers](uint64_t address) {
			if (address == g_memory.Address(stream.late_table) && !g_arrived.exchange(true)) {
				while (buffers.Arrives()) {
				}
			}
		};
	}
	cp.m_speculator        = std::make_unique<DrawSpeculator>(*renderer);
	if (mode.workers != 0) {
#if defined(_WIN32)
		_putenv_s("KYTY_FORK_FEED", mode.feed ? "1" : "0");
#else
		setenv("KYTY_FORK_FEED", mode.feed ? "1" : "0", 1);
#endif
		cp.m_forker          = std::make_unique<DrawForker>(*renderer, 0);
		cp.m_forker->m_count = mode.workers;
	}
	g_running = cp.m_forker.get();
	std::atomic<bool> quit {false};
	std::thread       other;
	if (other_thread) {
		other = std::thread([&quit, &buffers] {
			t_look_ahead = true; // (Not the graphics thread.)
			while (!quit) {
				if (!buffers.Arrives()) {
					std::this_thread::yield();
				}
			}
		});
	}
	uint32_t     since_restart = 0;
	Pm4Execution execution;
	execution.m_buffer_stack.push_back({std::span<const uint32_t>(stream.packets), 0});
	while (!execution.m_buffer_stack.empty()) {
		if (cp.m_fork_busy) {
			cp.ForkLoopCheck(execution, false);
		}
		auto& cursor = execution.m_buffer_stack.back();
		if (cursor.offset_dw == cursor.commands.size()) {
			execution.m_buffer_stack.pop_back();
			continue;
		}
		const auto* packet = cursor.commands.data() + cursor.offset_dw;
		const auto  total  = static_cast<uint32_t>(cursor.commands.size());
		const auto  opcode = (packet[0] >> 8u) & 0xffu;
		const bool  draw   = opcode == Pm4::IT_DRAW_INDEX_2 || opcode == Pm4::IT_DRAW_INDEX_OFFSET_2;
		t_speculated_draw  = draw && mode.ahead ? cp.m_speculator->Take(packet) : nullptr;
		cursor.offset_dw += g_cp_op_func[opcode](cp, packet[0], packet + 1, total - cursor.offset_dw, total) + 1u;
		t_speculated_draw = nullptr;
		if (draw) {
			cp.m_speculator->Release(nullptr);
		}
		if (draw && cp.m_forker != nullptr) {
			cp.ForkAfterDraw(cursor.commands, cursor.offset_dw, true);
		} else if (opcode == Pm4::IT_WRITE_DATA && mode.ahead) {
			// The walk over the next run begins now: the graphics thread has recorded the card's writes, nothing newer comes.
			cp.m_speculator->Restart(cp, execution.m_buffer_stack);
		}
		if (draw && mode.ahead && ++since_restart % 9u == 0) {
			// A walk that lost its place starts again in the middle of a run (DrawSpeculator::RestartDue). Its reads are
			// newer than the draw at which the card's last write was noticed.
			cp.m_speculator->Restart(cp, execution.m_buffer_stack);
		}
	}
	if (cp.m_fork_busy) {
		cp.ForkLeave(execution);
	}
	quit = true;
	if (other.joinable()) {
		other.join();
	}
	if (cp.m_forker != nullptr) {
		const auto& stats = cp.m_forker->m_stats;
		result.kept       = stats.worker_draws;
		result.forks      = stats.forks;
		result.dropped    = stats.discards;
		for (const auto& [name, count]: stats.reasons) {
			if (name != nullptr) {
				result.stops[name] += count;
			}
		}
		result.late = WaitForLateWorkers(*cp.m_forker);
		g_running = nullptr;
		cp.m_forker.reset();
	}
	g_memory.read_done = nullptr;
	FramesBehind(buffers, stream.read_later);
	result.registers = Counts::Of(buffers, 0);
	result.workers   = Counts::Of(buffers, 1);
	result.ahead     = Counts::Of(buffers, 2);
	result.faults      = g_memory.faults;
	result.draws       = std::move(renderer->scheduler.stream);
	return result;
}

// --- The cases: one draw of a run has tables of its own ------------------------------------------------------------

enum Case : uint32_t {
	Clean,         // The card wrote none of them, nor of their page.
	Buffers,       // The card wrote a vertex buffer's address, stride and count, and nobody asked for a download yet.
	AttributeList, // The card wrote the list of attributes.
	OnTheWay,      // A download is on its way, on its own queue.
	WithCommands,  // The same, a download recorded with the commands.
	ArrivesBehind, // It arrives right behind the first look at the old bytes, long before the draw is made.
	Arrived,       // Downloaded, and another part of the page is on the card: the page is held, the tables are good.
	Beside,        // Only another part of the page was ever written.
	SecondPage,    // The table of buffers lies over two pages; the card wrote on the second.
	Rewritten,     // Good and used by the workers in one run (the page is held), written by the card before the next.
	Unbacked,      // In memory without a backing.
	SameBytes,     // The card wrote the bytes that were there.
	Covered,       // A shader has a binding over the whole page, and writes another part of it.
	UnusedBits,    // The card wrote an attribute, and only bits differ that mean nothing.
	OtherWay,      // The card wrote the format and the offset of an attribute into the buffer's own: the same comes out.
	OtherFormat,   // The card wrote an attribute, and only its format differs.
	OtherBuffer,   // As AttributeList, and now the attributes name a buffer that no draw had looked at.
	WrittenAgain,  // As Buffers; before anybody asks for a download the card writes the table again.
	NobodyAsks,    // As Buffers, and there is never a download.
	GivenUp,       // As Buffers; the worker takes the tables and then leaves the draw to the graphics thread.
	Cases
};
constexpr std::array<const char*, Cases> CaseNames {"clean",          "buffers",  "attributes", "on the way",
                                                    "with commands",  "arrives behind the look", "arrived",    "beside",
                                                    "on the second page", "rewritten", "unbacked", "same bytes", "covered by a binding",
                                                    "unused bits", "the same another way", "another format", "another buffer", "written again", "nobody asks",
                                                    "given up"};
// Whether the draw is right all the same when its tables are read too early.
constexpr bool Right(uint32_t what) {
	return what == Clean || what == Arrived || what == Beside || what == Unbacked || (what >= SameBytes && what <= OtherWay);
}
// Whether a worker has to leave the draw to the graphics thread.
constexpr bool Stops(uint32_t what) { return what != Clean && what != Arrived && what != Beside && what != Unbacked; }

constexpr Tables   Usual {2u * GuestMemory::PageWords, 2u * GuestMemory::PageWords + 64u};
constexpr uint32_t OwnPage = 10;

void PutTables(Stream& stream, const Tables& tables, uint32_t seed) {
	const std::array<uint32_t, Attributes> attributes {Attribute(0, 0), Attribute(0, 12), Attribute(1, 0)};
	stream.Put(tables.attributes, attributes);
	stream.Put(tables.buffers, VertexBuffer(0x30000000u + seed * 0x1000u, 24, 100u + seed));
	stream.Put(tables.buffers + 4u, VertexBuffer(0x40000000u + seed * 0x1000u, 8, 100u + seed));
	stream.Put(tables.buffers + 8u, VertexBuffer(0x50000000u + seed * 0x1000u, 32, 100u + seed));
}

void AddRun(Stream& stream, uint32_t draws, uint32_t which, const Tables& own) {
	for (uint32_t i = 1; i <= draws; i++) {
		stream.Sh(4u + i % 4u, i);
		if (i % 5u == 0) {
			stream.Cx(i % 8u, i);
		}
		stream.Use(i == which ? own : Usual);
		stream.Draw();
	}
}

Stream OneDraw(uint32_t draws, uint32_t which, uint32_t what) {
	Stream stream;
	Tables own {OwnPage * GuestMemory::PageWords + 64u, OwnPage * GuestMemory::PageWords + 128u};
	if (what == SecondPage) {
		own.buffers = (OwnPage + 1u) * GuestMemory::PageWords - 4u; // The second buffer lies on the next page.
	}
	PutTables(stream, Usual, 1);
	PutTables(stream, own, 2);
	const auto                  now    = VertexBuffer(0x66000000u + draws, 48, 7); // What the card writes: another buffer.
	const std::vector<uint32_t> bytes  = what == AttributeList ? std::vector<uint32_t> {Attribute(1, 4), Attribute(1, 16)}
	                                                           : std::vector<uint32_t>(now.begin(), now.end());
	const uint32_t              at     = what == AttributeList ? own.attributes : what == SecondPage ? own.buffers + 4u : own.buffers;
	const uint32_t              beside = OwnPage * GuestMemory::PageWords + 512u;
	std::vector<Step>           steps;
	switch (what) {
		case NobodyAsks:
		case GivenUp:
			stream.read_later = what != NobodyAsks;
			stream.gives_up   = what == GivenUp ? which - 1u : UINT32_MAX;
			[[fallthrough]];
		case Buffers:
		case AttributeList:
		case WrittenAgain:
		case SecondPage: steps = {{Step::Write, at, bytes}}; break;
		case SameBytes: steps = {{Step::Write, own.attributes, {}, 0, Attributes}, {Step::Write, own.buffers, {}, 0, 12}}; break;
		case Covered: steps = {{Step::Write, beside, bytes, 512u, 500u}}; break;
		case UnusedBits: steps = {{Step::Write, own.attributes, {Attribute(0, 0) | (1u << 27u)}}}; break;
		case OtherWay: { // (The second attribute alone reads the second buffer: 12 bytes further on, in the buffer's address now.)
			const auto moved = VertexBuffer(0x30000000u + 2u * 0x1000u + 12u, 24, 102);
			steps            = {{Step::Write, own.attributes + 1u, {Attribute(2, 0)}}, {Step::Write, own.buffers + 8u, {moved.begin(), moved.end()}}};
			stream.Put(own.attributes + 2u, std::array {Attribute(3, 0)}); // (So that four buffers are looked at.)
			stream.Put(own.buffers + 12u, VertexBuffer(0x40002000u, 8, 102));
			break;
		}
		case OtherFormat: steps = {{Step::Write, own.attributes, {Attribute(0, 0, 0x2du)}}}; break;
		case OtherBuffer: steps = {{Step::Write, own.attributes, {Attribute(2, 4), Attribute(2, 16)}}}; break;
		case OnTheWay: steps = {{Step::Write, at, bytes}, {Step::Download, at}}; break;
		case WithCommands: steps = {{Step::Write, at, bytes}, {Step::DownloadWithCommands, at}}; break;
		case ArrivesBehind:
			steps             = {{Step::Write, at, bytes}, {Step::Download, at}};
			stream.late_table = own.buffers;
			break;
		case Arrived:
			steps = {{Step::Write, at, bytes}, {Step::Download, at}, {Step::Write, beside, bytes}, {Step::Arrive}};
			break;
		case Beside:
		case Rewritten: steps = {{Step::Write, beside, bytes}}; break;
		case Unbacked: stream.kinds = {{OwnPage, MemoryKind::Unbacked}}; break;
		default: break;
	}
	stream.Compute(std::move(steps));
	if (what == Rewritten) {
		AddRun(stream, draws, which, own);
		stream.Compute({{Step::Write, at, bytes}});
	}
	AddRun(stream, draws, which, own);
	if (what == WrittenAgain) {
		stream.Compute({{Step::Write, at, Words(VertexBuffer(0x67000000u, 12, 9))}});
	} else {
		stream.Compute({});
	}
	return stream;
}

// Tables all over a few pages, pointed to by registers or by register tables, and compute steps between the runs that write
// some of them, download, or let downloads arrive.
Stream RandomStream(std::mt19937& rng) {
	const auto pick = [&rng](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
	Stream     stream;
	std::vector<Tables> places;
	for (uint32_t i = 0; i < 10; i++) {
		const Tables place {(2u + i * 2u) * 512u + pick(100), (2u + i * 2u) * 512u + 200u + pick(280)};
		PutTables(stream, place, pick(200));
		places.push_back(place);
	}
	// Register tables: the four table pointers of a place.
	const uint32_t registers = 40u * GuestMemory::PageWords;
	const auto     pointers  = [&](const Tables& place) {
        const auto a = g_memory.Address(place.attributes), b = g_memory.Address(place.buffers);
        return std::vector<uint32_t> {0u, static_cast<uint32_t>(a), 1u, static_cast<uint32_t>(a >> 32u),
                                      2u, static_cast<uint32_t>(b), 3u, static_cast<uint32_t>(b >> 32u)};
	};
	for (uint32_t i = 0; i < 6; i++) {
		stream.Put(registers + i * 700u, pointers(places[pick(10)]));
	}
	stream.read_later = pick(4) != 0;
	for (uint32_t runs = 2 + pick(5); runs > 0; runs--) {
		std::vector<Step> steps;
		for (uint32_t i = pick(5); i > 0; i--) {
			const auto& place = places[pick(10)];
			uint32_t    word  = 0;
			switch (pick(3)) {
				case 0: {
					word           = place.attributes + pick(Attributes);
					steps.push_back({Step::Write, word, {Attribute(pick(3), pick(4) * 4u)}, pick(4), pick(8)});
					break;
				}
				case 1: {
					word             = place.buffers + pick(3) * 4u;
					const auto bytes = VertexBuffer(0x70000000u + pick(1000) * 0x100u, 8u + pick(12) * 4u, 1u + pick(500));
					steps.push_back({Step::Write, word, pick(6) == 0 ? std::vector<uint32_t> {} : Words(bytes), pick(8), 1u + pick(8)});
					break;
				}
				default:
					word = registers + pick(6) * 700u;
					steps.push_back({Step::Write, word, pointers(places[pick(10)])});
					break;
			}
			if (pick(20) == 0) {
				steps.push_back({pick(2) == 0 ? Step::Store : Step::GameWrites, place.buffers, {0x71000000u + pick(1000) * 0x100u}});
			}
			if (pick(3) != 0) {
				steps.push_back({pick(2) == 0 ? Step::Download : Step::DownloadWithCommands, word, {}});
			}
			if (pick(3) == 0) {
				steps.push_back({Step::Arrive});
			}
		}
		stream.Compute(std::move(steps));
		static constexpr std::array<uint32_t, 8> Lengths {3, 25, 26, 40, 60, 100, 257, 300};
		const uint32_t                           change = 1u + pick(12), indirect = 6u + pick(60);
		for (uint32_t i = Lengths[pick(Lengths.size())]; i > 0; i--) {
			if (stream.set == Tables {} && stream.draws == 0) {
				stream.Use(places[0]);
			}
			if (pick(indirect) == 0) {
				stream.RegisterTable(registers + pick(6) * 700u, 4);
			} else if (pick(change) == 0) {
				stream.Use(places[pick(10)]);
			}
			if (pick(3) == 0) {
				stream.Sh(4u + pick(4), rng());
			}
			stream.Draw();
		}
	}
	stream.Compute({});
	return stream;
}

// --- Checks --------------------------------------------------------------------------------------------------------

struct Totals {
	uint64_t streams = 0, wrong = 0, draws = 0, forks = 0, kept = 0, dropped = 0, stops = 0, faults = 0;
	uint64_t uncounted = 0, unknown = 0; // Wrong streams that no count tells of; that are not among "changed" or "never-arrived".
	uint64_t accused = 0;                // Streams with all draws right, and "changed" is not 0.
	uint64_t late = 0;                   // Streams in which a worker was held up each time.
	Counts   registers, workers, ahead;
};
uint32_t                         g_failed = 0;
std::array<Totals, Modes.size()> g_by_mode;

void Fail(const std::string& what) {
	if (g_failed++ < 12) {
		std::fprintf(stderr, "FAILED: %s\n", what.c_str());
	}
}

// Plays the stream until no worker is held up by the computer, at most `tries` times. `hold`: the first time one is, on purpose.
constexpr uint32_t Tries = 30;
uint32_t           g_held = 0; // Streams that were.
uint32_t           g_patience = 5; // So many streams may use all their tries: then the others get one.
// `check` looks at what has to be right however late a worker is, and says whether to play the stream again (two threads that
// want a lock at a time make a count "not-kept" or "unsure": that is the computer's doing, too).
template <class Check>
Result PlayInTime(const Stream& stream, const Mode& mode, bool other_thread, int hold, Check&& check, uint32_t tries) {
	for (uint32_t i = 1;; i++) {
		g_hold_at = i == 1 && g_hold_ms != 0 ? hold : -1;
		auto got  = Play(stream, mode, other_thread);
		g_held += i == 1 && hold >= 0 && g_hold_ms != 0 && g_hold_at < 0 ? 1u : 0u;
		g_hold_at = -1;
		const bool again = check(got);
		if (!got.late && !again) {
			return got;
		}
		if (i >= tries || g_patience == 0) {
			g_patience -= tries > 1 && g_patience > 0 ? 1u : 0u;
			return got;
		}
	}
}

Result Compare(const Stream& stream, size_t mode, bool other_thread, const std::string& name, Totals& totals, uint32_t tries = Tries,
               bool never_sure = false) {
	static uint32_t streams = 0;
	streams++;
	const auto want = Play(stream, {0, false, false, ""});
	EXIT_IF(want.draws.size() != stream.draws);
	uint64_t   differ = 0;
	bool       uncounted = false, unknown = false, accused = false;
	uint64_t   faults = 0;
	const auto got = PlayInTime(stream, Modes[mode], other_thread, streams % 197u == 0 ? static_cast<int>(streams / 197u % 20u) : -1, [&](const Result& r) {
		uint64_t   n   = r.draws.size() != want.draws.size() ? 1 : 0;
		const auto old = r.Old();
		for (size_t i = 0; i < std::min(r.draws.size(), want.draws.size()); i++) {
			n += r.draws[i] == want.draws[i] ? 0u : 1u;
		}
		faults += r.faults;
		if (n == 0) {
			accused = accused || old.changed != 0;
			return false;
		}
		uncounted = uncounted || old.changed + old.NotKnown() == 0;
		unknown   = old.Known() + old.not_kept == 0;
		differ    = std::max(differ, n);
		return unknown && !never_sure; // (Playing it again would not change that.)
	}, tries);
	for (auto* t: {&totals, &g_by_mode[mode]}) {
		t->streams++;
		t->draws += differ;
		t->wrong += differ != 0 ? 1u : 0u;
		t->uncounted += uncounted ? 1u : 0u;
		t->unknown += unknown ? 1u : 0u;
		t->accused += accused ? 1u : 0u;
		t->late += got.late && tries != 1 ? 1u : 0u;
		t->forks += got.forks;
		t->kept += got.kept;
		t->dropped += got.dropped;
		t->stops += got.Stops("card-written vertex table");
		t->faults += faults;
		t->registers.Add(got.registers);
		t->workers.Add(got.workers);
		t->ahead.Add(got.ahead);
	}
	if (differ != 0 && totals.wrong <= 2) {
		std::fprintf(stderr, "wrong: %s, %s: %" PRIu64 " of %u draws have other vertex buffers than on the graphics thread alone\n",
		             name.c_str(), Modes[mode].name, differ, stream.draws);
	}
	return got;
}

void Trace(uint32_t draws, uint32_t which, uint32_t what, size_t mode) {
	const auto stream = OneDraw(draws, which, what);
	Totals     totals;
	const auto want   = Play(stream, {0, false, false, ""});
	const auto result = Compare(stream, mode, false, CaseNames[what], totals);
	std::fprintf(stderr, "%s, %u draws, tables of draw %u, %s: %s picture\n", CaseNames[what], draws, which, Modes[mode].name,
	             totals.wrong != 0 ? "WRONG" : "right");
	for (size_t i = 0; i < result.draws.size();) {
		size_t end = i + 1;
		while (end < result.draws.size() && result.draws[end].worker == result.draws[i].worker) {
			end++;
		}
		std::fprintf(stderr, "  draws %zu..%zu: %s\n", i + 1, end, result.draws[i].worker ? "a worker" : "the graphics thread");
		i = end;
	}
	for (size_t i = 0; i < std::min(want.draws.size(), result.draws.size()); i++) {
		const auto &a = want.draws[i], &b = result.draws[i];
		if (!(a == b)) {
			std::fprintf(stderr, "  draw %zu: first buffer address=0x%" PRIx64 " stride=%u records=%u, should be 0x%" PRIx64 " %u %u\n",
			             i + 1, b.submit_id, b.cx, b.uc, a.submit_id, a.cx, a.uc);
		}
	}
	std::fprintf(stderr, "  old-bytes: worker-vertices %s\n             own-look-ahead-vertices %s\n", result.workers.Text().c_str(),
	             result.ahead.Text().c_str());
	std::fprintf(stderr, "  forks=%" PRIu64 " worker-draws=%" PRIu64 " dropped-forks=%" PRIu64 " | stops:", result.forks, result.kept, result.dropped);
	for (const auto& [name, count]: result.stops) {
		std::fprintf(stderr, " %s=%" PRIu64, name.c_str(), count);
	}
	std::fprintf(stderr, "\n");
}

// How far the workers get, to the draw, and what is counted. 60 draws and two workers: the graphics thread keeps 1..32, the
// workers get 33..46 and 47..60 (see fork_tables_tests).
struct Expect {
	uint32_t            what, which;
	std::vector<size_t> modes;
	uint64_t            kept, dropped;
	const char*         stop;
	Counts              workers {}, ahead {};
};
void ExactChecks(std::span<const Expect> all) {
	int        hold = 0;
	const auto same = [](const Counts& a, const Counts& b) {
		return a.changed == b.changed && a.same == b.same && a.never_arrived == b.never_arrived && a.unsure == b.unsure &&
		       a.not_kept == b.not_kept && a.not_looked_at == b.not_looked_at;
	};
	for (const auto& e: all) {
		for (const size_t mode: e.modes) {
			const auto got = PlayInTime(OneDraw(60, e.which, e.what), Modes[mode], false, Modes[mode].workers != 0 ? hold++ % 20 : -1,
			                            [&](const Result& r) { return !same(r.workers, e.workers) || !same(r.ahead, e.ahead); }, Tries);
			if (got.late) {
				std::fprintf(stderr, "(%s: not checked, this computer holds up a worker each time)\n", CaseNames[e.what]);
				continue;
			}
			const bool stops = Modes[mode].workers == 0 || (got.Stops(e.stop) == 1 && got.stops.size() == 1);
			if (got.kept != (Modes[mode].workers != 0 ? e.kept : 0u) || got.dropped != e.dropped || !stops || !same(got.workers, e.workers) ||
			    !same(got.ahead, e.ahead) || !same(got.registers, {})) {
				std::string text;
				for (const auto& [name, count]: got.stops) {
					text += " " + name + "=" + std::to_string(count);
				}
				Fail(std::string(CaseNames[e.what]) + ", tables of draw " + std::to_string(e.which) + ", " + Modes[mode].name +
				     ": the workers kept " + std::to_string(got.kept) + " draws (expected " + std::to_string(e.kept) + "), dropped windows " +
				     std::to_string(got.dropped) + " (" + std::to_string(e.dropped) + "), stops" + text + " (" + e.stop + "=1), workers " +
				     got.workers.Text() + " (" + e.workers.Text() + "), look-ahead " + got.ahead.Text() + " (" + e.ahead.Text() + ")");
			}
		}
	}
}
constexpr const char* Card = "card-written vertex table";
const std::vector<Expect> Checked {
    {Clean, 40, {1, 2, 4}, 28, 0, "end"},
    {Beside, 40, {1, 2, 4}, 28, 0, "end"}, // A held page alone stops nobody.
    {Arrived, 40, {1, 2, 4}, 28, 0, "end"},
    {Unbacked, 40, {1, 2, 4}, 28, 0, "end"},
    {Buffers, 40, {1, 2, 4}, 7, 0, Card}, // 33..39, then the graphics thread.
    {AttributeList, 40, {1, 2, 4}, 7, 0, Card},
    {OnTheWay, 40, {1, 2, 4}, 7, 0, Card},
    {WithCommands, 40, {1, 2, 4}, 7, 0, Card},
    {ArrivesBehind, 40, {1, 2}, 7, 0, Card}, // (With a look-ahead of the graphics thread, that one looks first: the bytes are there for the workers.)
    {SecondPage, 40, {1, 2, 4}, 7, 0, Card},
    {Buffers, 50, {1, 2, 4}, 17, 0, Card}, // The first worker's part, and 47..49.
    {Buffers, 33, {1, 2, 4}, 0, 0, Card},  // The first draw of a worker.
};
// Without the checks: all as before, and each draw made from old tables is counted once.
const std::vector<Expect> Unchecked {
    {Clean, 40, {1, 2, 4}, 28, 0, "end"},
    {Beside, 40, {1, 2, 4}, 28, 0, "end"},
    {Arrived, 40, {1, 2, 4}, 28, 0, "end"},
    {Unbacked, 40, {1, 2, 4}, 28, 0, "end"},
    {Buffers, 40, {1, 2, 4}, 28, 0, "end", {.changed = 1}},
    {AttributeList, 50, {1, 2, 4}, 28, 0, "end", {.changed = 1}},
    {OnTheWay, 40, {1, 2, 4}, 28, 0, "end", {.changed = 1}},
    {WithCommands, 40, {1, 2, 4}, 28, 0, "end", {.changed = 1}},
    {ArrivesBehind, 40, {1}, 28, 0, "end", {.changed = 1}},
    {ArrivesBehind, 40, {2}, 7, 0, "stage inputs"}, // (A worker compares what its look-ahead read, and finds the new bytes.)
    {SecondPage, 40, {1, 2, 4}, 28, 0, "end", {.changed = 1}},
    {SameBytes, 40, {1, 2, 4}, 28, 0, "end", {.same = 1}},
    {Covered, 40, {1, 2, 4}, 28, 0, "end", {.same = 1}},
    {UnusedBits, 40, {1, 2, 4}, 28, 0, "end", {.same = 1}},
    {OtherWay, 40, {1, 2, 4}, 28, 0, "end", {.same = 1}},
    {OtherFormat, 40, {1, 2, 4}, 28, 0, "end", {.changed = 1}},
    {OtherBuffer, 40, {1, 2, 4}, 28, 0, "end", {.unsure = 1}},
    {WrittenAgain, 40, {1, 2, 4}, 28, 0, "end", {.never_arrived = 1}},
    {NobodyAsks, 40, {1, 2, 4}, 28, 0, "end", {.never_arrived = 1}},
    {GivenUp, 40, {1, 2}, 7, 0, "a reason"}, // (The graphics thread makes the draw, from the new bytes.)
    // The graphics thread's own part. Without a look-ahead it reads the tables itself, which drops the window.
    {Buffers, 13, {1, 2}, 0, 1, "readback"},
    // With one it makes the draw from what that read.
    {Buffers, 13, {4, 5}, 28, 0, "end", {}, {.changed = 1}},
    {AttributeList, 13, {4, 5}, 28, 0, "end", {}, {.changed = 1}},
    {OnTheWay, 13, {4, 5}, 28, 0, "end", {}, {.changed = 1}},
    {ArrivesBehind, 13, {4, 5}, 28, 0, "end"}, // (The download was started behind the card's write: the reads count as old.)
    {Covered, 13, {4, 5}, 28, 0, "end", {}, {.same = 1}},
    {OtherWay, 13, {4, 5}, 28, 0, "end", {}, {.same = 1}},
    {NobodyAsks, 13, {4, 5}, 28, 0, "end", {}, {.never_arrived = 1}},
    {Beside, 13, {4, 5}, 28, 0, "end"},
};

} // namespace
} // namespace Libs::Graphics

int main(int argc, char** argv) {
	using namespace Libs::Graphics;
	if (argc > 2 && std::string_view(argv[argc - 2]) == "hold") {
		g_hold_ms = static_cast<uint32_t>(std::atoi(argv[argc - 1]));
		argc -= 2;
	}
	const std::string mode = argc > 1 ? argv[1] : "";
	const auto        set  = [](const char* name, const char* value) {
#if defined(_WIN32)
        _putenv_s(name, value);
#else
        setenv(name, value, 1);
#endif
	};
	// As the launcher and the title profile set them for players.
	set("KYTY_FORK_DRAWS", "3");
	set("KYTY_FORK_WORKERS", "2");
	set("KYTY_FORK_WORKER_PERCENT", "25");
	if (mode != "off" && mode != "trace-off") {
		const bool none = mode == "as-before";
		if (mode != "ahead") {
			set("KYTY_FORK_TABLE_CHECK", none ? "0" : "1");
			set("KYTY_FORK_VERTEX_CHECK", none ? "0" : "1");
		}
		if (mode != "workers") {
			set("KYTY_AHEAD_VERTEX_CHECK", none ? "0" : "1");
		}
	}
	g_bda_epoch = 1;
	if ((mode == "trace" || mode == "trace-off") && argc >= 5) {
		const auto number = [&](int i) { return static_cast<uint32_t>(std::atoi(argv[i])); };
		Trace(number(2), number(3), number(4) % Cases, argc > 5 ? number(5) % Modes.size() : 4u);
		return 0;
	}

	if (mode == "off") {
		ExactChecks(Unchecked); // (In front of the random streams: with those a thread runs out of its time for questions, and remembers it.)
	}
	std::array<Totals, Cases> cases;
	for (uint32_t what = 0; what < Cases; what++) {
		for (const uint32_t draws: {26u, 60u, 100u}) {
			for (uint32_t which = 1; which <= draws; which += what >= SameBytes ? 9 : 4) {
				for (size_t m = 0; m < Modes.size(); m++) {
					(void)Compare(OneDraw(draws, which, what), m, false,
					              std::string(CaseNames[what]) + ", " + std::to_string(draws) + " draws, tables of draw " +
					                  std::to_string(which),
					              cases[what], Tries, what == OtherBuffer);
				}
			}
		}
	}
	Totals random;
	for (uint32_t seed = 0; seed < 300; seed++) {
		std::mt19937 rng(seed);
		(void)Compare(RandomStream(rng), seed % Modes.size(), seed % 4u >= 2u, "random stream " + std::to_string(seed), random, 1);
	}
	Totals     sum;
	const auto print = [](const char* name, const Totals& t) {
		std::fprintf(stderr, "%-52s %4" PRIu64 " streams, %4" PRIu64 " wrong (%5" PRIu64 " draws, %3" PRIu64 " streams not counted, %3" PRIu64
		                     " right ones counted as changed); forks %4" PRIu64 ", dropped %4" PRIu64 ", worker draws %6" PRIu64 ", stops %4" PRIu64
		                     "; workers: %s; look-ahead: %s\n",
		             name, t.streams, t.wrong, t.draws, t.uncounted, t.accused, t.forks, t.dropped, t.kept, t.stops, t.workers.Text().c_str(),
		             t.ahead.Text().c_str());
	};
	for (uint32_t what = 0; what < Cases; what++) {
		print(CaseNames[what], cases[what]);
	}
	print("random", random);
	for (size_t m = 0; m < Modes.size(); m++) {
		const auto& t = g_by_mode[m];
		print(Modes[m].name, t);
		sum.wrong += t.wrong;
		sum.forks += t.forks;
		sum.faults += t.faults;
		sum.uncounted += t.uncounted;
		sum.accused += t.accused;
		sum.late += t.late;
		sum.stops += t.stops;
		sum.registers.Add(t.registers);
		sum.workers.Add(t.workers);
		sum.ahead.Add(t.ahead);
	}
	if (g_hold_ms != 0) {
		std::fprintf(stderr, "held a worker for %u ms in %u streams\n", g_hold_ms, g_held);
	}
	if (sum.late != 0) {
		std::fprintf(stderr, "in %" PRIu64 " streams this computer held up a worker %u times in a row: how far it gets there is not checked\n", sum.late, Tries);
	}
	if (sum.forks == 0) {
		Fail("no stream had a worker");
	}
	if (sum.faults != 0) {
		Fail("a thread other than the graphics thread read a held page at its address " + std::to_string(sum.faults) + " times");
	}
	const auto finish = [&mode] {
		std::fprintf(stderr, "fork_vertex%s%s: %s\n", mode.empty() ? "" : " ", mode.c_str(), g_failed == 0 ? "ok" : "failed");
		return g_failed == 0 ? 0 : 1;
	};
	const auto alone = g_by_mode[0].wrong + g_by_mode[1].wrong + g_by_mode[2].wrong; // Wrong through a worker.
	const auto own   = g_by_mode[5].wrong;                                           // Through the graphics thread's look-ahead.
	if (mode == "as-before") {
		if (sum.wrong == 0 || sum.registers.All() + sum.workers.All() + sum.ahead.All() != 0) {
			Fail(std::to_string(sum.wrong) + " streams wrong, and something is counted");
		}
		return finish();
	}
	if (sum.accused != 0) {
		Fail(std::to_string(sum.accused) + " streams have all draws right, and \"changed\" says otherwise");
	}
	if (sum.uncounted != 0) {
		Fail("nothing tells of " + std::to_string(sum.uncounted) + " wrong streams");
	}
	const bool slow = sum.late != 0; // (Then nobody can say what is reached.)
	if (mode == "workers" && (alone != 0 || own == 0 || (sum.stops == 0 && !slow) || sum.ahead.changed == 0 ||
	                          sum.workers.changed + sum.workers.same + sum.workers.NotKnown() != 0)) {
		Fail("the workers' check: " + std::to_string(alone) + " streams wrong through a worker, " + std::to_string(own) + " through the look-ahead");
	}
	if (mode == "ahead" && (own != 0 || (alone == 0 && !slow) || sum.stops != 0 || (sum.workers.changed == 0 && !slow) || sum.ahead.changed + sum.ahead.same + sum.ahead.NotKnown() != 0)) {
		Fail("the look-ahead's check: " + std::to_string(own) + " streams wrong through it, " + std::to_string(alone) + " through a worker");
	}
	if (mode == "workers" || mode == "ahead") {
		return finish();
	}
	if (mode == "off") {
		if ((alone == 0 && !slow) || own == 0) {
			Fail("no stream is wrong through a worker, or none through the look-ahead");
		}
		for (uint32_t what = 0; what < Cases; what++) {
			if (Right(what) && cases[what].wrong != 0) {
				Fail(std::string(CaseNames[what]) + ": wrong draws");
			}
			if (cases[what].unknown != 0 && what != OtherBuffer) {
				Fail(std::string(CaseNames[what]) + ": " + std::to_string(cases[what].unknown) +
				     " wrong streams are neither \"changed\" nor \"never-arrived\"");
			}
		}
		if (!slow && (random.workers.changed == 0 || random.workers.same == 0 || random.workers.never_arrived == 0 || random.ahead.changed == 0)) {
			Fail("the random streams did not reach all counts");
		}
		return finish();
	}
	if (sum.wrong != 0) {
		Fail(std::to_string(sum.wrong) + " streams have draws with other vertex buffers than on the graphics thread alone");
	}
	ExactChecks(Checked);
	for (uint32_t what = 0; what < Cases; what++) {
		// Tables that a worker can read cost it nothing; those it cannot read are really met.
		if (!Stops(what) && cases[what].stops != 0) {
			Fail(std::string(CaseNames[what]) + ": the workers stop at tables they can read");
		}
		if (Stops(what) && cases[what].stops == 0 && !slow) {
			Fail(std::string(CaseNames[what]) + ": no worker stopped");
		}
	}
	if (!slow && (random.kept == 0 || random.stops == 0)) {
		Fail("the random streams did not reach the case");
	}
	return finish();
}
