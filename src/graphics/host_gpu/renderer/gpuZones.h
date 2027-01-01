// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GPUZONES_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GPUZONES_H_

#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/renderer/lastWork.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <array>
#include <atomic>
#include <mutex>
#include <cstdint>

// Sites that record GPU work name its zone (see DrainStats::Zone). With zones off a mark costs
// one load; with them on, the render scheduler installs the marker and timestamps each change
// of zone in its recording buffer. Marks on other command buffers are ignored.
namespace Libs::Graphics::GpuZones {

using Marker = void (*)(void* context, vk::CommandBuffer buffer, DrainStats::Zone zone,
                        uint64_t key, uint64_t pixels);

inline Marker g_marker  = nullptr;
inline void*  g_context = nullptr;

// The key for marks that pass none: the texture cache sets the guest address of the image it
// transfers, with DownloadKey set for transfers back to guest memory.
inline thread_local uint64_t t_key       = 0;
constexpr uint64_t           DownloadKey = uint64_t {1} << 63u;

class KeyScope final {
public:
	explicit KeyScope(uint64_t key) noexcept: m_previous(t_key) { t_key = key; }
	~KeyScope() { t_key = m_previous; }
	KeyScope(const KeyScope&)            = delete;
	KeyScope& operator=(const KeyScope&) = delete;

private:
	uint64_t m_previous;
};

[[nodiscard]] inline bool Enabled() {
	return g_marker != nullptr;
}

// KYTY_DEBUG_GPU_CHECKPOINTS=1 (VK_NV_device_diagnostic_checkpoints): the marker records a
// checkpoint for each mark instead of a timestamp; when the device is lost, the queue's last
// checkpoints name the zone and key (the shader hash) the GPU was in (see ReportDeviceFault).
struct Checkpoint {
	DrainStats::Zone zone = DrainStats::Zone::Unmarked;
	uint64_t         key  = 0;
	// Draws: index/vertex count << 32 | instance count, the vertex shader hash, and the
	// GPU-written indirect arguments' address (t_detail, set before the mark).
	std::array<uint64_t, 3> detail {};
};
inline thread_local std::array<uint64_t, 3> t_detail {};
// KYTY_PIPELINE_COST_MAP=<csv>: optional per-call translation hash & replacement flag
// (populated by callers outside renderer/pipeline/** when available; 0/false otherwise).
inline thread_local uint64_t t_translation_xxh3 = 0;
inline thread_local bool     t_replaced         = false;
// Controlled by FrameReplay (true after warmup_frames) so warmup frames are excluded.
inline std::atomic<bool>     g_cost_map_measuring {false};
inline std::atomic<uint32_t> g_cost_map_frames {0};
inline void (*g_cost_map_flush)() = nullptr;
constexpr uint64_t                         CheckpointRing = uint64_t {1} << 16u;
inline std::array<Checkpoint, CheckpointRing> g_checkpoints {};
inline std::atomic<uint64_t>               g_checkpoint_next {1};
// The graphics queue's top-of-pipe checkpoint a lost device reported (0: none yet).
inline std::atomic<uint64_t>               g_fault_top_checkpoint {0};
// KYTY_DEBUG_OP_RING=1: the same ring filled on the host only (no GPU command, so the timing of
// a race stays as it is), with the scheduler tick each mark was recorded under. A lost device
// prints the marks of the submissions the GPU had not completed (see ReportDeviceFault).
inline std::array<uint64_t, CheckpointRing> g_checkpoint_ticks {};
inline bool                                 g_op_ring = false;
// KYTY_DEBUG_OP_RING=gpu (VK_AMD_buffer_marker): the GPU also writes each mark's index to host memory,
// [0] when it starts the mark and [1] when everything before the mark has finished.
inline const volatile uint32_t*             g_op_markers       = nullptr;
inline vk::Buffer                           g_op_marker_buffer = nullptr;
// KYTY_DEBUG_DEVICE_FAULT: names what a faulting device address belongs to (a live or recently
// freed game buffer, the page table, the zero page); set by the buffer cache.
inline void (*g_describe_device_address)(uint64_t address) = nullptr;
// The GDS buffer's host mapping (host-visible memory): a lost device prints its first words, the
// counters a hung persistent-thread shader loops on (the title cs 2ef93a49, 2026-10-23).
inline const volatile uint32_t* g_gds_words = nullptr;

// KYTY_DEBUG_DEVICE_FAULT: VK_EXT_device_address_binding_report events (the driver reports every
// bind and unbind of a GPU virtual address range: buffers, images, driver-internal allocations),
// kept in a host ring; a lost device prints the events covering each faulting address (see
// ReportDeviceFault) to tell a live binding from one already unbound.
struct AddressBinding {
	uint64_t base        = 0;
	uint64_t size        = 0;
	uint64_t handle      = 0; // the first reported Vulkan object (VkDeviceMemory, VkBuffer, ...)
	uint64_t mark        = 0; // g_checkpoint_next at the event (relates it to the op ring)
	uint64_t tick        = 0; // g_binding_tick at the event (scheduler tick, when set)
	uint32_t object_type = 0; // VkObjectType of `handle`
	uint32_t flags       = 0; // bit 0: bind (else unbind), bit 1: driver-internal, bit 2: sparse
	uint64_t object_name = 0; // first 8 chars of the object's debug name, if any
};
constexpr uint64_t                               AddressBindingRing = uint64_t {1} << 17u;
inline std::array<AddressBinding, AddressBindingRing> g_bindings {};
inline std::atomic<uint64_t>                     g_binding_next {0};
inline std::mutex                                g_binding_mutex;
// The master semaphore's current tick, read for the binding events (set by MasterSemaphore).
inline const std::atomic<uint64_t>*              g_binding_tick = nullptr;
inline bool                                      g_binding_report = false;

static_assert(LastWork::Unmarked == static_cast<uint8_t>(DrainStats::Zone::Unmarked) &&
              LastWork::Draw == static_cast<uint8_t>(DrainStats::Zone::GameDraw) &&
              LastWork::DrawPredicated == static_cast<uint8_t>(DrainStats::Zone::GameDrawPredicated) &&
              LastWork::Dispatch == static_cast<uint8_t>(DrainStats::Zone::GameDispatch) &&
              LastWork::DispatchAsync == static_cast<uint8_t>(DrainStats::Zone::GameDispatchAsync) &&
              LastWork::Kinds == static_cast<uint8_t>(DrainStats::Zone::Count));

// `pixels` is a draw's render area; per-pixel costs stay comparable when the game's dynamic
// resolution changes between runs.
inline void Mark(vk::CommandBuffer buffer, DrainStats::Zone zone, uint64_t key = 0,
                 uint64_t pixels = 0) {
	if (zone == DrainStats::Zone::GameDraw || zone == DrainStats::Zone::GameDrawPredicated ||
	    zone == DrainStats::Zone::GameDispatch || zone == DrainStats::Zone::GameDispatchAsync) {
		DrainStats::NoteBufferShader(key, zone == DrainStats::Zone::GameDispatch ||
		                                      zone == DrainStats::Zone::GameDispatchAsync);
	}
	// (The draws note themselves: they come here only while a marker is set, see LastWork::Add in renderDraw.cpp.)
	if (zone != DrainStats::Zone::GameDraw && zone != DrainStats::Zone::GameDrawPredicated) {
		LastWork::Add(static_cast<uint8_t>(zone), key);
	}
	if (g_marker != nullptr) [[unlikely]] {
		g_marker(g_context, buffer, zone, key != 0 ? key : t_key, pixels);
	}
}

} // namespace Libs::Graphics::GpuZones

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_GPUZONES_H_
