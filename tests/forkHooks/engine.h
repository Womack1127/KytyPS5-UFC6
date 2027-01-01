// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// What stands around DrawForker and CommandProcessor::ProcessPm4 in fork_hooks_tests, in place of the renderer: just
// enough to run the engine's own code of both on made-up packets, with real worker threads. What a draw reads and
// writes is plain memory, so that the thread checker sees an access the fork must not make.
#ifndef TESTS_FORKHOOKS_ENGINE_H_
#define TESTS_FORKHOOKS_ENGINE_H_

#include "common/common.h"
#include "common/switches.h"
#include "graphics/guest_gpu/pm4.h"
#include "graphics/host_gpu/renderer/forkJoin.h"
#include "graphics/host_gpu/renderer/gtStops.h"
#include "graphics/host_gpu/renderer/gtWhere.h"
#ifdef FORK_HOOKS_OWN_DRAWS
#include "graphics/shader/shaderBindings.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#define KYTY_PROFILER_THREAD(name) ((void)0)
#define KYTY_PROFILER_FUNCTION() ((void)0)
#define LOGF(...)                                                                                                       \
	do {                                                                                                                \
		if (false) {                                                                                                    \
			std::printf(__VA_ARGS__);                                                                                   \
		}                                                                                                               \
	} while (false)
#define EXIT(...) (std::fprintf(stderr, __VA_ARGS__), std::abort())
#define EXIT_IF(x)                                                                                                      \
	do {                                                                                                                \
		if (x) {                                                                                                        \
			std::fprintf(stderr, "EXIT_IF(%s) %s:%d\n", #x, __FILE__, __LINE__);                                        \
			std::abort();                                                                                               \
		}                                                                                                               \
	} while (false)
#define EXIT_NOT_IMPLEMENTED(x) EXIT_IF(x)

namespace fmt {
template <class... T>
std::string format(const char*, T&&...) {
	return {}; // (Texts of switches this test never sets.)
}
} // namespace fmt

#ifdef FORK_HOOKS_OWN_MEMORY
#include FORK_HOOKS_OWN_MEMORY // A test's own guest memory (BufferCache and the functions of kernel/memory.h).
#else
namespace Libs::LibKernel::Memory {
inline uint64_t          BackingWriteGeneration() { return 0; }
inline std::atomic<bool> g_readable {true};
inline bool              TryReadBacking(uint64_t address, void* data, size_t size) {
	if (!g_readable) {
		return false;
	}
	std::memcpy(data, reinterpret_cast<const void*>(address), size);
	return true;
}
inline bool TryReadUnbacked(uint64_t, void*, size_t) { return false; }
} // namespace Libs::LibKernel::Memory
#endif

namespace Libs::Graphics::ShaderRecompiler::IR {
struct ResourcePlan {
	static constexpr uint32_t ScratchSlots = 8;
};
inline thread_local uint32_t t_resource_scratch_slot = 0;
} // namespace Libs::Graphics::ShaderRecompiler::IR

namespace Libs::Graphics {

namespace HW {
struct VertexShaderInfo {
	std::array<uint32_t, 4> user {}; // Its user registers.
};
struct PixelShaderInfo {};
struct ShaderRegisters {};
struct ComputeShaderInfo {};
struct Context {
	std::array<uint32_t, 8> reg {};
	void                    CopyRenderStateFrom(const Context& other) { *this = other; }
	ShaderRegisters         GetShaderRegisters() const { return {}; }
};
struct Shader {
	std::array<uint32_t, 8> reg {};
	VertexShaderInfo        vs;
	PixelShaderInfo         ps;
	const VertexShaderInfo& GetVs() const { return vs; }
	const PixelShaderInfo&  GetPs() const { return ps; }
};
struct UserConfig {
	uint32_t value = 0;
#ifdef FORK_HOOKS_OWN_DRAWS
	Prospero::PrimitiveType GetPrimType() const { return Prospero::PrimitiveType::kTriList; }
#endif
};
enum class UserSgprType { Unknown, Vsharp, Region };
inline thread_local uint64_t g_context_register_writes = 0;
} // namespace HW

namespace DrainStats {
constexpr uint32_t           NoPm4Op  = 1024;
inline thread_local uint32_t t_pm4_op = NoPm4Op;
inline thread_local bool     t_predicated = false;
inline std::atomic<uint64_t> g_cpx_draw {0}, g_cpx_dispatch {0}, g_cpx_other {0}, g_cpx_between {0};
inline uint32_t Pm4Op(uint32_t opcode, uint32_t custom) { return opcode == 0x10u ? 256u + custom : opcode; }
inline void     SetPm4Op(uint32_t op) { t_pm4_op = op; }
inline bool     CpSplitStatsEnabled() { return false; }
inline bool     QueueSyncEnabled() { return false; }
inline bool     QueueSyncActive() { return false; }
inline void     QueueSyncLine(const char*, const std::string&) {}
inline void     NoteQueueCall(bool) {}
inline void     NoteCallPacket(bool) {}
enum class Kind { OcclusionQuery };
inline void     Record(Kind, uint64_t) {}
} // namespace DrainStats
namespace HitStats {
enum Id : uint32_t { RunCount, RunPackets, PlainPackets };
inline std::array<uint64_t, 256> g_ops {};
inline bool                      On() { return false; }
inline void                      Add(Id, uint64_t = 1) {}
} // namespace HitStats
struct DrawPhaseTimer {
	enum Phase { InputsCheck, VertexParams, PixelParams };
	struct ProbeScope {
		ProbeScope(DrawPhaseTimer&, Phase) {}
	};
	void            Mark(Phase) {}
	void            StopPlacing() {}
	static uint64_t Hash() { return 0; }
	static bool     Wanted() { return GtWhere::t_on; } // (Asked once, by the packet loop.)
	static uint64_t Now() { return 0; }
};
inline DrawPhaseTimer g_draw_phases;
struct Pm4OpTimer {
	enum Outcome : uint8_t { Drawn };
	std::array<uint64_t, 256>               ticks {}, counts {};
	uint64_t                                between = 0;
	Outcome                                 outcome = Drawn;
	std::array<std::array<uint64_t, 8>, 2>  outcome_ticks {}, outcome_counts {};
	std::array<uint64_t, 64>                nop_ticks {}, nop_counts {};
};
inline thread_local Pm4OpTimer g_pm4_ops;

// (Also asked for by code this fork may add to the forker.)
inline bool     AbSelected(const char*) noexcept { return false; }
inline uint32_t GlobalBarrierLiteLevel() noexcept { return 1; }

inline std::atomic<uint64_t> g_game_frames {0};
inline void                  StartThreadSampler(const char*) {}
inline void                  LogThreadStacks(const char*) {}
inline void                  ReserveCoreForCurrentThread(const char*, const char*) {}

inline thread_local uint32_t t_image_lane = 0;
struct RenderExecutor;
inline thread_local RenderExecutor* t_fork_executor = nullptr;
#ifdef FORK_HOOKS_OWN_DRAWS
#include FORK_HOOKS_OWN_DRAWS // A test's own preparation of draws (SpeculatedDraw, PipelineCache).
#else
struct VertexTableReads { // (As the engine's, without the words.)
	struct Read {
		uint64_t address = 0;
		uint32_t dwords  = 0;
	};
	uint32_t            count    = 0;
	bool                complete = true;
	std::array<Read, 2> reads;
};
struct SpeculatedDraw {
	uint64_t backing_writes = 0, read_epoch = 0, read_after = 0;
	bool     reads_current = false, global_reads_current = false;
	struct {
		VertexTableReads vertex_tables;
		bool             valid = false;
	} prepared;
	struct { // SpeculatedReadSet, without its hashes.
		struct Range {
			uint64_t address = 0;
			uint32_t size    = 0;
		};
		std::array<Range, 32> ranges;
		uint32_t              count = 0;
	} read_set;
};
#endif
inline thread_local SpeculatedDraw* t_speculated_draw = nullptr;

enum class DrawOffsetSource : uint8_t { DrawState, IndirectArgs };
struct DrawIndexArgs {
	uint32_t         index_count                = 0;
	const void*      index_addr                 = nullptr;
	uint32_t         instance_count             = 0;
	uint32_t         index_type_and_size        = 0;
	int32_t          base_vertex                = 0;
	uint32_t         first_instance             = 0;
	DrawOffsetSource offset_source              = DrawOffsetSource::DrawState;
	uint32_t         render_target_slice_offset = 0;
	uint64_t         indirect_args              = 0;
	uint32_t         index_limit                = 0;
};

// One recorded draw: everything the executor was given, and what it read.
struct Recorded {
	DrawIndexArgs args;
	uint64_t      submit_id = 0, value = 0;
	uint32_t      sh = 0, cx = 0, uc = 0;
	bool          worker = false; // Who recorded it (not compared).
	bool          operator==(const Recorded& o) const {
        return args.index_count == o.args.index_count && args.index_addr == o.args.index_addr &&
               args.instance_count == o.args.instance_count && args.index_type_and_size == o.args.index_type_and_size &&
               args.base_vertex == o.args.base_vertex && args.first_instance == o.args.first_instance &&
               args.offset_source == o.args.offset_source &&
               args.render_target_slice_offset == o.args.render_target_slice_offset &&
               args.indirect_args == o.args.indirect_args && args.index_limit == o.args.index_limit &&
               submit_id == o.submit_id && value == o.value && sh == o.sh && cx == o.cx && uc == o.uc;
	}
};

struct Mutex {
	std::recursive_mutex m;
	void                 Lock() { m.lock(); }
	void                 Unlock() { m.unlock(); }
	bool                 TryLock() { return m.try_lock(); }
};
using VkCommandBuffer = uint64_t;
struct Capture {
	std::vector<Recorded>  draws;
	uint64_t               base  = 0; // draws[0] is position `base`.
	bool                   on    = false;
	std::atomic<uint32_t>* begun = nullptr;
	void                   Begin(VkCommandBuffer) {
        EXIT_IF(on);
        on = true;
        begun->fetch_add(1, std::memory_order_release);
	}
	void                   End() { on = false; }
	uint64_t               Mark() const { return base + draws.size(); }
	void                   Rollback(uint64_t mark) {
        EXIT_IF(mark < base || mark > Mark());
        draws.resize(mark - base);
	}
};
struct CommandBuffer {
	HW::Context*    cx        = nullptr;
	HW::Shader*     sh        = nullptr;
	HW::UserConfig* uc        = nullptr;
	bool            rendering = false;
	uint32_t        pass      = 0;
	bool            IsRendering() const { return rendering; }
	bool            IsInvalid() const { return false; }
	uint64_t        Handle() const { return 1; }
};
struct CommandScheduler {
	CommandBuffer                cmd;
	std::array<CommandBuffer, 2> fork;
	std::array<Capture, 2>       capture;
	std::vector<Recorded>        stream;
	std::atomic<uint32_t>        begun {0}; // Workers of the open fork that started.
	uint32_t                     posted = 0;
	uint64_t                     written = 0;        // The number of the last write, whoever recorded it,
	std::array<uint64_t, 2>      written_at_fork {}; // and as it was when a lane was given its part.
	CommandScheduler() {
		for (auto& c: capture) {
			c.begun = &begun;
		}
	}
	bool           ForkPossible() const { return true; }
	CommandBuffer& Current() { return t_fork != nullptr ? fork[t_fork->index] : cmd; }
	void           PopPendingOperations(bool) { EXIT_IF(t_fork != nullptr); }
	uint64_t       CurrentTick() const { return 1; }
	Capture&       ForkCapture(uint32_t lane) { return capture[lane]; }
	CommandBuffer& PrepareForkCommand(uint32_t lane, HW::Context& cx, HW::UserConfig& uc, HW::Shader& sh) {
		if (lane == 0) {
			posted = 0;
			begun.store(0, std::memory_order_relaxed);
		}
		posted++;
		written_at_fork[lane] = written;
		fork[lane]    = cmd;
		fork[lane].cx = &cx;
		fork[lane].uc = &uc;
		fork[lane].sh = &sh;
		return fork[lane];
	}
	void SpliceFork(uint32_t lane, uint64_t from, uint64_t to) {
		auto& c = capture[lane];
		EXIT_IF(from != c.base || to != c.Mark()); // Nothing left behind, nothing skipped.
		stream.insert(stream.end(), c.draws.begin(), c.draws.end());
		c.base = to;
		c.draws.clear();
		cmd.rendering = fork[lane].rendering;
		cmd.pass      = fork[lane].pass;
	}
};
class RenderContext;
struct RenderExecutor {
	RenderContext* context = nullptr;
	uint64_t       pending = 0; // What follows the stream (the real one's list of pending shader writes), as the number of the last write.
	void           TakeStreamState(const RenderExecutor& other) { pending = other.pending; }
	void           SeedForkTargets(const RenderExecutor&) {}
	void           AbortForkDraw() {}
	void           BeginForkTemplates() {}
	void           ForgetForkTemplates() {}
	void           DrawIndex(uint64_t submit_id, CommandBuffer& buffer, const DrawIndexArgs& args);
};
struct Shared { // What draws read.
	std::array<uint64_t, 64> value {};
	uint64_t                 other = 0;
};
#ifndef FORK_HOOKS_OWN_MEMORY
class BufferCache {
public:
	uint64_t BufferSetGeneration() const { return 0; }
	uint64_t GpuDirtyGeneration() const { return 0; }
	enum class NewestBytes { InMemory, OnHeldPage, OnTheCard };
	NewestBytes FindNewestBytesForked(uint64_t, uint64_t) const { return NewestBytes::InMemory; }
	NewestBytes LookAtTable(OldTables::Kind, OldTables::Lane*, std::span<const OldTables::Read>) const { return NewestBytes::InMemory; }
	void        KeepOldTable(const OldTables::Use&, OldTables::Lane*) const {}
	void        CommitOldTables(OldTables::Lane&, bool) {}
	OldTables&  GetOldTables() const {
        static OldTables tables;
        return tables;
	}
	void     ApplyForkTouches(const std::vector<const void*>&) {}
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
#endif
struct TextureCache {
	uint64_t ImageSetGeneration() const { return 0; }
	uint64_t GpuModifiedGeneration() const { return 0; }
	bool     IsRegionGpuModified(uint64_t, uint64_t) const { return false; }
	bool     HasPendingDownload(uint64_t, uint64_t) const { return false; }
	void     MarkImagesAccessed(const std::vector<Common::SlotId>&) {}
};
#ifndef FORK_HOOKS_OWN_DRAWS
struct PipelineCache {
	static inline void (*s_prepare)(const HW::Shader&, SpeculatedDraw&) = nullptr; // (A test's.)
	bool SpeculateGraphicsPrograms(HW::Context&, HW::Shader& sh, HW::UserConfig&, const BufferCache&, SpeculatedDraw& draw) {
		if (s_prepare != nullptr) {
			s_prepare(sh, draw);
		}
		return true;
	}
	static bool VertexTableCheck() { return false; }
	static bool HasOldVertexTables(const SpeculatedDraw&) { return false; }
	uint64_t GraphicsPipelinesCreated() const { return 0; }
	uint64_t ComputePipelinesCreated() const { return 0; }
};
#endif
inline uint64_t g_bda_epoch = 0;
class RenderContext {
public:
	Shared                        shared;
	Mutex                         mutex;
	CommandScheduler              scheduler;
	BufferCache                   buffers;
	TextureCache                  textures;
	PipelineCache                 pipelines;
	RenderExecutor                executor {this};
	std::array<RenderExecutor, 2> fork {{{this}, {this}}};
	void                          EnsureForkResources(uint32_t) {}
	Mutex&                        GetMutex() { return mutex; }
	CommandScheduler&             GetCommandScheduler() { return scheduler; }
	BufferCache&                  GetBufferCache() { return buffers; }
	TextureCache&                 GetTextureCache() { return textures; }
	PipelineCache&                GetPipelineCache() { return pipelines; }
	RenderExecutor&               GetForkExecutor(uint32_t i) { return fork[i]; }
	RenderExecutor&               GetRenderExecutor() { return t_fork_executor != nullptr ? *t_fork_executor : executor; }
	uint64_t                      CurrentBdaEpoch() const { return g_bda_epoch; }
	void                          OrMipStats(uint32_t, uint64_t, uint64_t) {}
	void                          NoteForkUsedBda() {}
};

class CommandProcessor;
#ifdef FORK_HOOKS_OWN_SPECULATOR
#include FORK_HOOKS_OWN_SPECULATOR // A test's own DrawSpeculator.
#else
// Only the numbering of the GPU thread's draws: `number` is the place each packet has in the stream, as the look-ahead
// walk counts them, and a draw that takes another one's place stops the test.
class DrawSpeculator {
public:
	struct Cursor {
		std::span<const uint32_t> commands;
		uint32_t                  offset_dw = 0;
	};
	DrawSpeculator() = default;
	DrawSpeculator(RenderContext&, int, uint32_t, uint32_t, const char*) {}
	static bool     Enabled() { return true; }
	void            Restart(CommandProcessor&, std::span<const Cursor>) {}
	SpeculatedDraw* Take(const uint32_t* packet) {
		EXIT_IF(!number.empty() && number.at(packet) != next);
		return s_take != nullptr ? s_take(packet) : nullptr;
	}
	static inline SpeculatedDraw* (*s_take)(const uint32_t* packet) = nullptr; // (A test's.)
	void                                Release(SpeculatedDraw*) { next++; }
	void                                Halt() {}
	void                                LoseStep() {}
	bool                                RestartDue() const { return false; }
	void                                Skip(uint32_t draws) { next += draws; }
	uint64_t                            next = 0;
	std::map<const uint32_t*, uint64_t> number;
};
#endif
struct Pm4Execution {
	std::vector<DrawSpeculator::Cursor> m_buffer_stack;
	std::span<const uint32_t>           m_next_buffer;
	bool                                m_chain = false, m_suspended = false, m_made_progress = false;
};

struct CmdSplitWorker { // (Never there: it and the fork exclude each other.)
	enum class Kind { DrawIndex };
	struct Slot {
		uint64_t             submit_id = 0, cx_writes = 0;
		bool                 is_async_compute = false, has_ctx = false, has_ucfg = false, has_gfx_sh = false;
		HW::Context          ctx;
		HW::UserConfig       ucfg;
		HW::VertexShaderInfo vs;
		HW::PixelShaderInfo  ps;
		DrawIndexArgs        draw_index;
	} slot;
	Slot& Acquire() { return slot; }
	bool  NeedsContextSend(const void*, uint64_t) { return false; }
	void  NoteContextSent(const void*, uint64_t) {}
	void  Commit(Kind) {}
};

class DrawForker;
class CommandProcessor {
public:
	CommandProcessor(RenderContext& renderer, int): m_renderer(renderer) {}
	~CommandProcessor();
	void DrawIndex(DrawIndexArgs args);
	void DrawIndexOffset(uint32_t index_offset, uint32_t index_count);
	void ProcessPm4(Pm4Execution& execution);
	void JoinForkWindow(Pm4Execution& execution);
	void EndForkLane();
	void ForkLoopCheck(Pm4Execution& execution, bool commands_pending);
	void ForkLeave(Pm4Execution& execution);
	void ForkAfterDraw(std::span<const uint32_t> commands, uint32_t& offset_dw, bool speculated);

	uint32_t       NumInstances();
	CommandBuffer& CurrentBuffer() { return m_renderer.GetCommandScheduler().Current(); }
	bool           IsAsyncComputeQueue() const { return false; }
	bool           ShouldSkipPredicatedPackets() const { return m_predicate_skip; }
	bool           SpeculateDispatchesNow() const { return true; }
	bool           LookaheadWorkFinished() const { return false; }
	void           RunPipelineLookahead(const Pm4Execution&) {}
	void           RestartSpeculation(const Pm4Execution&) {}
	void           DrainSplitBackend(const char* = "") {}
	void           BreakComputeChain() { m_chains_broken++; }
	void           TriggerEvent(uint32_t event_type, uint32_t event_index, uint64_t event_address);
	void           EmitGlobalBarrier(uint32_t source);
	void           Flip() {}
	void           Flip(void*, uint32_t) {}
	void           FlipWithInterrupt(uint32_t, uint32_t, void*, uint32_t) {}
	void           SetUserDataMarker(HW::UserSgprType marker) { m_user_data_marker = marker; }
	DrawForker*    GetForker() const noexcept { return m_forker.get(); }
	HW::Shader&    GetShCtx() { return m_sh_ctx; }
	HW::UserSgprType GetUserDataMarker() const { return m_user_data_marker; }
	void             LookForStop(uint64_t vaddr, uint64_t size) const;

	RenderContext&                  m_renderer;
	HW::Context                     m_ctx;
	HW::UserConfig                  m_ucfg;
	HW::Shader                      m_sh_ctx;
	HW::UserSgprType                m_user_data_marker {};
	uint32_t                        m_index_type_and_size = 0, m_index_buffer_size = 0;
	uint64_t                        m_index_base_addr = 0, m_draw_indirect_args_base_addr = 0;
	uint32_t                        m_num_instances = 1;
	uint64_t                        m_num_instances_address = 0, m_submit_id = 0;
	std::unique_ptr<DrawSpeculator> m_speculator;
	std::unique_ptr<DrawForker>     m_forker;
	CmdSplitWorker*                 m_split_worker    = nullptr;
	const uint32_t*                 m_fork_lane_begin = nullptr;
	const uint32_t*                 m_fork_lane_end   = nullptr;
	const uint32_t*                 m_fork_window_end = nullptr;
	const uint32_t*                 m_fork_window_begin = nullptr;
	bool                            m_fork_busy = false, m_predicate_skip = false, m_lookahead_rewalk = false;
	uint32_t                        m_lookahead_draws_left = 0;
	uint64_t                        m_chains_broken = 0; // Counts ACQUIRE_MEM packets and harmless events.
	uint64_t                        m_synthetic_occlusion_counter = 0;
};
inline thread_local bool t_look_ahead = false; // A thread that prepares draws ahead (neither the GPU thread nor a worker).
class GuestGpu {
public:
	static bool IsGpuThread() { return t_fork == nullptr && !t_look_ahead; }
	void        ProcessCommands();
	std::atomic<uint32_t>          m_pending_commands {0};
	RenderContext*                 context = nullptr;
};
inline GuestGpu* g_gpu_state = nullptr;
inline bool      g_cp_thread = true;

using cp_op_parser_func_t = uint32_t (*)(CommandProcessor&, uint32_t, const uint32_t*, uint32_t, uint32_t);
extern const std::array<cp_op_parser_func_t, 256>        g_cp_op_func;
extern const std::array<cp_op_parser_func_t, Pm4::R_NUM> g_cp_op_custom_func;
void                            MeetsRun(CommandProcessor&, const uint32_t*, uint32_t);
inline bool                     IndirectRegistersKnown(uint32_t, std::span<const uint32_t>) { return true; }
uint32_t CpSetShaderReg(CommandProcessor&, uint32_t, const uint32_t*, uint32_t, uint32_t, bool);
inline bool SkipSameRegsEnabled() { return false; }
inline bool GraphicsRunDebugDumpEnabled() { return false; }
inline bool RecentPm4Enabled() { return false; }
inline void RecordRecentPm4(const uint32_t*, uint32_t) {}
inline bool VerifyPm4FastRegsEnabled() { return false; }
#ifndef FORK_HOOKS_OWN_GT_WHERE
constexpr std::array<uint8_t, 256> GtPlaces {};
inline uint8_t GtEnterPacket(const BufferCache&, uint8_t, uint32_t) { return 0; } // (KYTY_GT_WHERE is off here: see gt_stops_tests.)
inline void GtLeavePacket(const BufferCache&) {}
#endif
inline void VerifyPm4FastRegsRun(CommandProcessor&, const uint32_t*, uint32_t, uint32_t, uint32_t, const HW::Shader&,
                                 HW::UserSgprType) {}

} // namespace Libs::Graphics

#endif // TESTS_FORKHOOKS_ENGINE_H_
