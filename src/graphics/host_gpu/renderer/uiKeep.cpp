// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/host_gpu/renderer/uiKeep.h"

#include "graphics/host_gpu/renderer/engineSets.h"
#include "common/switches.h"
#include "gpu_blit_shaders/gpu_blit_fs_triangle_spv.h"
#include "graphics/host_gpu/graphicContext.h"
#include "gpu_blit_shaders/ui_keep_find_spv.h"
#include "gpu_blit_shaders/ui_keep_layer_spv.h"
#include "gpu_blit_shaders/ui_keep_restore_spv.h"

#include <array>
#include <cstdio>
#include <span>
#include <utility>
#include <vector>

namespace Libs::Graphics::UiKeep {

namespace {

// ui_keep.inc
struct Constants {
	uint32_t extent[2];
	int32_t  origin[2];
	uint32_t size[2];
	float    motion_scale[2];
	uint32_t motion_size[2];
	uint32_t flags;
	uint32_t pad;
};
static_assert(sizeof(Constants) == 48);
constexpr uint32_t FLAG_FIRST   = 1;
constexpr uint32_t FLAG_NO_STEP = 2;

struct Picture {
	VulkanImage   image;
	vk::ImageView view = nullptr;
};

// Everything runs on the thread that presents, and on one queue in the order it is recorded: this frame and the one
// before are enough, however many command buffers are on their way.
GraphicContext*                                   g_graphics = nullptr;
vk::Sampler                                       g_sampler  = nullptr;
vk::DescriptorSetLayout                           g_bindings = nullptr;
vk::PipelineLayout                                g_layout   = nullptr;
vk::Pipeline                                      g_find     = nullptr;
vk::Pipeline                                      g_restore  = nullptr;
vk::Pipeline                                      g_layer    = nullptr;
vk::Format                                        g_layer_format = vk::Format::eUndefined;
std::array<Picture, 2>                            g_pictures;
std::array<Picture, 2>                            g_masks;
vk::Format                                        g_format = vk::Format::eUndefined;
vk::Extent2D                                      g_extent {};
std::vector<std::pair<vk::Image, vk::ImageView>> g_generated; // AMD's images, a few that take turns
uint32_t                                          g_now    = 0;     // index of this frame's picture and mask
bool                                              g_before = false; // the other index holds the frame before
bool                                              g_found  = false;
bool                                              g_failed = false;
Constants                                         g_constants {};
vk::ImageView                                     g_motion = nullptr;

constexpr vk::ImageSubresourceRange COLOR {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};

bool Fail(const char* what, vk::Result result) {
	std::printf("WARNING: FG: menus and HUD cannot be kept out of generated frames: %s (%s)\n", what,
	            vk::to_string(result).c_str());
	std::fflush(stdout);
	g_failed = true;
	return false;
}

vk::ImageView MakeView(vk::Image image, vk::Format format, vk::ImageUsageFlags usage) {
	vk::ImageViewUsageCreateInfo only {};
	only.usage = usage;
	vk::ImageViewCreateInfo create {};
	create.pNext            = &only;
	create.image            = image;
	create.viewType         = vk::ImageViewType::e2D;
	create.format           = format;
	create.subresourceRange = COLOR;
	vk::ImageView view      = nullptr;
	return g_graphics->device.createImageView(&create, nullptr, &view) == vk::Result::eSuccess ? view : nullptr;
}

bool MakePicture(Picture& picture, vk::Format format, vk::Extent2D extent, vk::ImageUsageFlags usage) {
	vk::ImageCreateInfo create {};
	create.imageType     = vk::ImageType::e2D;
	create.extent        = vk::Extent3D {extent.width, extent.height, 1};
	create.mipLevels     = 1;
	create.arrayLayers   = 1;
	create.format        = format;
	create.tiling        = vk::ImageTiling::eOptimal;
	create.initialLayout = vk::ImageLayout::eUndefined;
	create.usage         = usage;
	create.sharingMode   = vk::SharingMode::eExclusive;
	create.samples       = vk::SampleCountFlagBits::e1;
	if (!g_graphics->CreateImage(create, picture.image, CardMemory::Group::FrameGen)) {
		return false;
	}
	picture.view = MakeView(picture.image.image, format, usage & ~vk::ImageUsageFlagBits::eTransferDst);
	return picture.view != nullptr;
}

vk::ShaderModule Module(std::span<const uint32_t> code) {
	vk::ShaderModuleCreateInfo create {};
	create.codeSize         = code.size_bytes();
	create.pCode            = code.data();
	vk::ShaderModule module = nullptr;
	return g_graphics->device.createShaderModule(&create, nullptr, &module) == vk::Result::eSuccess ? module : nullptr;
}

vk::Pipeline ComputePipeline(std::span<const uint32_t> code) {
	const auto module = Module(code);
	if (module == nullptr) {
		return nullptr;
	}
	vk::ComputePipelineCreateInfo create {};
	create.stage.stage  = vk::ShaderStageFlagBits::eCompute;
	create.stage.module = module;
	create.stage.pName  = "main";
	create.layout       = g_layout;
	vk::Pipeline pipeline = nullptr;
	const auto   result   = g_graphics->device.createComputePipelines(nullptr, 1, &create, nullptr, &pipeline);
	g_graphics->device.destroyShaderModule(module, nullptr);
	return result == vk::Result::eSuccess ? pipeline : nullptr;
}

vk::Pipeline LayerPipeline(vk::Format format) {
	const auto vertex   = Module(GPU_BLIT_FS_TRIANGLE_SPV);
	const auto fragment = Module(UI_KEEP_LAYER_SPV);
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
	attachment.colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
	                            vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA;
	vk::PipelineColorBlendStateCreateInfo blend {};
	blend.attachmentCount = 1;
	blend.pAttachments    = &attachment;
	const std::array                   dynamic_states {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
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
	create.layout              = g_layout;
	vk::Pipeline pipeline      = nullptr;
	const bool   made          = vertex != nullptr && fragment != nullptr &&
	                  g_graphics->device.createGraphicsPipelines(nullptr, 1, &create, nullptr, &pipeline) ==
	                      vk::Result::eSuccess;
	g_graphics->device.destroyShaderModule(fragment, nullptr);
	g_graphics->device.destroyShaderModule(vertex, nullptr);
	return made ? pipeline : nullptr;
}

bool Prepare(GraphicContext& graphics, vk::Format format, vk::Extent2D extent) {
	if (g_failed) {
		return false;
	}
	if (g_layout != nullptr && g_format == format && g_extent == extent) {
		return true;
	}
	Release();
	g_graphics    = &graphics;
	auto&  device = graphics.device;
	vk::SamplerCreateInfo sampler {};
	sampler.magFilter    = vk::Filter::eLinear;
	sampler.minFilter    = vk::Filter::eLinear;
	sampler.addressModeU = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeV = vk::SamplerAddressMode::eClampToEdge;
	sampler.addressModeW = vk::SamplerAddressMode::eClampToEdge;
	if (const auto result = device.createSampler(&sampler, nullptr, &g_sampler); result != vk::Result::eSuccess) {
		return Fail("sampler", result);
	}
	constexpr auto stages = vk::ShaderStageFlagBits::eCompute | vk::ShaderStageFlagBits::eFragment;
	std::array<vk::DescriptorSetLayoutBinding, 5> bindings {};
	for (uint32_t i = 0; i < bindings.size(); i++) {
		bindings[i] = vk::DescriptorSetLayoutBinding {
		    i, i < 4 ? vk::DescriptorType::eCombinedImageSampler : vk::DescriptorType::eStorageImage, 1,
		    i < 4 ? stages : vk::ShaderStageFlags {vk::ShaderStageFlagBits::eCompute}};
	}
	vk::DescriptorSetLayoutCreateInfo set {};
	set.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	set.bindingCount = static_cast<uint32_t>(bindings.size());
	set.pBindings    = bindings.data();
	if (const auto result = device.createDescriptorSetLayout(&set, nullptr, &g_bindings);
	    result != vk::Result::eSuccess) {
		return Fail("bindings", result);
	}
	const vk::PushConstantRange  constants {stages, 0, sizeof(Constants)};
	vk::PipelineLayoutCreateInfo layout {};
	layout.setLayoutCount         = 1;
	layout.pSetLayouts            = &g_bindings;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges    = &constants;
	if (const auto result = device.createPipelineLayout(&layout, nullptr, &g_layout); result != vk::Result::eSuccess) {
		return Fail("pipeline layout", result);
	}
	g_find    = ComputePipeline(UI_KEEP_FIND_SPV);
	g_restore = ComputePipeline(UI_KEEP_RESTORE_SPV);
	if (g_find == nullptr || g_restore == nullptr) {
		return Fail("pipelines", vk::Result::eErrorInitializationFailed);
	}
	vk::FormatProperties small {};
	graphics.physical_device.getFormatProperties(vk::Format::eR8Unorm, &small);
	const bool r8 = static_cast<bool>(small.optimalTilingFeatures & vk::FormatFeatureFlagBits::eStorageImage);
	for (uint32_t i = 0; i < 2; i++) {
		if (!MakePicture(g_pictures[i], format, extent,
		                 vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst) ||
		    !MakePicture(g_masks[i], r8 ? vk::Format::eR8Unorm : vk::Format::eR32Sfloat, extent,
		                 vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage)) {
			return Fail("images", vk::Result::eErrorOutOfDeviceMemory);
		}
	}
	g_format = format;
	g_extent = extent;
	static bool said = false;
	if (!std::exchange(said, true)) {
		std::printf("FG: menus, HUD and text are kept out of generated frames (KYTY_FRAMEGEN_KEEP_UI=0: off)\n");
		std::fflush(stdout);
	}
	return true;
}

vk::ImageMemoryBarrier Barrier(vk::Image image, vk::AccessFlags from, vk::AccessFlags to, vk::ImageLayout old_layout,
                               vk::ImageLayout new_layout) {
	vk::ImageMemoryBarrier barrier {};
	barrier.srcAccessMask       = from;
	barrier.dstAccessMask       = to;
	barrier.oldLayout           = old_layout;
	barrier.newLayout           = new_layout;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image               = image;
	barrier.subresourceRange    = COLOR;
	return barrier;
}

void Bind(vk::CommandBuffer command, vk::PipelineBindPoint point, vk::Pipeline pipeline, uint32_t mask,
          vk::ImageView storage) {
	constexpr auto read = vk::ImageLayout::eShaderReadOnlyOptimal;
	const std::array<vk::DescriptorImageInfo, 5> images {
	    vk::DescriptorImageInfo {g_sampler, g_pictures[g_now].view, read},
	    // The first frame has none before it, and its shader asks for none; the binding has to be valid anyway.
	    vk::DescriptorImageInfo {g_sampler, g_pictures[g_before ? g_now ^ 1u : g_now].view, read},
	    vk::DescriptorImageInfo {g_sampler, g_motion, read},
	    vk::DescriptorImageInfo {g_sampler, g_masks[mask].view, read},
	    vk::DescriptorImageInfo {nullptr, storage, vk::ImageLayout::eGeneral}};
	std::array<vk::WriteDescriptorSet, 5> writes {};
	for (uint32_t i = 0; i < writes.size(); i++) {
		writes[i].dstBinding      = i;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType =
		    i < 4 ? vk::DescriptorType::eCombinedImageSampler : vk::DescriptorType::eStorageImage;
		writes[i].pImageInfo = &images[i];
	}
	command.bindPipeline(point, pipeline);
	PushEngineSet(command, point, g_layout, {storage != nullptr ? 5u : 4u, writes.data()});
	command.pushConstants(g_layout, vk::ShaderStageFlagBits::eCompute | vk::ShaderStageFlagBits::eFragment, 0,
	                      sizeof(g_constants), &g_constants);
}

} // namespace

bool Enabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_FRAMEGEN_KEEP_UI");
		return text == nullptr || text[0] != '0';
	}();
	return enabled && !g_failed;
}

void Forget() {
	g_before = false;
	g_found  = false;
}

bool Find(GraphicContext& graphics, vk::CommandBuffer command, vk::Image picture, vk::Format format,
          vk::Extent2D extent, vk::Rect2D target, const Motion& motion) {
	g_found = false;
	if (motion.view == nullptr || motion.width == 0 || motion.height == 0 || target.extent.width == 0 ||
	    target.extent.height == 0 || !Prepare(graphics, format, extent)) {
		return false;
	}
	g_now ^= 1u;
	const uint32_t old = g_now ^ 1u;
	g_motion           = motion.view;
	g_constants        = {{extent.width, extent.height},
	                      {target.offset.x, target.offset.y},
	                      {target.extent.width, target.extent.height},
	                      {motion.scale[0] * static_cast<float>(target.extent.width) / static_cast<float>(motion.width),
	                       motion.scale[1] * static_cast<float>(target.extent.height) / static_cast<float>(motion.height)},
	                      {motion.width, motion.height},
	                      (g_before ? 0u : FLAG_FIRST) | (motion.step ? 0u : FLAG_NO_STEP),
	                      0};

	// The two images written here were last read for the frame before the last one.
	constexpr auto readers = vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eFragmentShader;
	const std::array begin {
	    Barrier(g_pictures[g_now].image.image, {}, vk::AccessFlagBits::eTransferWrite, vk::ImageLayout::eUndefined,
	            vk::ImageLayout::eTransferDstOptimal),
	    Barrier(g_masks[g_now].image.image, {}, vk::AccessFlagBits::eShaderWrite, vk::ImageLayout::eUndefined,
	            vk::ImageLayout::eGeneral),
	    Barrier(g_masks[old].image.image, {}, vk::AccessFlagBits::eShaderRead, vk::ImageLayout::eUndefined,
	            vk::ImageLayout::eShaderReadOnlyOptimal)};
	command.pipelineBarrier(readers | vk::PipelineStageFlagBits::eTransfer,
	                        vk::PipelineStageFlagBits::eTransfer | vk::PipelineStageFlagBits::eComputeShader, {}, 0,
	                        nullptr, 0, nullptr, g_before ? 2u : 3u, begin.data());
	vk::ImageCopy region {};
	region.srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
	region.dstSubresource = region.srcSubresource;
	region.extent         = vk::Extent3D {extent.width, extent.height, 1};
	command.copyImage(picture, vk::ImageLayout::eTransferSrcOptimal, g_pictures[g_now].image.image,
	                  vk::ImageLayout::eTransferDstOptimal, 1, &region);
	const auto copied =
	    Barrier(g_pictures[g_now].image.image, vk::AccessFlagBits::eTransferWrite, vk::AccessFlagBits::eShaderRead,
	            vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal);
	command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, readers, {}, 0, nullptr, 0, nullptr, 1, &copied);

	Bind(command, vk::PipelineBindPoint::eCompute, g_find, old, g_masks[g_now].view);
	command.dispatch((extent.width + 7) / 8, (extent.height + 7) / 8, 1);
	const auto found =
	    Barrier(g_masks[g_now].image.image, vk::AccessFlagBits::eShaderWrite, vk::AccessFlagBits::eShaderRead,
	            vk::ImageLayout::eGeneral, vk::ImageLayout::eShaderReadOnlyOptimal);
	command.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, readers, {}, 0, nullptr, 0, nullptr, 1, &found);
	g_found  = std::exchange(g_before, true);
	return g_found;
}

void Restore(vk::CommandBuffer command, vk::Image generated, vk::Format format) {
	if (!g_found || g_failed || generated == nullptr) {
		return;
	}
	vk::ImageView view = nullptr;
	for (const auto& [image, made]: g_generated) {
		if (image == generated) {
			view = made;
		}
	}
	if (view == nullptr) {
		view = MakeView(generated, format, vk::ImageUsageFlagBits::eStorage);
		if (view == nullptr) {
			(void)Fail("generated frame", vk::Result::eErrorFormatNotSupported);
			return;
		}
		g_generated.emplace_back(generated, view);
	}
	auto barrier = Barrier(generated, vk::AccessFlagBits::eShaderWrite, vk::AccessFlagBits::eShaderWrite,
	                       vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral);
	command.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eComputeShader, {}, 0,
	                        nullptr, 0, nullptr, 1, &barrier);
	Bind(command, vk::PipelineBindPoint::eCompute, g_restore, g_now, view);
	command.dispatch((g_extent.width + 7) / 8, (g_extent.height + 7) / 8, 1);
	barrier.dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;
	command.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader, vk::PipelineStageFlagBits::eAllCommands, {}, 0,
	                        nullptr, 0, nullptr, 1, &barrier);
}

bool Layer(vk::CommandBuffer command, vk::ImageView target, vk::Format format) {
	if (!g_found || g_failed) {
		return false;
	}
	if (g_layer == nullptr || g_layer_format != format) {
		g_graphics->device.destroyPipeline(g_layer, nullptr);
		g_layer        = LayerPipeline(format);
		g_layer_format = format;
		if (g_layer == nullptr) {
			return Fail("layer", vk::Result::eErrorInitializationFailed);
		}
	}
	vk::RenderingAttachmentInfo attachment {};
	attachment.imageView   = target;
	attachment.imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
	attachment.loadOp      = vk::AttachmentLoadOp::eDontCare; // every pixel is drawn
	attachment.storeOp     = vk::AttachmentStoreOp::eStore;
	vk::RenderingInfo rendering {};
	rendering.renderArea.extent    = g_extent;
	rendering.layerCount           = 1;
	rendering.colorAttachmentCount = 1;
	rendering.pColorAttachments    = &attachment;
	command.beginRendering(&rendering);
	Bind(command, vk::PipelineBindPoint::eGraphics, g_layer, g_now, nullptr);
	const vk::Viewport viewport {0.0f, 0.0f, static_cast<float>(g_extent.width), static_cast<float>(g_extent.height),
	                             0.0f, 1.0f};
	const vk::Rect2D   scissor {{0, 0}, g_extent};
	command.setViewport(0, 1, &viewport);
	command.setScissor(0, 1, &scissor);
	command.draw(3, 1, 0, 0);
	command.endRendering();
	return true;
}

void Release() {
	Forget();
	if (g_graphics == nullptr) {
		return;
	}
	auto& device = g_graphics->device;
	for (auto& [image, view]: g_generated) {
		device.destroyImageView(view, nullptr);
	}
	g_generated.clear();
	for (auto* pair: {&g_pictures, &g_masks}) {
		for (auto& picture: *pair) {
			device.destroyImageView(picture.view, nullptr);
			picture.view = nullptr;
			if (picture.image.image != nullptr) {
				g_graphics->DeleteImage(picture.image);
				picture.image.image = nullptr;
			}
		}
	}
	for (auto* pipeline: {&g_find, &g_restore, &g_layer}) {
		device.destroyPipeline(*pipeline, nullptr);
		*pipeline = nullptr;
	}
	device.destroyPipelineLayout(g_layout, nullptr);
	device.destroyDescriptorSetLayout(g_bindings, nullptr);
	device.destroySampler(g_sampler, nullptr);
	g_layout       = nullptr;
	g_bindings     = nullptr;
	g_sampler      = nullptr;
	g_motion       = nullptr;
	g_layer_format = vk::Format::eUndefined;
	g_format       = vk::Format::eUndefined;
	g_extent       = vk::Extent2D {};
	g_graphics     = nullptr;
}

} // namespace Libs::Graphics::UiKeep
