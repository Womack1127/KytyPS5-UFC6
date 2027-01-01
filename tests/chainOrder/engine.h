// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The engine's own code for barriers around compute dispatches (cut.cmake takes it out of the engine's files) with stubs
// for what stands around it. `Engine` plays packets of the game through it into a real vk::CommandBuffer; what is drawn
// and dispatched comes from a Host. Used by ChainOrderTests.cpp (which only notes the Vulkan calls) and by
// ChainOrderVulkan.cpp (which records them on a graphics card).
#ifndef TESTS_CHAINORDER_ENGINE_H_
#define TESTS_CHAINORDER_ENGINE_H_

#define VK_NO_PROTOTYPES
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#define VULKAN_HPP_NO_CONSTRUCTORS
#define VULKAN_HPP_NO_EXCEPTIONS
#include <vulkan/vulkan.hpp>

#include "common/switches.h"
#include "common/uniqueFunction.h"
// Absent in an engine from before KYTY_CHAIN_FLUSH_ORDER: the test then shows what that one records.
#if __has_include("graphics/host_gpu/renderer/chainOrder.h")
#include "graphics/host_gpu/renderer/chainOrder.h"
#include "graphics/host_gpu/renderer/frameCensus.h" // (The dispatch code asks whether a frame is being taken apart: never, here.)
#include "graphics/host_gpu/renderer/gtWhere.h" // (Its marks are off here.)
#define CHAIN_ORDER_KNOWN 1
#else
#define CHAIN_ORDER_KNOWN 0
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fmt/format.h>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <utility>
#include <vector>

// What the launcher sets for a player with an NVIDIA card (ufc6/launcher/launch.c, "ON"). A variable of the environment
// goes first, so that other settings can be tried.
inline const char* ChainOrderSwitch(const char* name) {
	if (const char* text = std::getenv(name); text != nullptr) {
		return text[0] != '\0' ? text : nullptr;
	}
	for (const char* on: {"KYTY_GLOBAL_BARRIER_LITE", "KYTY_COMPUTE_CHAIN", "KYTY_CHAIN_IMAGE_SKIP", "KYTY_INDIRECT_IN_CHAIN",
	                      "KYTY_LATER_ACCESS", "KYTY_THREADCOUNT_MERGE", "KYTY_SHADER_BARRIER_NARROW",
	                      "KYTY_THREADCOUNT_BATCH", "KYTY_THREADCOUNT_BATCH_TRUST_CHAIN"}) {
		if (std::strcmp(on, name) == 0) {
			return "1";
		}
	}
	return nullptr;
}
#undef KYTY_GETENV
#define KYTY_GETENV(name) ChainOrderSwitch(name)

// The two switches of chainOrder.h, changed by a test while it runs.
inline bool g_flush_order = true;
inline bool g_tc_fence    = false;
#define ChainFlushOrderOn()  g_flush_order
#define ThreadCountFenceOn() g_tc_fence

#define EXIT_IF(x)                                                                                                     \
	do {                                                                                                               \
		if (x) {                                                                                                       \
			std::fprintf(stderr, "chain order: EXIT_IF(%s) at %s:%d\n", #x, __FILE__, __LINE__);                       \
			std::abort();                                                                                              \
		}                                                                                                              \
	} while (0)
#define EXIT_NOT_IMPLEMENTED(x)     EXIT_IF(x)
#define KYTY_PROFILER_BLOCK(...)    ((void)0)
#define KYTY_PROFILER_FUNCTION(...) ((void)0)

namespace std {
inline int ChainOrderQuiet(const char*, ...) { // The statistics lines of the cut code.
	return 0;
}
} // namespace std

namespace Common {
struct LockGuard {
	explicit LockGuard(int&) {}
	~LockGuard() {}
};
namespace DebugCounters {
enum class Counter { Dispatches };
inline void Add(Counter) {}
} // namespace DebugCounters
} // namespace Common

namespace Libs::Graphics {

struct CommandBuffer;
struct CommandScheduler;
struct RenderContext;

// ---- What the packets need from the program around: the draw, the dispatch and its descriptors.
struct Host {
	virtual ~Host()                                               = default;
	virtual vk::CommandBuffer NewCommandBuffer()                  = 0;
	virtual void              Submit(vk::CommandBuffer)           = 0;
	virtual void              BeginPass(vk::CommandBuffer)        = 0;
	virtual void              Draw(vk::CommandBuffer, uint32_t)   = 0; // Its packet.
	virtual void              Bind(vk::CommandBuffer, uint32_t)   = 0; // The descriptors of a packet's dispatch.
	virtual void              Convert(vk::CommandBuffer, uint32_t) = 0; // The thread-count pass of a packet.
	virtual void              Barrier(const char*) {}                  // Named just before it is recorded.
	virtual vk::Buffer        Records()                           = 0; // Holds the group counts the passes write.
	virtual vk::Buffer        Arguments()                         = 0; // Holds the group counts of the game.
	virtual vk::Buffer        GlobalDataShare()                   = 0;
	virtual vk::Pipeline      Pipeline(uint32_t)                  = 0;
};
inline Host* g_host = nullptr;

// ---- Stubs
namespace Portability {
enum class Switch { ComputeChain, ChainDeps, ChainImageSkip, IndirectInChain, ThreadCountMerge, LaterAccess, GlobalBarrierLite, ShaderBarrierNarrow };
inline bool Allow(Switch) { // An NVIDIA card.
	return true;
}
} // namespace Portability
inline bool AbSelected(const char*) { return false; }
inline bool AbFeatureOff() { return false; }
struct FileSwitch {
	FileSwitch(const char*, const char*) {}
	bool Exists() { return false; }
};
inline struct { // debug.h: the marks of KYTY_GT_WHERE around a compute step's work. (Off here, as gtWhere.h's.)
	void BeginStep() {}
	void EndStep() {}
} g_draw_phases;
inline bool ComputeChainEnabled() { // debug.cpp; KYTY_COMPUTE_CHAIN=0 as on an AMD card.
	static const bool on = [] {
		const char* text = KYTY_GETENV("KYTY_COMPUTE_CHAIN");
		return text != nullptr && text[0] != '0';
	}();
	return on;
}
inline void NoteComputeChain(bool) {}
inline bool DebugFullBarriers() { return false; }
inline void RecordFullBarrier(vk::CommandBuffer) {}
inline bool ForkReadOnly() { return false; }
inline bool ForkBail(const char*) { return false; }
inline void ForkNote(const char*) {}
namespace PassCensus {
enum class EndReason { Other, UploadOrBarrier };
inline void NoteEnd(EndReason, std::source_location = {}) {}
} // namespace PassCensus
namespace DrainStats {
enum class Zone { GameDispatch, GameDispatchAsync, MeshArgs };
inline thread_local bool t_async_compute = false;
template <class... Stages>
inline void NoteBarrier(const char* source, Stages...) {
	g_host->Barrier(source);
}
template <class Dependency>
inline void NoteBarrier2(const char* source, const Dependency&) {
	g_host->Barrier(source);
}
} // namespace DrainStats
namespace GpuZones {
inline void Mark(vk::CommandBuffer, DrainStats::Zone, uint64_t) {}
} // namespace GpuZones
struct {
	std::atomic<bool>     counting {false};
	std::atomic<bool>     log_barriers {false};
	std::atomic<uint64_t> image_barriers {0}, render_ends {0};
} inline g_render_debug_counters;
inline std::atomic<uint64_t> g_debug_submission_seq {0};
inline thread_local bool     t_transit_in_chain = false;

namespace ShaderRecompiler::IR {
enum class ImageResourceClass { Sampled, Storage };
struct BufferResource {
	static constexpr uint32_t NoIndirectBuffer = UINT32_MAX;
	bool                      read             = false;
	bool                      written          = false;
	uint32_t                  indirect_root    = NoIndirectBuffer;
};
struct ImageResource {
	bool               written        = false;
	ImageResourceClass resource_class = ImageResourceClass::Storage;
};
struct PushData {
	static constexpr uint32_t NoStart = UINT32_MAX;
};
struct CompiledShaderInfo {
	uint64_t shader_hash        = 1;
	uint32_t wave_size          = 64;
	bool     has_address_writes = false;
	struct {
		std::vector<BufferResource> buffers;
		std::vector<ImageResource>  images;
		bool                        uses_dma = false;
	} info;
	struct {
		uint32_t           dispatch_thread_dword = PushData::NoStart;
		[[nodiscard]] bool UsesPushData() const { return false; }
	} bindings;
};
struct DescriptorValue {
	std::array<uint32_t, 8> dwords {};
	uint32_t                dword_count = 4;
};
struct ResourceSnapshot {
	std::vector<DescriptorValue>                buffers;
	std::vector<std::pair<uint64_t, uint64_t>> specialization_reads;
};
} // namespace ShaderRecompiler::IR
struct ShaderStageRuntime {
	const ShaderRecompiler::IR::CompiledShaderInfo* program   = nullptr;
	const ShaderRecompiler::IR::ResourceSnapshot*   resources = nullptr;
	explicit operator bool() const { return program != nullptr && resources != nullptr; }
};
struct ShaderBufferResource { // A guest address and a size.
	uint32_t               fields[4] = {0};
	[[nodiscard]] uint64_t Base48() const { return fields[0]; }
	[[nodiscard]] uint32_t NumRecords() const { return fields[2]; }
	[[nodiscard]] uint64_t GetSize() const { return fields[2]; }
	[[nodiscard]] bool     SwizzleEnabled() const { return false; }
};
template <class Resource>
inline Resource DecodeNativeDescriptor(const ShaderRecompiler::IR::DescriptorValue& value) {
	Resource result;
	std::memcpy(result.fields, value.dwords.data(), sizeof(result.fields));
	return result;
}
using ImageId = uint32_t;
struct CachedImage {
	struct {
		struct {
			uint64_t address = 0, size = 0;
		} data;
	} info;
};
struct PreparedBindings {
	struct BufferSource {
		uint32_t id = 0;
		uint64_t address = 0, size = 0;
	};
	struct ImageSource {
		bool    null_image = false;
		ImageId found      = 0;
	};
	struct ImageBinding {
		ImageId image_id = 0;
	};
	const ShaderStageRuntime*             runtime = nullptr;
	std::vector<vk::DescriptorBufferInfo> buffers;
	std::vector<BufferSource>             buffer_sources;
	std::vector<ImageBinding>             images;
	std::vector<ImageSource>              image_sources;
	std::vector<ImageId>                  bindless_images;
	vk::DescriptorBufferInfo              gds, shared_memory, shader_data_buffer;
	uint32_t                              packet = 0; // Only here: which packet of the test it is.
};
struct ShaderComputeInputInfo {
	ShaderStageRuntime stage;
};
struct GraphicContext {};
struct Buffer {
	vk::Buffer               handle;
	[[nodiscard]] vk::Buffer Handle() const { return handle; }
	[[nodiscard]] bool       IsDeviceLocal() const { return true; }
};
struct BufferCache {
	Buffer        buffer;
	void          NoteAddressWrites(uint64_t) {}
	bool          IsBufferHandle(uint32_t, vk::Buffer) { return false; }
	const Buffer& GetBuffer(uint32_t) { return buffer; }
	void          OnCommandRecorded() {}
};
struct TextureCache {
	std::map<ImageId, CachedImage> images;
	const CachedImage*             PeekImage(ImageId id) {
		const auto found = images.find(id);
		return found != images.end() ? &found->second : nullptr;
	}
};
struct CommandScheduler {
	RenderContext*     context = nullptr;
	CommandBuffer*     command = nullptr;
	void               CloseAsyncBundle() {}
	void               CloseAsyncBundle() const {}
	void               EndRendering();
	[[nodiscard]] bool RecordingAsync() const { return false; }
	[[nodiscard]] bool Active() const { return true; }
	CommandBuffer&     Current() { return *command; }
	uint64_t           CurrentTick() { return 1; }
};
struct RenderContext {
	int               mutex = 0;
	CommandScheduler  scheduler;
	BufferCache       buffers;
	TextureCache      textures;
	CommandScheduler& GetCommandScheduler() { return scheduler; }
	BufferCache&      GetBufferCache() { return buffers; }
	TextureCache&     GetTextureCache() { return textures; }
	int&              GetMutex() { return mutex; }
};

#define printf ChainOrderQuiet

#include "later_access.inc"
#include "later_access_functions.inc"

bool                   GlobalBarrierLiteEnabled() noexcept;
uint32_t               GlobalBarrierLiteLevel() noexcept;
#include "barriers.inc"

// ---- render.h, context.cpp: the command buffer
void FlushDeferredThreadCountDispatches(const CommandBuffer& buffer);
static void NoteChainBreaker() {}
struct RenderState {};

struct CommandBuffer {
	struct GraphicsState {
		VkCommandBuffer db_bound_cmd = VK_NULL_HANDLE;
	};
	CommandBuffer(RenderContext& context, GraphicContext& graphics): m_context(context), m_graphics(graphics) {}
	void InvalidateGraphicsState() const noexcept { m_graphics_state = {}; }
#include "command_methods.inc"
	[[nodiscard]] RenderContext& GetContext() const noexcept { return m_context; }
	[[nodiscard]] bool           IsInvalid() const;
	void                         LeaveAsyncBundle() const;
	void                         Begin();
	void                         End() const;
	void                         EndRendering(std::source_location from = std::source_location::current()) const;

	bool                m_async_held = false;
	RenderContext&      m_context;
	GraphicContext&     m_graphics;
	vk::CommandBuffer   m_buffer = nullptr;
	mutable RenderState m_render_state;
	mutable bool        m_rendering = false;
#include "command_members.inc"
	mutable vk::PipelineStageFlags m_pending_shader_writes;
	mutable GraphicsState          m_graphics_state;
};
inline void CommandScheduler::EndRendering() {
	command->EndRendering();
}
#include "command_functions.inc"
#include "command_end_rendering.inc"

// ---- graphicsRun.cpp: flushes and waits
#include "guest_flush.inc"
#include "guest_wait.inc"

// ---- dispatchThreadGroups.cpp
static bool TcInChainOn() noexcept;
static bool TcBarrierNarrowOn() noexcept;
static void NoteTcBeforeNarrow(bool) {}
struct DispatchThreadGroups {
	void Record(vk::CommandBuffer command, const Buffer&, uint64_t arguments_offset, const Buffer&, uint64_t,
	            const std::array<uint32_t, 3>&, const vk::DescriptorBufferInfo& extent, uint32_t, uint32_t, uint64_t,
	            bool merge_barriers, bool emit_before, bool emit_after) {
#include "thread_count_before.inc"
		g_host->Convert(command, static_cast<uint32_t>(arguments_offset)); // (The offset carries the packet.)
		if (emit_after) {
			RecordPostBarrier(command, merge_barriers, extent.buffer != nullptr);
		}
	}
	static void RecordPostBarrier(vk::CommandBuffer command, bool merge_barriers, bool with_extent);
};
#include "thread_count_after.inc"

// ---- image.cpp: a storage image keeps its layout (GENERAL, KYTY_SAMPLE_GENERAL)
struct ImageStub {
	struct {
		vk::Extent3D       extent;
		[[nodiscard]] bool IsDepth() const { return false; }
	} info;
	struct {
		vk::Format format = vk::Format::eUndefined;
	} backing;
	CommandScheduler& m_scheduler;
	void Transit(const std::vector<vk::ImageMemoryBarrier2>& barriers, vk::CommandBuffer command_buffer) {
		const struct {
			vk::ImageLayout  layout = vk::ImageLayout::eGeneral;
			vk::AccessFlags2 access_mask;
		} old_state;
		const auto destination_layout = vk::ImageLayout::eGeneral;
		const auto destination_access = vk::AccessFlagBits2::eShaderWrite;
#include "image_transit.inc"
};

// ---- renderCompute.cpp
struct AsyncSlice {
	struct Arguments {
		vk::Buffer buffer;
		uint64_t   offset = 0, size = 0;
	};
	template <class Pipeline>
	void Begin(RenderContext&, CommandBuffer&, const ShaderStageRuntime&, PreparedBindings&, Pipeline&, int&) {}
	template <class Pipeline>
	void Begin(RenderContext&, CommandBuffer&, const ShaderStageRuntime&, PreparedBindings&, Pipeline&, int&, Arguments) {}
};
enum class HairQueue { Off, On, Join };
inline HairQueue HairQueueMode() { return HairQueue::Off; }
inline struct {
	bool barrier = false;
} g_cloud32;
inline auto& Cloud32Debug() { return g_cloud32; }
struct Cloud32DebugConfig {
	static constexpr uint64_t TargetShader = 0;
};
inline bool StepWatched() { return false; } // (KYTY_GT_WHERE is off here.)
inline bool DispatchBindingsEnabled() { return false; }
template <class... T>
inline void LogDispatchBindings(T&&...) {}
inline bool DrawResourcesEnabled() { return false; }
inline void NoteDrawResources(TextureCache&, std::span<PreparedBindings* const>, std::initializer_list<int>, std::nullptr_t,
                              std::nullptr_t, uint32_t, uint64_t, uint64_t) {}
struct BdaCaptureState {
	bool     active         = false;
	uint32_t dispatch_index = 0;
	uint64_t shader_hash    = 0;
};
inline bool ShouldCaptureBdaDispatch(uint64_t, uint32_t&) { return false; }
template <class... T>
inline void BeginBdaCapture(T&&...) {}
inline uint32_t LdsGroups(const ShaderComputeInputInfo&, const PreparedBindings&) { return UINT32_MAX; }
#include "dispatch_functions.inc"

// One packet that dispatches.
struct Dispatch {
	struct Range {
		uint64_t address = 0, size = 0;
		bool     write   = false;
	};
	std::vector<Range> buffers;
	bool               writes_image  = false; // The storage image of the test.
	bool               indirect      = false;
	bool               thread_counts = false; // Only with `indirect`.
	bool               gds           = false;
	bool               shared_memory = false; // Never joins a chain.
	bool               raw_addresses = false; // Writes the host cannot place.
	uint64_t           arguments     = 0;     // Their guest address, for `indirect`.
};

// Of the class RenderExecutor only what the two cut parts use.
struct Engine {
	struct Pipeline {
		explicit Pipeline(vk::Pipeline handle): pipeline(handle) {}
		vk::Pipeline pipeline;
	};
	explicit Engine(Host& host): m_buffer(m_context, m_graphics) {
		g_host = &host;
		m_context.scheduler.context = &m_context;
		m_context.scheduler.command = &m_buffer;
		m_context.textures.images[1].info.data = {0x900000, 0x10000};
		m_buffer.m_buffer                      = host.NewCommandBuffer();
		m_buffer.Begin();
	}
	// CommandBuffer::BeginRendering and the draw.
	void Draw(uint32_t packet) {
		if (!m_buffer.m_rendering) {
			m_buffer.EndRendering();
			g_host->BeginPass(m_buffer.Handle());
			m_buffer.m_rendering = true;
		}
		g_host->Draw(m_buffer.Handle(), packet);
	}
	void Flush(uint32_t source) { ExecuteEmitGlobalBarrier(m_context, source); }
	void Wait() { ExecuteBreakComputeChain(m_context); }
	// CommandScheduler::SubmitOpen and BeginCommand: one CommandBuffer object, the next Vulkan buffer.
	void Submit(bool more) {
		m_buffer.End();
		g_host->Submit(m_buffer.m_buffer);
		m_buffer.m_buffer = nullptr;
		if (more) {
			m_buffer.m_buffer = g_host->NewCommandBuffer();
			m_buffer.Begin();
		}
	}
	void Run(const Dispatch& what, uint32_t packet) {
		ShaderRecompiler::IR::CompiledShaderInfo program;
		ShaderRecompiler::IR::ResourceSnapshot   resources;
		ShaderComputeInputInfo                   input_info;
		PreparedBindings                         bindings;
		for (const auto& range: what.buffers) {
			program.info.buffers.push_back({.read = true, .written = range.write});
			auto& value     = resources.buffers.emplace_back();
			value.dwords[0] = static_cast<uint32_t>(range.address);
			value.dwords[2] = static_cast<uint32_t>(range.size);
			bindings.buffer_sources.push_back({0, range.address, range.size});
			bindings.buffers.emplace_back();
		}
		if (what.writes_image) {
			program.info.images.push_back({.written = true});
			bindings.images.push_back({1});
			bindings.image_sources.push_back({false, 1});
		}
		program.has_address_writes = what.raw_addresses;
		if (what.gds) {
			bindings.gds.buffer = g_host->GlobalDataShare();
		}
		if (what.shared_memory) {
			bindings.shared_memory.buffer = g_host->GlobalDataShare(); // (Any buffer.)
		}
		input_info.stage = {&program, &resources};
		bindings.runtime = &input_info.stage;
		bindings.packet  = packet;
		auto& pipeline = m_pipelines.emplace_back(g_host->Pipeline(packet)); // A deferred dispatch keeps a reference.
		m_buffer.EndRendering();
		if (what.indirect) {
			(void)Indirect(m_buffer, input_info, program, bindings, pipeline, what.arguments, what.thread_counts, packet);
		} else {
			Direct(m_buffer, input_info, program, bindings, pipeline);
		}
	}

	void Direct(CommandBuffer& buffer, ShaderComputeInputInfo& input_info,
	            const ShaderRecompiler::IR::CompiledShaderInfo& program, PreparedBindings& bindings, Pipeline& pipeline) {
		const uint32_t thread_group_x = 1, thread_group_y = 1, thread_group_z = 1;
#include "dispatch_direct.inc"
	}
	bool Indirect(CommandBuffer& buffer, ShaderComputeInputInfo& input_info,
	              const ShaderRecompiler::IR::CompiledShaderInfo& program, PreparedBindings& bindings, Pipeline& pipeline,
	              uint64_t args_addr, bool thread_dimensions, uint32_t packet) {
		struct {
			struct {
				uint32_t num_thread_x = 1, num_thread_y = 1, num_thread_z = 1;
			} cs_regs;
		} cs_regs;
		Buffer         records {g_host->Records()};
		Buffer         arguments {g_host->Arguments()};
		Buffer*        args_buffer = &arguments;
		const uint64_t args_offset = thread_dimensions ? packet : 0;
		const uint64_t groups_slot = uint64_t {packet} * 64u;
#include "dispatch_indirect.inc"
		return true;
	}
	// descriptors.cpp: of CommitBindings the barriers, and whose descriptors they are.
	void CommitBindings(CommandBuffer& buffer, vk::PipelineBindPoint, Pipeline&, std::span<PreparedBindings* const> stages,
	                    bool compute_chain = false) {
		auto       vk_buffer     = compute_chain ? buffer.ChainHandle() : buffer.Handle();
		const auto shader_stages = vk::PipelineStageFlags {vk::PipelineStageFlagBits::eComputeShader};
		auto&      descriptors   = *stages[0];
#include "gds_binding.inc"
		if (!descriptors.images.empty()) {
			// Image::GetBarriers for an image that was last sampled in the GENERAL layout.
			vk::ImageMemoryBarrier2 barrier {};
			barrier.srcStageMask  = vk::PipelineStageFlagBits2::eAllGraphics | vk::PipelineStageFlagBits2::eComputeShader;
			barrier.srcAccessMask = vk::AccessFlagBits2::eShaderRead;
			barrier.dstStageMask  = barrier.srcStageMask;
			barrier.dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
			barrier.oldLayout = barrier.newLayout = vk::ImageLayout::eGeneral;
			barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
			barrier.image            = m_image;
			barrier.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
			ImageStub image {{}, {}, m_context.scheduler};
			image.Transit({barrier}, vk_buffer);
		}
		g_host->Bind(vk_buffer, descriptors.packet);
	}
	void ResetBindings() {}

	RenderContext                         m_context;
	GraphicContext                        m_graphics;
	CommandBuffer                         m_buffer;
	vk::Image                             m_image; // The storage image, when a test has one.
	std::deque<Pipeline>                  m_pipelines;
	int                                   m_track_entries   = 0;
	std::unique_ptr<DispatchThreadGroups> m_dispatch_groups = std::make_unique<DispatchThreadGroups>();
};

#undef printf

} // namespace Libs::Graphics

#endif // TESTS_CHAINORDER_ENGINE_H_
