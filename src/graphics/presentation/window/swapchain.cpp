// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/forkJoin.h"
#include "common/assert.h"
#include "common/common.h"
#include "common/debugCounters.h"
#include "common/emulatorConfig.h"
#include "common/latencyMeter.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/switches.h"
#include "common/threads.h"
#include "gpu_blit_shaders/gpu_blit_fs_triangle_spv.h"
#include "gpu_blit_shaders/gpu_video_out_downscale_spv.h"
#include "gpu_blit_shaders/gpu_video_out_fxaa_spv.h"
#include "gpu_blit_shaders/gpu_video_out_overlay_spv.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/portability.h"
#include "graphics/host_gpu/renderer/engineSets.h"
#include "graphics/host_gpu/renderer/debug.h"
#include <SDL3/SDL.h>

#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/renderer/antiLag.h"
#include "graphics/host_gpu/renderer/dlssg.h"
#include "graphics/host_gpu/renderer/frameGen.h"
#include "graphics/host_gpu/renderer/gtWhere.h"
#include "graphics/host_gpu/renderer/masterSemaphore.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/presentation/performanceOverlay.h"
#include "graphics/presentation/presenter.h"
#include "graphics/presentation/systemOverlay.h"
#include "graphics/presentation/videoOut.h"
#include "graphics/presentation/window/windowInternal.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <vulkan/vk_platform.h>

// IWYU pragma: no_include <intrin.h>

namespace Libs::Graphics {

struct Presenter::Frame {
	VulkanImage   image;
	vk::ImageView view         = nullptr;
	// Every mip level, for the filtered presentation downscale (see PresentFilter).
	vk::ImageView mips_view    = nullptr;
	uint64_t      present_tick = 0;
	bool          busy         = false;
	bool          hdr          = false;
	bool          blank        = false;
	uint64_t      capture_id   = 0; // FrameGen::EndFrame(): the motion data that goes with it

	void Configure(GraphicContext& graphics, vk::Extent2D extent, vk::Format format);
	void Transit(vk::CommandBuffer command, vk::ImageLayout layout, vk::AccessFlags2 access);
	void CopyFrom(CommandBuffer& command, Image& source);
	void Clear(CommandBuffer& command, const vk::ClearColorValue& color);
};

class FramePool final {
public:
	FramePool(WindowContext& window, CommandScheduler& scheduler)
	    : m_window(window), m_scheduler(scheduler) {}
	~FramePool() {
		m_scheduler.Wait(m_scheduler.CurrentTick() - 1);
		for (auto& frame: m_frames) {
			m_window.graphic_ctx.device.destroyImageView(frame->view, nullptr);
			m_window.graphic_ctx.device.destroyImageView(frame->mips_view, nullptr);
			if (frame->image.image != nullptr) {
				m_window.graphic_ctx.DeleteImage(frame->image);
			}
		}
	}
	KYTY_CLASS_NO_COPY(FramePool);

	void Initialize(uint32_t count, vk::Format format) {
		if (count == 0 || format == vk::Format::eUndefined) {
			EXIT("prepared-frame pool requires at least one frame\n");
		}
		Common::LockGuard lock(m_mutex);
		if (!m_frames.empty()) {
			EXIT("prepared-frame pool was initialized twice\n");
		}
		m_format = format;
		m_frames.reserve(count);
		m_free.reserve(count);
		for (uint32_t i = 0; i < count; i++) {
			auto frame = std::make_unique<Presenter::Frame>();
			m_free.push_back(frame.get());
			m_frames.push_back(std::move(frame));
		}
	}

	void SetFormat(vk::Format format) {
		if (format == vk::Format::eUndefined) {
			EXIT("prepared-frame pool requires a presentation format\n");
		}
		Common::LockGuard lock(m_mutex);
		m_format = format;
	}

	vk::Format GetFormat() {
		Common::LockGuard lock(m_mutex);
		if (m_format == vk::Format::eUndefined) {
			EXIT("prepared-frame pool has no presentation format\n");
		}
		return m_format;
	}

	Presenter::Frame* Acquire(vk::Extent2D extent, vk::Format format) {
		m_mutex.Lock();
		if (m_frames.empty()) {
			EXIT("prepared-frame pool was used before swapchain initialization\n");
		}
		// A synchronized flip may need more frames than the swapchain has images.
		// Queue capacity bounds growth; waiting here can prevent its master from recording.
		if (m_free.empty()) {
			auto frame = std::make_unique<Presenter::Frame>();
			m_free.push_back(frame.get());
			m_frames.push_back(std::move(frame));
		}
		const auto compatible = std::ranges::find_if(m_free, [&](const auto* frame) {
			return frame->image.extent.width == extent.width &&
			       frame->image.extent.height == extent.height && frame->image.format == format;
		});
		auto*      frame      = compatible == m_free.end() ? m_free.back() : *compatible;
		if (compatible != m_free.end()) {
			*compatible = m_free.back();
		}
		m_free.pop_back();
		if (frame->busy) {
			EXIT("prepared-frame pool returned an invalid frame\n");
		}
		frame->busy = true;
		m_mutex.Unlock();

		WaitForFrame(*frame);
		return frame;
	}

	void ValidateForPresent(Presenter::Frame* frame) {
		Common::LockGuard lock(m_mutex);
		if (frame == nullptr || !frame->busy) {
			EXIT("prepared frame has invalid presentation ownership\n");
		}
	}

	void Release(Presenter::Frame* frame) {
		if (frame == nullptr) {
			EXIT("cannot release a null prepared frame\n");
		}
		Common::LockGuard lock(m_mutex);
		if (!frame->busy) {
			EXIT("prepared frame was released twice\n");
		}
		frame->busy = false;
		m_free.push_back(frame);
	}

private:
	void WaitForFrame(Presenter::Frame& frame) {
		DrainStats::ReasonScope reason(DrainStats::Reason::PresentFrame);
		m_scheduler.Wait(frame.present_tick);
	}

	WindowContext&                                 m_window;
	CommandScheduler&                              m_scheduler;
	Common::Mutex                                  m_mutex;
	std::vector<std::unique_ptr<Presenter::Frame>> m_frames;
	std::vector<Presenter::Frame*>                 m_free;
	vk::Format                                     m_format = vk::Format::eUndefined;
};

void Presenter::Frame::Configure(GraphicContext& graphics, vk::Extent2D extent, vk::Format format) {
	if (extent.width == 0 || extent.height == 0 || format == vk::Format::eUndefined) {
		EXIT("unsupported prepared frame, extent=%ux%u format=%d\n", extent.width, extent.height,
		     static_cast<int>(format));
	}
	auto&      dst        = image;
	const bool compatible = dst.image != nullptr && dst.extent.width == extent.width &&
	                        dst.extent.height == extent.height && dst.format == format;
	if (compatible) {
		return;
	}

	const auto features = graphics.GetFormatProperties(format).optimalTilingFeatures;
	const auto required =
	    vk::FormatFeatureFlagBits::eBlitSrc | vk::FormatFeatureFlagBits::eSampledImageFilterLinear |
	    vk::FormatFeatureFlagBits::eSampledImage | vk::FormatFeatureFlagBits::eTransferSrc |
	    vk::FormatFeatureFlagBits::eTransferDst;
	if ((features & required) != required) {
		EXIT("prepared presentation format lacks optimal blit support: format=%d features=0x%x\n",
		     static_cast<int>(format), static_cast<vk::FormatFeatureFlags::MaskType>(features));
	}

	if (dst.image != nullptr) {
		graphics.device.destroyImageView(view, nullptr);
		graphics.device.destroyImageView(mips_view, nullptr);
		view      = nullptr;
		mips_view = nullptr;
		graphics.DeleteImage(dst);
	}

	// The mip chain lets presentation shrink the frame without aliasing (see
	// PresentSourceLevel). Without blit-destination support, frames present from level 0 only.
	const bool mips = static_cast<bool>(features & vk::FormatFeatureFlagBits::eBlitDst);
	vk::ImageCreateInfo create {};
	create.sType         = vk::StructureType::eImageCreateInfo;
	create.imageType     = vk::ImageType::e2D;
	create.extent        = {extent.width, extent.height, 1};
	create.mipLevels =
	    mips ? static_cast<uint32_t>(std::bit_width(std::max(extent.width, extent.height))) : 1u;
	create.arrayLayers   = 1;
	create.format        = format;
	create.tiling        = vk::ImageTiling::eOptimal;
	create.initialLayout = vk::ImageLayout::eUndefined;
	create.usage = vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst |
	               vk::ImageUsageFlagBits::eSampled;
	create.sharingMode = vk::SharingMode::eExclusive;
	create.samples     = vk::SampleCountFlagBits::e1;
	if (!graphics.CreateImage(create, dst, CardMemory::Group::Screen)) {
		EXIT("failed to allocate prepared presentation image, extent=%ux%u format=%d\n",
		     extent.width, extent.height, static_cast<int>(format));
	}
}

void Presenter::Frame::Transit(vk::CommandBuffer command, vk::ImageLayout layout,
                               vk::AccessFlags2 access) {
	const auto     stage  = access == vk::AccessFlagBits2::eTransferRead ||
	                                access == vk::AccessFlagBits2::eTransferWrite
	                            ? vk::PipelineStageFlagBits2::eTransfer
	                            : vk::PipelineStageFlagBits2::eAllCommands;
	constexpr auto writes = vk::AccessFlagBits2::eTransferWrite |
	                        vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eMemoryWrite;
	if (image.state.layout == layout && image.state.access_mask == access &&
	    !static_cast<bool>(image.state.access_mask & writes)) {
		return;
	}
	vk::ImageMemoryBarrier2 barrier {};
	barrier.srcStageMask                    = image.state.pl_stage;
	barrier.srcAccessMask                   = image.state.access_mask;
	barrier.dstStageMask                    = stage;
	barrier.dstAccessMask                   = access;
	barrier.oldLayout                       = image.state.layout;
	barrier.newLayout                       = layout;
	barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
	barrier.image                           = image.image;
	barrier.subresourceRange.aspectMask     = vk::ImageAspectFlagBits::eColor;
	barrier.subresourceRange.baseMipLevel   = 0;
	barrier.subresourceRange.levelCount     = VK_REMAINING_MIP_LEVELS;
	barrier.subresourceRange.baseArrayLayer = 0;
	barrier.subresourceRange.layerCount     = VK_REMAINING_ARRAY_LAYERS;
	vk::DependencyInfo dependency {};
	dependency.imageMemoryBarrierCount = 1;
	dependency.pImageMemoryBarriers    = &barrier;
	DrainStats::NoteBarrier2("present frame layout", dependency);
	command.pipelineBarrier2(dependency);
	image.state = {stage, access, layout};
	image.subresource_states.clear();
}

void Presenter::Frame::CopyFrom(CommandBuffer& command_buffer, Image& source) {
	command_buffer.EndRendering();
	auto command = command_buffer.Handle();
	source.Transit(vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead, {},
	               command);
	Transit(command, vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits2::eTransferWrite);
	vk::ImageCopy copy {};
	copy.srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, source.backing.layers};
	copy.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, image.layers};
	copy.extent         = {std::min(source.backing.extent.width, image.extent.width),
	                       std::min(source.backing.extent.height, image.extent.height), 1};
	EXIT_IF(copy.srcSubresource.layerCount != copy.dstSubresource.layerCount);
	command.copyImage(source.backing.image, vk::ImageLayout::eTransferSrcOptimal, image.image,
	                  vk::ImageLayout::eTransferDstOptimal, copy);
}

static vk::Extent2D MipExtent(vk::Extent2D extent, uint32_t level) {
	return {std::max(extent.width >> level, 1u), std::max(extent.height >> level, 1u)};
}

uint32_t PresentSourceLevel(vk::Extent2D source, vk::Extent2D target, uint32_t levels) noexcept {
	uint32_t level = 0;
	for (; level + 1 < levels; level++) {
		const auto extent = MipExtent(source, level);
		if (extent.width <= 2ull * target.width && extent.height <= 2ull * target.height) {
			break;
		}
	}
	return level;
}

vk::Rect2D PresentRect(vk::Extent2D source, vk::Extent2D target) noexcept {
	// KYTY_PRESENT_STRETCH=1 fills the window like before (the frame's aspect ratio is lost).
	static const bool stretch = [] {
		const char* value = KYTY_GETENV("KYTY_PRESENT_STRETCH");
		return value != nullptr && std::string_view(value) != "0";
	}();
	if (stretch || source.width == 0 || source.height == 0 || target.width == 0 ||
	    target.height == 0) {
		return {{0, 0}, target};
	}
	const uint64_t sw = source.width, sh = source.height, tw = target.width, th = target.height;
	vk::Extent2D   fit = target;
	if (sw * th >= tw * sh) {
		// Wider than the window: full width, bars above and below.
		fit.height = static_cast<uint32_t>(std::max<uint64_t>(1, (tw * sh + sw / 2) / sw));
	} else {
		fit.width = static_cast<uint32_t>(std::max<uint64_t>(1, (th * sw + sh / 2) / sh));
	}
	return {{static_cast<int32_t>((target.width - fit.width) / 2),
	         static_cast<int32_t>((target.height - fit.height) / 2)},
	        fit};
}

void RecordPresentDownscale(vk::CommandBuffer command, vk::Image image, vk::Extent2D extent,
                            uint32_t level) {
	for (uint32_t mip = 1; mip <= level; mip++) {
		// Undefined discards the level; the transfer-stage source scope orders this write after
		// an earlier presentation's read of it.
		vk::ImageMemoryBarrier2 barrier {};
		barrier.srcStageMask        = vk::PipelineStageFlagBits2::eTransfer;
		barrier.dstStageMask        = vk::PipelineStageFlagBits2::eTransfer;
		barrier.dstAccessMask       = vk::AccessFlagBits2::eTransferWrite;
		barrier.oldLayout           = vk::ImageLayout::eUndefined;
		barrier.newLayout           = vk::ImageLayout::eTransferDstOptimal;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image               = image;
		barrier.subresourceRange    = {vk::ImageAspectFlagBits::eColor, mip, 1, 0, 1};
		vk::DependencyInfo dependency {};
		dependency.imageMemoryBarrierCount = 1;
		dependency.pImageMemoryBarriers    = &barrier;
		DrainStats::NoteBarrier2("present mips", dependency);
		command.pipelineBarrier2(dependency);

		const auto  source      = MipExtent(extent, mip - 1);
		const auto  destination = MipExtent(extent, mip);
		vk::ImageBlit region {};
		region.srcSubresource = {vk::ImageAspectFlagBits::eColor, mip - 1, 0, 1};
		region.srcOffsets[1]  = vk::Offset3D {static_cast<int32_t>(source.width),
		                                      static_cast<int32_t>(source.height), 1};
		region.dstSubresource = {vk::ImageAspectFlagBits::eColor, mip, 0, 1};
		region.dstOffsets[1]  = vk::Offset3D {static_cast<int32_t>(destination.width),
		                                      static_cast<int32_t>(destination.height), 1};
		command.blitImage(image, vk::ImageLayout::eTransferSrcOptimal, image,
		                  vk::ImageLayout::eTransferDstOptimal, 1, &region, vk::Filter::eLinear);

		barrier.srcAccessMask = vk::AccessFlagBits2::eTransferWrite;
		barrier.dstAccessMask = vk::AccessFlagBits2::eTransferRead;
		barrier.oldLayout     = vk::ImageLayout::eTransferDstOptimal;
		barrier.newLayout     = vk::ImageLayout::eTransferSrcOptimal;
		DrainStats::NoteBarrier2("present mips", dependency);
		command.pipelineBarrier2(dependency);
	}
}

// A pipeline that draws the fullscreen triangle with `fragment` into one `format` attachment,
// optionally blending premultiplied alpha over it.
static vk::Pipeline CreateFullscreenPipeline(vk::Device device, vk::PipelineLayout layout,
                                             std::span<const uint32_t> fragment_code,
                                             vk::Format format, bool blend_over) {
	const auto vertex   = CompileSPV(GPU_BLIT_FS_TRIANGLE_SPV, device);
	const auto fragment = CompileSPV(fragment_code, device);
	std::array<vk::PipelineShaderStageCreateInfo, 2> stages {};
	stages[0].stage  = vk::ShaderStageFlagBits::eVertex;
	stages[0].module = vertex;
	stages[0].pName  = "main";
	stages[1].stage  = vk::ShaderStageFlagBits::eFragment;
	stages[1].module = fragment;
	stages[1].pName  = "main";
	vk::PipelineVertexInputStateCreateInfo   vertex_input {};
	vk::PipelineInputAssemblyStateCreateInfo assembly {};
	assembly.topology = vk::PrimitiveTopology::eTriangleList;
	vk::PipelineViewportStateCreateInfo viewport {};
	viewport.viewportCount = 1;
	viewport.scissorCount  = 1;
	vk::PipelineRasterizationStateCreateInfo rasterization {};
	rasterization.lineWidth = 1.0f;
	vk::PipelineMultisampleStateCreateInfo multisample {};
	multisample.rasterizationSamples = vk::SampleCountFlagBits::e1;
	vk::PipelineColorBlendAttachmentState attachment {};
	attachment.blendEnable         = blend_over ? VK_TRUE : VK_FALSE;
	attachment.srcColorBlendFactor = vk::BlendFactor::eOne;
	attachment.dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
	attachment.srcAlphaBlendFactor = vk::BlendFactor::eOne;
	attachment.dstAlphaBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
	attachment.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
	                            vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
	vk::PipelineColorBlendStateCreateInfo blend {};
	blend.attachmentCount = 1;
	blend.pAttachments    = &attachment;
	const std::array dynamic_states {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
	vk::PipelineDynamicStateCreateInfo dynamic {};
	dynamic.dynamicStateCount = static_cast<uint32_t>(dynamic_states.size());
	dynamic.pDynamicStates    = dynamic_states.data();
	vk::PipelineRenderingCreateInfo rendering {};
	rendering.colorAttachmentCount    = 1;
	rendering.pColorAttachmentFormats = &format;
	vk::GraphicsPipelineCreateInfo create {};
	create.pNext               = &rendering;
	create.stageCount          = static_cast<uint32_t>(stages.size());
	create.pStages             = stages.data();
	create.pVertexInputState   = &vertex_input;
	create.pInputAssemblyState = &assembly;
	create.pViewportState      = &viewport;
	create.pRasterizationState = &rasterization;
	create.pMultisampleState   = &multisample;
	create.pColorBlendState    = &blend;
	create.pDynamicState       = &dynamic;
	create.layout              = layout;
	vk::Pipeline pipeline      = nullptr;
	RequireVulkanSuccess(device.createGraphicsPipelines(nullptr, 1, &create, nullptr, &pipeline),
	                     "create video-out fullscreen pipeline");
	device.destroyShaderModule(fragment, nullptr);
	device.destroyShaderModule(vertex, nullptr);
	return pipeline;
}

// A combined image sampler at binding 0, pushed per draw.
static vk::DescriptorSetLayout CreatePushedSamplerLayout(vk::Device device) {
	const vk::DescriptorSetLayoutBinding binding {0, vk::DescriptorType::eCombinedImageSampler, 1,
	                                              vk::ShaderStageFlagBits::eFragment};
	vk::DescriptorSetLayoutCreateInfo    descriptors {};
	descriptors.flags              = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	descriptors.bindingCount       = 1;
	descriptors.pBindings          = &binding;
	vk::DescriptorSetLayout layout = nullptr;
	RequireVulkanSuccess(device.createDescriptorSetLayout(&descriptors, nullptr, &layout),
	                     "create video-out descriptor layout");
	return layout;
}

bool PresentNeedsFilter(vk::Extent2D source, vk::Extent2D target) noexcept {
	const bool shrinks = source.width > target.width || source.height > target.height;
	const bool halves =
	    source.width == 2ull * target.width && source.height == 2ull * target.height;
	return shrinks && !halves && source.width <= 2ull * target.width &&
	       source.height <= 2ull * target.height;
}

void PresentFilter::Record(vk::Device device, vk::CommandBuffer command, vk::ImageView source_view,
                           uint32_t level, vk::Extent2D source, vk::ImageView target_view,
                           vk::Format target_format, vk::Extent2D target_extent,
                           vk::Rect2D target, bool fxaa) {
	struct Constants {
		int32_t  size[2];
		float    scale[2];
		uint32_t level;
		uint32_t pad;
		int32_t  offset[2];
	};
	static_assert(sizeof(Constants) == 32);
	if (m_layout == nullptr) {
		vk::SamplerCreateInfo sampler {};
		sampler.magFilter    = vk::Filter::eLinear;
		sampler.minFilter    = vk::Filter::eLinear;
		sampler.mipmapMode   = vk::SamplerMipmapMode::eNearest;
		sampler.addressModeU = vk::SamplerAddressMode::eClampToEdge;
		sampler.addressModeV = vk::SamplerAddressMode::eClampToEdge;
		sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
		sampler.maxLod       = VK_LOD_CLAMP_NONE;
		RequireVulkanSuccess(device.createSampler(&sampler, nullptr, &m_sampler),
		                     "create video-out downscale sampler");
		m_descriptors = CreatePushedSamplerLayout(device);
		const vk::PushConstantRange  constants {vk::ShaderStageFlagBits::eFragment, 0,
		                                        sizeof(Constants)};
		vk::PipelineLayoutCreateInfo layout {};
		layout.setLayoutCount         = 1;
		layout.pSetLayouts            = &m_descriptors;
		layout.pushConstantRangeCount = 1;
		layout.pPushConstantRanges    = &constants;
		RequireVulkanSuccess(device.createPipelineLayout(&layout, nullptr, &m_layout),
		                     "create video-out downscale pipeline layout");
	}
	if (m_format != target_format) {
		device.destroyPipeline(m_pipeline, nullptr);
		device.destroyPipeline(m_fxaa, nullptr);
		m_pipeline = nullptr;
		m_fxaa     = nullptr;
		m_format   = target_format;
	}
	auto& pipeline = fxaa ? m_fxaa : m_pipeline;
	if (pipeline == nullptr) {
		pipeline = CreateFullscreenPipeline(
		    device, m_layout,
		    fxaa ? std::span<const uint32_t>(GPU_VIDEO_OUT_FXAA_SPV)
		         : std::span<const uint32_t>(GPU_VIDEO_OUT_DOWNSCALE_SPV),
		    target_format, false);
	}

	const vk::DescriptorImageInfo image {m_sampler, source_view,
	                                     vk::ImageLayout::eShaderReadOnlyOptimal};
	vk::WriteDescriptorSet        write {};
	write.dstBinding      = 0;
	write.descriptorCount = 1;
	write.descriptorType  = vk::DescriptorType::eCombinedImageSampler;
	write.pImageInfo      = &image;
	PushEngineSet(command, vk::PipelineBindPoint::eGraphics, m_layout, {1, &write});
	const Constants constants {
	    {static_cast<int32_t>(source.width), static_cast<int32_t>(source.height)},
	    {static_cast<float>(source.width) / static_cast<float>(target.extent.width),
		 static_cast<float>(source.height) / static_cast<float>(target.extent.height)},
	    level,
	    0,
	    {target.offset.x, target.offset.y}};
	command.pushConstants(m_layout, vk::ShaderStageFlagBits::eFragment, 0, sizeof(constants),
	                      &constants);
	command.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
	vk::RenderingAttachmentInfo attachment {};
	attachment.imageView   = target_view;
	attachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
	// A letterboxed frame clears the bars: the render area is the whole image, the draw is
	// scissored to the frame.
	const bool clear = target.offset.x != 0 || target.offset.y != 0 ||
	                   target.extent.width != target_extent.width ||
	                   target.extent.height != target_extent.height;
	attachment.loadOp      = clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eDontCare;
	attachment.storeOp     = vk::AttachmentStoreOp::eStore;
	attachment.clearValue.color = vk::ClearColorValue {};
	vk::RenderingInfo rendering {};
	rendering.renderArea.extent    = target_extent;
	rendering.layerCount           = 1;
	rendering.colorAttachmentCount = 1;
	rendering.pColorAttachments    = &attachment;
	command.beginRendering(&rendering);
	DrainStats::NoteBarrier("begin-rendering present");
	const vk::Viewport viewport {
	    static_cast<float>(target.offset.x),     static_cast<float>(target.offset.y),
	    static_cast<float>(target.extent.width), static_cast<float>(target.extent.height),
	    0.0f,                                    1.0f};
	const vk::Rect2D scissor = target;
	command.setViewport(0, 1, &viewport);
	command.setScissor(0, 1, &scissor);
	command.draw(3, 1, 0, 0);
	command.endRendering();
}

void PresentFilter::Release(vk::Device device) {
	device.destroyPipeline(m_pipeline, nullptr);
	device.destroyPipeline(m_fxaa, nullptr);
	device.destroyPipelineLayout(m_layout, nullptr);
	device.destroyDescriptorSetLayout(m_descriptors, nullptr);
	device.destroySampler(m_sampler, nullptr);
	m_pipeline    = nullptr;
	m_fxaa        = nullptr;
	m_layout      = nullptr;
	m_descriptors = nullptr;
	m_sampler     = nullptr;
	m_format      = vk::Format::eUndefined;
}

void Presenter::Frame::Clear(CommandBuffer& command_buffer, const vk::ClearColorValue& color) {
	command_buffer.EndRendering();
	auto command = command_buffer.Handle();
	Transit(command, vk::ImageLayout::eTransferDstOptimal, vk::AccessFlagBits2::eTransferWrite);
	const vk::ImageSubresourceRange range {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	command.clearColorImage(image.image, vk::ImageLayout::eTransferDstOptimal, &color, 1, &range);
}

namespace {

// Minimal dependency-free stored-zlib 24-bit RGB PNG writer for KYTY_DEBUG_AB_SHOTS.
void AppendBe32(std::vector<uint8_t>& out, uint32_t value) {
	out.push_back(static_cast<uint8_t>((value >> 24u) & 0xffu));
	out.push_back(static_cast<uint8_t>((value >> 16u) & 0xffu));
	out.push_back(static_cast<uint8_t>((value >> 8u) & 0xffu));
	out.push_back(static_cast<uint8_t>(value & 0xffu));
}

uint32_t PngCrc32(const uint8_t* data, size_t length) {
	static const auto table = [] {
		std::array<uint32_t, 256> t {};
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++) {
				c = (c & 1u) != 0 ? (0xedb88320u ^ (c >> 1u)) : (c >> 1u);
			}
			t[i] = c;
		}
		return t;
	}();
	uint32_t crc = 0xffffffffu;
	for (size_t i = 0; i < length; i++) {
		crc = table[(crc ^ data[i]) & 0xffu] ^ (crc >> 8u);
	}
	return crc ^ 0xffffffffu;
}

void AppendPngChunk(std::vector<uint8_t>& out, const char type[4], const uint8_t* data,
                    size_t length) {
	AppendBe32(out, static_cast<uint32_t>(length));
	const size_t type_offset = out.size();
	out.insert(out.end(), type, type + 4);
	if (length != 0) {
		out.insert(out.end(), data, data + length);
	}
	AppendBe32(out, PngCrc32(out.data() + type_offset, 4 + length));
}

bool WriteRgbPng(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgb) {
	const size_t         row_bytes = static_cast<size_t>(width) * 3u;
	const size_t         raw_size  = static_cast<size_t>(height) * (1u + row_bytes);
	std::vector<uint8_t> raw;
	raw.reserve(raw_size);
	for (uint32_t y = 0; y < height; y++) {
		raw.push_back(0); // PNG filter type 0 (None).
		const uint8_t* row = rgb + static_cast<size_t>(y) * row_bytes;
		raw.insert(raw.end(), row, row + row_bytes);
	}

	// Stored-block zlib stream (RFC 1950 + RFC 1951 BTYPE=00).
	constexpr size_t     MaxBlock = 65535;
	std::vector<uint8_t> zlib;
	zlib.reserve(raw.size() + (raw.size() / MaxBlock + 1u) * 5u + 6u);
	zlib.push_back(0x78);
	zlib.push_back(0x01);
	uint32_t s1 = 1;
	uint32_t s2 = 0;
	for (size_t offset = 0; offset < raw.size();) {
		const size_t   len   = std::min(MaxBlock, raw.size() - offset);
		const bool     final = (offset + len) == raw.size();
		const uint16_t l16   = static_cast<uint16_t>(len);
		const uint16_t nl16  = static_cast<uint16_t>(~l16);
		zlib.push_back(final ? 0x01 : 0x00);
		zlib.push_back(static_cast<uint8_t>(l16 & 0xffu));
		zlib.push_back(static_cast<uint8_t>((l16 >> 8u) & 0xffu));
		zlib.push_back(static_cast<uint8_t>(nl16 & 0xffu));
		zlib.push_back(static_cast<uint8_t>((nl16 >> 8u) & 0xffu));
		const uint8_t* chunk = raw.data() + offset;
		zlib.insert(zlib.end(), chunk, chunk + len);
		for (size_t i = 0; i < len; i++) {
			s1 += chunk[i];
			if (s1 >= 65521u) {
				s1 -= 65521u;
			}
			s2 += s1;
			if (s2 >= 65521u) {
				s2 -= 65521u;
			}
		}
		offset += len;
	}
	AppendBe32(zlib, (s2 << 16u) | s1);

	std::vector<uint8_t> png;
	png.reserve(zlib.size() + 64u);
	static constexpr uint8_t Sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
	png.insert(png.end(), Sig, Sig + 8);
	std::vector<uint8_t> ihdr;
	ihdr.reserve(13);
	AppendBe32(ihdr, width);
	AppendBe32(ihdr, height);
	ihdr.push_back(8); // bit depth
	ihdr.push_back(2); // color type: RGB
	ihdr.push_back(0); // compression
	ihdr.push_back(0); // filter
	ihdr.push_back(0); // interlace
	AppendPngChunk(png, "IHDR", ihdr.data(), ihdr.size());
	AppendPngChunk(png, "IDAT", zlib.data(), zlib.size());
	AppendPngChunk(png, "IEND", nullptr, 0);

	FILE* file = std::fopen(path.c_str(), "wb");
	if (file == nullptr) {
		return false;
	}
	const bool ok = std::fwrite(png.data(), 1, png.size(), file) == png.size();
	std::fclose(file);
	return ok;
}

bool ConvertSwapchainToRgb(const uint8_t* src, uint32_t width, uint32_t height, vk::Format format,
                           std::vector<uint8_t>& rgb) {
	const size_t pixels = static_cast<size_t>(width) * static_cast<size_t>(height);
	rgb.resize(pixels * 3u);
	switch (format) {
		case vk::Format::eB8G8R8A8Unorm:
		case vk::Format::eB8G8R8A8Srgb:
			for (size_t i = 0; i < pixels; i++) {
				rgb[i * 3u + 0u] = src[i * 4u + 2u];
				rgb[i * 3u + 1u] = src[i * 4u + 1u];
				rgb[i * 3u + 2u] = src[i * 4u + 0u];
			}
			return true;
		case vk::Format::eR8G8B8A8Unorm:
		case vk::Format::eR8G8B8A8Srgb:
			for (size_t i = 0; i < pixels; i++) {
				rgb[i * 3u + 0u] = src[i * 4u + 0u];
				rgb[i * 3u + 1u] = src[i * 4u + 1u];
				rgb[i * 3u + 2u] = src[i * 4u + 2u];
			}
			return true;
		case vk::Format::eA2B10G10R10UnormPack32:
			for (size_t i = 0; i < pixels; i++) {
				uint32_t px = 0;
				std::memcpy(&px, src + i * 4u, sizeof(px));
				rgb[i * 3u + 0u] = static_cast<uint8_t>((px & 0x3ffu) >> 2u);
				rgb[i * 3u + 1u] = static_cast<uint8_t>(((px >> 10u) & 0x3ffu) >> 2u);
				rgb[i * 3u + 2u] = static_cast<uint8_t>(((px >> 20u) & 0x3ffu) >> 2u);
			}
			return true;
		case vk::Format::eA2R10G10B10UnormPack32:
			for (size_t i = 0; i < pixels; i++) {
				uint32_t px = 0;
				std::memcpy(&px, src + i * 4u, sizeof(px));
				rgb[i * 3u + 0u] = static_cast<uint8_t>(((px >> 20u) & 0x3ffu) >> 2u);
				rgb[i * 3u + 1u] = static_cast<uint8_t>(((px >> 10u) & 0x3ffu) >> 2u);
				rgb[i * 3u + 2u] = static_cast<uint8_t>((px & 0x3ffu) >> 2u);
			}
			return true;
		default: return false;
	}
}

} // namespace

class Swapchain final {
public:
	enum class Status : uint8_t { Success, Recreate, SurfaceLost };

	explicit Swapchain(WindowContext& window): m_window(window) {}
	~Swapchain();
	KYTY_CLASS_NO_COPY(Swapchain);

	void                 Create();
	void                 Recreate(bool surface_lost = false);
	[[nodiscard]] bool   NeedsResize() const;
	[[nodiscard]] Status AcquireNextImage(CommandScheduler& scheduler);
	[[nodiscard]] bool   PrepareSystemOverlay();
	void     RecordPresentCommands(CommandBuffer& command, Presenter::Frame* source,
	                               const Presenter::Layer& overlay, bool draw_system_overlay,
	                               bool capture_shot, bool new_frame);
	void     SaveCapturedShot(const std::string& path);
	uint64_t Submit(CommandScheduler& scheduler);
	[[nodiscard]] Status Present(bool new_frame = true);
	// The new picture that Present handed to Windows last: when. Reset before each picture.
	Common::Latency::FirstShown shown;

	[[nodiscard]] uint32_t ImageCount() const noexcept {
		return static_cast<uint32_t>(m_images.size());
	}
	[[nodiscard]] vk::Format Format() const noexcept { return m_format; }
	[[nodiscard]] bool IsHdrSupported() const noexcept { return m_hdr_supported.load(); }
	bool SetHdr(bool hdr) {
		const bool changed = m_hdr_active != (hdr && IsHdrSupported());
		m_hdr_requested = hdr;
		return changed;
	}

private:
	vk::SurfaceFormatKHR SelectFormat();
	[[nodiscard]] bool SuboptimalNeedsRecreate();
	void Destroy();
	void DrawOverlay(vk::CommandBuffer command, const Presenter::Layer& layer, vk::Rect2D target,
	                 vk::ImageView target_view, vk::AttachmentLoadOp load_op);
	bool EnsureFgUiImage();
	void ReleaseFgUiImage();
	bool EnsureShotBuffer();
	void ReleaseShotBuffer();

	WindowContext&   m_window;
	vk::SwapchainKHR m_handle = nullptr;
	vk::Format       m_format = vk::Format::eUndefined;
	std::atomic_bool m_hdr_supported {false};
	bool             m_hdr_requested = false;
	bool             m_hdr_active    = false;
	vk::Extent2D     m_extent {};
	// Drawable pixel size observed when this swapchain was created.
	vk::Extent2D                   m_window_extent {};
	std::vector<vk::Image>         m_images;
	std::vector<vk::ImageView>     m_image_views;
	std::vector<vk::Semaphore>     m_image_acquired;
	std::vector<uint64_t>          m_image_acquired_ticks;
	std::vector<vk::Semaphore>     m_render_complete;
	std::unique_ptr<SystemOverlay> m_system_overlay;
	vk::DescriptorSetLayout        m_overlay_descriptors = nullptr;
	vk::PipelineLayout             m_overlay_layout      = nullptr;
	vk::Pipeline                   m_overlay_pipeline    = nullptr;
	vk::Sampler                    m_overlay_sampler     = nullptr;
	PresentFilter                  m_filter;
	bool                           m_transfer_src        = false;
	vk::Buffer                     m_shot_buffer         = nullptr;
	vk::DeviceMemory               m_shot_memory         = nullptr;
	void*                          m_shot_mapped         = nullptr;
	vk::DeviceSize                 m_shot_size           = 0;
	bool                           m_fg_active           = false;
	bool                           m_dlssg_active        = false;
	VulkanImage                    m_fg_ui_image {};
	vk::ImageView                  m_fg_ui_view          = nullptr;
	bool                           m_fg_ui_has_content   = false;
	vk::Rect2D                     m_fg_target_rect {};
	uint32_t                       m_image_index         = static_cast<uint32_t>(-1);
	uint32_t                       m_frame_index         = 0;
	std::chrono::steady_clock::time_point m_last_suboptimal {};
};

struct Presenter::Impl {
	explicit Impl(WindowContext& owner)
	    : renderer(*owner.render_context), window(owner), swapchain(owner),
	      present_scheduler(renderer, owner.graphic_ctx), frames(owner, present_scheduler) {
		EXIT_IF(owner.render_context == nullptr);
		if (owner.graphic_ctx.present_queue) {
			present_scheduler.UseQueue(owner.graphic_ctx.present_queue,
			                           &owner.graphic_ctx.present_queue_mutex);
		}
		swapchain.Create();
		frames.Initialize(swapchain.ImageCount(), swapchain.Format());
	}

	void RecoverSwapchain(Swapchain::Status status) {
		LOGF("Recovering Vulkan swapchain%s\n",
		     status == Swapchain::Status::SurfaceLost ? " and surface" : "");
		Common::DebugCounters::Add(Common::DebugCounters::Counter::SwapchainRecreations);
		swapchain.Recreate(status == Swapchain::Status::SurfaceLost);
		frames.SetFormat(swapchain.Format());
	}

	Image& ResolveSurface(const ImageInfo& info) {
		TextureCache::ImageDesc desc {};
		desc.info                  = info;
		desc.view_info.format      = info.pixel_format;
		desc.view_info.type        = vk::ImageViewType::e2D;
		desc.view_info.aspect      = vk::ImageAspectFlagBits::eColor;
		desc.view_info.base_level  = 0;
		desc.view_info.level_count = 1;
		desc.view_info.base_layer  = 0;
		desc.view_info.layer_count = 1;
		desc.view_info.usage       = vk::ImageUsageFlagBits::eTransferSrc;
		desc.type                  = TextureCache::BindingType::VideoOut;

		auto&      cache      = renderer.GetTextureCache();
		const auto image_id   = cache.FindImage(desc);
		auto&      image      = cache.GetImage(image_id);
		image.usage.video_out = true;
		cache.UpdateImage(image_id);
		return image;
	}
	// new_frame is false when the last frame is shown again (the title counts only new ones).
	void Present(bool new_frame = true);

	RenderContext&        renderer;
	WindowContext&        window;
	Swapchain             swapchain;
	CommandScheduler      present_scheduler;
	FramePool             frames;
	Common::Mutex         present_mutex;
	std::array<Layer, 2>  layers {};
	std::atomic<uint64_t> presented_overlay_revision {0};
	// KYTY_DEBUG_AB_SHOTS: captures presented frames at -2 and +4 frames around each A/B flip.
	struct AbShotState {
		static constexpr int PreFlipLead   = 2;
		static constexpr int PostFlipDelay = 4;
		uint64_t frame_index        = 0;
		uint64_t flip_index         = 0;
		int      frames_until_flip  = -1;
		int      frames_until_after = -1;
		uint64_t pending_after_win  = 0;
		bool     last_ab_off        = false;
		bool     initialized        = false;
	};
	AbShotState ab_shots;
};

vk::SurfaceFormatKHR Swapchain::SelectFormat() {
	const auto& formats    = m_window.surface_capabilities.formats;
	auto&       graphics   = m_window.graphic_ctx;
	const auto  hdr_format = std::ranges::find_if(formats, [&](const auto& candidate) {
		return candidate.colorSpace == vk::ColorSpaceKHR::eHdr10St2084EXT &&
		       IsHdrSwapchainFormat(candidate.format) &&
		       static_cast<bool>(
		           graphics.GetFormatProperties(candidate.format).optimalTilingFeatures &
		           vk::FormatFeatureFlagBits::eBlitDst);
	});
	m_hdr_supported        = Config::HdrEnabled() && hdr_format != formats.end();
	m_hdr_active           = m_hdr_requested && IsHdrSupported();
	if (m_hdr_active) {
		return *hdr_format;
	}
	if (Config::HdrEnabled() && !IsHdrSupported()) {
		LOGF("HDR10 surface unavailable; using SDR output\n");
	}
	if (formats.size() == 1 && formats.front().format == vk::Format::eUndefined) {
		return {vk::Format::eR8G8B8A8Unorm, vk::ColorSpaceKHR::eSrgbNonlinear};
	}
	for (const auto& candidate: formats) {
		if (candidate.colorSpace != vk::ColorSpaceKHR::eSrgbNonlinear) {
			continue;
		}
		switch (candidate.format) {
			case vk::Format::eB8G8R8A8Unorm:
			case vk::Format::eR8G8B8A8Unorm: return candidate;
			default: break;
		}
	}
	EXIT("no supported UNORM swapchain format\n");
}

void Swapchain::Create() {
	auto& graphics = m_window.graphic_ctx;
	EXIT_IF(graphics.device == nullptr);
	EXIT_IF(m_window.surface == nullptr);

	// Capture the size before querying surface capabilities. If the window changes
	// during creation, the next presentation will detect the newer size.
	{
		Common::LockGuard lock(m_window.mutex);
		m_window_extent = {graphics.screen_width, graphics.screen_height};
	}
	EXIT_IF(m_window_extent.width == 0);
	EXIT_IF(m_window_extent.height == 0);
	m_window.RefreshSurfaceCapabilities();
	const auto& surface = m_window.surface_capabilities;
	EXIT_NOT_IMPLEMENTED(surface.formats.empty());

	m_extent = surface.capabilities.currentExtent;
	if (m_extent.width == std::numeric_limits<uint32_t>::max()) {
		m_extent.width =
		    std::clamp(m_window_extent.width, surface.capabilities.minImageExtent.width,
		               surface.capabilities.maxImageExtent.width);
		m_extent.height =
		    std::clamp(m_window_extent.height, surface.capabilities.minImageExtent.height,
		               surface.capabilities.maxImageExtent.height);
	}
	uint32_t image_count = surface.capabilities.minImageCount + 1;
	if (surface.capabilities.maxImageCount != 0) {
		image_count = std::min(image_count, surface.capabilities.maxImageCount);
	}
	const auto transform =
	    surface.capabilities.supportedTransforms & vk::SurfaceTransformFlagBitsKHR::eIdentity
	        ? vk::SurfaceTransformFlagBitsKHR::eIdentity
	        : surface.capabilities.currentTransform;
	const auto composite =
	    surface.capabilities.supportedCompositeAlpha & vk::CompositeAlphaFlagBitsKHR::eOpaque
	        ? vk::CompositeAlphaFlagBitsKHR::eOpaque
	        : vk::CompositeAlphaFlagBitsKHR::eInherit;

	const auto format = SelectFormat();
	m_format                      = format.format;
	const auto swapchain_features = graphics.GetFormatProperties(m_format).optimalTilingFeatures;
	if (!static_cast<bool>(swapchain_features & vk::FormatFeatureFlagBits::eBlitDst)) {
		EXIT("swapchain format cannot be a blit destination: format=%d\n",
		     static_cast<int>(m_format));
	}

	vk::SwapchainCreateInfoKHR create_info {};
	create_info.sType            = vk::StructureType::eSwapchainCreateInfoKHR;
	create_info.surface          = m_window.surface;
	create_info.minImageCount    = image_count;
	create_info.imageFormat      = format.format;
	create_info.imageColorSpace  = format.colorSpace;
	create_info.imageExtent      = m_extent;
	create_info.imageArrayLayers = 1;
	create_info.imageUsage =
	    vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferDst;
	m_transfer_src = false;
	// The second for UiKeep, which reads the finished picture back from the screen's image.
	if ((AbShotsEnabled() || ((FrameGen::Active() || Dlssg::FrameGenActive()) && UiKeep::Enabled())) &&
	    static_cast<bool>(surface.capabilities.supportedUsageFlags &
	                      vk::ImageUsageFlagBits::eTransferSrc)) {
		create_info.imageUsage |= vk::ImageUsageFlagBits::eTransferSrc;
		m_transfer_src = true;
	}
	create_info.imageSharingMode = vk::SharingMode::eExclusive;
	create_info.preTransform     = transform;
	create_info.compositeAlpha   = composite;
	switch (Config::GetPresentMode()) {
		case Config::PresentMode::Mailbox:
			// Tears on AMD's proprietary driver (RX 6700 XT, 26.11.2, player report), where Fifo does not. Its newer
			// versions have a mode that does the same without tearing (vulkanWindow.cpp, LatestReadyExtension).
			create_info.presentMode = graphics.fifo_latest_ready_enabled ? vk::PresentModeKHR::eFifoLatestReady
			                          : Portability::IsAmdProprietary()  ? vk::PresentModeKHR::eFifo
			                                                             : vk::PresentModeKHR::eMailbox;
			break;
		case Config::PresentMode::Immediate:
			create_info.presentMode = vk::PresentModeKHR::eImmediate;
			break;
		case Config::PresentMode::Fifo:
		default: create_info.presentMode = vk::PresentModeKHR::eFifo; break;
	}
	if (std::find(surface.present_modes.begin(), surface.present_modes.end(),
	              create_info.presentMode) == surface.present_modes.end()) {
		LOGF("warning: requested present mode is unavailable; falling back to Fifo\n");
		create_info.presentMode = vk::PresentModeKHR::eFifo;
	}
	std::string offered;
	for (const auto mode: surface.present_modes) {
		offered += " " + vk::to_string(mode);
	}
	std::printf("present mode: %s (offered:%s)\n", vk::to_string(create_info.presentMode).c_str(), offered.c_str());
	std::fflush(stdout);
	PerformanceOverlaySetPresentMode(create_info.presentMode);
	create_info.clipped = VK_TRUE;
	m_fg_active          = false;
	m_dlssg_active       = false;
	m_fg_ui_has_content  = false;
	if (Dlssg::Active()) {
		m_dlssg_active = Dlssg::CreateSwapchain(create_info, m_hdr_active, m_handle, m_images);
	} else if (FrameGen::Active()) {
		float display_refresh_hz = 0.0f;
		if (m_window.window != nullptr) {
			if (const SDL_DisplayID display = SDL_GetDisplayForWindow(m_window.window); display != 0) {
				if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display);
				    mode != nullptr && mode->refresh_rate > 0.0f) {
					display_refresh_hz = mode->refresh_rate;
				}
			}
		}
		m_fg_active = FrameGen::CreateSwapchain(create_info, m_hdr_active, display_refresh_hz,
		                                        m_handle, m_images);
		if (!m_fg_active) {
			ShowOffNotice(SwitchedOff::FrameGeneration);
		}
	}
	if (!m_fg_active && !m_dlssg_active) {
		RequireVulkanSuccess(graphics.device.createSwapchainKHR(&create_info, nullptr, &m_handle),
		                     "vkCreateSwapchainKHR");
		EXIT_IF(m_handle == nullptr);
		m_images = EnumerateVulkan<vk::Image>(
		    "vkGetSwapchainImagesKHR", [&](uint32_t* count, vk::Image* images) {
			    return graphics.device.getSwapchainImagesKHR(m_handle, count, images);
		    });
	}
	EXIT_IF(m_handle == nullptr);
	LOGF("Vulkan presentation: %s%s\n", m_hdr_active ? "HDR10 (PQ)" : "SDR",
	     m_dlssg_active
	         ? (Dlssg::FrameGenActive() ? " (NVIDIA DLSS-G swapchain)"
	                                    : " (NVIDIA Reflex swapchain)")
	         : (m_fg_active ? " (AMD FSR FG swapchain)" : ""));
	EXIT_NOT_IMPLEMENTED(m_images.empty());

	m_image_views.resize(m_images.size());
	for (size_t i = 0; i < m_images.size(); i++) {
		vk::ImageViewCreateInfo view {};
		view.sType                           = vk::StructureType::eImageViewCreateInfo;
		view.image                           = m_images[i];
		view.viewType                        = vk::ImageViewType::e2D;
		view.format                          = m_format;
		view.components                      = {};
		view.subresourceRange.aspectMask     = vk::ImageAspectFlagBits::eColor;
		view.subresourceRange.baseArrayLayer = 0;
		view.subresourceRange.baseMipLevel   = 0;
		view.subresourceRange.layerCount     = 1;
		view.subresourceRange.levelCount     = 1;
		RequireVulkanSuccess(graphics.device.createImageView(&view, nullptr, &m_image_views[i]),
		                     "vkCreateImageView");
		EXIT_IF(m_image_views[i] == nullptr);
	}

	vk::SemaphoreCreateInfo semaphore_info {};
	semaphore_info.sType = vk::StructureType::eSemaphoreCreateInfo;
	m_image_acquired.resize(m_images.size());
	m_image_acquired_ticks.assign(m_images.size(), 0);
	m_render_complete.resize(m_images.size());
	for (size_t i = 0; i < m_images.size(); i++) {
		RequireVulkanSuccess(
		    graphics.device.createSemaphore(&semaphore_info, nullptr, &m_image_acquired[i]),
		    "create swapchain image-acquired semaphore");
		RequireVulkanSuccess(
		    graphics.device.createSemaphore(&semaphore_info, nullptr, &m_render_complete[i]),
		    "create swapchain render-complete semaphore");
	}
	m_image_index = static_cast<uint32_t>(-1);
	m_frame_index = 0;
}

Swapchain::~Swapchain() {
	Destroy();
}

void Swapchain::Destroy() {
	if (m_handle == nullptr && m_image_acquired.empty() && m_render_complete.empty() &&
	    m_image_views.empty()) {
		return;
	}
	auto& graphics = m_window.graphic_ctx;

	{
		Common::LockGuard queue_lock(graphics.queue_mutex);
		RequireVulkanSuccess(graphics.queue.waitIdle(), "wait for swapchain queue");
	}
	if (graphics.present_queue) {
		Common::LockGuard queue_lock(graphics.present_queue_mutex);
		RequireVulkanSuccess(graphics.present_queue.waitIdle(), "wait for present queue");
	}
	if (m_system_overlay != nullptr) {
		m_system_overlay->ReleaseVulkan();
	}
	graphics.device.destroyPipeline(m_overlay_pipeline, nullptr);
	graphics.device.destroyPipelineLayout(m_overlay_layout, nullptr);
	graphics.device.destroyDescriptorSetLayout(m_overlay_descriptors, nullptr);
	graphics.device.destroySampler(m_overlay_sampler, nullptr);
	m_overlay_pipeline    = nullptr;
	m_overlay_layout      = nullptr;
	m_overlay_descriptors = nullptr;
	m_overlay_sampler     = nullptr;
	m_filter.Release(graphics.device);
	ReleaseShotBuffer();
	m_transfer_src = false;

	for (const auto semaphore: m_image_acquired) {
		if (semaphore != nullptr) {
			graphics.device.destroySemaphore(semaphore, nullptr);
		}
	}
	for (const auto semaphore: m_render_complete) {
		if (semaphore != nullptr) {
			graphics.device.destroySemaphore(semaphore, nullptr);
		}
	}
	for (const auto view: m_image_views) {
		if (view != nullptr) {
			graphics.device.destroyImageView(view, nullptr);
		}
	}
	if (m_handle != nullptr) {
		if (m_dlssg_active) {
			Dlssg::DestroySwapchain(m_handle);
		} else if (m_fg_active) {
			FrameGen::DestroySwapchain();
		} else {
			graphics.device.destroySwapchainKHR(m_handle, nullptr);
		}
	}
	UiKeep::Release();
	// After FrameGen::DestroySwapchain, which waits for AMD's presents on their own queue: they read
	// this UI image (1.3.5, AMD frame-generation crash, hole 2: it was freed before that wait).
	ReleaseFgUiImage();

	m_fg_active          = false;
	m_dlssg_active       = false;
	m_fg_ui_has_content  = false;
	m_fg_target_rect    = {};
	m_handle            = nullptr;
	m_format        = vk::Format::eUndefined;
	m_extent        = {};
	m_window_extent = {};
	m_image_index   = static_cast<uint32_t>(-1);
	m_frame_index   = 0;
	m_images.clear();
	m_image_views.clear();
	m_image_acquired.clear();
	m_image_acquired_ticks.clear();
	m_render_complete.clear();
}

void Swapchain::Recreate(bool surface_lost) {
	Destroy();
	if (surface_lost) {
#if defined(__APPLE__)
		// Surface recreation goes through SDL_Vulkan_CreateSurface, which touches the
		// window's view/layer and must run on the main thread on macOS.
		EXIT_IF(!SDL_RunOnMainThread(
		    [](void* window) { static_cast<WindowContext*>(window)->RecreateSurface(); }, &m_window,
		    true));
#else
		m_window.RecreateSurface();
#endif
	}
	Create();
}

bool Swapchain::NeedsResize() const {
	Common::LockGuard lock(m_window.mutex);
	return m_window_extent.width != m_window.graphic_ctx.screen_width ||
	       m_window_extent.height != m_window.graphic_ctx.screen_height;
}

// "Suboptimal" still shows the picture. A rebuild (a visible hitch) helps when the window changed size, or
// when something else changed once (HDR, the screen). Some drivers keep answering it after the rebuild:
// rebuilding on every frame would then stutter for good, so repeated answers for the same size are left alone.
bool Swapchain::SuboptimalNeedsRecreate() {
	vk::SurfaceCapabilitiesKHR capabilities {};
	if (m_window.graphic_ctx.physical_device.getSurfaceCapabilitiesKHR(
	        m_window.surface, &capabilities) != vk::Result::eSuccess) {
		return true;
	}
	const auto now    = std::chrono::steady_clock::now();
	const bool repeat = m_last_suboptimal != std::chrono::steady_clock::time_point {} &&
	                    now - m_last_suboptimal < std::chrono::seconds(5);
	m_last_suboptimal = now;
	if (capabilities.currentExtent.width != std::numeric_limits<uint32_t>::max() &&
	    capabilities.currentExtent != m_extent) {
		return true;
	}
	return !repeat;
}

Swapchain::Status Swapchain::AcquireNextImage(CommandScheduler& scheduler) {
	EXIT_IF(m_handle == nullptr || m_frame_index >= m_image_acquired.size());
	// Repeated frames can wrap the semaphore ring without acquiring a new source frame.
	// Wait for the submission that consumed this slot before signaling it again.
	scheduler.Wait(m_image_acquired_ticks[m_frame_index]);
	m_image_index     = static_cast<uint32_t>(-1);
	DrainStats::TraceQueue("acquire", m_frame_index);
	const auto result =
	    m_dlssg_active ? Dlssg::AcquireNextImage(m_handle, std::numeric_limits<uint64_t>::max(),
	                                             m_image_acquired[m_frame_index], m_image_index)
	    : m_fg_active  ? FrameGen::AcquireNextImage(m_handle, std::numeric_limits<uint64_t>::max(),
	                                                m_image_acquired[m_frame_index], m_image_index)
	                   : m_window.graphic_ctx.device.acquireNextImageKHR(
	                         m_handle, std::numeric_limits<uint64_t>::max(),
	                         m_image_acquired[m_frame_index], nullptr, &m_image_index);
	DrainStats::TraceQueue("acquired", m_image_index, static_cast<uint64_t>(static_cast<int64_t>(result)));
	switch (result) {
		case vk::Result::eSuccess: break;
		case vk::Result::eNotReady:
			LOGF("vkAcquireNextImageKHR returned vk::Result::eNotReady\n");
			return Status::Recreate;
		case vk::Result::eSuboptimalKHR:
			if (SuboptimalNeedsRecreate()) {
				LOGF("vkAcquireNextImageKHR returned vk::Result::eSuboptimalKHR\n");
				return Status::Recreate;
			}
			break;
		case vk::Result::eErrorOutOfDateKHR:
			LOGF("vkAcquireNextImageKHR returned vk::Result::eErrorOutOfDateKHR\n");
			return Status::Recreate;
		case vk::Result::eErrorUnknown:
			LOGF("vkAcquireNextImageKHR returned vk::Result::eErrorUnknown\n");
			return Status::Recreate;
		case vk::Result::eErrorSurfaceLostKHR:
			LOGF("vkAcquireNextImageKHR returned vk::Result::eErrorSurfaceLostKHR\n");
			return Status::SurfaceLost;
		default:
			ReportDeviceLoss(m_window.graphic_ctx, result);
			EXIT("vkAcquireNextImageKHR failed: %s\n", vk::to_string(result).c_str());
	}
	EXIT_IF(m_image_index >= m_images.size());
	return Status::Success;
}

bool Swapchain::PrepareSystemOverlay() {
	if (m_system_overlay == nullptr) {
		m_system_overlay = std::make_unique<SystemOverlay>(m_window.graphic_ctx);
	}
	return m_system_overlay->PrepareFrame(m_extent, m_format, ImageCount());
}

void Swapchain::DrawOverlay(vk::CommandBuffer command, const Presenter::Layer& layer,
                            vk::Rect2D target, vk::ImageView target_view,
                            vk::AttachmentLoadOp load_op) {
	auto device = m_window.graphic_ctx.device;
	if (m_overlay_pipeline == nullptr) {
		vk::SamplerCreateInfo sampler {};
		sampler.magFilter    = vk::Filter::eLinear;
		sampler.minFilter    = vk::Filter::eLinear;
		sampler.addressModeU = vk::SamplerAddressMode::eClampToEdge;
		sampler.addressModeV = vk::SamplerAddressMode::eClampToEdge;
		sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
		RequireVulkanSuccess(device.createSampler(&sampler, nullptr, &m_overlay_sampler),
		                     "create video-out overlay sampler");
		m_overlay_descriptors = CreatePushedSamplerLayout(device);
		const vk::PushConstantRange alpha {vk::ShaderStageFlagBits::eFragment, 0, sizeof(uint32_t)};
		vk::PipelineLayoutCreateInfo layout {};
		layout.setLayoutCount         = 1;
		layout.pSetLayouts            = &m_overlay_descriptors;
		layout.pushConstantRangeCount = 1;
		layout.pPushConstantRanges    = &alpha;
		RequireVulkanSuccess(device.createPipelineLayout(&layout, nullptr, &m_overlay_layout),
		                     "create video-out overlay pipeline layout");
		m_overlay_pipeline = CreateFullscreenPipeline(device, m_overlay_layout,
		                                              GPU_VIDEO_OUT_OVERLAY_SPV, m_format, true);
	}
	auto& frame = *layer.frame;
	if (frame.view == nullptr) {
		vk::ImageViewCreateInfo view {};
		view.image            = frame.image.image;
		view.viewType         = vk::ImageViewType::e2D;
		view.format           = frame.image.format;
		view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		RequireVulkanSuccess(device.createImageView(&view, nullptr, &frame.view),
		                     "create video-out overlay image view");
	}
	const vk::DescriptorImageInfo image {m_overlay_sampler, frame.view,
	                                     vk::ImageLayout::eShaderReadOnlyOptimal};
	vk::WriteDescriptorSet        write {};
	write.dstBinding      = 0;
	write.descriptorCount = 1;
	write.descriptorType  = vk::DescriptorType::eCombinedImageSampler;
	write.pImageInfo      = &image;
	PushEngineSet(command, vk::PipelineBindPoint::eGraphics, m_overlay_layout, {1, &write});
	const uint32_t flags = (layer.premultiplied_alpha ? 1u : 0u) |
	                       (m_hdr_active ? 2u : 0u) | (frame.hdr ? 4u : 0u) |
	                       (frame.image.format == vk::Format::eR16G16B16A16Sfloat ? 8u : 0u);
	command.pushConstants(m_overlay_layout, vk::ShaderStageFlagBits::eFragment, 0,
	                      sizeof(flags), &flags);
	command.bindPipeline(vk::PipelineBindPoint::eGraphics, m_overlay_pipeline);
	vk::RenderingAttachmentInfo attachment {};
	attachment.imageView        = target_view;
	attachment.imageLayout      = vk::ImageLayout::eColorAttachmentOptimal;
	attachment.loadOp           = load_op;
	attachment.storeOp          = vk::AttachmentStoreOp::eStore;
	attachment.clearValue.color = vk::ClearColorValue {std::array<float, 4> {0.0f, 0.0f, 0.0f, 0.0f}};
	vk::RenderingInfo rendering {};
	rendering.renderArea.extent    = m_extent;
	rendering.layerCount           = 1;
	rendering.colorAttachmentCount = 1;
	rendering.pColorAttachments    = &attachment;
	command.beginRendering(&rendering);
	DrainStats::NoteBarrier("begin-rendering present");
	// The overlay layer covers the same letterboxed rectangle as the frame.
	const vk::Viewport viewport {
	    static_cast<float>(target.offset.x),     static_cast<float>(target.offset.y),
	    static_cast<float>(target.extent.width), static_cast<float>(target.extent.height),
	    0.0f,                                    1.0f};
	const vk::Rect2D scissor = target;
	command.setViewport(0, 1, &viewport);
	command.setScissor(0, 1, &scissor);
	command.draw(3, 1, 0, 0);
	command.endRendering();
}

bool Swapchain::EnsureFgUiImage() {
	if (m_extent.width == 0 || m_extent.height == 0 || m_format == vk::Format::eUndefined) {
		return false;
	}
	if (m_fg_ui_image.image != nullptr && m_fg_ui_view != nullptr &&
	    m_fg_ui_image.extent.width == m_extent.width &&
	    m_fg_ui_image.extent.height == m_extent.height && m_fg_ui_image.format == m_format) {
		return true;
	}
	ReleaseFgUiImage();
	auto&               graphics = m_window.graphic_ctx;
	vk::ImageCreateInfo create {};
	create.sType         = vk::StructureType::eImageCreateInfo;
	create.imageType     = vk::ImageType::e2D;
	create.extent        = {m_extent.width, m_extent.height, 1};
	create.mipLevels     = 1;
	create.arrayLayers   = 1;
	create.format        = m_format;
	create.tiling        = vk::ImageTiling::eOptimal;
	create.initialLayout = vk::ImageLayout::eUndefined;
	create.usage         = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eSampled |
	                       vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst;
	create.sharingMode   = vk::SharingMode::eExclusive;
	create.samples       = vk::SampleCountFlagBits::e1;
	if (!graphics.CreateImage(create, m_fg_ui_image, CardMemory::Group::FrameGen)) {
		std::printf("FG: warning: could not allocate %ux%u UI texture; overlays will composite onto "
		            "the backbuffer\n",
		            m_extent.width, m_extent.height);
		std::fflush(stdout);
		return false;
	}
	vk::ImageViewCreateInfo view {};
	view.sType                           = vk::StructureType::eImageViewCreateInfo;
	view.image                           = m_fg_ui_image.image;
	view.viewType                        = vk::ImageViewType::e2D;
	view.format                          = m_format;
	view.subresourceRange.aspectMask     = vk::ImageAspectFlagBits::eColor;
	view.subresourceRange.baseArrayLayer = 0;
	view.subresourceRange.baseMipLevel   = 0;
	view.subresourceRange.layerCount     = 1;
	view.subresourceRange.levelCount     = 1;
	if (graphics.device.createImageView(&view, nullptr, &m_fg_ui_view) != vk::Result::eSuccess) {
		ReleaseFgUiImage();
		return false;
	}
	return true;
}

void Swapchain::ReleaseFgUiImage() {
	auto& graphics = m_window.graphic_ctx;
	if (m_fg_ui_view != nullptr) {
		graphics.device.destroyImageView(m_fg_ui_view, nullptr);
		m_fg_ui_view = nullptr;
	}
	if (m_fg_ui_image.image != nullptr) {
		graphics.DeleteImage(m_fg_ui_image);
	}
	m_fg_ui_has_content = false;
}

bool Swapchain::EnsureShotBuffer() {
	const vk::DeviceSize needed =
	    static_cast<vk::DeviceSize>(m_extent.width) * static_cast<vk::DeviceSize>(m_extent.height) * 4u;
	if (needed == 0) {
		return false;
	}
	if (m_shot_buffer != nullptr && m_shot_size >= needed) {
		return true;
	}
	ReleaseShotBuffer();
	auto&                graphics = m_window.graphic_ctx;
	vk::BufferCreateInfo info {};
	info.size        = needed;
	info.usage       = vk::BufferUsageFlagBits::eTransferDst;
	info.sharingMode = vk::SharingMode::eExclusive;
	if (graphics.device.createBuffer(&info, nullptr, &m_shot_buffer) != vk::Result::eSuccess) {
		return false;
	}
	const auto reqs  = graphics.device.getBufferMemoryRequirements(m_shot_buffer);
	const auto props = graphics.physical_device.getMemoryProperties();
	constexpr auto wanted =
	    vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent;
	uint32_t mem_type = UINT32_MAX;
	for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
		if ((reqs.memoryTypeBits & (1u << i)) != 0 &&
		    (props.memoryTypes[i].propertyFlags & wanted) == wanted) {
			mem_type = i;
			break;
		}
	}
	if (mem_type == UINT32_MAX) {
		ReleaseShotBuffer();
		return false;
	}
	vk::MemoryAllocateInfo alloc {};
	alloc.allocationSize  = reqs.size;
	alloc.memoryTypeIndex = mem_type;
	if (graphics.device.allocateMemory(&alloc, nullptr, &m_shot_memory) != vk::Result::eSuccess ||
	    graphics.device.bindBufferMemory(m_shot_buffer, m_shot_memory, 0) != vk::Result::eSuccess ||
	    graphics.device.mapMemory(m_shot_memory, 0, needed, {}, &m_shot_mapped) !=
	        vk::Result::eSuccess) {
		ReleaseShotBuffer();
		return false;
	}
	m_shot_size = needed;
	return true;
}

void Swapchain::ReleaseShotBuffer() {
	auto& graphics = m_window.graphic_ctx;
	if (m_shot_mapped != nullptr) {
		graphics.device.unmapMemory(m_shot_memory);
		m_shot_mapped = nullptr;
	}
	if (m_shot_buffer != nullptr) {
		graphics.device.destroyBuffer(m_shot_buffer, nullptr);
		m_shot_buffer = nullptr;
	}
	if (m_shot_memory != nullptr) {
		graphics.device.freeMemory(m_shot_memory, nullptr);
		m_shot_memory = nullptr;
	}
	m_shot_size = 0;
}

void Swapchain::SaveCapturedShot(const std::string& path) {
	if (m_shot_mapped == nullptr || m_extent.width == 0 || m_extent.height == 0) {
		return;
	}
	std::vector<uint8_t> rgb;
	if (!ConvertSwapchainToRgb(static_cast<const uint8_t*>(m_shot_mapped), m_extent.width,
	                           m_extent.height, m_format, rgb)) {
		std::printf("ab-shot: unsupported swapchain format %d\n", static_cast<int>(m_format));
		std::fflush(stdout);
		return;
	}
	std::error_code ec;
	std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
	if (WriteRgbPng(path, m_extent.width, m_extent.height, rgb.data())) {
		std::printf("ab-shot: %s (%ux%u)\n", path.c_str(), m_extent.width, m_extent.height);
	} else {
		std::printf("ab-shot: failed to write %s\n", path.c_str());
	}
	std::fflush(stdout);
}

void Swapchain::RecordPresentCommands(CommandBuffer& command, Presenter::Frame* source,
                                      const Presenter::Layer& overlay, bool draw_system_overlay,
                                      bool capture_shot, bool new_frame) {
	EXIT_IF(m_image_index >= m_images.size());
	auto       vk_command      = command.Handle();
	// The overlays bind their own graphics pipelines and dynamic state.
	command.InvalidateGraphicsState();
	const bool draw_overlay      = overlay.frame != nullptr;
	const bool draw_attachment   = draw_overlay || draw_system_overlay;
	const bool fg_separate_ui    = ((m_fg_active && FrameGen::SeparateOverlay()) || m_dlssg_active) &&
	                            draw_attachment && EnsureFgUiImage();
	// AMD's frame generation swapchain hands out images of its own, not the screen's: they go to it to be read
	// by shaders (gpuopen.com, FfxSwapchainReplacementFunctions: queuePresentKHR), never in the present layout.
	const auto present_layout =
	    m_fg_active ? vk::ImageLayout::eShaderReadOnlyOptimal : vk::ImageLayout::ePresentSrcKHR;
	const auto present_access = m_fg_active ? vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eTransferRead
	                                        : vk::AccessFlags {vk::AccessFlagBits::eMemoryRead};
	// AMD FG composites uiResource onto both real and generated frames; NVIDIA DLSS-G expects the
	// real swapchain backbuffer to carry the final composited UI while also receiving the UI
	// Color&Alpha tag for generated frames (ProgrammingGuideDLSS_G.md:268-269). The optional
	// HUD-less tag is not sent (cloud-40 review: its copy was recorded after the present barrier).
	const bool draw_on_swapchain = draw_attachment && (!fg_separate_ui || m_dlssg_active);
	const bool do_capture        = capture_shot && m_transfer_src && EnsureShotBuffer();
	if (source != nullptr) {
		source->Transit(vk_command, vk::ImageLayout::eTransferSrcOptimal,
		                vk::AccessFlagBits2::eTransferRead);
	}
	if (draw_overlay) {
		overlay.frame->Transit(vk_command, vk::ImageLayout::eShaderReadOnlyOptimal,
		                       vk::AccessFlagBits2::eShaderRead);
	}

	// A large frame shrinks through its mip chain first, so the final blit never skips source
	// texels (see PresentSourceLevel). Shrinking by less than 2x draws with PresentFilter.
	// The frame keeps its aspect ratio inside the window; the bars around it are black.
	vk::Rect2D target {{0, 0}, m_extent};
	if (source != nullptr) {
		target = PresentRect({source->image.extent.width, source->image.extent.height}, m_extent);
	} else if (draw_overlay) {
		target = PresentRect(
		    {overlay.frame->image.extent.width, overlay.frame->image.extent.height}, m_extent);
	}
	m_fg_target_rect          = target;
	if (m_fg_active) {
		FrameGen::PrepareShown(vk_command, source != nullptr ? source->capture_id : 0, target, new_frame);
	}
	const bool   bars         = target.offset.x != 0 || target.offset.y != 0;
	// One log line per change of the shown rectangle (window resized, frame size changed).
	static vk::Rect2D   logged_target {};
	static vk::Extent2D logged_window {};
	if (target.offset.x != logged_target.offset.x || target.offset.y != logged_target.offset.y ||
	    target.extent.width != logged_target.extent.width ||
	    target.extent.height != logged_target.extent.height ||
	    m_extent.width != logged_window.width || m_extent.height != logged_window.height) {
		logged_target = target;
		logged_window = m_extent;
		// printf, not LOGF: the test runs silence the log; flushed so a redirected stdout shows it.
		KYTY_INTERNAL_PRINTF("Presentation: frame shown at %ux%u offset (%d,%d) in the %ux%u window%s\n",
		                     target.extent.width, target.extent.height, target.offset.x,
		                     target.offset.y, m_extent.width, m_extent.height,
		                     bars ? " (black bars)" : "");
		std::fflush(stdout);
	}
	uint32_t     source_level = 0;
	vk::Extent2D blit_extent {};
	bool         filtered = false;
	bool         fxaa     = false;
	if (source != nullptr) {
		const vk::Extent2D source_extent {source->image.extent.width, source->image.extent.height};
		source_level = PresentSourceLevel(source_extent, target.extent, source->image.mip_levels);
		RecordPresentDownscale(vk_command, source->image.image, source_extent, source_level);
		blit_extent = MipExtent(source_extent, source_level);
		// FXAA draws every frame through the filter, at any scale the filter takes.
		fxaa        = Config::FxaaEnabled() && blit_extent.width <= 2u * target.extent.width &&
		              blit_extent.height <= 2u * target.extent.height;
		filtered    = fxaa || PresentNeedsFilter(blit_extent, target.extent);
		if (filtered) {
			if (source->mips_view == nullptr) {
				vk::ImageViewCreateInfo view {};
				view.image            = source->image.image;
				view.viewType         = vk::ImageViewType::e2D;
				view.format           = source->image.format;
				view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0,
				                         source->image.mip_levels, 0, 1};
				RequireVulkanSuccess(
				    m_window.graphic_ctx.device.createImageView(&view, nullptr, &source->mips_view),
				    "create presentation source view");
			}
			source->Transit(vk_command, vk::ImageLayout::eShaderReadOnlyOptimal,
			                vk::AccessFlagBits2::eShaderRead);
		}
	}

	vk::ImageMemoryBarrier to_transfer {};
	to_transfer.sType = vk::StructureType::eImageMemoryBarrier;
	to_transfer.dstAccessMask =
	    filtered ? vk::AccessFlagBits::eColorAttachmentWrite : vk::AccessFlagBits::eTransferWrite;
	to_transfer.oldLayout = vk::ImageLayout::eUndefined;
	to_transfer.newLayout =
	    filtered ? vk::ImageLayout::eColorAttachmentOptimal : vk::ImageLayout::eTransferDstOptimal;
	to_transfer.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
	to_transfer.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
	to_transfer.image                           = m_images[m_image_index];
	to_transfer.subresourceRange.aspectMask     = vk::ImageAspectFlagBits::eColor;
	to_transfer.subresourceRange.baseMipLevel   = 0;
	to_transfer.subresourceRange.levelCount     = 1;
	to_transfer.subresourceRange.baseArrayLayer = 0;
	to_transfer.subresourceRange.layerCount     = 1;
	// Match the acquire wait stage so the layout transition cannot precede acquisition.
	const auto write_stage = filtered ? vk::PipelineStageFlagBits::eColorAttachmentOutput
	                                  : vk::PipelineStageFlagBits::eTransfer;
	DrainStats::NoteBarrier("present swapchain", vk::PipelineStageFlagBits::eTransfer, write_stage);
	vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, write_stage,
	                           vk::DependencyFlags {}, 0, nullptr, 0, nullptr, 1, &to_transfer);

	if (filtered) {
		m_filter.Record(m_window.graphic_ctx.device, vk_command, source->mips_view, source_level,
		                blit_extent, m_image_views[m_image_index], m_format, m_extent, target,
		                fxaa);
	} else if (source != nullptr) {
		if (bars) {
			// Black bars, then the frame; the barrier orders the two transfer writes.
			const vk::ClearColorValue black {};
			vk_command.clearColorImage(m_images[m_image_index],
			                           vk::ImageLayout::eTransferDstOptimal, &black, 1,
			                           &to_transfer.subresourceRange);
			vk::ImageMemoryBarrier cleared = to_transfer;
			cleared.srcAccessMask          = vk::AccessFlagBits::eTransferWrite;
			cleared.dstAccessMask          = vk::AccessFlagBits::eTransferWrite;
			cleared.oldLayout              = vk::ImageLayout::eTransferDstOptimal;
			cleared.newLayout              = vk::ImageLayout::eTransferDstOptimal;
			DrainStats::NoteBarrier("present swapchain", vk::PipelineStageFlagBits::eTransfer,
			                        vk::PipelineStageFlagBits::eTransfer);
			vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
			                           vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlags {},
			                           0, nullptr, 0, nullptr, 1, &cleared);
		}
		vk::ImageBlit region {};
		region.srcSubresource.aspectMask     = vk::ImageAspectFlagBits::eColor;
		region.srcSubresource.mipLevel       = source_level;
		region.srcSubresource.baseArrayLayer = 0;
		region.srcSubresource.layerCount     = 1;
		region.srcOffsets[1].x               = static_cast<int>(blit_extent.width);
		region.srcOffsets[1].y               = static_cast<int>(blit_extent.height);
		region.srcOffsets[1].z               = 1;
		region.dstSubresource.aspectMask     = vk::ImageAspectFlagBits::eColor;
		region.dstSubresource.mipLevel       = 0;
		region.dstSubresource.baseArrayLayer = 0;
		region.dstSubresource.layerCount     = 1;
		region.dstOffsets[0].x               = target.offset.x;
		region.dstOffsets[0].y               = target.offset.y;
		region.dstOffsets[1].x = target.offset.x + static_cast<int>(target.extent.width);
		region.dstOffsets[1].y = target.offset.y + static_cast<int>(target.extent.height);
		region.dstOffsets[1].z = 1;
		vk_command.blitImage(source->image.image, vk::ImageLayout::eTransferSrcOptimal,
		                     m_images[m_image_index], vk::ImageLayout::eTransferDstOptimal, 1,
		                     &region, vk::Filter::eLinear);
	} else {
		const vk::ClearColorValue black {};
		vk_command.clearColorImage(m_images[m_image_index], vk::ImageLayout::eTransferDstOptimal,
		                           &black, 1, &to_transfer.subresourceRange);
	}

	auto picture_stage  = write_stage;
	auto picture_access = filtered ? vk::AccessFlagBits::eColorAttachmentWrite : vk::AccessFlagBits::eTransferWrite;
	auto picture_layout = to_transfer.newLayout;
	// The menus and the HUD stay out of the frame that frame generation makes next (uiKeep.h). They are looked for
	// in the screen's image, which is in eTransferSrcOptimal afterwards.
	const bool keep_ui = (m_fg_active || (m_dlssg_active && Dlssg::FrameGenActive())) && new_frame;
	const auto motion  = keep_ui && source != nullptr && m_transfer_src && UiKeep::Enabled()
	                         ? FrameGen::ShownMotion(source->capture_id)
	                         : UiKeep::Motion {};
	if (keep_ui && motion.view == nullptr) {
		UiKeep::Forget();
	}
	const auto find_ui = [&](vk::PipelineStageFlags stage, vk::AccessFlags access, vk::ImageLayout layout) {
		vk::ImageMemoryBarrier to_read = to_transfer;
		to_read.srcAccessMask          = access;
		to_read.dstAccessMask          = vk::AccessFlagBits::eTransferRead;
		to_read.oldLayout              = layout;
		to_read.newLayout              = vk::ImageLayout::eTransferSrcOptimal;
		DrainStats::NoteBarrier("present swapchain", stage, vk::PipelineStageFlagBits::eTransfer);
		vk_command.pipelineBarrier(stage, vk::PipelineStageFlagBits::eTransfer, vk::DependencyFlags {}, 0, nullptr, 0,
		                           nullptr, 1, &to_read);
		return UiKeep::Find(m_window.graphic_ctx, vk_command, m_images[m_image_index], m_format, m_extent, target,
		                    motion);
	};
	// NVIDIA's code gets our own overlays by themselves, so there the game's picture is searched before they come
	// over it. For AMD they are part of the picture, and it is searched at the end.
	bool ui_layer = false;
	if (m_dlssg_active && motion.view != nullptr) {
		ui_layer       = find_ui(picture_stage, picture_access, picture_layout) && EnsureFgUiImage();
		picture_stage  = vk::PipelineStageFlagBits::eTransfer;
		picture_access = vk::AccessFlagBits::eTransferRead;
		picture_layout = vk::ImageLayout::eTransferSrcOptimal;
	}

	vk::ImageMemoryBarrier to_present {};
	to_present.sType               = vk::StructureType::eImageMemoryBarrier;
	to_present.srcAccessMask       = picture_access;
	to_present.dstAccessMask =
	    draw_on_swapchain
	        ? (vk::AccessFlagBits::eColorAttachmentRead | vk::AccessFlagBits::eColorAttachmentWrite)
	        : (do_capture ? vk::AccessFlags {vk::AccessFlagBits::eTransferRead} : present_access);
	to_present.oldLayout = picture_layout;
	to_present.newLayout =
	    draw_on_swapchain
	        ? vk::ImageLayout::eColorAttachmentOptimal
	        : (do_capture ? vk::ImageLayout::eTransferSrcOptimal : present_layout);
	to_present.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	to_present.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	to_present.image               = m_images[m_image_index];
	to_present.subresourceRange.aspectMask     = vk::ImageAspectFlagBits::eColor;
	to_present.subresourceRange.baseMipLevel   = 0;
	to_present.subresourceRange.levelCount     = 1;
	to_present.subresourceRange.baseArrayLayer = 0;
	to_present.subresourceRange.layerCount     = 1;
	const auto next_stage =
	    draw_on_swapchain
	        ? vk::PipelineStageFlagBits::eColorAttachmentOutput
	        : (do_capture ? vk::PipelineStageFlagBits::eTransfer
	                      : vk::PipelineStageFlagBits::eAllCommands);
	DrainStats::NoteBarrier("present swapchain", picture_stage, next_stage);
	vk_command.pipelineBarrier(picture_stage, next_stage, vk::DependencyFlagBits::eByRegion, 0,
	                           nullptr, 0, nullptr, 1, &to_present);
	if (draw_on_swapchain) {
		if (draw_overlay) {
			DrawOverlay(vk_command, overlay, target, m_image_views[m_image_index],
			            vk::AttachmentLoadOp::eLoad);
			if (draw_system_overlay) {
				to_present.srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite;
				to_present.oldLayout     = vk::ImageLayout::eColorAttachmentOptimal;
				DrainStats::NoteBarrier("present swapchain", vk::PipelineStageFlagBits::eColorAttachmentOutput,
				                        vk::PipelineStageFlagBits::eColorAttachmentOutput);
				vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
				                           vk::PipelineStageFlagBits::eColorAttachmentOutput,
				                           vk::DependencyFlagBits::eByRegion, 0, nullptr, 0,
				                           nullptr, 1, &to_present);
			}
		}
		if (draw_system_overlay) {
			m_system_overlay->Record(vk_command, m_image_views[m_image_index]);
		}
		to_present.srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite;
		to_present.dstAccessMask =
		    do_capture ? vk::AccessFlags {vk::AccessFlagBits::eTransferRead} : present_access;
		to_present.oldLayout = vk::ImageLayout::eColorAttachmentOptimal;
		to_present.newLayout =
		    do_capture ? vk::ImageLayout::eTransferSrcOptimal : present_layout;
		const auto post_draw_stage =
		    do_capture ? vk::PipelineStageFlagBits::eTransfer
		               : vk::PipelineStageFlagBits::eAllCommands;
		DrainStats::NoteBarrier("present swapchain", vk::PipelineStageFlagBits::eColorAttachmentOutput,
		                        post_draw_stage);
		vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput, post_draw_stage,
		                           vk::DependencyFlagBits::eByRegion, 0, nullptr, 0, nullptr, 1,
		                           &to_present);
	}
	// When FSR 3.1 Frame Generation is active, composite VideoOut overlay (layers[1]) and
	// SystemOverlay into a dedicated premultiplied-alpha UI texture cleared to {0,0,0,0},
	// then pass it to AMD's swapchain via RegisterUiResourceVK so overlays stay sharp on both
	// real and generated frames. For NVIDIA the game's own menus and HUD come first in it (ui_layer).
	if (fg_separate_ui || ui_layer) {
		vk::ImageMemoryBarrier ui_barrier {};
		ui_barrier.sType                           = vk::StructureType::eImageMemoryBarrier;
		ui_barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
		ui_barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
		ui_barrier.image                           = m_fg_ui_image.image;
		ui_barrier.subresourceRange.aspectMask     = vk::ImageAspectFlagBits::eColor;
		ui_barrier.subresourceRange.baseMipLevel   = 0;
		ui_barrier.subresourceRange.levelCount     = 1;
		ui_barrier.subresourceRange.baseArrayLayer = 0;
		ui_barrier.subresourceRange.layerCount     = 1;
		if (ui_layer) {
			ui_barrier.srcAccessMask = {};
			ui_barrier.dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite;
			ui_barrier.oldLayout     = vk::ImageLayout::eUndefined;
			ui_barrier.newLayout     = vk::ImageLayout::eColorAttachmentOptimal;
			vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe,
			                           vk::PipelineStageFlagBits::eColorAttachmentOutput, {}, 0, nullptr, 0, nullptr,
			                           1, &ui_barrier);
			ui_layer = UiKeep::Layer(vk_command, m_fg_ui_view, m_format);
		}
		if (ui_layer) {
			const auto over = [&] {
				ui_barrier.srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite;
				ui_barrier.dstAccessMask =
				    vk::AccessFlagBits::eColorAttachmentRead | vk::AccessFlagBits::eColorAttachmentWrite;
				ui_barrier.oldLayout = vk::ImageLayout::eColorAttachmentOptimal;
				ui_barrier.newLayout = vk::ImageLayout::eColorAttachmentOptimal;
				vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
				                           vk::PipelineStageFlagBits::eColorAttachmentOutput,
				                           vk::DependencyFlagBits::eByRegion, 0, nullptr, 0, nullptr, 1, &ui_barrier);
			};
			if (draw_overlay) {
				over();
				DrawOverlay(vk_command, overlay, target, m_fg_ui_view, vk::AttachmentLoadOp::eLoad);
			}
			if (draw_system_overlay) {
				over();
				m_system_overlay->Record(vk_command, m_fg_ui_view);
			}
		} else if (draw_overlay) {
			ui_barrier.srcAccessMask = {};
			ui_barrier.dstAccessMask = vk::AccessFlagBits::eColorAttachmentWrite;
			ui_barrier.oldLayout     = vk::ImageLayout::eUndefined;
			ui_barrier.newLayout     = vk::ImageLayout::eColorAttachmentOptimal;
			vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe,
			                           vk::PipelineStageFlagBits::eColorAttachmentOutput, {}, 0,
			                           nullptr, 0, nullptr, 1, &ui_barrier);
			DrawOverlay(vk_command, overlay, target, m_fg_ui_view, vk::AttachmentLoadOp::eClear);
			if (draw_system_overlay) {
				ui_barrier.srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite;
				ui_barrier.dstAccessMask = vk::AccessFlagBits::eColorAttachmentRead |
				                           vk::AccessFlagBits::eColorAttachmentWrite;
				ui_barrier.oldLayout     = vk::ImageLayout::eColorAttachmentOptimal;
				ui_barrier.newLayout     = vk::ImageLayout::eColorAttachmentOptimal;
				vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
				                           vk::PipelineStageFlagBits::eColorAttachmentOutput,
				                           vk::DependencyFlagBits::eByRegion, 0, nullptr, 0,
				                           nullptr, 1, &ui_barrier);
				m_system_overlay->Record(vk_command, m_fg_ui_view);
			}
		} else {
			// SystemOverlay uses eLoad; clear the UI texture to transparent black first.
			ui_barrier.srcAccessMask = {};
			ui_barrier.dstAccessMask = vk::AccessFlagBits::eTransferWrite;
			ui_barrier.oldLayout     = vk::ImageLayout::eUndefined;
			ui_barrier.newLayout     = vk::ImageLayout::eTransferDstOptimal;
			vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eTopOfPipe,
			                           vk::PipelineStageFlagBits::eTransfer, {}, 0, nullptr, 0,
			                           nullptr, 1, &ui_barrier);
			const vk::ClearColorValue transparent {std::array<float, 4> {0.0f, 0.0f, 0.0f, 0.0f}};
			vk_command.clearColorImage(m_fg_ui_image.image, vk::ImageLayout::eTransferDstOptimal,
			                           &transparent, 1, &ui_barrier.subresourceRange);
			ui_barrier.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
			ui_barrier.dstAccessMask = vk::AccessFlagBits::eColorAttachmentRead |
			                           vk::AccessFlagBits::eColorAttachmentWrite;
			ui_barrier.oldLayout     = vk::ImageLayout::eTransferDstOptimal;
			ui_barrier.newLayout     = vk::ImageLayout::eColorAttachmentOptimal;
			vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer,
			                           vk::PipelineStageFlagBits::eColorAttachmentOutput, {}, 0,
			                           nullptr, 0, nullptr, 1, &ui_barrier);
			m_system_overlay->Record(vk_command, m_fg_ui_view);
		}
		ui_barrier.srcAccessMask = vk::AccessFlagBits::eColorAttachmentWrite;
		ui_barrier.dstAccessMask = vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eTransferRead;
		ui_barrier.oldLayout     = vk::ImageLayout::eColorAttachmentOptimal;
		ui_barrier.newLayout     = vk::ImageLayout::eShaderReadOnlyOptimal;
		vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eColorAttachmentOutput,
		                           vk::PipelineStageFlagBits::eComputeShader |
		                               vk::PipelineStageFlagBits::eFragmentShader |
		                               vk::PipelineStageFlagBits::eTransfer,
		                           {}, 0, nullptr, 0, nullptr, 1, &ui_barrier);
		m_fg_ui_has_content = true;
	} else {
		m_fg_ui_has_content = false;
	}
	if (do_capture) {
		vk::BufferImageCopy region {};
		region.imageSubresource.aspectMask = vk::ImageAspectFlagBits::eColor;
		region.imageSubresource.layerCount = 1;
		region.imageExtent                 = {m_extent.width, m_extent.height, 1};
		vk_command.copyImageToBuffer(m_images[m_image_index],
		                             vk::ImageLayout::eTransferSrcOptimal, m_shot_buffer, 1,
		                             &region);
		to_present.srcAccessMask = vk::AccessFlagBits::eTransferRead;
		to_present.dstAccessMask = present_access;
		to_present.oldLayout     = vk::ImageLayout::eTransferSrcOptimal;
		to_present.newLayout     = present_layout;
		vk::BufferMemoryBarrier host_barrier {};
		host_barrier.srcAccessMask       = vk::AccessFlagBits::eTransferWrite;
		host_barrier.dstAccessMask       = vk::AccessFlagBits::eHostRead;
		host_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		host_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		host_barrier.buffer              = m_shot_buffer;
		host_barrier.size                = m_shot_size;
		vk_command.pipelineBarrier(
		    vk::PipelineStageFlagBits::eTransfer,
		    vk::PipelineStageFlagBits::eAllCommands | vk::PipelineStageFlagBits::eHost, {}, 0,
		    nullptr, 1, &host_barrier, 1, &to_present);
	}
	if (m_fg_active && motion.view != nullptr) {
		(void)find_ui(vk::PipelineStageFlagBits::eAllCommands, vk::AccessFlagBits::eMemoryWrite, present_layout);
		vk::ImageMemoryBarrier back = to_transfer;
		back.srcAccessMask          = {};
		back.dstAccessMask          = present_access;
		back.oldLayout              = vk::ImageLayout::eTransferSrcOptimal;
		back.newLayout              = present_layout;
		vk_command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eAllCommands,
		                           vk::DependencyFlags {}, 0, nullptr, 0, nullptr, 1, &back);
	}
}

uint64_t Swapchain::Submit(CommandScheduler& scheduler) {
	EXIT_IF(m_frame_index >= m_image_acquired.size() || m_image_index >= m_render_complete.size());
	SubmitInfo submit;
	submit.AddWait(m_image_acquired[m_frame_index], 1, vk::PipelineStageFlagBits::eTransfer);
	DrainStats::TraceQueue("swap-submit(waits acquire)", m_frame_index, m_image_index);
	submit.AddSignal(m_render_complete[m_image_index]);
	if (m_window.graphic_ctx.present_queue) {
		// KYTY_PRESENT_OWN_QUEUE: the frames were written on the game queue, and a flip is presented
		// only once its tick completed; waiting for the completed value makes those writes visible here.
		auto& game = scheduler.Context().GetCommandScheduler().GetMasterSemaphore();
		if (const uint64_t done = game.KnownGpuTick(); done != 0) {
			submit.AddWait(game.Handle(), done);
		}
	}
	const auto tick                       = scheduler.Submit(submit);
	m_image_acquired_ticks[m_frame_index] = tick;
	return tick;
}

Swapchain::Status Swapchain::Present(bool new_frame) {
	EXIT_IF(m_image_index >= m_render_complete.size());
	const auto ready = m_render_complete[m_image_index];

	m_window.graphic_ctx.presented_frames.fetch_add(1, std::memory_order_relaxed);
	vk::Result result;
	if (m_dlssg_active) {
		DrainStats::ReasonScope reason(DrainStats::Reason::PresentFrame);
		if (Dlssg::FrameGenActive()) {
			Dlssg::Resource        ui_res {};
			const Dlssg::Resource* ui_ptr = nullptr;
			if (m_fg_ui_has_content && m_fg_ui_image.image != nullptr) {
				ui_res.image  = static_cast<VkImage>(m_fg_ui_image.image);
				ui_res.view   = static_cast<VkImageView>(m_fg_ui_view);
				ui_res.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
				ui_res.format = static_cast<VkFormat>(m_fg_ui_image.format);
				ui_res.usage  = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
				                VK_IMAGE_USAGE_SAMPLED_BIT;
				ui_res.width  = m_fg_ui_image.extent.width;
				ui_res.height = m_fg_ui_image.extent.height;
				ui_ptr        = &ui_res;
			}
			Dlssg::SetPresentOverlayResources(nullptr, ui_ptr, m_fg_target_rect);
		}
		result = Dlssg::Present(m_handle, m_image_index, ready, new_frame);
	} else if (m_fg_active) {
		// Do NOT hold graphics.queue_mutex here: AMD's proxy present submits on gameQueue via our
		// submitFunc callback, which locks graphics.queue_mutex internally.
		DrainStats::ReasonScope reason(DrainStats::Reason::PresentFrame);
		FrameGen::Image         ui_image {};
		const FrameGen::Image*  ui_ptr = nullptr;
		if (m_fg_ui_has_content && m_fg_ui_image.image != nullptr) {
			ui_image.image  = static_cast<VkImage>(m_fg_ui_image.image);
			ui_image.format = static_cast<VkFormat>(m_fg_ui_image.format);
			ui_image.width  = m_fg_ui_image.extent.width;
			ui_image.height = m_fg_ui_image.extent.height;
			ui_ptr          = &ui_image;
		}
		result = FrameGen::Present(m_handle, m_image_index, ready, ui_ptr, new_frame);
	} else {
		vk::PresentInfoKHR present {};
		present.sType              = vk::StructureType::ePresentInfoKHR;
		present.swapchainCount     = 1;
		present.pSwapchains        = &m_handle;
		present.pImageIndices      = &m_image_index;
		present.pWaitSemaphores    = &ready;
		present.waitSemaphoreCount = 1;
		DrainStats::ReasonScope reason(DrainStats::Reason::PresentFrame);
		DrainStats::WaitTimer   held(DrainStats::Kind::Submit);
		auto& graphics = m_window.graphic_ctx;
		AntiLag::MarkPresent();
		Common::LockGuard       lock(graphics.present_queue ? graphics.present_queue_mutex
		                                                    : graphics.queue_mutex);
		DrainStats::TraceQueue("present", m_image_index);
		result         = (graphics.present_queue ? graphics.present_queue : graphics.queue).presentKHR(&present);
		DrainStats::TraceQueue("presented", m_image_index, static_cast<uint64_t>(static_cast<int64_t>(result)));
	}
	if (new_frame && Common::Latency::Enabled()) {
		// (Suboptimal: the picture was taken, also where the swapchain is made anew below and gets it again.)
		shown.Presented(result == vk::Result::eSuccess || result == vk::Result::eSuboptimalKHR);
	}
	switch (result) {
		case vk::Result::eSuccess: break;
		case vk::Result::eSuboptimalKHR:
			if (SuboptimalNeedsRecreate()) {
				LOGF("vkQueuePresentKHR returned vk::Result::eSuboptimalKHR\n");
				return Status::Recreate;
			}
			break;
		case vk::Result::eErrorOutOfDateKHR:
			LOGF("vkQueuePresentKHR returned vk::Result::eErrorOutOfDateKHR\n");
			return Status::Recreate;
		case vk::Result::eErrorSurfaceLostKHR:
			LOGF("vkQueuePresentKHR returned vk::Result::eErrorSurfaceLostKHR\n");
			return Status::SurfaceLost;
		default:
			ReportDeviceLoss(m_window.graphic_ctx, result);
			EXIT("vkQueuePresentKHR failed: %s\n", vk::to_string(result).c_str());
	}
	m_frame_index = (m_frame_index + 1u) % static_cast<uint32_t>(m_images.size());
	return Status::Success;
}

Presenter::Presenter(WindowContext& window): m_impl(std::make_unique<Impl>(window)) {}

Presenter::~Presenter() = default;

Presenter::Frame& Presenter::PrepareFrame(CommandBuffer& buffer, const ImageInfo& info, bool hdr) {
	KYTY_PROFILER_FUNCTION();
	EXIT_IF(buffer.IsInvalid());
	auto frame_format = info.pixel_format;
	switch (frame_format) {
		case vk::Format::eR8G8B8A8Srgb: frame_format = vk::Format::eR8G8B8A8Unorm; break;
		case vk::Format::eB8G8R8A8Srgb: frame_format = vk::Format::eB8G8R8A8Unorm; break;
		default: break;
	}
	auto* frame = m_impl->frames.Acquire({info.extent.width, info.extent.height}, frame_format);
	frame->hdr   = hdr;
	frame->blank = false;
	frame->capture_id = FrameGen::EndFrame();
	// (Counted while it waits and holds: KYTY_FORK_DRAWS opens no window meanwhile.)
	const RenderLockWaiter render_lock_waiter;
	Common::LockGuard render_lock(m_impl->renderer.GetMutex());
	const GtWhere::RenderLockTaken render_lock_taken;
	auto&             image = m_impl->ResolveSurface(info);
	if (image.backing.format == vk::Format::eUndefined) {
		EXIT("unsupported presentation source, image=%p\n", static_cast<const void*>(&image));
	}
	frame->Configure(m_impl->window.graphic_ctx,
	                 {image.backing.extent.width, image.backing.extent.height}, frame_format);
	frame->CopyFrom(buffer, image);
	return *frame;
}

Presenter::Frame& Presenter::PrepareBlankFrame(uint32_t width, uint32_t height, bool opaque,
                                               CommandBuffer* producer) {
	KYTY_PROFILER_FUNCTION();
	auto              format = m_impl->frames.GetFormat();
	auto*             frame  = m_impl->frames.Acquire({width, height}, format);
	frame->hdr   = false;
	frame->blank = true;
	frame->capture_id = 0;
	// (Counted while it waits and holds: KYTY_FORK_DRAWS opens no window meanwhile.)
	const RenderLockWaiter render_lock_waiter;
	Common::LockGuard render_lock(m_impl->renderer.GetMutex());
	const GtWhere::RenderLockTaken render_lock_taken;
	frame->Configure(m_impl->window.graphic_ctx, {width, height}, format);
	vk::ClearColorValue clear {};
	clear.float32[3] = opaque ? 1.0f : 0.0f;
	if (producer != nullptr) {
		EXIT_IF(producer->IsInvalid());
		frame->Clear(*producer, clear);
	} else {
		auto& command = m_impl->present_scheduler.BeginCommand();
		frame->Clear(command, clear);
		frame->present_tick = m_impl->present_scheduler.Submit();
	}
	return *frame;
}

bool Presenter::PresentLastFrame() {
	Common::LockGuard lock(m_impl->present_mutex);
	if (m_impl->layers[0].frame == nullptr && m_impl->layers[1].frame == nullptr) {
		return false;
	}
	m_impl->Present(false);
	return true;
}

bool Presenter::IsGuestPaused() const noexcept {
	return m_impl->window.loop.paused.load(std::memory_order_acquire);
}

bool Presenter::IsHdrSupported() const noexcept {
	return m_impl->swapchain.IsHdrSupported();
}

bool Presenter::NeedsSystemOverlayRefresh() const noexcept {
	const auto visual = GetSystemOverlayVisualState();
	return visual.interactive ||
	       visual.revision != m_impl->presented_overlay_revision.load(std::memory_order_acquire);
}

RenderContext& Presenter::Renderer() const noexcept {
	return m_impl->renderer;
}

void Presenter::Present(Frame& frame) {
	const Layer layer {&frame, 0, false};
	Present(std::span(&layer, 1));
}

uint64_t Presenter::Present(std::span<const Layer> layers) {
	Common::LockGuard lock(m_impl->present_mutex);
	for (const auto& layer: layers) {
		EXIT_IF(layer.bus < 0 || layer.bus >= static_cast<int>(m_impl->layers.size()));
		m_impl->frames.ValidateForPresent(layer.frame);
		auto& previous = m_impl->layers[layer.bus];
		if (previous.frame != nullptr) {
			m_impl->frames.Release(previous.frame);
		}
		previous = layer;
	}
	m_impl->swapchain.shown.Reset();
	m_impl->Present();
	return m_impl->swapchain.shown.Ns();
}

void Presenter::ClearLayer(int bus) {
	if (static_cast<size_t>(bus) >= m_impl->layers.size()) {
		return;
	}
	Common::LockGuard lock(m_impl->present_mutex);
	auto& layer = m_impl->layers[bus];
	if (layer.frame != nullptr) {
		m_impl->frames.Release(layer.frame);
		layer = {};
	}
}

void Presenter::Impl::Present(bool new_frame) {
	KYTY_PROFILER_FUNCTION();

	const auto overlay_visual = GetSystemOverlayVisualState();
	// Keep black/blank flips in the current color space; only real main-bus frames switch it.
	const auto* main_frame = layers[0].frame;
	const bool hdr_changed = main_frame != nullptr && !main_frame->blank &&
	                         swapchain.SetHdr(main_frame->hdr);
	std::string shot_path;
	if (new_frame && AbShotsEnabled()) [[unlikely]] {
		const auto frame_no = ++ab_shots.frame_index;
		if (!ab_shots.initialized) {
			ab_shots.last_ab_off = AbFeatureOff();
			ab_shots.initialized = true;
		}
		const auto make_path = [&](const char* role, uint64_t win, bool ab_off) {
			char name[128];
			std::snprintf(name, sizeof(name), "flip_%04" PRIu64 "_%s_win%04" PRIu64 "_ab-%s_f%06" PRIu64 ".png",
			              ab_shots.flip_index, role, win, ab_off ? "off" : "on", frame_no);
			return (std::filesystem::path(AbShotsDir()) / name).string();
		};
		if (AbConsumePendingFlip()) {
			ab_shots.flip_index++;
			shot_path                  = make_path("before", AbWindowIndex(), AbFeatureOff());
			ab_shots.frames_until_flip = AbShotState::PreFlipLead;
		} else if (ab_shots.frames_until_flip > 0) {
			if (--ab_shots.frames_until_flip == 0) {
				AbCommitPendingFlip();
				ab_shots.last_ab_off        = AbFeatureOff();
				ab_shots.pending_after_win  = AbWindowIndex();
				ab_shots.frames_until_flip  = -1;
				ab_shots.frames_until_after = AbShotState::PostFlipDelay;
			}
		} else if (ab_shots.frames_until_after > 0) {
			if (--ab_shots.frames_until_after == 0) {
				shot_path                   = make_path("after", ab_shots.pending_after_win, AbFeatureOff());
				ab_shots.frames_until_after = -1;
			}
		} else if (const bool ab_off = AbFeatureOff(); ab_off != ab_shots.last_ab_off) {
			// File-driven A/B (KYTY_DEBUG_AB_OFF_FILE): capture at flip detection and +4 frames.
			ab_shots.flip_index++;
			shot_path                   = make_path("before", ab_shots.flip_index - 1, ab_shots.last_ab_off);
			ab_shots.pending_after_win  = ab_shots.flip_index;
			ab_shots.last_ab_off        = ab_off;
			ab_shots.frames_until_after = AbShotState::PostFlipDelay;
		}
	}
	const bool capture_shot = !shot_path.empty();

	// Some window systems keep presenting an old swapchain after a resize.
	if (hdr_changed || swapchain.NeedsResize()) {
		RecoverSwapchain(Swapchain::Status::Recreate);
	}
	for (uint32_t attempt = 0; attempt < 2; attempt++) {
		auto status = swapchain.AcquireNextImage(present_scheduler);
		if (status != Swapchain::Status::Success) {
			RecoverSwapchain(status);
			continue;
		}
		uint64_t shot_tick = 0;
		{
			// (Counted while it waits and holds: KYTY_FORK_DRAWS opens no window meanwhile.)
			const RenderLockWaiter render_lock_waiter;
			Common::LockGuard render_lock(renderer.GetMutex());
			const GtWhere::RenderLockTaken render_lock_taken;
			auto&             command = present_scheduler.BeginCommand();
			const bool        draw_system_overlay =
			    (overlay_visual.active || PerformanceOverlayEnabled() || DebugMenuOpen() || MenuButtonVisible()) &&
			    swapchain.PrepareSystemOverlay();
			swapchain.RecordPresentCommands(command, layers[0].frame, layers[1],
			                                draw_system_overlay, capture_shot, new_frame);
			const auto tick = swapchain.Submit(present_scheduler);
			shot_tick       = tick;
			for (const auto& layer: layers) {
				if (layer.frame != nullptr) {
					layer.frame->present_tick = tick;
				}
			}
		}
		status = swapchain.Present(new_frame);
		if (status != Swapchain::Status::Success) {
			RecoverSwapchain(status);
			continue;
		}
		if (capture_shot) [[unlikely]] {
			present_scheduler.Wait(shot_tick);
			swapchain.SaveCapturedShot(shot_path);
		}

		presented_overlay_revision.store(overlay_visual.revision, std::memory_order_release);
		window.UpdateTitle(new_frame);
		return;
	}
	LOGF("Vulkan presentation retry exhausted; dropping frame\n");
	Common::DebugCounters::Add(Common::DebugCounters::Counter::DroppedPresents);
}

void Presenter::Discard(Frame& frame) {
	m_impl->frames.Release(&frame);
}

WindowContext::WindowContext() = default;

} // namespace Libs::Graphics
