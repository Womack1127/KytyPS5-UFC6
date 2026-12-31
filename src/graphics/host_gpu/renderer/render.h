// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_GRAPHICS_GRAPHICSRENDER_H_
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_GRAPHICSRENDER_H_

#include "common/abi.h"
#include "common/assert.h"
#include "common/common.h"
#include "graphics/guest_gpu/hardwareContext.h"
#include "graphics/host_gpu/renderer/colorRenderTarget.h"
#include "graphics/host_gpu/renderer/depthRenderTarget.h"
#include "graphics/host_gpu/renderer/pipeline/bindlessTable.h"
#include "graphics/host_gpu/renderer/pipeline/descriptors.h"
#include "graphics/host_gpu/renderer/pipeline/pipelineCache.h"
#include "graphics/host_gpu/renderer/renderTarget.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <source_location>
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Libs::Graphics {

namespace Pssr {
struct Request;
} // namespace Pssr

namespace HW {
class Context;
class UserConfig;
class Shader;
} // namespace HW

struct GraphicContext;
struct ShaderBufferResource;
struct ShaderComputeInputInfo;
struct RenderDepthInfo;
struct RenderColorInfo;
struct DrawCallInfo;
class MeshIndirectArgs;
class DispatchThreadGroups;
struct DrawEmitInfo;
struct DrawIndexBufferSource;
struct DrawRenderState;
class RenderContext;
class CommandScheduler;
struct RenderExecutorTestAccess;
struct DrawTemplateTestAccess;
namespace DrawTemplateCounts {
struct Thread;
}

// KYTY_DEBUG_IMAGE_USERS=<guest address> (see renderDraw.cpp): whether it is set, and a draw's or
// dispatch's bindings to count (pixel_hash 0 and no targets for a dispatch).
[[nodiscard]] bool ImageUsersEnabled();
void NoteImageUsers(TextureCache& cache, std::span<PreparedBindings* const> stages,
                    std::span<const RenderColorInfo> colors, const RenderDepthInfo* depth,
                    uint64_t pixel_hash, uint64_t vertex_hash);

// KYTY_DEBUG_DEVICE_FAULT=1 also keeps the last 32 draws' and dispatches' targets and written
// resources (guest address, extent, Vulkan image, view, buffer) in a ring, which a lost device
// prints (ReportRecentDrawResources): which resource a faulting draw writes.
[[nodiscard]] bool DrawResourcesEnabled();
// KYTY_DEBUG_ADDR_WRITERS: prints an emulator upload from guest memory (`what`) that overlaps a
// watched range (the host->device path the draw/dispatch watch cannot see).
void NoteAddrWatchUpload(uint64_t address, uint64_t size, const char* what);
// Adds [lo, hi) to the KYTY_DEBUG_ADDR_WRITERS watch at run time (KYTY_DEBUG_INDIRECT_PAIRS arms
// the pair lists whose read drained the GPU); the switch must be set for draws to be checked.
void AddAddrWatchRange(uint64_t lo, uint64_t hi);
void NoteDrawResources(TextureCache& cache, std::span<PreparedBindings* const> stages,
                       std::span<const RenderColorInfo> colors, const RenderDepthInfo* depth,
                       const RenderState* rendering, uint64_t pixel_hash, uint64_t vertex_hash,
                       uint64_t tick);
void ReportRecentDrawResources();
// The same ring for a copy-engine or emulator operation (upload, download, tiler): its key (guest
// address) and its two Vulkan objects. Also reports at once when one of them is already destroyed
// (HandleRegistry), the command then uses freed memory.
void NoteGpuOp(const char* what, uint64_t key, uint64_t handle0, uint64_t offset0, uint64_t size0,
               uint64_t handle1, uint64_t offset1, uint64_t size1);

enum class CommandBufferDebugOp : uint32_t {
	DispatchDirect,
	DrawIndex,
	DrawIndexAuto,
	EopWrite,
	EopInterrupt,
	EopWriteBack,
	EopFlip,
	EopWriteBackFlip,
	EopOnlyFlip,
	DispatchIndirect,
	Unknown,
};

enum class DrawOffsetSource : uint8_t {
	DrawState,
	IndirectArgs,
};

struct DrawIndexArgs {
	uint32_t         index_count                = 0;
	const void*      index_addr                 = nullptr;
	uint32_t         instance_count             = 0;
	uint32_t         index_type_and_size        = 0;
	int32_t          base_vertex                = 0;
	uint32_t         first_instance             = 0;
	DrawOffsetSource offset_source              = DrawOffsetSource::DrawState;
	uint32_t         render_target_slice_offset = 0;
	// GPU-written DrawIndexedIndirectArgs for a mesh-emulated draw: the counts above are
	// placeholders, index_addr is the index buffer base, and index_limit its size in elements.
	uint64_t         indirect_args              = 0;
	uint32_t         index_limit                = 0;
};

struct DrawAutoArgs {
	uint32_t         vertex_count               = 0;
	uint32_t         instance_count             = 0;
	uint32_t         first_vertex               = 0;
	uint32_t         first_instance             = 0;
	DrawOffsetSource offset_source              = DrawOffsetSource::DrawState;
	uint32_t         render_target_slice_offset = 0;
	// GPU-written DrawIndirectArgs (VkDrawIndirectCommand layout) for a draw with a natively
	// supported primitive type: the counts above are placeholders.
	uint64_t         indirect_args              = 0;
};

struct SubmitInfo {
	static constexpr uint32_t MaxSemaphores = 4;

	std::array<vk::Semaphore, MaxSemaphores>          wait_semaphores {};
	std::array<uint64_t, MaxSemaphores>               wait_ticks {};
	std::array<vk::PipelineStageFlags, MaxSemaphores> wait_stages {};
	std::array<vk::Semaphore, MaxSemaphores>          signal_semaphores {};
	std::array<uint64_t, MaxSemaphores>               signal_ticks {};
	uint32_t                                          num_wait_semaphores   = 0;
	uint32_t                                          num_signal_semaphores = 0;

	void AddWait(vk::Semaphore semaphore, uint64_t tick = 1,
	             vk::PipelineStageFlags stage = vk::PipelineStageFlagBits::eAllCommands) {
		EXIT_IF(semaphore == nullptr || num_wait_semaphores >= MaxSemaphores);
		wait_semaphores[num_wait_semaphores] = semaphore;
		wait_ticks[num_wait_semaphores]      = tick;
		wait_stages[num_wait_semaphores++]   = stage;
	}

	void AddSignal(vk::Semaphore semaphore, uint64_t tick = 1) {
		EXIT_IF(semaphore == nullptr || num_signal_semaphores >= MaxSemaphores);
		signal_semaphores[num_signal_semaphores] = semaphore;
		signal_ticks[num_signal_semaphores++]    = tick;
	}
};

class CommandBuffer {
public:
	~CommandBuffer() = default;

	KYTY_CLASS_NO_COPY(CommandBuffer);

	[[nodiscard]] bool IsInvalid() const;

	void SetDebugInfo(uint32_t op, uint64_t submit_id, uint32_t arg0 = 0, uint32_t arg1 = 0,
	                  uint32_t arg2 = 0, uint32_t arg3 = 0, uint64_t arg4 = 0);
	void BeginRendering(const RenderState& state) const;
	// Ends the rendering instance, then records the barrier of any deferred shader writes.
	// `from` only names the caller for KYTY_PASS_CENSUS.
	void EndRendering(std::source_location from = std::source_location::current()) const;
	[[nodiscard]] bool IsRendering() const noexcept { return m_rendering; }
	// A draw whose shaders wrote buffers leaves the barrier that makes the writes visible pending
	// while rendering continues. Every command other than a draw ends rendering before it records,
	// which records the barrier; a later draw that may read the writes ends rendering first.
	void DeferShaderWriteBarrier(vk::PipelineStageFlags source_stages) const {
		m_pending_shader_writes |= source_stages;
	}
	[[nodiscard]] bool HasPendingShaderWrites() const noexcept {
		return static_cast<bool>(m_pending_shader_writes);
	}

	// The graphics pipeline and dynamic state draws last recorded into this command buffer, so
	// that a draw skips commands that would set the same values again. Every graphics pipeline a
	// draw binds keeps this state dynamic, except color write enables without color attachments.
	// Anything else that binds a graphics pipeline or sets dynamic state here must call
	// InvalidateGraphicsState.
	struct GraphicsState {
		static constexpr uint32_t ViewportSlots = 16;

		vk::Pipeline                                pipeline;
		uint32_t                                    viewport_count = 0; // 0: unknown.
		std::array<vk::Viewport, ViewportSlots>     viewports {};
		uint32_t                                    scissor_count = 0; // 0: unknown.
		std::array<vk::Rect2D, ViewportSlots>       scissors {};
		bool                                        fixed_valid   = false;
		float                                       line_width    = 1.0f;
		std::array<float, 4>                        blend_constants {};
		vk::Bool32                                  depth_test    = VK_FALSE;
		vk::Bool32                                  depth_write   = VK_FALSE;
		vk::CompareOp                               depth_compare = vk::CompareOp::eNever;
		vk::Bool32                                  depth_bias    = VK_FALSE;
		vk::Bool32                                  stencil_test  = VK_FALSE;
		bool                                        bias_valid    = false;
		std::array<float, 3>                        bias {};
		bool                                        stencil_valid = false;
		std::array<vk::StencilOpState, 2>           stencil {};
		uint32_t                                    color_write_count = 0; // 0: unknown.
		std::array<vk::Bool32, RENDER_COLOR_ATTACHMENTS_MAX> color_write {};
		bool                                        feedback_valid = false;
		vk::ImageAspectFlags                        feedback;
		// KYTY_VB_IB_CACHE: last bound vertex/index buffers on this command buffer.
		uint32_t                                    vb_count = 0;
		std::array<vk::Buffer, 32>                  vb_buffers {};
		std::array<vk::DeviceSize, 32>              vb_offsets {};
		std::array<vk::DeviceSize, 32>              vb_sizes {};
		vk::Buffer                                  ib_buffer = nullptr;
		vk::DeviceSize                              ib_offset = 0;
		vk::IndexType                               ib_type   = vk::IndexType::eUint16;
		// KYTY_DYNAMIC_STATE_CHAIN: inputs of the last SetGraphicsDynamicParams call.
		uint64_t                                    dynamic_cx_writes    = 0;
		uint64_t                                    dynamic_cx_hash      = 0;
		const void*                                 dynamic_vs_program   = nullptr;
		uint32_t                                    dynamic_width        = 0;
		uint32_t                                    dynamic_height       = 0;
		uint32_t                                    dynamic_color_count  = 0;
		uint32_t                                    dynamic_color_mask   = 0;
		vk::Format                                  dynamic_depth_format = vk::Format::eUndefined;
		// KYTY_COMMIT_DEDUP: cleared automatically by InvalidateGraphicsState() / new command buffer.
		bool                                        commit_bindings_valid = false;
		// KYTY_DESCRIPTOR_BUFFER: cleared automatically by InvalidateGraphicsState() / Begin().
		// Tracks the currently bound descriptor buffers and last emitted set offsets per bind
		// point on this command buffer; any helper pass (InvalidateGraphicsState) or new
		// VkCommandBuffer forces re-binding vkCmdBindDescriptorBuffersEXT + offsets.
		VkCommandBuffer                             db_bound_cmd          = VK_NULL_HANDLE;
		uint64_t                                    db_bound_generation   = 0;
		vk::DeviceAddress                           db_bound_bindless     = 0;
		VkPipelineLayout                            db_gfx_layout         = VK_NULL_HANDLE;
		uint32_t                                    db_gfx_set_count      = 0;
		std::array<uint32_t, 3>                     db_gfx_indices {};
		std::array<vk::DeviceSize, 3>               db_gfx_offsets {};
		VkPipelineLayout                            db_cmp_layout         = VK_NULL_HANDLE;
		uint32_t                                    db_cmp_set_count      = 0;
		std::array<uint32_t, 3>                     db_cmp_indices {};
		std::array<vk::DeviceSize, 3>               db_cmp_offsets {};
		uint64_t                                    db_engine_sets        = 0; // t_engine_sets when the offsets were sent.
	};
	[[nodiscard]] GraphicsState& GetGraphicsState() const noexcept { return m_graphics_state; }
	void InvalidateGraphicsState() const noexcept { m_graphics_state = {}; }

	[[nodiscard]] vk::CommandBuffer Handle() const;
	// KYTY_COMPUTE_CHAIN=1: a dispatch leaves the barrier that orders it before later work pending
	// instead of recording it, so consecutive dispatches the guest did not separate by a cache
	// flush, partial flush, wait or end-of-pipe write run without host barriers between them, as
	// on the PS5. Every other command (Handle) records the pending barrier first.
	[[nodiscard]] vk::CommandBuffer ChainHandle() const;
	[[nodiscard]] bool ComputeChainPending() const noexcept { return m_compute_access_pending; }
	void ContinueComputeChain() const noexcept { m_compute_access_pending = true; }
	// For a caller that records a full memory dependency at once, which covers the pending one.
	[[nodiscard]] vk::CommandBuffer HandleForFullBarrier() const;
	// KYTY_INDIRECT_IN_CHAIN: the last indirect-argument barrier still covers the arguments at
	// [address, address + size) of a chained dispatch: nothing was recorded through Handle() since
	// (any command but a chained dispatch may write memory) and no chained dispatch since wrote them
	// through a host-evaluated descriptor (see NoteChainWrites in renderCompute.cpp). Only chained
	// dispatches set the mark, so it implies a pending chain barrier: the game's next flush point
	// calls Handle(), which ends it.
	[[nodiscard]] bool IndirectArgsVisible(uint64_t address, uint64_t size) const noexcept {
		return m_indirect_visible &&
		       std::none_of(m_chain_writes.begin(), m_chain_writes.end(), [&](const auto& range) {
			       return range.first < address + size && address < range.second;
		       });
	}
	void SetIndirectArgsVisible() const noexcept {
		m_indirect_visible = true;
		m_chain_writes.clear();
	}
	void NoteChainWrite(uint64_t begin, uint64_t end) const {
		if (m_indirect_visible && begin < end) {
			m_chain_writes.emplace_back(begin, end);
		}
	}
	// KYTY_CHAIN_DEPS=1 (dependency-tracked compute barriers; KYTY_DEBUG_AB=chaindeps): a guest CS
	// partial flush inside a compute chain records nothing while every access of the chain is a
	// placed buffer range (DeferGuestFlush); the next chained dispatch then takes the pending
	// barrier (Handle) only if it touches what the dispatches before the flush wrote, or writes
	// what they read (ChainDepsConflict). Any other command still records the barrier first.
	struct ChainRange {
		uint64_t begin = 0;
		uint64_t end   = 0;
		bool     write = false;
	};
	[[nodiscard]] static bool ChainDepsEnabled() noexcept;
	[[nodiscard]] bool        DeferGuestFlush() const;
	[[nodiscard]] bool        ChainDeferred() const noexcept { return m_dep_deferred; }
	[[nodiscard]] bool        ChainDepsConflict(std::span<const ChainRange> next) const noexcept;
	void NoteChainAccesses(std::span<const ChainRange> next, bool unplaced) const;
	void MarkChainFenced() const noexcept { m_dep_fenced = true; }
	[[nodiscard]] bool ChainFenced() const noexcept { return m_dep_fenced; }
	// Handle() for a caller that records nothing itself: only what the chain left pending is recorded.
	void FlushChain() const;
	// KYTY_CHAIN_FLUSH_ORDER (chainOrder.h): what is recorded through Handle() (draws, copies) may read memory that
	// a later dispatch writes. The game asked for order between the two (NoteGameOrder: a flush, a wait, an
	// end-of-pipe event) and no barrier from everything before it to compute has been recorded since
	// (NoteEarlierWorkOrdered): the next writing dispatch owes it, also inside a chain.
	void NoteGameOrder() const noexcept { m_order_owed = m_order_owed || m_work_unordered; }
	void NoteEarlierWorkOrdered() const noexcept { m_work_unordered = m_order_owed = false; }
	[[nodiscard]] bool GameOrderOwed() const noexcept { return m_order_owed; }
	[[nodiscard]] GraphicContext&   GetGraphics() const noexcept { return m_graphics; }
	[[nodiscard]] RenderContext&    GetContext() const noexcept { return m_context; }
	[[nodiscard]] HW::Context&      GetRegisters() const noexcept { return *m_registers; }
	[[nodiscard]] HW::UserConfig&   GetUserConfig() const noexcept { return *m_user_config; }
	[[nodiscard]] HW::Shader&       GetShaders() const noexcept { return *m_shaders; }

private:
	explicit CommandBuffer(CommandScheduler& scheduler);
	void Bind(HW::Context& registers, HW::UserConfig& user_config, HW::Shader& shaders) noexcept {
		m_registers   = &registers;
		m_user_config = &user_config;
		m_shaders     = &shaders;
	}

	void Begin();
	void End() const;
	// The open buffer is an async one between two slices: graphics work needs its own first.
	void LeaveAsyncBundle() const;

	bool                m_async_held = false; // CommandScheduler::AsyncHeld.
	RenderContext&      m_context;
	GraphicContext&     m_graphics;
	vk::CommandBuffer   m_buffer          = nullptr;
	uint32_t            m_debug_op        = 0;
	uint64_t            m_debug_submit_id = 0;
	uint32_t            m_debug_arg0      = 0;
	uint32_t            m_debug_arg1      = 0;
	uint32_t            m_debug_arg2      = 0;
	uint32_t            m_debug_arg3      = 0;
	uint64_t            m_debug_arg4      = 0;
	mutable RenderState m_render_state;
	mutable bool        m_rendering   = false;
	mutable bool        m_compute_access_pending = false;
	mutable bool        m_indirect_visible       = false;
	mutable std::vector<std::pair<uint64_t, uint64_t>> m_chain_writes;
	void ResetChainDeps() const noexcept {
		m_dep_before.clear();
		m_dep_current.clear();
		m_dep_unplaced = false;
		m_dep_deferred = false;
		m_dep_fenced   = false;
	}
	mutable std::vector<ChainRange> m_dep_before;  // Accesses before the deferred guest flushes.
	mutable std::vector<ChainRange> m_dep_current; // Accesses since the last deferred flush.
	mutable bool m_dep_unplaced = false; // The chain accessed memory the host cannot place.
	mutable bool m_dep_deferred = false; // A guest flush is deferred into the pending barrier.
	mutable bool m_dep_fenced   = false; // The chain began with a write-hazard barrier.
	// Not part of the chain and not reset with it or with the command buffer: draws of an earlier buffer count too.
	mutable bool m_work_unordered = false; // Recorded through Handle() since the last barrier to compute.
	mutable bool m_order_owed     = false; // The game's order after such work has no barrier yet.
	mutable vk::PipelineStageFlags m_pending_shader_writes;
	mutable GraphicsState          m_graphics_state;
	HW::Context*        m_registers   = nullptr;
	HW::UserConfig*     m_user_config = nullptr;
	HW::Shader*         m_shaders     = nullptr;

	friend class CommandScheduler;
};

// KYTY_CMD_SPLIT: Thread_Render sets the draw's snapshotted HW::g_context_register_writes so
// DrawChain / DrawMemo / UpdateDrawPipeline do not race with Thread_Gpu's later PM4 writes.
inline thread_local bool     t_render_cx_writes_override_active = false;
inline thread_local uint64_t t_render_cx_writes_override        = 0;

class RenderExecutor {
public:
	explicit RenderExecutor(RenderContext& context);
	~RenderExecutor();
	KYTY_CLASS_NO_COPY(RenderExecutor);

	// With `may_defer`, a dispatch whose compute pipeline is still compiling records nothing and
	// returns false; the caller runs it again later (see CommandProcessor::DispatchDirect).
	// Otherwise it waits for the pipeline, and always returns true. With `may_defer_reads`
	// (KYTY_DEFER_DIRTY_READS), one whose program lookup would read GPU-written bytes not yet
	// published returns false too (BufferCache::DeferDirtyReads).
	bool DispatchDirect(uint64_t submit_id, CommandBuffer& buffer, uint32_t thread_group_x,
	                    uint32_t thread_group_y, uint32_t thread_group_z, uint32_t mode,
	                    bool may_defer = false, bool may_defer_reads = false);
	bool DispatchIndirect(uint64_t submit_id, CommandBuffer& buffer, uint64_t args_addr,
	                      uint32_t mode, bool may_defer = false, bool may_defer_reads = false);
	// PS5 Pro upscaling request (graphics/guest_gpu/pssr.h), recorded into `buffer`.
	void ProcessPssr(uint64_t submit_id, CommandBuffer& buffer, const Pssr::Request& request);

	void PrepareBindings(const ShaderStageRuntime& runtime, PreparedBindings& prepared);
	// Bindless heaps: register the draw's heaps, patch their regions, and once per frame resolve
	// the keys shaders flagged as pending.
	void PrepareBindlessHeaps(const ShaderStageRuntime& runtime, PreparedBindings& prepared);
	void ResolveBindlessRequests();
	bool ResolveBindlessKey(BindlessTable::Heap& heap, uint32_t key);
	// KYTY_BINDLESS_EAGER: resolves every image T# key of a heap nothing has resolved yet.
	void ResolveBindlessHeapEagerly(BindlessTable::Heap& heap, uint32_t entries, uint64_t shader_hash);
	void                           FindBuffers(PreparedBindings& bindings);
	void                           RebindBuffers(PreparedBindings& bindings);
	void                           RebindImages(PreparedBindings& bindings);
	void CommitBindings(CommandBuffer& buffer, vk::PipelineBindPoint pipeline_bind_point,
	                    const PipelineCache::Pipeline&     pipeline,
	                    std::span<PreparedBindings* const> bindings, bool compute_chain = false);

private:
	friend class CmdSplitWorker;
	friend class DrawForker;
	void DrawIndex(uint64_t submit_id, CommandBuffer& buffer, const DrawIndexArgs& args);
	// KYTY_FORK_DRAWS: the state that follows the command stream rather than this executor, taken
	// over when the stream's draws move to this executor from `other` (the pending shader writes).
	void TakeStreamState(const RenderExecutor& other) { m_pending_writes = other.m_pending_writes; }
	// KYTY_FORK_DRAWS: the read-only fork worker gave a draw up half-way (ForkBailSignal). Forgets
	// what the draw may have left half-updated in this executor.
	void AbortForkDraw();
	// The lane's worker starts a job, with templates that stand; its draws are dropped, and so is what it learned in them.
	void BeginForkTemplates() { m_draw_template_fork_slots.clear(); }
	void ForgetForkTemplates();
	// The target memos of the GPU thread's executor, for the fork lane's first draw (they carry
	// their own generations; the draw chain does not move: it counts on its lane's register clock).
	void SeedForkTargets(const RenderExecutor& other) {
		m_color_target_sources = other.m_color_target_sources;
		m_depth_target_source  = other.m_depth_target_source;
	}
	void DrawAuto(uint64_t submit_id, CommandBuffer& buffer, const DrawAutoArgs& args);

	struct GraphicsBindings {
		std::array<PreparedBindings, 3> vertex;
		std::optional<PreparedBindings> pixel;
		// KYTY_STAGE_RECORDS: per-(program, images) stage bindings (slot 0: VS, 1: PS, 2: CS).
		std::array<std::unordered_map<uint64_t, std::unique_ptr<PreparedBindings>>, 3> records;
	};
	// The bindings to prepare a stage in: with KYTY_STAGE_RECORDS, the record of the runtime's
	// program and image descriptors (`slot` 0: vertex, 1: pixel), else `fallback`.
	[[nodiscard]] PreparedBindings& StageRecord(uint32_t slot, const ShaderStageRuntime& runtime,
	                                            PreparedBindings& fallback);

	[[nodiscard]] TextureBinding ResolveTexture(const ShaderRecompiler::IR::ImageResource& resource,
	                                            const ShaderRecompiler::IR::DescriptorValue& value,
	                                            PreparedBindings::ImageSource* source = nullptr);
	// ResolveTexture into `out`, keeping its mip view storage: bindings resolve into the draw's own
	// slots without copying the image description around.
	void ResolveTextureInto(const ShaderRecompiler::IR::ImageResource&   resource,
	                        const ShaderRecompiler::IR::DescriptorValue& value,
	                        PreparedBindings::ImageSource* source, TextureBinding& out);
	void PrepareGraphicsBindings(std::span<PreparedBindings* const> stages,
	                             std::span<RenderColorInfo> colors);
	void ResolveRenderColorTarget(CommandBuffer& buffer, RenderColorInfo& target,
	                              uint32_t render_target_slice_offset, uint32_t render_target_slot,
	                              bool ignore_target_mask = false, bool exact_format = false);
	void ResolveRenderDepthTarget(CommandBuffer& buffer, RenderDepthInfo& target);
	[[nodiscard]] bool DepthStencilCopy(CommandBuffer& buffer);
	[[nodiscard]] bool CopyDepthToColor(CommandBuffer& buffer, const DrawCallInfo& draw,
	                                   const DrawEmitInfo& emit, DrawRenderState& state);
	[[nodiscard]] bool ConsumeMetadataColorOperation(CommandBuffer& buffer,
	                                                 uint32_t       render_target_slice_offset);
	[[nodiscard]] bool PrepareDrawRenderState(CommandBuffer& buffer,
	                                          const DrawCallInfo& draw,
	                                          uint32_t            render_target_slice_offset,
	                                          DrawRenderState& state,
	                                          vk::PrimitiveTopology topology = vk::PrimitiveTopology::ePointList,
	                                          bool primitive_restart = false);
	void ExecutePreparedDraw(uint64_t submit_id, CommandBuffer& buffer, const DrawCallInfo& draw,
	                         DrawRenderState& state, vk::PrimitiveTopology topology,
	                         const DrawEmitInfo& emit, const DrawIndexBufferSource& index_source,
	                         bool primitive_restart_enable);
	[[nodiscard]] RenderState AcquireRenderTargets(CommandBuffer& buffer, RenderColorInfo* colors,
	                                               uint32_t color_count, RenderDepthInfo& depth,
	                                               vk::ImageAspectFlags& feedback_aspects,
	                                               std::span<PreparedBindings* const> stages = {});
	[[nodiscard]] bool        ResolveColorTargets(CommandBuffer& buffer,
	                                              uint32_t render_target_slice_offset);
	void                      BindImage(ImageId id, bool storage);
	void                      BindRenderTarget(ImageId id);
	void                      ResetBindings();
	// Rebuilds the HTile of depth surfaces the dispatch's buffers read (TextureCache::SyncHtile).
	void                      SyncHtileReads(const ShaderComputeInputInfo& input);
	// Records an in-place HTile rewrite (read and write, no swizzle) as a clear.
	void                      RecordHtileRewriteClear(const ShaderComputeInputInfo& input);
	// The dispatch's groups and mode prove a uniform fill (ResolveComputeBufferFill), whose HTile word
	// decides whether the clear also covers the stencil.
	[[nodiscard]] bool        TryConsumeComputeMetaClear(const ShaderComputeInputInfo& input,
	                                                     const CommandBuffer& buffer, uint32_t group_x,
	                                                     uint32_t group_y, uint32_t group_z, uint32_t mode,
	                                                     bool consume = true);
	[[nodiscard]] bool TryConsumeComputeImageClear(const ShaderComputeInputInfo& input,
	                                              CommandBuffer& command, uint32_t group_x,
	                                              uint32_t group_y, uint32_t group_z, uint32_t mode);
	[[nodiscard]] bool TryConsumeComputeDccSingleClear(const ShaderComputeInputInfo& input,
	                                                  CommandBuffer& command, uint32_t group_x,
	                                                  uint32_t group_y, uint32_t group_z,
	                                                  uint32_t mode);
	[[nodiscard]] bool ReadsPendingWrites(std::span<PreparedBindings* const> stages,
	                                      const ShaderVertexInputInfo&       vertex_input,
	                                      const DrawIndexBufferSource&       index_source,
	                                      const DrawCallInfo&                draw) const;
	void RecordPendingWrites(std::span<PreparedBindings* const> stages);

	// Buffer ranges that draws wrote while their barrier is still pending (see
	// CommandBuffer::DeferShaderWriteBarrier), and whether only atomics wrote each one.
	struct PendingWrite {
		uint64_t begin       = 0;
		uint64_t end         = 0;
		bool     atomic_only = false;
	};

	// What ResolveRenderColorTarget resolved for each target slot, so that a draw with the same
	// target registers keeps it (see TextureCache::RefindImage).
	struct ColorTargetSource {
		HW::RenderTarget registers;
		uint32_t         mask                = 0;
		uint32_t         slice_offset        = 0;
		bool             ignore_target_mask  = false;
		bool             exact_format        = false;
		uint64_t         generation          = 0; // 0: not reusable.
		bool             overlap             = false; // See TextureCache::LastFindOverlap.
		uint32_t         metadata_base_layer = 0;
		RenderColorInfo  target;
		// The view FindRenderTarget last returned for this slot (see
		// TextureCache::IsRenderTargetCurrent); view_generation 0: none.
		vk::ImageView    view;
		ImageId          view_image;
		ImageViewInfo    view_info;
		uint64_t         view_generation = 0;
	};
	[[nodiscard]] static bool TargetReuseEnabled();
	// The same for the depth target: its description and image, keyed by its registers.
	struct DepthTargetSource {
		HW::DepthRenderTarget   registers;
		uint64_t                generation          = 0; // 0: not reusable.
		bool                    overlap             = false; // See TextureCache::LastFindOverlap.
		uint32_t                metadata_base_layer = 0;
		TextureCache::ImageDesc desc;
		ImageId                 image_id;
		// The view FindDepthTarget last returned (see TextureCache::IsDepthTargetCurrent);
		// view_generation 0: none.
		vk::ImageView           view;
		ImageId                 view_image;
		ImageViewInfo           view_info;
		uint64_t                view_generation      = 0;
		uint64_t                view_meta_generation = 0;
	};

	// KYTY_DRAW_CHAIN: the targets the last indexed draw resolved, with what they were resolved
	// under. A draw after it with no context register write between them, the same slot filter,
	// slice offset and pixel outputs, and an unchanged target state takes them (see
	// TakeDrawChain in renderDraw.cpp).
	struct DrawChain {
		bool                      valid        = false;
		uint64_t                  cx_writes    = 0;
		uint64_t                  cx_hash      = 0; // Context content hash (KYTY_CHAIN_CONTENT_HASH).
		uint32_t                  slice_offset = 0;
		uint32_t                  color_filter = ~0u;
		uint32_t                  mrt_mask     = 0;
		TextureCache::TargetState targets {};
		uint32_t                  color_count  = 0;
		std::array<RenderColorInfo, RENDER_COLOR_ATTACHMENTS_MAX> colors {};
		std::array<uint32_t, RENDER_COLOR_ATTACHMENTS_MAX>        color_base_layers {};
		RenderDepthInfo           depth {};
		uint32_t                  depth_base_layer = 0;
		// KYTY_RT_STATE_CHAIN (cloud-29b): AcquireRenderTargets' result for the chain's targets, and
		// the attachment states it left them in, taken again by the chain's next draws.
		bool                      render_state_valid      = false;
		uint64_t                  surface_meta_generation = 0;
		uint64_t                  meta_clear_generation   = 0;
		RenderState               render_state {};
		std::array<vk::ImageLayout, RENDER_COLOR_ATTACHMENTS_MAX> color_layouts {};
		vk::ImageLayout           depth_layout = vk::ImageLayout::eUndefined;
		vk::AccessFlags2          depth_access {};
	};
	// KYTY_RT_STATE_CHAIN: this draw took the chain's targets (it may reuse the chain's render state),
	// or recorded the chain (it may store its render state there). Reset by every draw.
	bool m_draw_chain_taken = false;
	bool m_draw_chain_own   = false;
	[[nodiscard]] bool TakeChainRenderState(DrawRenderState& state, RenderState& rendering);
	void RecordChainRenderState(const DrawRenderState& state, const RenderState& rendering,
	                            vk::ImageAspectFlags feedback_aspects);
	void CheckChainRenderState(CommandBuffer& buffer, const DrawRenderState& state,
	                           const RenderState& rendering, std::span<PreparedBindings* const> stages);
	[[nodiscard]] bool TakeDrawChain(uint32_t slice_offset, uint32_t mrt_mask, uint64_t cx_hash,
	                                 DrawRenderState& state);
	void               RecordDrawChain(uint32_t slice_offset, uint32_t mrt_mask, uint64_t cx_hash,
	                                   const DrawRenderState& state);

	// KYTY_PIPELINE_CHAIN: the pipeline the last draw looked up, with the inputs of the lookup that
	// do not come from context registers (programs, targets' formats, topology, vertex input; see
	// MakePipelineChainKey in renderDraw.cpp). A draw with no context register written since and
	// the same inputs takes it without building the pipeline key.
	struct PipelineChainKey {
		uint32_t                 size = 0;
		bool                     usable = true;
		std::array<uint64_t, 64> words; // The first `size` are set.
		void                     Push(uint64_t word) {
			if (size == words.size()) {
				usable = false;
				return;
			}
			words[size++] = word;
		}
		[[nodiscard]] bool operator==(const PipelineChainKey& other) const {
			return size == other.size && std::memcmp(words.data(), other.words.data(), size * sizeof(uint64_t)) == 0;
		}
	};
	struct PipelineChain {
		PipelineCache::Pipeline* pipeline  = nullptr;
		uint64_t                 cx_writes = 0;
		uint64_t                 cx_hash   = 0;
		PipelineChainKey         key;
	};

	// KYTY_DRAW_MEMO=1 (see renderDraw.cpp): what an indexed draw prepared (targets, stage
	// bindings, pipeline), kept across frames for the next draw with the same key: the context
	// register content hash, the stages' programs and resource snapshots, the slice offset and the
	// color slots. A taken entry is checked like the per-draw reuse paths check theirs (RefindImage,
	// image groups, KeepReadBinding, the pipeline chain key).
	struct DrawMemoStage {
		PreparedBindings bindings; // As the recorded draw left them; runtime is set per draw.
		// Per buffer binding: 0 obtained anew every draw (a stream copy when recorded, a texel
		// buffer an image starts on), 1 the cached buffer's range (kept while
		// BufferCache::KeepReadBinding holds), 2 a binding without a range (the null buffer), 3 a
		// texel buffer's cached range no image starts on (kept while KeepReadBinding holds and
		// the range's image generation is buffer_generations[i]).
		std::vector<uint8_t>                  buffer_kinds;
		std::vector<vk::DescriptorBufferInfo> buffers;     // As recorded; kinds 1 to 3 are reused.
		std::vector<uint32_t>                 shader_data; // As RebindBuffers left it.
		// The buffer descriptors the bindings were made for: the key leaves their base addresses
		// out (ring-buffered constants move every frame), so a moved one is obtained anew.
		std::vector<ShaderRecompiler::IR::DescriptorValue> buffer_values;
		std::vector<uint64_t>                              buffer_generations;
		// Memory::RangeMapGeneration when the buffer ranges were clamped (FindBuffers).
		uint64_t                                           map_generation = 0;
	};
	struct DrawMemoEntry {
		std::array<uint64_t, 2>      key {};
		uint64_t                     frame       = 0;
		uint32_t                     stage_count = 0;
		std::array<DrawMemoStage, 2> stages;
		std::vector<RenderColorInfo> colors;
		std::array<uint64_t, RENDER_COLOR_ATTACHMENTS_MAX> color_generations {};
		std::array<uint32_t, RENDER_COLOR_ATTACHMENTS_MAX> color_base_layers {};
		RenderDepthInfo          depth {};
		uint64_t                 depth_generation = 0;
		uint32_t                 depth_base_layer = 0;
		PipelineCache::Pipeline* pipeline         = nullptr;
		PipelineChainKey         chain_key;
	};
	// The draw being prepared: its key once computed, and the entry whose targets it took.
	struct DrawMemoDraw {
		bool                    keyed = false;
		std::array<uint64_t, 2> key {};
		DrawMemoEntry*          hit   = nullptr;
	};
	struct DrawMemoBufferCounts {
		uint32_t obtained = 0; // Bindings obtained anew (not kept).
		uint32_t texel    = 0; // ...of which texel buffers.
		uint32_t moved    = 0; // ...of which with another base address than recorded.
		uint32_t fresh    = 0; // ...kept anew every draw (kind 0).
		uint32_t images   = 0; // ...texel buffers whose range saw images come or go.
		uint32_t dirty    = 0; // ...KeepReadBinding refused (CPU-dirty slice, buffer gone).
	};
	// Keys the draw after RefreshShaders (PrepareDrawRenderState) and takes a matching entry's
	// targets when they still resolve to the same images.
	void DrawMemoLookup(CommandBuffer& buffer, const DrawCallInfo& draw, uint32_t slice_offset,
	                    uint32_t mrt_mask, DrawRenderState& state);
	// A keyed draw that resolved its targets: keeps them, as RecordDrawChain does, for
	// DrawMemoRecord when every target came from a lookup RefindImage can repeat.
	void DrawMemoNoteTargets(uint32_t slice_offset, const DrawRenderState& state);
	// Records the draw that ExecutePreparedDraw prepared the normal way under its key.
	void DrawMemoRecord(std::span<PreparedBindings* const> stages, PipelineCache::Pipeline* pipeline,
	                    const PipelineChainKey& chain_key);
	// descriptors.cpp: whether a stage's kept images still stand (ImageGroupStandsOrRevalidates),
	// then binding them, its buffers (kept or obtained anew) and the per-draw uploads.
	[[nodiscard]] bool   ReuseMemoImages(DrawMemoStage& stage, const ShaderStageRuntime& runtime);
	DrawMemoBufferCounts ApplyMemoStage(DrawMemoStage& stage, const ShaderStageRuntime& runtime);
	[[nodiscard]] bool   RecordMemoStage(DrawMemoStage& stage, const PreparedBindings& prepared);
	[[nodiscard]] uint8_t MemoBufferKind(const ShaderRecompiler::IR::BufferResource& resource,
	                                     const PreparedBindings::BufferSource&       source,
	                                     const vk::DescriptorBufferInfo& info, uint64_t& generation);
	std::unordered_map<uint64_t, std::unique_ptr<DrawMemoEntry>> m_draw_memo;
	DrawMemoDraw                                                  m_draw_memo_draw;
	// The keyed draw's targets (DrawMemoNoteTargets), filled in by DrawMemoRecord.
	std::unique_ptr<DrawMemoEntry>                                m_draw_memo_pending;
	bool                                                          m_draw_memo_pending_valid = false;

public: // the template types are used by file-local helpers in renderDraw.cpp
	// KYTY_DRAW_TEMPLATE=1 (cloud-31): flat, fixed-size draw template pool (zero per-entry heap
	// allocations). Stores everything prepared for an indexed graphics draw except moving ring-
	// allocated buffers, validated via existing TextureCache / BufferCache / PipelineCache epochs.
	// Requires KYTY_DESCRIPTOR_BUFFER=1; when DB is off, logs once and stays inactive.
	static constexpr size_t   DrawTemplatePoolSize       = 4096; // Power of 2, L2-resident tags.
	static constexpr uint32_t DrawTemplateProbeLen       = 4;
	static constexpr size_t   DrawTemplateSightingSize   = 8192; // Tag-only 2-frame gate.
	static constexpr uint32_t DrawTemplateKeyParts       = 6;
	static constexpr uint32_t DrawTemplateMaxStages      = 2;
	static constexpr uint32_t DrawTemplateMaxImages      = 16;
	static constexpr uint32_t DrawTemplateMaxBuffers     = 16;
	static constexpr uint32_t DrawTemplateMaxMipCounters = 16;
	static constexpr size_t   DrawTemplateMaxSetBytes    = 768;

	struct DrawTemplateTag {
		uint64_t key_lo            = 0;
		uint64_t key_hi            = 0;
		uint32_t last_frame        = 0;
		uint32_t last_record_frame = 0;
		uint8_t  valid             = 0;
		uint8_t  pad[7]            = {};
	};
	struct DrawTemplateSighting {
		uint64_t key_lo = 0;
		uint32_t frame  = 0;
		uint32_t pad    = 0;
	};
	struct DrawTemplateImage {
		ImageId               found_id {};
		ImageId               bound_id {};
		uint64_t              range_gen           = 0;
		uint64_t              view_gen            = 0;
		uint32_t              metadata_base_layer = 0;
		vk::ImageView         view                = nullptr;
		vk::ImageLayout       layout              = vk::ImageLayout::eUndefined;
		ImageSubresourceRange range {};
		uint16_t              db_offset           = 0;
		uint8_t               db_set              = 0;
		uint8_t               flags               = 0; // bit0=null, bit1=depth, bit2=color_meta, bit3=has_db
		vk::DescriptorType    db_type             = vk::DescriptorType::eSampledImage;
	};
	struct DrawTemplateBuffer {
		std::array<uint32_t, 4>  vsharp {};
		BufferId                 id {};
		uint64_t                 address        = 0;
		uint64_t                 clamped_size   = 0;
		uint64_t                 map_gen        = 0;
		uint64_t                 buffer_set     = 0;
		uint64_t                 image_set      = 0;
		uint64_t                 cpu_dirty_gen  = 0;
		uint64_t                 lru_gc_tick    = 0;
		vk::DescriptorBufferInfo info {};
		uint32_t                 buffer_offset  = 0;
		uint16_t                 db_offset      = 0;
		uint8_t                  db_set         = 0;
		uint8_t                  flags          = 0; // bit0=written, bit1=formatted, bit2=uniform, bit3=rebind_valid, bit4=has_db, bit5=has_extra_patches
		vk::DescriptorType       db_type        = vk::DescriptorType::eStorageBuffer;
	};
	struct DrawTemplateBufferPatch {
		uint8_t            resource   = 0;
		uint8_t            db_set     = 0;
		uint8_t            is_uniform = 0;
		uint16_t           db_offset  = 0;
		vk::DescriptorType db_type    = vk::DescriptorType::eStorageBuffer;
	};
	struct DrawTemplateStage {
		uint8_t                                         image_count       = 0;
		uint8_t                                         buffer_count      = 0;
		uint8_t                                         mip_counter_count = 0;
		uint8_t                                         has_flattened_srt = 0;
		uint8_t                                         has_shader_data   = 0;
		uint8_t                                         has_shared_memory = 0;
		uint8_t                                         extra_patch_count = 0;
		uint16_t                                        srt_db_offset     = 0;
		uint16_t                                        sdata_db_offset   = 0;
		uint8_t                                         db_set            = 0;
		std::array<DrawTemplateImage, DrawTemplateMaxImages>        images {};
		std::array<DrawTemplateBuffer, DrawTemplateMaxBuffers>      buffers {};
		std::array<DrawTemplateBufferPatch, DrawTemplateMaxBuffers> extra_patches {};
		std::array<uint16_t, DrawTemplateMaxMipCounters>            mip_counters {};
	};
	struct DrawTemplateColorTarget {
		ImageId               image_id {};
		uint64_t              range_gen           = 0;
		uint64_t              view_gen            = 0;
		uint32_t              target_slot         = 0;
		uint32_t              metadata_base_layer = 0;
		vk::ImageView         view                = nullptr;
		vk::ImageLayout       layout              = vk::ImageLayout::eUndefined;
		ImageSubresourceRange range {};
		TextureCache::ImageDesc desc {};
		vk::Extent2D          extent {};
		vk::Format            format              = vk::Format::eUndefined;
		uint8_t               samples             = 1;
		uint8_t               has_color_meta      = 0;
	};
	struct DrawTemplateDynamicState {
		bool                                              valid              = false;
		bool                                              indexed_viewports  = false;
		vk::Viewport                                      viewport {};
		vk::Rect2D                                        scissor {};
		float                                             line_width         = 1.0f;
		std::array<float, 4>                              blend_constants {};
		vk::Bool32                                        depth_test         = VK_FALSE;
		vk::Bool32                                        depth_write        = VK_FALSE;
		vk::CompareOp                                     depth_compare      = vk::CompareOp::eAlways;
		vk::Bool32                                        depth_bias         = VK_FALSE;
		std::array<float, 3>                              bias {};
		vk::Bool32                                        stencil_test       = VK_FALSE;
		std::array<vk::StencilOpState, 2>                 stencil {};
		uint32_t                                          color_write_count  = 0;
		std::array<vk::Bool32, RENDER_COLOR_ATTACHMENTS_MAX> color_write {};
	};
	struct DrawTemplatePayload {
		uint8_t                   stage_count      = 0;
		uint8_t                   ps_active        = 0;
		uint8_t                   color_count      = 0;
		uint8_t                   has_depth        = 0;
		uint8_t                   clear_free       = 0;
		uint8_t                   has_shader_write = 0;
		uint32_t                  slice_offset     = 0;
		uint32_t                  mrt_mask         = 0;
		uint64_t                  cx_hash          = 0;
		uint64_t                  depth_range_gen          = 0;
		uint64_t                  depth_view_gen           = 0;
		uint32_t                  depth_htile_download_gen = 0;
		TextureCache::TargetState target_state {};
		PipelineCache::Pipeline*  pipeline         = nullptr;
		vk::Pipeline              pipeline_handle  = nullptr;
		vk::PipelineStageFlags    write_stages {};
		vk::ImageLayout           depth_layout     = vk::ImageLayout::eUndefined;
		vk::AccessFlags2          depth_access {};
		RenderState               render_state {};
		RenderDepthInfo           depth_info {};
		std::array<DrawTemplateColorTarget, RENDER_COLOR_ATTACHMENTS_MAX> colors {};
		std::array<DrawTemplateStage, DrawTemplateMaxStages>              stages {};
		DrawTemplateDynamicState                                          dynamic_state {};
		uint16_t                                          set0_size    = 0;
		uint16_t                                          set1_size    = 0;
		uint16_t                                          set0_aligned = 0;
		uint16_t                                          set1_aligned = 0;
		std::pair<uint64_t, uint64_t>                     set0_hash {};
		std::pair<uint64_t, uint64_t>                     set1_hash {};
		std::array<uint8_t, DrawTemplateMaxSetBytes>      set0_bytes {};
		std::array<uint8_t, DrawTemplateMaxSetBytes>      set1_bytes {};
	};
	struct DrawTemplateActive {
		bool                 keyed         = false;
		bool                 hit           = false;
		bool                 eligible      = false;
		bool                 should_record = false;
		bool                 undrawn       = false; // A hit that is not drawn yet, nor given up.
		uint32_t             slot          = 0;
		std::array<uint64_t, 2> key {};
		uint64_t             start_tsc     = 0;
		uint32_t             slice_offset  = 0;
		uint32_t             mrt_mask      = 0;
		vk::PrimitiveTopology topology     = vk::PrimitiveTopology::ePointList;
		bool                 prim_restart  = false;
	};
	struct DrawTemplateBufStats {
		enum ResolveReason : uint32_t {
			Vsharp = 0,
			Written,
			Formatted,
			NoRebind,
			MapGen,
			BufAlive,
			CpuDirty,
			Clamped0,
			Count
		};
		// (Their names in the log: DrawTemplateCounts::BufReasonNames.)
		uint32_t                    patched_buffers = 0;
		uint32_t                    patched_images  = 0;
		uint32_t                    kept_clean      = 0;
		uint32_t                    same_buf_fast   = 0;
		uint32_t                    full_resolve    = 0;
		std::array<uint32_t, Count> resolve_reasons {};
	};
	struct DrawTemplateVerifyBuf {
		uint64_t address       = 0;
		uint64_t clamped_size  = 0;
		uint64_t info_range    = 0;
		uint32_t buffer_offset = 0;
		uint8_t  path          = 0; // 1=clamped0, 2=gen-eq, 3=KeepRead, 4=full-resolve, 5=same-buf-fast
		uint8_t  flags         = 0;
		uint8_t  db_set        = 0;
		uint16_t db_offset     = 0;
	};
	struct DrawTemplateCommitResult {
		uint16_t                                     set0_size = 0;
		uint16_t                                     set1_size = 0;
		std::array<uint8_t, DrawTemplateMaxSetBytes> set0_bytes {};
		std::array<uint8_t, DrawTemplateMaxSetBytes> set1_bytes {};
		std::array<std::array<vk::ImageLayout, DrawTemplateMaxImages>, DrawTemplateMaxStages>
		         image_layouts {};
		uint32_t patched_buffers     = 0;
		uint32_t patched_images      = 0;
		bool     upload_content_diff = false;
		uint64_t upload_diff_tmpl    = 0;
		uint64_t upload_diff_full    = 0;
		// Verify-only debug: per buffer, path<<28 | flags<<20 | db_set<<16 | db_offset
		// (path 1 = kept clamped0, 2 = kept gen-equal, 3 = kept KeepReadBinding, 4 = resolved, 5 = same-buf-fast).
		std::array<std::array<uint32_t, DrawTemplateMaxBuffers>, DrawTemplateMaxStages>              dbg_buf {};
		std::array<std::array<DrawTemplateVerifyBuf, DrawTemplateMaxBuffers>, DrawTemplateMaxStages> verify_buf {};
		// What a hit would ask Image::Transit for (no range: the whole image), and what it would push.
		std::array<std::array<vk::ImageLayout, DrawTemplateMaxImages>, DrawTemplateMaxStages> image_asked {};
		std::array<std::array<std::optional<ImageSubresourceRange>, DrawTemplateMaxImages>, DrawTemplateMaxStages>
		                               image_ranges {};
		ShaderRecompiler::IR::PushData push_data {};

		// One bit for each buffer that a hit would have looked up anew when the normal way began (VerifyTemplateBuffersPreSync).
		std::array<uint16_t, DrawTemplateMaxStages> looked_up {};

		// Whether a hit looks this buffer up anew. The normal way may have bound a copy of the same bytes, elsewhere and with
		// an offset of its own: FinishDrawTemplate compares what the shader reaches ("resolved-buf-range"), not where it is.
		[[nodiscard]] bool LookedUp(size_t stage, size_t resource) const noexcept {
			return verify_buf[stage][resource].path == 4u || ((looked_up[stage] >> resource) & 1u) != 0;
		}
		// The bits of a stage's shader data that are the offset of such a buffer.
		[[nodiscard]] uint32_t ResolvedOffsetBits(size_t stage, uint32_t memory_offset_dword, size_t dword) const noexcept {
			uint32_t bits = 0;
			for (uint32_t i = 0; dword >= memory_offset_dword && i < 4u; i++) {
				const size_t resource = (dword - memory_offset_dword) * 4u + i;
				if (resource < DrawTemplateMaxBuffers && LookedUp(stage, resource)) {
					bits |= 0xffu << (i * 8u);
				}
			}
			return bits;
		}
	};

private:
	[[nodiscard]] bool DrawTemplateLookup(CommandBuffer& buffer, const DrawCallInfo& draw,
	                                      uint32_t slice_offset, uint32_t mrt_mask,
	                                      vk::PrimitiveTopology topology, bool primitive_restart,
	                                      DrawRenderState& state);
	void               DrawTemplateRecord(CommandBuffer& buffer, const DrawRenderState& state,
	                                      const RenderState& rendering,
	                                      vk::ImageAspectFlags feedback_aspects,
	                                      std::span<PreparedBindings* const> stages,
	                                      PipelineCache::Pipeline* pipeline,
	                                      const DrawTemplateDynamicState& dyn_state);
	[[nodiscard]] bool BuildTemplateDescriptorBlocks(const PipelineCache::Pipeline&     pipeline,
	                                                 std::span<PreparedBindings* const> stages,
	                                                 DrawTemplatePayload&               payload);
	void               VerifyTemplateBuffersPreSync(const DrawRenderState& state);
	// A hit's targets in the layouts it draws with, and earlier shader writes made visible.
	void               PrepareTemplateTargets(CommandBuffer& buffer, const DrawTemplatePayload& payload);
	// KYTY_VERIFY_DESCRIPTOR_BUFFER=1: see descriptors.cpp.
	void               VerifyDescriptorBufferSets(const PipelineCache::Pipeline& pipeline, vk::PipelineBindPoint point,
	                                              size_t pixel_write_start, const std::array<vk::DeviceSize, 3>& offsets,
	                                              bool sent, vk::CommandBuffer command);
	void               CommitTemplateDescriptorBuffer(CommandBuffer&                         buffer,
	                                                  const PipelineCache::Pipeline&         pipeline,
	                                                  DrawTemplatePayload&                   payload,
	                                                  std::span<const ShaderStageRuntime* const> runtimes,
	                                                  bool                                   emit_vulkan,
	                                                  DrawTemplateCommitResult*              out_result,
	                                                  DrawTemplateBufStats*                  out_stats          = nullptr,
	                                                  std::span<PreparedBindings* const>     verify_full_stages = {});

	std::vector<DrawTemplateTag>      m_draw_template_tags;
	std::vector<DrawTemplatePayload>  m_draw_template_payloads;
	std::vector<DrawTemplateSighting> m_draw_template_sightings;
	DrawTemplateActive                m_draw_template_active;
	std::array<uint16_t, DrawTemplateMaxStages> m_draw_template_looked_up {}; // Check mode: see DrawTemplateCommitResult.
	std::unique_ptr<CommandBuffer::GraphicsState> m_draw_template_marks; // Check mode: the command buffer's at the look-up.
	// The counts of this table: made with it, owned by DrawTemplateCounts::TheBook().
	struct DrawTemplateCountsCloser {
		void operator()(DrawTemplateCounts::Thread* counts) const noexcept;
	};
	std::unique_ptr<DrawTemplateCounts::Thread, DrawTemplateCountsCloser> m_draw_template_counts;
	// A fork worker can give a draw up at any guard or lock (ForkBailSignal), and Thread_Gpu can drop all that a worker did.
	// So the entry that is being written is marked until its bytes, their hash and all the rest belong together again
	// (AbortForkDraw), and the ones a worker wrote since its job began are kept in mind (ForgetForkTemplates).
	bool                  m_draw_template_changing = false;
	std::vector<uint32_t> m_draw_template_fork_slots;
	void                  NoteDrawTemplateChange();
	// The hit of this draw is over: its command is recorded, or it is given up on purpose. Nothing else may end one.
	void                  EndTemplateHit(bool drawn) noexcept;
	void                  DropDrawTemplate(uint32_t slot);

	RenderContext&                        m_context;
	DrawChain                             m_draw_chain;
	PipelineChain                         m_pipeline_chain;
	static constexpr size_t               PipelineTableSize = 256; // KYTY_DRAW_LEAN=2.
	std::vector<PipelineChain>            m_pipeline_table;
	std::array<ColorTargetSource, RENDER_COLOR_ATTACHMENTS_MAX> m_color_target_sources;
	// Colour slots PrepareDrawRenderState may bind: all but one pass of a draw that binds one
	// surface to several slots (see AliasedColorSlots in renderDraw.cpp).
	uint32_t                              m_color_slot_filter = ~0u;
	DepthTargetSource                     m_depth_target_source;
	std::vector<PendingWrite>             m_pending_writes;
	GraphicsBindings                     m_graphics_bindings;
	// KYTY_STAGE_RECORD_FAST: 1-entry MRU cache per stage slot (VS=0, PS=1) to skip XXH3 + map lookup.
	struct LastStageRecord {
		const void*                                        program = nullptr;
		std::vector<ShaderRecompiler::IR::DescriptorValue> images;
		uint64_t                                           plan_key = 0; // See ImageGroup::plan_key.
		PreparedBindings*                                  record   = nullptr;
	};
	std::array<LastStageRecord, 3>        m_last_stage_record;
	PreparedBindings                     m_compute_bindings;
	std::vector<ImageId>                  m_bound_images;

	void PrepareBindlessSamplers(const ShaderStageRuntime& runtime, PreparedBindings& prepared);
	uint64_t                              m_bindless_frame = UINT64_MAX;
	std::vector<uint32_t>                 m_bindless_requests;
	std::vector<uint32_t>                 m_bindless_srt;
	// KYTY_TABLE_MODE: the block of the stage being rebound (RebindBuffers).
	std::vector<uint32_t>                 m_table_block;
	// KYTY_GPU_DIRTY_TRACK: the track entries of the dispatch RebindBuffers prepares.
	std::vector<uint32_t>                 m_track_entries;
	std::vector<vk::DescriptorBufferInfo> m_descriptor_buffers;
	std::vector<vk::DescriptorImageInfo>  m_descriptor_images;
	std::vector<vk::WriteDescriptorSet>   m_descriptor_writes;
	std::vector<uint32_t>                 m_image_occurrences;
	// KYTY_VB_IB_CACHE / KYTY_VB_IB_CACHE_V2: direct-mapped read-only VB/IB host-buffer cache.
	struct BufferRangeCacheEntry {
		uint64_t   address        = 0;
		uint64_t   requested_size = 0;
		uint64_t   clamped_size   = 0;
		BufferId   id;
		vk::Buffer handle         = nullptr;
		uint64_t   offset         = 0;
		uint64_t   map_generation = 0;
		uint64_t   buffer_set     = 0;
		uint64_t   cpu_dirty_gen  = 0;
		uint64_t   lru_gc_tick    = 0;
	};
	std::array<BufferRangeCacheEntry, 64> m_vb_ib_cache;
	std::vector<BufferRangeCacheEntry>    m_vb_ib_cache_v2;
	// KYTY_CROSS_BUFFER_CACHE / V2: cross-stage read-only buffer cache (FindBuffers/RebindBuffers).
	struct CrossBufferCacheEntry {
		uint64_t                 address        = 0;
		uint64_t                 requested_size = 0;
		uint64_t                 clamped_size   = 0;
		BufferId                 id;
		uint64_t                 map_generation = 0;
		uint64_t                 buffer_set     = 0;
		uint64_t                 image_set      = 0;
		uint64_t                 cpu_dirty_gen  = 0;
		uint64_t                 lru_gc_tick    = 0;
		bool                     rebind_valid   = false;
		bool                     formatted_ok   = false;
		vk::DescriptorBufferInfo info {};
		uint32_t                 buffer_offset  = 0;
		vk::DeviceAddress        device_address = 0;
	};
	static constexpr size_t CrossBufferCacheSize = 1024;
	std::array<CrossBufferCacheEntry, CrossBufferCacheSize> m_cross_buffer_cache;
	static constexpr size_t CrossBufferCacheV2Sets = 8192;
	std::vector<CrossBufferCacheEntry>                      m_cross_buffer_cache_v2;
	std::vector<uint8_t>                                    m_cross_v2_lru;
	std::unique_ptr<MeshIndirectArgs>     m_mesh_indirect; // Created on first GPU-args draw.
	// Created on the first indirect dispatch in thread dimensions.
	std::unique_ptr<DispatchThreadGroups> m_dispatch_groups;

	friend class CommandProcessor;
	friend struct RenderExecutorTestAccess;
	friend struct DrawTemplateTestAccess;
};

[[nodiscard]] bool ResolveComputeBufferFill(const ShaderComputeInputInfo& input, uint32_t group_x,
                                            uint32_t group_y, uint32_t group_z, uint32_t mode,
                                            ShaderBufferResource& descriptor,
                                            uint32_t& packed_clear, uint64_t& size);

} // namespace Libs::Graphics

#endif /* EMULATOR_INCLUDE_EMULATOR_GRAPHICS_GRAPHICSRENDER_H_ */
