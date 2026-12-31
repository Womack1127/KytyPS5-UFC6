// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Multi-thread rendering records every draw of the stream once and in order, whatever makes a fork worker stop.
// It runs the real DrawForker (drawForker.cpp, included below) and the real fork functions of graphicsRun.cpp (cut
// out of it at configure time: fork_functions.inc) with real worker threads around a small model of the renderer.
// Each stream is also run without a forker: the recorded commands must be the same.
//   fork_repeat_tests                              all checks
//   fork_repeat_tests trace <draws> <table before draw> <kind 0..4>   one run: who recorded what
//   fork_repeat_tests random <seed>                                   the same for a random stream
#include "common/assert.h"
#include "common/slotVector.h"
#include "common/switches.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// The engine's headers that the model below stands for.
#define KYTY_COMMON_PROFILER_H_
#define GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_DRAW_SPECULATOR_H
#define GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_COMMAND_PROCESSOR_H
#define GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_PM4_DISPATCH_H
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_BUFFERCACHE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TEXTURECACHE_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDSCHEDULER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINECACHE_H_
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_GRAPHICSRENDER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_RENDERCONTEXT_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_THREADSAMPLER_H_
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_SHADERIR_H_
#define EMULATOR_INCLUDE_EMULATOR_KERNEL_MEMORY_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_DRAWSPECULATION_H_
#define KYTY_PROFILER_THREAD(name) ((void)0)

#include "graphics/guest_gpu/pm4.h"
#include "graphics/host_gpu/renderer/forkJoin.h"

using VkCommandBuffer = uint64_t;

namespace Libs::Graphics {

// --- Register tables (SET_SH_REG_INDIRECT) -----------------------------------------------------------------------
// The GPU thread always reads a table at its address, as the engine's handler can. The workers read the backing.
enum TableKind : uint32_t {
	Backed,     // Workers can read it.
	Unbacked,   // Memory without a backing (the game program's own data): no worker can.
	FirstOnce,  // Only the first worker's first read fails (a mapping being changed just then).
	SecondOnce, // Only the second worker's.
	Stale,      // The backing holds something else, which is no known register.
};
struct Table {
	std::array<uint32_t, 4>          pairs {};
	TableKind                        kind = Backed;
	std::array<std::atomic<bool>, 2> failed {};
};
static std::deque<Table>          g_tables;
static std::atomic<uint32_t>      g_unread {0}; // Reads of a worker that failed.
static constexpr uint32_t         UnknownRegister = 0x3ffu;

} // namespace Libs::Graphics

namespace Libs::LibKernel::Memory {
static uint64_t BackingWriteGeneration() { return 0; }
static bool     TryReadBacking(uint64_t address, void* data, uint64_t size) {
	using namespace Libs::Graphics;
	auto& table = *reinterpret_cast<Table*>(address); // `pairs` is its first member.
	EXIT_IF(t_fork == nullptr || size != sizeof(table.pairs));
	const auto lane = t_fork->index;
	if (table.kind == Unbacked || (table.kind == FirstOnce && lane == 0 && !table.failed[0].exchange(true)) ||
	    (table.kind == SecondOnce && lane == 1 && !table.failed[1].exchange(true))) {
		g_unread++;
		return false;
	}
	std::memcpy(data, table.pairs.data(), size);
	if (table.kind == Stale) {
		g_unread++;
		static_cast<uint32_t*>(data)[0] = UnknownRegister;
	}
	return true;
}
// (Memory a worker can read at its address is fork_tables_tests' case: here a table no worker can read stays one.)
[[maybe_unused]] static bool TryReadUnbacked(uint64_t, void*, uint64_t) { return false; }
} // namespace Libs::LibKernel::Memory

// --- The renderer, as far as DrawForker sees it. What draws read is plain memory, for the thread checker. ---------
namespace Libs::Graphics {
namespace ShaderRecompiler::IR {
struct ResourcePlan {
	static constexpr uint32_t ScratchSlots = 8;
};
inline thread_local uint32_t t_resource_scratch_slot = 0;
} // namespace ShaderRecompiler::IR
namespace HW {
struct Registers {
	std::array<uint32_t, 8> reg {};
	[[nodiscard]] uint32_t  Hash() const {
		uint32_t hash = 2166136261u;
		for (const auto value: reg) {
			hash = (hash ^ value) * 16777619u;
		}
		return hash;
	}
};
using Context = Registers;
using Shader  = Registers;
struct UserConfig {};
inline thread_local uint64_t g_context_register_writes = 0;
} // namespace HW

struct RenderExecutor {
	// The draw chain: the context of the last draw, kept while the write clock stands.
	bool     chain        = false;
	uint64_t chain_writes = 0;
	uint32_t chain_cx     = 0;
	void     TakeStreamState(const RenderExecutor&) {}
	void     SeedForkTargets(const RenderExecutor&) {}
	void     AbortForkDraw() { chain = false; }
	void     BeginForkTemplates() {}
	void     ForgetForkTemplates() {}
};
inline thread_local uint32_t        t_image_lane    = 0;
inline thread_local RenderExecutor* t_fork_executor = nullptr;
struct SpeculatedDraw {
	uint64_t backing_writes = 0, read_epoch = 0, read_after = 0;
	bool     reads_current = false, global_reads_current = false;
	// What KYTY_GT_WHERE's dry run reads of a worker's draw (drawForker.cpp); never filled here.
	struct {
		struct {
			struct Read {
				uint64_t address = 0;
				uint32_t dwords  = 0;
			};
			uint32_t            count = 0;
			std::array<Read, 2> reads;
		} vertex_tables;
	} prepared;
	struct {
		struct Range {
			uint64_t address = 0;
			uint32_t size    = 0;
		};
		std::array<Range, 32> ranges;
		uint32_t              count = 0;
	} read_set;
};
inline thread_local SpeculatedDraw* t_speculated_draw = nullptr;
static std::atomic<uint64_t>        g_game_frames {0};
static void                         StartThreadSampler(const char*) {}
static void                         LogThreadStacks(const char*) {}
static void                         ReserveCoreForCurrentThread(const char*, const char*) {}

struct Command {
	uint32_t id = 0, sh = 0, cx = 0;
	uint64_t value = 0;
	uint32_t by    = 0; // 0: the GPU thread, else the worker + 1.
	bool     operator==(const Command& other) const {
		return id == other.id && sh == other.sh && cx == other.cx && value == other.value;
	}
};
struct Capture { // As CommandCapture: positions go on, spliced ranges are consecutive.
	std::vector<Command>   commands;
	uint64_t               base = 0;
	bool                   on   = false;
	std::atomic<uint32_t>* begun = nullptr;
	void                   Begin(VkCommandBuffer) {
		EXIT_IF(on);
		on = true;
		begun->fetch_add(1, std::memory_order_release);
	}
	void                   End() { on = false; }
	[[nodiscard]] uint64_t Mark() const { return base + commands.size(); }
	void                   Rollback(uint64_t mark) {
		EXIT_IF(mark < base || mark > Mark());
		commands.resize(mark - base);
	}
};
struct CommandBuffer {
	bool                          rendering = false;
	[[nodiscard]] bool            IsRendering() const { return rendering; }
	[[nodiscard]] VkCommandBuffer Handle() const { return 1; }
};
struct CommandScheduler {
	CommandBuffer                command;
	std::array<CommandBuffer, 2> fork;
	std::array<Capture, 2>       capture;
	std::vector<Command>         stream; // What the card gets.
	std::atomic<uint32_t>        begun {0};
	uint32_t                     prepared = 0;
	CommandScheduler() {
		for (auto& c: capture) {
			c.begun = &begun;
		}
	}
	[[nodiscard]] bool     ForkPossible() const { return true; }
	CommandBuffer&         Current() { return t_fork != nullptr ? fork[t_fork->index] : command; }
	void                   PopPendingOperations(bool) { EXIT_IF(t_fork != nullptr); }
	[[nodiscard]] uint64_t CurrentTick() const { return 1; }
	Capture&               ForkCapture(uint32_t lane) { return capture[lane]; }
	CommandBuffer&         PrepareForkCommand(uint32_t lane, HW::Context&, HW::UserConfig&, HW::Shader&) {
		if (lane == 0) {
			prepared = 0;
			begun.store(0, std::memory_order_relaxed);
		}
		prepared++;
		return fork[lane] = command;
	}
	void SpliceFork(uint32_t lane, uint64_t from, uint64_t to) {
		auto& c = capture[lane];
		EXIT_IF(from != c.base || to != c.Mark());
		stream.insert(stream.end(), c.commands.begin(), c.commands.end());
		c.base = to;
		c.commands.clear();
	}
};
struct BufferCache {
	uint64_t               generation = 1;
	[[nodiscard]] uint64_t BufferSetGeneration() const { return generation; }
	[[nodiscard]] uint64_t GpuDirtyGeneration() const { return 0; }
	enum class NewestBytes { InMemory, OnHeldPage, OnTheCard }; // (The card writes none here: see fork_tables_tests.)
	NewestBytes FindNewestBytesForked(uint64_t, uint64_t) const { return NewestBytes::InMemory; }
	NewestBytes LookAtTable(OldTables::Kind, OldTables::Lane*, std::span<const OldTables::Read>) const { return NewestBytes::InMemory; }
	void        KeepOldTable(const OldTables::Use&, OldTables::Lane*) const {}
	void        CommitOldTables(OldTables::Lane&, bool) {}
	OldTables&  GetOldTables() const {
        static OldTables tables;
        return tables;
	}
	void                   ApplyForkTouches(const std::vector<const void*>&) {}
	// KYTY_GT_WHERE's dry run (off here): the write log is empty and nothing is looked for.
	struct WriteLog {
		struct Write {
			uint64_t begin = 0, end = 0;
		};
		uint64_t From() const { return 0; }
		uint64_t End() const { return 0; }
		Write    At(uint64_t) const { return {}; }
	};
	WriteLog GetWriteLog() const { return {}; }
	void     LookForStop(GtStops::Table, uint64_t, uint64_t, uint64_t, const GtWaitedReads* = nullptr) const {}
};
struct TextureCache {
	[[nodiscard]] uint64_t ImageSetGeneration() const { return 0; }
	[[nodiscard]] uint64_t GpuModifiedGeneration() const { return 0; }
	void                   MarkImagesAccessed(const std::vector<Common::SlotId>&) {}
};
struct PipelineCache {
	static bool VertexTableCheck() { return false; }
	static bool HasOldVertexTables(const SpeculatedDraw&) { return false; } // (See fork_vertex_tests.)
	bool SpeculateGraphicsPrograms(HW::Context&, HW::Shader&, HW::UserConfig&, const BufferCache&, SpeculatedDraw&) {
		return true;
	}
};
struct Mutex {
	std::recursive_mutex mutex;
	void                 Lock() { mutex.lock(); }
	void                 Unlock() { mutex.unlock(); }
};
class RenderContext {
public:
	std::array<uint64_t, 16>      value {}; // What draws read.
	Mutex                         mutex;
	CommandScheduler              scheduler;
	BufferCache                   buffers;
	TextureCache                  textures;
	PipelineCache                 pipelines;
	RenderExecutor                executor;
	std::array<RenderExecutor, 2> fork;
	void                          EnsureForkResources(uint32_t) {}
	Mutex&                        GetMutex() { return mutex; }
	CommandScheduler&             GetCommandScheduler() { return scheduler; }
	BufferCache&                  GetBufferCache() { return buffers; }
	TextureCache&                 GetTextureCache() { return textures; }
	PipelineCache&                GetPipelineCache() { return pipelines; }
	RenderExecutor&               GetForkExecutor(uint32_t lane) { return fork[lane]; }
	RenderExecutor&               GetRenderExecutor() { return t_fork_executor != nullptr ? *t_fork_executor : executor; }
	[[nodiscard]] uint64_t        CurrentBdaEpoch() const { return 0; }
	void                          OrMipStats(uint32_t, uint64_t, uint64_t) {}
	void                          NoteForkUsedBda() {}
};
class CommandProcessor;
class DrawSpeculator { // Only the GPU thread's numbering of the draws.
public:
	struct Cursor {
		std::span<const uint32_t> commands;
		uint32_t                  offset_dw = 0;
	};
	DrawSpeculator() = default;
	DrawSpeculator(RenderContext&, int, uint32_t, uint32_t, const char*) {}
	void            Restart(CommandProcessor&, std::span<const Cursor>) {}
	SpeculatedDraw* Take(const uint32_t*) { return nullptr; }
	void            Release(SpeculatedDraw*) {}
	void            Halt() {}
	void            Skip(uint64_t draws) { next += draws; }
	uint64_t        next = 0;
};
struct Pm4Execution {
	std::vector<DrawSpeculator::Cursor> m_buffer_stack;
};
class DrawForker;
class CommandProcessor {
public:
	CommandProcessor(RenderContext& renderer, int): m_renderer(renderer) {}
	~CommandProcessor();
	RenderContext&  m_renderer;
	HW::Context     m_ctx;
	HW::UserConfig  m_ucfg;
	HW::Shader      m_sh_ctx;
	int             m_user_data_marker = 0;
	uint32_t        m_index_type_and_size = 0, m_index_buffer_size = 0, m_num_instances = 1;
	uint64_t        m_index_base_addr = 0, m_draw_indirect_args_base_addr = 0, m_num_instances_address = 0, m_submit_id = 0;
	std::unique_ptr<DrawSpeculator> m_speculator;
	std::unique_ptr<DrawForker>     m_forker;
	const uint32_t *m_fork_lane_begin = nullptr, *m_fork_lane_end = nullptr, *m_fork_window_begin = nullptr,
	               *m_fork_window_end = nullptr;
	bool m_fork_busy = false;
	void EndForkLane();
	void ForkLoopCheck(Pm4Execution&, bool);
	void ForkLeave(Pm4Execution&);
	void ForkAfterDraw(std::span<const uint32_t>, uint32_t&, bool);
	void JoinForkWindow(Pm4Execution&);
};
using Handler = uint32_t (*)(CommandProcessor&, uint32_t, const uint32_t*, uint32_t, uint32_t);
static std::array<Handler, 256> g_cp_op_func {};
static bool                     IndirectRegistersKnown(uint32_t, std::span<const uint32_t> pairs) {
	for (size_t i = 0; i < pairs.size(); i += 2) {
		if (pairs[i] >= 8u) {
			return false;
		}
	}
	return true;
}
} // namespace Libs::Graphics

#define private public // The test reads the forker's counters and picks the number of workers.
#include "graphics/guest_gpu/command_processor/drawForker.h"
#undef private
#include "graphics/guest_gpu/command_processor/drawForker.cpp"

namespace Libs::Graphics {

CommandProcessor::~CommandProcessor() = default;

#include "fork_functions.inc"

namespace {

std::atomic<uint32_t> g_pending {0}; // Commands of another thread.
bool                  g_late = false; // Workers may start late (the window is dropped then).
enum Action : uint32_t { Plain, Write, WorkerCannot, Slow };

// Body: id, action, value slot, two unused.
uint32_t Draw(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	auto&      renderer = cp.m_renderer;
	auto&      scheduler = renderer.scheduler;
	const bool worker   = t_fork != nullptr;
	if (!worker && !g_late && t_fork_quiesce != nullptr) {
		while (scheduler.begun.load(std::memory_order_acquire) < scheduler.prepared) {
			std::this_thread::yield();
		}
	}
	auto& value = renderer.value[body[2] % renderer.value.size()];
	switch (body[1]) {
		case Write:
			ForkGuard("gpu write");
			value++;
			break;
		case WorkerCannot:
			if (ForkBailHard("8-bit indices")) {
				return 5;
			}
			break;
		case Slow: std::this_thread::sleep_for(std::chrono::microseconds(body[0] % 40u)); break;
		default: break;
	}
	if (auto& buffer = scheduler.Current(); !buffer.rendering) {
		if (ForkBail("new pass")) {
			return 5;
		}
		ForkNote("new pass");
		buffer.rendering = true;
	}
	auto& executor = renderer.GetRenderExecutor();
	if (!executor.chain || executor.chain_writes != HW::g_context_register_writes) {
		executor.chain_cx = cp.m_ctx.Hash();
	}
	EXIT_IF(executor.chain_cx != cp.m_ctx.Hash()); // A stale memo.
	executor.chain        = true;
	executor.chain_writes = HW::g_context_register_writes;
	auto& out = worker ? scheduler.capture[t_fork->index].commands : scheduler.stream;
	out.push_back({body[0], cp.m_sh_ctx.Hash(), executor.chain_cx, value, worker ? t_fork->index + 1u : 0u});
	return 5;
}
uint32_t SetSh(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	cp.m_sh_ctx.reg[body[0]] = body[1];
	return 2;
}
uint32_t SetCx(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	cp.m_ctx.reg[body[0]] = body[1];
	HW::g_context_register_writes++;
	return 2;
}
uint32_t SetShIndirect(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	const auto* pairs = reinterpret_cast<const uint32_t*>(body[0] | (static_cast<uint64_t>(body[1]) << 32u));
	for (uint32_t i = 0; i < (body[3] & 0x3fffu); i++) {
		cp.m_sh_ctx.reg[pairs[i * 2]] = pairs[i * 2 + 1];
	}
	return 4;
}
uint32_t Breaker(CommandProcessor& cp, uint32_t, const uint32_t*, uint32_t, uint32_t) { // Ends the run and the pass.
	EXIT_IF(t_fork != nullptr);
	ForkNote("pass end");
	cp.m_renderer.scheduler.command.rendering = false;
	return 2;
}

constexpr uint32_t Header(uint32_t opcode, uint32_t dwords) {
	return 0xc0000000u | ((dwords - 2u) << 16u) | (opcode << 8u);
}
struct Stream {
	std::vector<uint32_t> words;
	uint32_t              draws = 0;
	void Add(std::initializer_list<uint32_t> packet) { words.insert(words.end(), packet); }
	void Draw(uint32_t action, uint32_t slot) { Add({Header(Pm4::IT_DRAW_INDEX_2, 6), draws++, action, slot, 0, 0}); }
	void Sh(uint32_t reg, uint32_t value) { Add({Header(Pm4::IT_SET_SH_REG, 3), reg, value}); }
	void Cx(uint32_t reg, uint32_t value) { Add({Header(Pm4::IT_SET_CONTEXT_REG, 3), reg, value}); }
	void AddTable(TableKind kind, uint32_t value) {
		auto& table = g_tables.emplace_back();
		table.pairs = {1, value, 2, value * 7u};
		table.kind  = kind;
		const auto address = reinterpret_cast<uint64_t>(table.pairs.data());
		EXIT_IF(address != reinterpret_cast<uint64_t>(&table));
		Add({Header(Pm4::IT_SET_SH_REG_INDIRECT, 5), static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32u),
		     0, 2});
	}
	void Break() { Add({Header(Pm4::IT_WRITE_DATA, 3), 0, 0}); }
};

struct Result {
	std::vector<Command>            commands;
	uint64_t                        kept = 0, forks = 0, dropped = 0, out_of_step = 0;
	std::map<std::string, uint64_t> stops;
};

// As CommandProcessor::ProcessPm4 runs the packets of one submission. `workers` 0: no forker.
Result Play(const Stream& stream, uint32_t workers, bool other_threads = false) {
	for (auto& table: g_tables) {
		table.failed[0] = table.failed[1] = false;
	}
	Result           result;
	auto             renderer = std::make_unique<RenderContext>();
	CommandProcessor cp(*renderer, 0);
	cp.m_speculator = std::make_unique<DrawSpeculator>();
	if (workers != 0) {
		cp.m_forker          = std::make_unique<DrawForker>(*renderer, 0);
		cp.m_forker->m_count = workers;
		cp.m_forker->SetCommandsPending([] { return g_pending.load(std::memory_order_acquire) != 0; });
	}
	g_late = other_threads;
	std::atomic<bool>        quit {false};
	std::vector<std::thread> others;
	if (other_threads) {
		others.emplace_back([&quit] {
			while (!quit) {
				std::this_thread::sleep_for(std::chrono::microseconds(700));
				g_pending.store(1, std::memory_order_release);
			}
		});
		others.emplace_back([&quit, &renderer] { // The presenter.
			while (!quit) {
				{
					const RenderLockWaiter waiter;
					renderer->mutex.Lock();
					renderer->mutex.Unlock();
				}
				std::this_thread::sleep_for(std::chrono::microseconds(900));
			}
		});
	}
	Pm4Execution execution;
	execution.m_buffer_stack.push_back({std::span<const uint32_t>(stream.words), 0});
	while (!execution.m_buffer_stack.empty()) {
		const bool pending = g_pending.load(std::memory_order_acquire) != 0;
		if (cp.m_fork_busy) {
			cp.ForkLoopCheck(execution, pending);
		}
		if (pending) {
			ForkNote("gpu command");
			g_pending.store(0, std::memory_order_relaxed);
		}
		auto& cursor = execution.m_buffer_stack.back();
		if (cursor.offset_dw == cursor.commands.size()) {
			execution.m_buffer_stack.pop_back();
			continue;
		}
		const auto* packet = cursor.commands.data() + cursor.offset_dw;
		const auto  total  = static_cast<uint32_t>(cursor.commands.size());
		const auto  opcode = (packet[0] >> 8u) & 0xffu;
		const bool  draw   = opcode == Pm4::IT_DRAW_INDEX_2;
		const bool  lock   = draw && t_fork_quiesce == nullptr;
		if (lock) {
			renderer->mutex.Lock();
		}
		const auto dwords = g_cp_op_func[opcode](cp, packet[0], packet + 1, total - cursor.offset_dw, total) + 1u;
		if (lock) {
			renderer->mutex.Unlock();
		}
		if (draw) { // DrawSpeculator::Take compares its number's packet with this one ("mismatched").
			result.out_of_step += cp.m_speculator->next != packet[1] ? 1u : 0u;
			cp.m_speculator->next = packet[1] + 1u;
		}
		cursor.offset_dw += dwords;
		if (draw && cp.m_forker != nullptr) {
			cp.ForkAfterDraw(cursor.commands, cursor.offset_dw, true);
		}
	}
	if (cp.m_fork_busy) {
		cp.ForkLeave(execution);
	}
	quit = true;
	for (auto& thread: others) {
		thread.join();
	}
	g_pending = 0;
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
		cp.m_forker.reset();
	}
	result.commands = std::move(renderer->scheduler.stream);
	return result;
}

struct Totals {
	uint64_t streams = 0, bad = 0, forks = 0, kept = 0, dropped = 0, early = 0;
};

void Compare(const Stream& stream, uint32_t workers, bool other_threads, const std::string& name, Totals& totals) {
	const auto want = Play(stream, 0);
	const auto got  = Play(stream, workers, other_threads);
	totals.streams++;
	totals.forks += got.forks;
	totals.kept += got.kept;
	totals.dropped += got.dropped;
	for (const auto& [reason, count]: got.stops) {
		totals.early += reason.ends_with("before its part") ? count : 0u;
	}
	EXIT_IF(want.commands.size() != stream.draws);
	if (got.commands != want.commands || got.out_of_step != 0) {
		if (totals.bad++ < 6) {
			std::printf("FAILED: %s, %u workers: %zu draws recorded, %u in the stream; speculator out of step %" PRIu64
			            " times\n",
			            name.c_str(), workers, got.commands.size(), stream.draws, got.out_of_step);
		}
	}
}

Stream OneTable(uint32_t draws, uint32_t before, TableKind kind) {
	Stream stream;
	for (uint32_t i = 1; i <= draws; i++) {
		stream.Sh(i % 8u, i);
		if (i % 5u == 0) {
			stream.Cx(i % 8u, i);
		}
		if (i == before) {
			stream.AddTable(kind, i);
		}
		stream.Draw(Plain, i);
	}
	stream.Break();
	return stream;
}

Stream RandomStream(std::mt19937& rng) {
	const auto pick = [&rng](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
	Stream     stream;
	for (uint32_t runs = 1 + pick(6); runs > 0; runs--) {
		static constexpr std::array<uint32_t, 10> Lengths {3, 25, 26, 32, 40, 60, 100, 256, 257, 400};
		const uint32_t                            tables = pick(3) == 0 ? 0u : 20u + pick(150);
		const uint32_t                            guards = pick(3) == 0 ? 0u : 20u + pick(150);
		for (uint32_t i = Lengths[pick(Lengths.size())]; i > 0; i--) {
			if (pick(2) == 0) {
				stream.Sh(pick(8), rng());
			}
			if (pick(9) == 0) {
				stream.Cx(pick(8), rng());
			}
			if (tables != 0 && pick(tables) == 0) {
				stream.AddTable(static_cast<TableKind>(pick(5)), rng());
			}
			stream.Draw(guards != 0 && pick(guards) == 0 ? 1u + pick(3) : static_cast<uint32_t>(Plain), pick(16));
		}
		stream.Break();
	}
	return stream;
}

void Trace(const Stream& stream) {
	const auto result = Play(stream, 2);
	std::printf("%u draws in the stream; %zu draws recorded:\n", stream.draws, result.commands.size());
	for (size_t i = 0; i < result.commands.size();) {
		size_t end = i + 1;
		while (end < result.commands.size() && result.commands[end].by == result.commands[i].by &&
		       result.commands[end].id == result.commands[end - 1].id + 1u) {
			end++;
		}
		std::printf("  commands %zu..%zu: draws %u..%u, recorded by %s\n", i + 1, end, result.commands[i].id + 1u,
		            result.commands[end - 1].id + 1u,
		            result.commands[i].by == 0   ? "the GPU thread"
		            : result.commands[i].by == 1 ? "worker 1"
		                                         : "worker 2");
		i = end;
	}
	std::printf("  forks=%" PRIu64 " worker-draws=%" PRIu64 " dropped-forks=%" PRIu64 " | stops:", result.forks, result.kept,
	            result.dropped);
	for (const auto& [reason, count]: result.stops) {
		std::printf(" %s=%" PRIu64, reason.c_str(), count);
	}
	std::printf("\n");
}

} // namespace
} // namespace Libs::Graphics

int main(int argc, char** argv) {
	using namespace Libs::Graphics;
	// As the launcher and the title profile set them for players.
	KYTY_SET_DEFAULT_SWITCH("KYTY_FORK_DRAWS", "3");
	KYTY_SET_DEFAULT_SWITCH("KYTY_FORK_FEED", "1");
	KYTY_SET_DEFAULT_SWITCH("KYTY_FORK_WORKERS", "2");
	KYTY_SET_DEFAULT_SWITCH("KYTY_FORK_WORKER_PERCENT", "25");
	g_cp_op_func[Pm4::IT_DRAW_INDEX_2]        = Draw;
	g_cp_op_func[Pm4::IT_SET_SH_REG]          = SetSh;
	g_cp_op_func[Pm4::IT_SET_CONTEXT_REG]     = SetCx;
	g_cp_op_func[Pm4::IT_SET_SH_REG_INDIRECT] = SetShIndirect;
	g_cp_op_func[Pm4::IT_WRITE_DATA]          = Breaker;
	if (argc == 5 && std::string(argv[1]) == "trace") {
		Trace(OneTable(static_cast<uint32_t>(std::atoi(argv[2])), static_cast<uint32_t>(std::atoi(argv[3])),
		               static_cast<TableKind>(std::atoi(argv[4]))));
		return 0;
	}
	if (argc == 3 && std::string(argv[1]) == "random") {
		std::mt19937 rng(static_cast<uint32_t>(std::atoi(argv[2])));
		Trace(RandomStream(rng));
		return 0;
	}

	Totals sweep;
	for (const uint32_t draws: {26u, 40u, 60u, 300u}) {
		for (uint32_t before = 1; before <= draws; before += draws > 100 ? 23 : 3) {
			for (const auto kind: {Backed, Unbacked, FirstOnce, SecondOnce, Stale}) {
				for (const uint32_t workers: {1u, 2u}) {
					Compare(OneTable(draws, before, kind), workers, false,
					        std::to_string(draws) + " draws, table before draw " + std::to_string(before) + ", kind " +
					            std::to_string(static_cast<uint32_t>(kind)),
					        sweep);
					g_tables.clear();
				}
			}
		}
	}
	Totals random;
	for (uint32_t seed = 0; seed < 160; seed++) {
		std::mt19937 rng(seed);
		const auto   stream = RandomStream(rng);
		Compare(stream, 1u + seed % 2u, seed % 4u >= 2u, "random stream " + std::to_string(seed), random);
		g_tables.clear();
	}
	for (const auto& [name, totals]: {std::pair {"one table", sweep}, std::pair {"random", random}}) {
		std::printf("%s: %" PRIu64 " streams, %" PRIu64 " wrong; forks %" PRIu64 ", dropped %" PRIu64 ", worker draws kept %" PRIu64
		            ", workers stopped before their part %" PRIu64 "\n",
		            name, totals.streams, totals.bad, totals.forks, totals.dropped, totals.kept, totals.early);
	}
	if (sweep.bad + random.bad != 0) {
		return 1;
	}
	// The case is really in there, and workers still work.
	if (sweep.early == 0 || random.early == 0 || sweep.kept == 0 || random.kept == 0 || g_unread == 0) {
		std::printf("FAILED: the checks did not reach the case\n");
		return 1;
	}
	std::printf("fork_repeat: ok\n");
	return 0;
}
