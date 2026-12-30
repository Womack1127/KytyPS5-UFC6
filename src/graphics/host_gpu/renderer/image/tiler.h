// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TILER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TILER_H_

#include "common/common.h"
#include "graphics/guest_gpu/tile.h"
#include "graphics/host_gpu/cardMemory.h"
#include "graphics/host_gpu/renderer/image/imageInfo.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <array>
#include <memory>
#include <span>
#include <vector>
#include <vk_mem_alloc.h>

namespace Libs::Graphics {

class CommandScheduler;
class Image;
class StreamBuffer;
struct GraphicContext;
struct TileManagerTestAccess;

struct GpuTileInfo {
	TileBlockFamily family              = TileBlockFamily::Count;
	uint32_t        bytes_per_element   = 0;
	uint64_t        linear_offset       = 0;
	uint64_t        linear_size         = 0;
	uint64_t        tiled_offset        = 0;
	uint64_t        tiled_size          = 0;
	uint64_t        linear_slice_stride = 0;
	uint32_t        width               = 0;
	uint32_t        height              = 0;
	uint32_t        depth               = 1;
	uint32_t        pitch               = 0;
	uint32_t        tail_x              = 0;
	uint32_t        tail_y              = 0;
	bool            tail                = false;
	uint32_t        tiled_width         = 0;
	uint32_t        tiled_height        = 0;
	uint32_t        surface_z           = 0;
};

class TileManager final {
public:
	enum class D16Direction { Promote, Demote };

	struct Result {
		vk::Buffer buffer   = nullptr;
		uint64_t   offset   = 0;
		uint64_t   size     = 0;
		uint64_t   capacity = 0; // The whole VkBuffer's size; 0: offset + size.
	};
	struct D16Layout {
		uint32_t width               = 0;
		uint32_t height              = 0;
		uint32_t layers              = 0;
		uint64_t source_row_stride   = 0;
		uint64_t target_row_stride   = 0;
		uint64_t source_slice_stride = 0;
		uint64_t target_slice_stride = 0;
	};

	TileManager(GraphicContext& graphics, CommandScheduler& scheduler, StreamBuffer& stream_buffer);
	~TileManager();
	KYTY_CLASS_NO_COPY(TileManager);

	// Scratch buffers handed out while a scope is open on this thread (Detile, TransformColor,
	// GetScratchBuffer, ...) are released when the outermost scope closes, under the tick then
	// being recorded: after every copy or dispatch the caller recorded with them, however many
	// ring wraps submitted ticks in between. Outside a scope the release is deferred twice (see
	// DeferRelease).
	class ScratchScope {
	public:
		explicit ScratchScope(TileManager& tiler);
		~ScratchScope();
		KYTY_CLASS_NO_COPY(ScratchScope);

	private:
		TileManager& m_tiler;
	};

	// The returned device-local buffer remains alive through the current scheduler tick.
	[[nodiscard]] Result Detile(vk::Buffer tiled, uint64_t tiled_offset, uint64_t tiled_capacity,
	                            uint64_t linear_capacity, std::span<const GpuTileInfo> infos,
	                            ColorTransform transform = ColorTransform::None);
	void Tile(vk::Buffer linear, uint64_t linear_offset, uint64_t linear_capacity, vk::Buffer tiled,
	          uint64_t tiled_offset, uint64_t tiled_capacity, std::span<const GpuTileInfo> infos);
	void TileImage(Image& image, std::span<const vk::BufferImageCopy> regions, vk::Buffer tiled,
	               uint64_t tiled_offset, uint64_t tiled_capacity, uint64_t linear_capacity,
	               std::span<const GpuTileInfo> infos,
	               ColorTransform               transform = ColorTransform::None);
	[[nodiscard]] Result GetScratchBuffer(uint64_t size);
	// KYTY_DETILE_DIRECT=1: detiles one whole 2D level straight into `image` through a raw-integer
	// storage view, instead of into a scratch buffer the image is then copied from (Detile +
	// Image::Upload: a copy and two more barriers). False when the tile or image doesn't qualify
	// (standard 256 B / 4 KiB / 64 KiB families, 1-16 byte elements, one level and layer); the
	// caller then takes the copy path.
	[[nodiscard]] bool DetileToImage(Image& image, vk::Buffer tiled, uint64_t tiled_offset,
	                                 uint64_t tiled_capacity, const GpuTileInfo& info,
	                                 ColorTransform transform);
	[[nodiscard]] static bool DetileDirectEnabled() noexcept;
	void                 ConvertD16(Result source, Result target, D16Direction direction, bool d32,
	                                const D16Layout& layout);
	[[nodiscard]] Result TransformColor(Result input, ColorTransform transform, bool to_host);
	void TransformColor(Result input, Result output, ColorTransform transform, bool to_host);
	// Frees idle scratch buffers, the ones that wait longest first (giveBack.h). Only what the pool's list holds: a buffer
	// that was handed out gets there when its deferred release has run, so the GPU is done with it. Any thread.
	[[nodiscard]] CardMemory::Freed GiveBackIdle(const GiveBack::Order& order, uint64_t frame);

private:
	friend struct TileManagerTestAccess;

	static constexpr uint32_t FamilyCount          = static_cast<uint32_t>(TileBlockFamily::Count);
	static constexpr uint32_t BytesPerElementCount = 5;
	static constexpr uint32_t DirectionCount       = 2;
	static constexpr uint32_t PipelineCount = FamilyCount * BytesPerElementCount * DirectionCount;

	struct Push {
		uint32_t src_base;
		uint32_t dst_base;
		uint32_t width;
		uint32_t height;
		uint32_t depth;
		uint32_t surface_z;
		uint32_t pitch_bytes;
		uint32_t slice_bytes;
		uint32_t blocks_per_row;
		uint32_t blocks_per_slice;
		uint32_t tail_x;
		uint32_t tail_y;
		uint32_t tail;
		uint32_t color_transform;
		uint32_t to_host;
	};
	struct Dispatch {
		Push     push {};
		uint32_t pipeline_slot = 0;
		uint64_t params_offset = 0;
	};
	struct Scratch {
		vk::Buffer    buffer     = nullptr;
		VmaAllocation allocation = nullptr;
		uint64_t      size       = 0; // Bytes requested.
		uint64_t      capacity   = 0; // Bytes allocated.
		// Frames (KYTY_CARD_GIVE_BACK; else 0): when it was last handed out, and when it came back.
		uint64_t      taken      = 0;
		uint64_t      returned   = 0;
	};
	// Scratch buffers the GPU is done with, for reuse (see AllocateScratch).
	struct ScratchPool;
	static thread_local uint32_t              t_scratch_scope_depth;
	static thread_local std::vector<Scratch>* t_scratch_held;
	struct StorageBinding {
		vk::DescriptorBufferInfo info;
		uint32_t                 base = 0;
	};

	[[nodiscard]] Scratch         AllocateScratch(uint64_t size);
	[[nodiscard]] StorageBinding  BindStorage(Result buffer, uint64_t size) const;
	[[nodiscard]] static uint32_t ConversionRows(uint64_t offset, uint64_t row_stride,
	                                             uint64_t active, uint32_t remaining,
	                                             uint64_t alignment, uint64_t max_range,
	                                             uint32_t max_groups) noexcept;
	void                          DeferRelease(Scratch scratch);
	void Prepare(bool tile, uint64_t tiled_capacity, uint64_t linear_capacity,
	             std::span<const GpuTileInfo> infos, uint64_t source_base, uint64_t target_base,
	             std::vector<Dispatch>& dispatches, ColorTransform transform = ColorTransform::None);
	void Record(vk::Buffer source, uint64_t source_offset, uint64_t source_capacity,
	            vk::Buffer target, uint64_t target_offset, uint64_t target_capacity,
	            std::span<Dispatch> dispatches, bool clear_target);
	[[nodiscard]] vk::Pipeline GetPipeline(uint32_t slot);
	[[nodiscard]] vk::Pipeline GetDirectPipeline(uint32_t family_slot, uint32_t element_index);

	GraphicContext&                         m_graphics;
	CommandScheduler&                       m_scheduler;
	StreamBuffer&                           m_stream_buffer;
	vk::DescriptorSetLayout                 m_descriptor_layout = nullptr;
	vk::PipelineLayout                      m_pipeline_layout   = nullptr;
	std::array<vk::Pipeline, PipelineCount> m_pipelines {};
	// DetileToImage: binding 1 is a storage image; families 256 B, 4 KiB, 64 KiB x element sizes.
	vk::DescriptorSetLayout                     m_direct_descriptor_layout = nullptr;
	vk::PipelineLayout                          m_direct_pipeline_layout   = nullptr;
	std::array<vk::Pipeline, 3 * BytesPerElementCount> m_direct_pipelines {};
	vk::Pipeline                            m_d16_to_d24      = nullptr;
	vk::Pipeline                            m_d16_to_d32      = nullptr;
	vk::Pipeline                            m_d24_to_d16      = nullptr;
	vk::Pipeline                            m_d32_to_d16      = nullptr;
	vk::Pipeline                            m_color_transform = nullptr;
	// Shared with the deferred operations that return buffers, which may outlive this manager.
	std::shared_ptr<ScratchPool>            m_scratch_pool;
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_TILER_H_
