// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.
// Also has code from PORTHEON by XAndromedaXR (GPL-2.0).

#include "common/logging/log.h"
#include "graphics/guest_gpu/gpu_format.h"
#include "common/switches.h"
#include "graphics/guest_gpu/pssr.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/commandHooks.h"
#include "graphics/host_gpu/renderer/dlss.h"
#include "graphics/host_gpu/renderer/dlssg.h"
#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/portability.h"
#include "graphics/host_gpu/renderer/gpuZones.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/frameGen.h"
#include "graphics/host_gpu/renderer/fsr.h"
#include "graphics/host_gpu/renderer/image/blitHelper.h"
#include "graphics/host_gpu/renderer/image/image.h"
#include "graphics/host_gpu/renderer/image/imageView.h"
#include "graphics/host_gpu/renderer/image/textureCommon.h"
#include "graphics/host_gpu/renderer/pipeline/shaderResourceBarrier.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/renderer/uiKeep.h"
#include "graphics/presentation/performanceOverlay.h"
#include "graphics/shader/shaderBindings.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>

namespace Libs::Graphics {

// After upstream PR 1553 (339ff29db, PSSR1 for Astro Bot); here also PSSR2 (the title, 2026-10-29).

namespace {

enum class PssrRole : uint8_t { Unknown, Color, Depth, Motion, Output };

struct PssrSlot {
	bool                  valid = false;
	ShaderTextureResource descriptor;
	uint32_t              width  = 0;
	uint32_t              height = 0;
	vk::Format            format = vk::Format::eUndefined;
	PssrRole              role   = PssrRole::Unknown;
};

uint32_t ComponentCount(vk::Format format) {
	switch (format) {
		case vk::Format::eR16G16Sfloat:
		case vk::Format::eR16G16Snorm:
		case vk::Format::eR16G16Unorm:
		case vk::Format::eR32G32Sfloat:
		case vk::Format::eR16G16Sint:
		case vk::Format::eR8G8Snorm:
		case vk::Format::eR8G8Unorm: return 2;
		case vk::Format::eR32Sfloat:
		case vk::Format::eR16Unorm:
		case vk::Format::eR16Sfloat:
		case vk::Format::eD32Sfloat:
		case vk::Format::eD16Unorm:
		case vk::Format::eR8Unorm:
		case vk::Format::eR32Uint: return 1;
		default: return 4;
	}
}

// DLSS (KYTY_DLSS_DIR): one feature, made for the output size, flags and quality mode of the
// requests. `refused` counts what DLSS did not take; at 8 the requests stay linear.
struct DlssState {
	Dlss::Feature* feature = nullptr;
	Dlss::Creation creation {};
	bool           have    = false;
	uint32_t       refused = 0;
	uint32_t       preset  = 0; // the preset the feature was made with
};
DlssState g_dlss;

// AMD FSR (KYTY_FSR_DIR, fsr.cpp): one context, made for the output size and the depth/exposure
// mode of the requests (every render size up to the output). `refused` as for DLSS.
struct FsrState {
	Fsr::Context* context = nullptr;
	uint32_t      refused = 0;
};
FsrState g_fsr;

// DLSS and FSR read and write with stages and accesses of their own.
bool UpscalerBarrierNarrowOn() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_UPSCALER_BARRIER_NARROW");
		return text != nullptr && text[0] == '1';
	}();
	if (!enabled || !Portability::Allow(Portability::Switch::UpscalerBarrierNarrow)) {
		return false;
	}
	static FileSwitch off(KYTY_GETENV("KYTY_UPSCALER_BARRIER_NARROW_OFF_FILE"), "upscaler-barrier");
	return !off.Exists();
}

// KYTY_UPSCALER_BARRIER_MERGE=1 (cloud-26): merge the 4-5 pre-upscaler Image::Transit calls and
// UpscalerPreBarrier into one batched GetBarriers(eComputeShader|eTransfer) call, close the
// "barrier upscaler" debug label before Evaluate/Dispatch, and omit UpscalerPostBarrier so
// Image::GetBarriers emits exact consumer-side RAW/WAR barriers on actual next use.
bool UpscalerBarrierMergeOn() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_UPSCALER_BARRIER_MERGE");
		const bool  on   = text != nullptr && text[0] == '1';
		if (on) {
			std::printf("upscaler-barrier-merge: ON (KYTY_UPSCALER_BARRIER_MERGE=1)\n");
			std::fflush(stdout);
		}
		return on;
	}();
	return enabled;
}

void CollectUpscalerBarriers(Image& image, vk::ImageLayout layout, bool write,
                             vk::CommandBuffer command,
                             std::vector<vk::ImageMemoryBarrier2>& out) {
	// Let Transit handle first-use eUndefined images so KYTY_ZERO_NEW_IMAGES still clears them.
	if (image.backing.state.layout == vk::ImageLayout::eUndefined &&
	    image.backing.subresource_states.empty()) {
		image.Transit(layout,
		              write ? vk::AccessFlagBits2::eShaderWrite : vk::AccessFlagBits2::eShaderRead,
		              {}, command);
	}
	const auto dst_access =
	    write ? (vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite |
	             vk::AccessFlagBits2::eTransferWrite)
	          : (vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eTransferRead);
	constexpr auto dst_stage =
	    vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eTransfer;
	auto b = image.GetBarriers(layout, dst_access, dst_stage, {});
	out.insert(out.end(), b.begin(), b.end());
}

void UpscalerMemoryBarrier(vk::CommandBuffer command) {
	vk::MemoryBarrier2 barrier {};
	barrier.srcStageMask  = vk::PipelineStageFlagBits2::eAllCommands;
	barrier.srcAccessMask = vk::AccessFlagBits2::eMemoryWrite;
	barrier.dstStageMask  = vk::PipelineStageFlagBits2::eAllCommands;
	barrier.dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite;
	vk::DependencyInfo dependency {};
	dependency.memoryBarrierCount = 1;
	dependency.pMemoryBarriers    = &barrier;
	DrainStats::NoteBarrier2("upscaler", dependency);
	command.pipelineBarrier2(dependency);
}

struct UpscalerImageRef {
	vk::Image                 image {};
	vk::ImageSubresourceRange range {};
	vk::ImageLayout           layout = vk::ImageLayout::eGeneral;
	bool                      write  = false;
};

void UpscalerPreBarrier(vk::CommandBuffer command, const UpscalerImageRef* refs, uint32_t count) {
	if (!UpscalerBarrierNarrowOn()) {
		UpscalerMemoryBarrier(command);
		return;
	}
	std::array<vk::ImageMemoryBarrier2, 5> barriers {};
	for (uint32_t i = 0; i < count; i++) {
		auto& b = barriers[i];
		b.srcStageMask = refs[i].write
		                     ? (vk::PipelineStageFlagBits2::eColorAttachmentOutput |
		                        vk::PipelineStageFlagBits2::eComputeShader |
		                        vk::PipelineStageFlagBits2::eFragmentShader |
		                        vk::PipelineStageFlagBits2::eTransfer)
		                     : (vk::PipelineStageFlagBits2::eColorAttachmentOutput |
		                        vk::PipelineStageFlagBits2::eLateFragmentTests |
		                        vk::PipelineStageFlagBits2::eComputeShader |
		                        vk::PipelineStageFlagBits2::eFragmentShader |
		                        vk::PipelineStageFlagBits2::eTransfer);
		b.srcAccessMask = refs[i].write
		                      ? (vk::AccessFlagBits2::eColorAttachmentWrite |
		                         vk::AccessFlagBits2::eShaderWrite |
		                         vk::AccessFlagBits2::eTransferWrite)
		                      : (vk::AccessFlagBits2::eColorAttachmentWrite |
		                         vk::AccessFlagBits2::eDepthStencilAttachmentWrite |
		                         vk::AccessFlagBits2::eShaderWrite |
		                         vk::AccessFlagBits2::eTransferWrite);
		b.dstStageMask  = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eTransfer;
		b.dstAccessMask = refs[i].write
		                      ? (vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite |
		                         vk::AccessFlagBits2::eTransferWrite)
		                      : (vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eTransferRead);
		b.oldLayout           = refs[i].layout;
		b.newLayout           = refs[i].layout;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image               = refs[i].image;
		b.subresourceRange    = refs[i].range;
	}
	vk::DependencyInfo dependency {};
	dependency.imageMemoryBarrierCount = count;
	dependency.pImageMemoryBarriers    = barriers.data();
	DrainStats::NoteBarrier2("upscaler", dependency);
	command.pipelineBarrier2(dependency);
}

void UpscalerPostBarrier(vk::CommandBuffer command, const UpscalerImageRef* refs, uint32_t count) {
	if (!UpscalerBarrierNarrowOn()) {
		UpscalerMemoryBarrier(command);
		return;
	}
	std::array<vk::ImageMemoryBarrier2, 5> barriers {};
	for (uint32_t i = 0; i < count; i++) {
		auto& b        = barriers[i];
		b.srcStageMask = vk::PipelineStageFlagBits2::eComputeShader | vk::PipelineStageFlagBits2::eTransfer;
		if (refs[i].write) {
			b.srcAccessMask = vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eTransferWrite;
			b.dstStageMask  = vk::PipelineStageFlagBits2::eFragmentShader |
			                  vk::PipelineStageFlagBits2::eComputeShader |
			                  vk::PipelineStageFlagBits2::eColorAttachmentOutput |
			                  vk::PipelineStageFlagBits2::eTransfer;
			b.dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite |
			                  vk::AccessFlagBits2::eColorAttachmentRead |
			                  vk::AccessFlagBits2::eColorAttachmentWrite |
			                  vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite;
		} else {
			b.srcAccessMask = vk::AccessFlagBits2::eNone;
			b.dstStageMask  = vk::PipelineStageFlagBits2::eColorAttachmentOutput |
			                  vk::PipelineStageFlagBits2::eEarlyFragmentTests |
			                  vk::PipelineStageFlagBits2::eLateFragmentTests |
			                  vk::PipelineStageFlagBits2::eComputeShader |
			                  vk::PipelineStageFlagBits2::eFragmentShader |
			                  vk::PipelineStageFlagBits2::eTransfer;
			b.dstAccessMask = vk::AccessFlagBits2::eNone;
		}
		b.oldLayout           = refs[i].layout;
		b.newLayout           = refs[i].layout;
		b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image               = refs[i].image;
		b.subresourceRange    = refs[i].range;
	}
	vk::DependencyInfo dependency {};
	dependency.imageMemoryBarrierCount = count;
	dependency.pImageMemoryBarriers    = barriers.data();
	DrainStats::NoteBarrier2("upscaler", dependency);
	command.pipelineBarrier2(dependency);
}

// The PSSR2 dispatch parameters (upstream bc934ef, libPsml.cpp DispatchParameters): dword index.
constexpr uint32_t kPreExposure = 0x30 / 4, kX = 0x34 / 4, kY = 0x38 / 4, kWidth = 0x3c / 4,
                   kHeight = 0x40 / 4, kJitter = 0x44 / 4, kMotionScale = 0x4c / 4,
                   kMotionOffset = 0x54 / 4, kNear = 0x5c / 4, kFar = 0x60 / 4, kReset = 0x64 / 4,
                   kFlags = 0x68 / 4;

float AsFloat(uint32_t bits) {
	float value = 0.0f;
	std::memcpy(&value, &bits, sizeof(value));
	return value;
}

// KYTY_DLSS_<name>: a float factor for tests (default 1).
float Factor(const char* text) {
	return text != nullptr && text[0] != 0 ? static_cast<float>(std::atof(text)) : 1.0f;
}

} // namespace

// PS5 Pro upscaling request (graphics/guest_gpu/pssr.h). Which descriptor slot holds which image
// is worked out from sizes and formats: the largest image is the output; at the render size, a
// two-channel image is the motion vectors, a one-channel one the depth, the rest colour.
// The colour image is scaled into the output (linear filter).
void RenderExecutor::ProcessPssr(uint64_t /*submit_id*/, CommandBuffer& buffer,
                                 const Pssr::Request& request) {
	if (request.magic != Pssr::Magic || (request.version != 1 && request.version != Pssr::Version)) {
		LOGF("PSSR: ignoring request with magic 0x%08x version %u\n", request.magic, request.version);
		return;
	}
	std::array<PssrSlot, Pssr::TextureSlots> slots {};
	for (uint32_t i = 0; i < Pssr::TextureSlots; i++) {
		if ((request.texture_mask & (1u << i)) == 0) {
			continue;
		}
		auto& slot = slots[i];
		std::memcpy(slot.descriptor.fields, request.textures[i], sizeof(slot.descriptor.fields));
		if (slot.descriptor.IsNull()) {
			continue;
		}
		slot.valid  = true;
		slot.width  = static_cast<uint32_t>(slot.descriptor.Width5()) + 1u;
		slot.height = static_cast<uint32_t>(slot.descriptor.Height5()) + 1u;
		slot.format = TextureGetSurfaceFormatInfo(slot.descriptor.Format()).vk_format;
	}

	int output = -1;
	for (uint32_t i = 0; i < slots.size(); i++) {
		if (slots[i].valid && ComponentCount(slots[i].format) >= 3 &&
		    (output < 0 || uint64_t {slots[i].width} * slots[i].height >
		                       uint64_t {slots[output].width} * slots[output].height)) {
			output = static_cast<int>(i);
		}
	}
	int color = -1;
	for (uint32_t i = 0; i < slots.size(); i++) {
		auto& slot = slots[i];
		if (!slot.valid) {
			continue;
		}
		if (static_cast<int>(i) == output) {
			slot.role = PssrRole::Output;
			continue;
		}
		const auto components = ComponentCount(slot.format);
		slot.role = components == 2   ? PssrRole::Motion
		            : components == 1 ? PssrRole::Depth
		                              : PssrRole::Color;
		if (slot.role == PssrRole::Color && color < 0 &&
		    (output < 0 || slot.width < slots[output].width || slot.height < slots[output].height)) {
			color = static_cast<int>(i);
		}
	}

	// A colour as large as the output (the title in Pro mode with dynamic resolution off, 2026-12-05:
	// black menu, noise in fights, no request ever upscaled) still has to reach the output, or nothing
	// is drawn: take it, and DLSS runs at 1:1 (DLAA) or the copy below scales nothing.
	if (output >= 0 && color < 0) {
		for (uint32_t i = 0; i < slots.size(); i++) {
			if (slots[i].valid && slots[i].role == PssrRole::Color) {
				color = static_cast<int>(i);
				break;
			}
		}
	}
	if (output < 0 || color < 0 || slots[output].format == vk::Format::eUndefined) {
		static std::atomic<uint32_t> dropped {0};
		if (dropped.fetch_add(1, std::memory_order_relaxed) < 4) {
			std::printf("PSSR%u: request dropped (output slot %d, colour slot %d; mask 0x%x)\n",
			            request.version, output, color, request.texture_mask);
			for (uint32_t i = 0; i < slots.size(); i++) {
				if (slots[i].valid) {
					std::printf("  slot %u: %ux%u format %s role %d\n", i, slots[i].width, slots[i].height,
					            vk::to_string(slots[i].format).c_str(), static_cast<int>(slots[i].role));
				}
			}
			std::fflush(stdout);
		}
		return;
	}

	const auto resolve = [&](const PssrSlot& slot, bool storage = false) {
		ShaderRecompiler::IR::ImageResource resource {};
		resource.resource_class = storage ? ShaderRecompiler::IR::ImageResourceClass::Storage
		                                  : ShaderRecompiler::IR::ImageResourceClass::Sampled;
		resource.numeric_class  = Prospero::SampledTextureNumericClass(slot.descriptor.Format());
		resource.dimension      = ShaderRecompiler::Decoder::ImageDimension::Dim2D;
		resource.read           = !storage;
		resource.written        = storage;
		ShaderRecompiler::IR::DescriptorValue value {};
		std::memcpy(value.dwords.data(), slot.descriptor.fields, sizeof(slot.descriptor.fields));
		value.dword_count = 8;
		return ResolveTexture(resource, value);
	};
	auto&      cache          = m_context.GetTextureCache();
	const auto source_binding = resolve(slots[color]);
	const auto target_binding = resolve(slots[output]);
	auto&      source         = cache.GetImage(source_binding.image_id);
	auto&      target         = cache.GetImage(target_binding.image_id);
	if (&source == &target) {
		return;
	}

	// The first two requests are named: this line marks the first real game frame.
	static std::atomic<uint32_t> named {0};
	if (named.fetch_add(1, std::memory_order_relaxed) < 2) {
		std::printf("PSSR%u: colour slot %d %ux%u -> output slot %d %ux%u\n", request.version, color,
		            slots[color].width, slots[color].height, output, slots[output].width, slots[output].height);
		std::fflush(stdout);
	}

	// AMD FSR 3.1 Frame Generation (KYTY_FRAMEGEN_DIR, frameGen.cpp): keeps a copy of the frame's depth
	// and motion vectors (FrameGen::Capture) right after the PSSR2 upscale, regardless of whether
	// DLSS, FSR, or the linear fallback produced the upscaled frame. Runs on the same render
	// command buffer so depth and motion vectors are still valid and in-flight.
	const auto dispatch_frame_gen = [&](bool extra_reset) {
		const bool amd_fg_on = FrameGen::Active();
		const bool dlssg_on  = Dlssg::Active();
		if (!amd_fg_on && !dlssg_on) {
			return;
		}
		if (request.version != Pssr::Version || !slots[2].valid || !slots[3].valid) {
			return;
		}
		const auto&    p     = request.params;
		const uint32_t flags = p[kFlags];
		const bool     plain = ((p[kReset] >> 16u) & 0xffu) == 0 && (flags & 4u) == 0 &&
		                       p[kMotionOffset] == 0 && p[kMotionOffset + 1] == 0 && p[kX] == 0 &&
		                       p[kY] == 0;
		if (!plain) {
			return;
		}
		FrameGen::PrepareFrame fg_frame {};
		fg_frame.width         = p[kWidth];
		fg_frame.height        = p[kHeight];
		fg_frame.output_width  = slots[output].width;
		fg_frame.output_height = slots[output].height;
		if (fg_frame.width == 0 || fg_frame.height == 0 || fg_frame.width > slots[color].width ||
		    fg_frame.height > slots[color].height) {
			return;
		}
		static const float fg_jitter_x = Factor(KYTY_GETENV("KYTY_FRAMEGEN_JITTER_X"));
		static const float fg_jitter_y = Factor(KYTY_GETENV("KYTY_FRAMEGEN_JITTER_Y"));
		static const float fg_motion_x = Factor(KYTY_GETENV("KYTY_FRAMEGEN_MOTION_X"));
		static const float fg_motion_y = Factor(KYTY_GETENV("KYTY_FRAMEGEN_MOTION_Y"));
		fg_frame.jitter[0]       = AsFloat(p[kJitter]) * fg_jitter_x;
		fg_frame.jitter[1]       = AsFloat(p[kJitter + 1]) * fg_jitter_y;
		fg_frame.motion_scale[0] = AsFloat(p[kMotionScale]) * fg_motion_x;
		fg_frame.motion_scale[1] = AsFloat(p[kMotionScale + 1]) * fg_motion_y;
		const float pre_exposure = AsFloat(p[kPreExposure]);
		fg_frame.pre_exposure    = pre_exposure > 0.0f ? pre_exposure : 1.0f;
		const float near_plane   = AsFloat(p[kNear]);
		const float far_plane    = AsFloat(p[kFar]);
		if (near_plane > 0.0f && far_plane > near_plane && far_plane < 1.0e30f) {
			fg_frame.near_plane = near_plane;
			fg_frame.far_plane  = far_plane;
		}
		static const char* fg_depth_text = KYTY_GETENV("KYTY_FRAMEGEN_DEPTH");
		fg_frame.reverse_depth = fg_depth_text != nullptr && fg_depth_text[0] != 0
		                             ? fg_depth_text[0] == '1'
		                             : (flags & 1u) != 0;

		const auto motion_binding = resolve(slots[2]);
		const auto depth_binding  = resolve(slots[3]);
		bool       whole          = true;
		const auto fg_image_of    = [&](const TextureBinding& binding, const PssrSlot& slot) {
			auto&       image = cache.GetImage(binding.image_id);
			const auto& view  = binding.desc.view_info;
			whole = whole && view.base_level == 0 && view.base_layer == 0 && image.info.samples <= 1 &&
			        image.info.extent.width >= slot.width && image.info.extent.height >= slot.height;
			FrameGen::Image out {};
			out.image   = static_cast<VkImage>(image.backing.image);
			out.depth   = image.info.IsDepth();
			out.format  = static_cast<VkFormat>(out.depth ? image.backing.format : view.format);
			out.stencil = out.depth && (out.format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
			                            out.format == VK_FORMAT_D24_UNORM_S8_UINT ||
			                            out.format == VK_FORMAT_D16_UNORM_S8_UINT);
			out.width   = slot.width;
			out.height  = slot.height;
			return out;
		};
		FrameGen::PrepareInputs fg_inputs {fg_image_of(depth_binding, slots[3]),
		                                   fg_image_of(motion_binding, slots[2])};
		if (!whole) {
			return;
		}
		buffer.EndRendering();
		const auto command        = buffer.Handle();
		const bool fg_reset       = (p[kReset] & 0xffu) != 0 || extra_reset;
		if (amd_fg_on) {
			for (const auto image_id: {depth_binding.image_id, motion_binding.image_id}) {
				cache.GetImage(image_id).Transit(vk::ImageLayout::eTransferSrcOptimal,
				                                 vk::AccessFlagBits2::eTransferRead, {}, command);
			}
			// Capture records straight into the VkCommandBuffer: flush deferred commands first.
			DrainGpuThreadCommands();
			(void)FrameGen::Capture(command, fg_frame, fg_inputs, fg_reset);
			buffer.InvalidateGraphicsState();
			return;
		}
		if (Dlssg::FrameGenActive() && UiKeep::Enabled()) {
			// DLSS-G takes the depth and the motion vectors itself, below; UiKeep needs the latter as well.
			cache.GetImage(motion_binding.image_id)
			    .Transit(vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead, {}, command);
			DrainGpuThreadCommands();
			(void)FrameGen::Capture(command, fg_frame, {{}, fg_inputs.motion}, fg_reset);
		}
		const bool merge_barriers = UpscalerBarrierMergeOn();
		std::array<UpscalerImageRef, 2> fg_refs {};
		if (merge_barriers) {
			std::vector<vk::ImageMemoryBarrier2> barriers;
			barriers.reserve(2);
			CollectUpscalerBarriers(cache.GetImage(depth_binding.image_id),
			                        vk::ImageLayout::eShaderReadOnlyOptimal, false, command, barriers);
			CollectUpscalerBarriers(cache.GetImage(motion_binding.image_id),
			                        vk::ImageLayout::eShaderReadOnlyOptimal, false, command, barriers);
			if (!barriers.empty()) {
				vk::DependencyInfo dependency {};
				dependency.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
				dependency.pImageMemoryBarriers    = barriers.data();
				DrainStats::NoteBarrier2("upscaler", dependency);
				command.pipelineBarrier2(dependency);
			}
			GpuZones::Mark(command, DrainStats::Zone::Blit);
		} else {
			cache.GetImage(depth_binding.image_id)
			    .Transit(vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead, {},
			             command);
			cache.GetImage(motion_binding.image_id)
			    .Transit(vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead, {},
			             command);
			const auto make_ref = [](const FrameGen::Image& r) {
				const vk::ImageAspectFlags aspect =
				    r.depth ? (r.stencil ? (vk::ImageAspectFlagBits::eDepth |
				                            vk::ImageAspectFlagBits::eStencil)
				                         : vk::ImageAspectFlags {vk::ImageAspectFlagBits::eDepth})
				            : vk::ImageAspectFlags {vk::ImageAspectFlagBits::eColor};
				return UpscalerImageRef {vk::Image {r.image}, {aspect, 0, 1, 0, 1},
				                         vk::ImageLayout::eShaderReadOnlyOptimal, false};
			};
			fg_refs[0] = make_ref(fg_inputs.depth);
			fg_refs[1] = make_ref(fg_inputs.motion);
			UpscalerPreBarrier(command, fg_refs.data(), 2);
		}
		// External runtimes record straight into the VkCommandBuffer: flush deferred commands first.
		DrainGpuThreadCommands();
		if (dlssg_on) {
			const auto dlssg_res_of = [&](const TextureBinding& binding, const FrameGen::Image& img) {
				auto&            host_img = cache.GetImage(binding.image_id);
				const auto       view     = cache.FindTexture(binding.image_id, binding.desc);
				Dlssg::Resource  out {};
				out.image        = img.image;
				out.view         = static_cast<VkImageView>(view);
				out.memory       = VK_NULL_HANDLE;
				out.layout       = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
				out.format       = img.format;
				out.usage        = static_cast<VkImageUsageFlags>(host_img.backing.usage);
				out.width        = img.width;
				out.height       = img.height;
				out.mip_levels   = 1;
				out.array_layers = 1;
				return out;
			};
			Dlssg::PrepareFrame d_frame {};
			d_frame.width           = fg_frame.width;
			d_frame.height          = fg_frame.height;
			d_frame.output_width    = fg_frame.output_width;
			d_frame.output_height   = fg_frame.output_height;
			d_frame.jitter[0]       = fg_frame.jitter[0];
			d_frame.jitter[1]       = fg_frame.jitter[1];
			d_frame.motion_scale[0] = fg_frame.motion_scale[0];
			d_frame.motion_scale[1] = fg_frame.motion_scale[1];
			d_frame.reverse_depth   = fg_frame.reverse_depth;
			d_frame.reset           = fg_reset;
			Dlssg::Prepare(command, d_frame, dlssg_res_of(depth_binding, fg_inputs.depth),
			               dlssg_res_of(motion_binding, fg_inputs.motion));
		}
		if (!merge_barriers) {
			UpscalerPostBarrier(command, fg_refs.data(), 2);
		}
		buffer.InvalidateGraphicsState();
	};

	// Every 1800 requests: how many DLSS took and why the others went linear (the last one's numbers).
	// Printed at the start of request 1801, 3601, ...: each line counts exactly 1800 processed
	// requests (printed at the 1800th, the first line read 1799 of 1800).
	static std::atomic<uint32_t> stat_all {0}, stat_dlss {0}, stat_gate {0}, stat_plain {0},
	    stat_take {0};
	if (const uint32_t seen = Dlss::Capabilities() != nullptr ? stat_all.fetch_add(1, std::memory_order_relaxed) : 0;
	    seen != 0 && seen % 1800 == 0) {
		const auto& p = request.params;
		std::printf("DLSS: of 1800 requests %u upscaled; left linear: %u by the request's shape "
		            "(version %u colour %d output %d slots 2/3 %d/%d refused %u), %u not plain "
		            "(reset/encoding 0x%08x flags 0x%x motion offset %u,%u), %u by size or mode; last "
		            "render %ux%u\n",
		            stat_dlss.exchange(0), stat_gate.exchange(0), request.version, color, output,
		            slots[2].valid ? 1 : 0, slots[3].valid ? 1 : 0, g_dlss.refused, stat_plain.exchange(0),
		            p[kReset], p[kFlags], p[kMotionOffset], p[kMotionOffset + 1], stat_take.exchange(0),
		            p[kWidth], p[kHeight]);
		std::fflush(stdout);
	}
	// A preset chosen in the in-game menu gives DLSS a new try (one that failed set refused to 8).
	if (g_dlss.have && g_dlss.preset != Dlss::CurrentPreset()) {
		g_dlss.refused = 0;
	}
	if (Dlss::Capabilities() != nullptr &&
	    !(request.version == Pssr::Version && color == 1 && output == 0 && slots[2].valid &&
	      slots[3].valid && g_dlss.refused < 8)) {
		stat_gate.fetch_add(1, std::memory_order_relaxed);
	}
	// DLSS: PSSR2 requests with motion vectors (slot 2) and depth (slot 3), linear colour, plain
	// motion vectors. Anything else, or a render size no quality mode takes, scales linearly.
	if (Dlss::Capabilities() != nullptr && request.version == Pssr::Version && color == 1 &&
	    output == 0 && slots[2].valid && slots[3].valid && g_dlss.refused < 8) {
		const auto&    p     = request.params;
		const uint32_t flags = p[kFlags];
		const bool     plain = ((p[kReset] >> 16u) & 0xffu) == 0 && (flags & 4u) == 0 &&
		                       p[kMotionOffset] == 0 && p[kMotionOffset + 1] == 0;
		Dlss::Frame frame {};
		frame.x      = p[kX];
		frame.y      = p[kY];
		frame.width  = p[kWidth];
		frame.height = p[kHeight];
		static const float jitter_x = Factor(KYTY_GETENV("KYTY_DLSS_JITTER_X"));
		static const float jitter_y = Factor(KYTY_GETENV("KYTY_DLSS_JITTER_Y"));
		static const float motion_x = Factor(KYTY_GETENV("KYTY_DLSS_MOTION_X"));
		static const float motion_y = Factor(KYTY_GETENV("KYTY_DLSS_MOTION_Y"));
		frame.jitter[0]       = AsFloat(p[kJitter]) * jitter_x;
		frame.jitter[1]       = AsFloat(p[kJitter + 1]) * jitter_y;
		frame.motion_scale[0] = AsFloat(p[kMotionScale]) * motion_x;
		frame.motion_scale[1] = AsFloat(p[kMotionScale + 1]) * motion_y;
		frame.pre_exposure    = AsFloat(p[kPreExposure]) == 0.0f ? 1.0f : AsFloat(p[kPreExposure]);
		// KYTY_DLSS_DEPTH: 0 forward, 1 reverse; default the request's flag.
		static const char* depth_text = KYTY_GETENV("KYTY_DLSS_DEPTH");
		frame.reverse_depth = depth_text != nullptr && depth_text[0] != 0 ? depth_text[0] == '1'
		                                                                   : (flags & 1u) != 0;
		// KYTY_DLSS_EXPOSURE: 0 the game's exposure image, 1 DLSS's own; default the request's flag.
		static const char* exposure_text = KYTY_GETENV("KYTY_DLSS_EXPOSURE");
		frame.auto_exposure = exposure_text != nullptr && exposure_text[0] != 0
		                          ? exposure_text[0] == '1'
		                          : (flags & 2u) != 0 || !slots[4].valid;
		static std::atomic<uint32_t> described {0};
		if (described.fetch_add(1, std::memory_order_relaxed) < 3) {
			std::printf("DLSS request: render %ux%u at %u,%u jitter %.3f,%.3f motion scale %.2f,%.2f "
			            "pre-exposure %.3f flags 0x%x reset/encoding 0x%08x motion %ux%u depth %ux%u "
			            "exposure %d %s\n",
			            frame.width, frame.height, frame.x, frame.y, frame.jitter[0], frame.jitter[1],
			            frame.motion_scale[0], frame.motion_scale[1], frame.pre_exposure, flags, p[kReset],
			            slots[2].width, slots[2].height, slots[3].width, slots[3].height,
			            slots[4].valid ? 1 : 0, plain ? "" : "(not plain: linear)");
			std::fflush(stdout);
		}
		if (!plain) {
			stat_plain.fetch_add(1, std::memory_order_relaxed);
		}
		if (plain && frame.width != 0 && frame.height != 0 &&
		    frame.x + frame.width <= slots[color].width &&
		    frame.y + frame.height <= slots[color].height) {
			const auto storage_binding  = resolve(slots[output], true);
			const auto motion_binding   = resolve(slots[2]);
			const auto depth_binding    = resolve(slots[3]);
			const bool with_exposure    = slots[4].valid && !frame.auto_exposure;
			const auto exposure_binding = with_exposure ? resolve(slots[4]) : TextureBinding {};
			const auto resource = [&](const TextureBinding& binding, const PssrSlot& slot, bool write) {
				auto&      image = cache.GetImage(binding.image_id);
				const auto view  = cache.FindTexture(binding.image_id, binding.desc);
				// DLSS takes a depth image in its backing format and depth aspect.
				const bool depth  = image.info.IsDepth();
				const auto aspect = depth ? vk::ImageAspectFlags {vk::ImageAspectFlagBits::eDepth}
				                          : binding.desc.view_info.aspect;
				// The first requests' resources, for the log.
				static std::atomic<uint32_t> listed {0};
				if (listed.fetch_add(1, std::memory_order_relaxed) < 5) {
					const auto& v = binding.desc.view_info;
					std::printf("DLSS resource %s: %ux%u view format %s type %s aspect %s levels %u+%u "
					            "layers %u+%u usage %s swizzle %d%d%d%d, image format %s\n",
					            write ? "output" : "input", slot.width, slot.height,
					            vk::to_string(v.format).c_str(), vk::to_string(v.type).c_str(),
					            vk::to_string(v.aspect).c_str(), v.base_level, v.level_count, v.base_layer,
					            v.layer_count, vk::to_string(v.usage).c_str(), static_cast<int>(v.mapping.r),
					            static_cast<int>(v.mapping.g), static_cast<int>(v.mapping.b),
					            static_cast<int>(v.mapping.a), vk::to_string(image.backing.format).c_str());
					std::printf("  host image: extent %ux%ux%u samples %u levels %u layers %u, handles "
					            "view %p image %p\n",
					            image.info.extent.width, image.info.extent.height, image.info.extent.depth,
					            image.info.samples, image.info.resources.levels, image.info.resources.layers,
					            static_cast<void*>(static_cast<VkImageView>(view)),
					            static_cast<void*>(static_cast<VkImage>(image.backing.image)));
					std::fflush(stdout);
				}
				Dlss::Resource out {};
				out.view   = static_cast<VkImageView>(view);
				out.image  = static_cast<VkImage>(image.backing.image);
				out.range  = {static_cast<VkImageAspectFlags>(aspect), binding.desc.view_info.base_level,
				              1, binding.desc.view_info.base_layer, 1};
				out.format = static_cast<VkFormat>(depth ? image.backing.format
				                                         : binding.desc.view_info.format);
				out.width      = slot.width;
				out.height     = slot.height;
				out.read_write = write ? 1 : 0;
				return out;
			};
			Dlss::Resource exposure {};
			Dlss::Inputs   inputs {resource(source_binding, slots[color], false),
			                       resource(depth_binding, slots[3], false),
			                       resource(motion_binding, slots[2], false), nullptr,
			                       resource(storage_binding, slots[output], true)};
			if (with_exposure) {
				exposure        = resource(exposure_binding, slots[4], false);
				inputs.exposure = &exposure;
			}
			// KYTY_DLSS_TEST=depthcolor / mvcolor (tests): the colour image stands in for the depth
			// or the motion vectors, to tell which input the device is lost on.
			if (const char* test = KYTY_GETENV("KYTY_DLSS_TEST"); test != nullptr) {
				if (std::strstr(test, "depthcolor") != nullptr) {
					inputs.depth = inputs.color;
				}
				if (std::strstr(test, "mvcolor") != nullptr) {
					inputs.motion = inputs.color;
				}
			}
			bool reset = (p[kReset] & 0xffu) != 0;
			if (!g_dlss.have || g_dlss.preset != Dlss::CurrentPreset() ||
			    !Dlss::Takes(g_dlss.creation, frame, inputs)) {
				const auto creation = Dlss::Choose(*Dlss::Capabilities(), frame, inputs);
				if (!creation) {
					if (g_dlss.refused++ == 0) {
						std::printf("WARNING: DLSS: no quality mode takes %ux%u -> %ux%u; linear.\n",
						            frame.width, frame.height, inputs.output.width, inputs.output.height);
						std::fflush(stdout);
					}
				} else {
					if (g_dlss.feature != nullptr) {
						m_context.GetCommandScheduler().DeferOperation(
						    [feature = g_dlss.feature] { Dlss::ReleaseFeature(feature); });
					}
					buffer.EndRendering();
					g_dlss.creation = *creation;
					// NGX records straight into the command buffer with the driver's own functions.
					// With deferred recording (the record thread) everything recorded so far is
					// still in the stream: it has to reach the buffer first, or NGX's commands land
					// before the barriers above and race the stream's consumer (PORTHEON 2026-11-12:
					// the first evaluation lost the device, 8 of 8 starts).
					DrainGpuThreadCommands();
					g_dlss.preset   = Dlss::CurrentPreset();
					g_dlss.feature  = Dlss::CreateFeature(buffer.Handle(), *creation);
					g_dlss.have     = true;
					reset           = true;
					if (g_dlss.feature == nullptr) {
						g_dlss.refused = 8;
					}
				}
			}
			// KYTY_DLSS_TEST=create: the feature is made, no request is evaluated (a test).
			static const bool create_only = KYTY_GETENV("KYTY_DLSS_TEST") != nullptr &&
			                                std::strcmp(KYTY_GETENV("KYTY_DLSS_TEST"), "create") == 0;
			if (!create_only && g_dlss.have && g_dlss.feature != nullptr &&
			    Dlss::Takes(g_dlss.creation, frame, inputs)) {
				buffer.EndRendering();
				const auto command = buffer.Handle();
				const bool merge_barriers = UpscalerBarrierMergeOn();
				std::array<UpscalerImageRef, 5> refs {};
				uint32_t                        ref_count = 0;
				if (merge_barriers) {
					std::vector<vk::ImageMemoryBarrier2> barriers;
					barriers.reserve(5);
					CollectUpscalerBarriers(cache.GetImage(source_binding.image_id), vk::ImageLayout::eGeneral, false, command, barriers);
					CollectUpscalerBarriers(cache.GetImage(depth_binding.image_id), vk::ImageLayout::eGeneral, false, command, barriers);
					CollectUpscalerBarriers(cache.GetImage(motion_binding.image_id), vk::ImageLayout::eGeneral, false, command, barriers);
					if (with_exposure) {
						CollectUpscalerBarriers(cache.GetImage(exposure_binding.image_id), vk::ImageLayout::eGeneral, false, command, barriers);
					}
					CollectUpscalerBarriers(cache.GetImage(storage_binding.image_id), vk::ImageLayout::eGeneral, true, command, barriers);
					if (!barriers.empty()) {
						vk::DependencyInfo dependency {};
						dependency.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
						dependency.pImageMemoryBarriers    = barriers.data();
						DrainStats::NoteBarrier2("upscaler", dependency);
						command.pipelineBarrier2(dependency);
					}
					// Close "barrier upscaler" before NGX opens its nested nv.ngx.dlss.Evaluate label.
					GpuZones::Mark(command, DrainStats::Zone::Blit);
				} else {
					const auto transit = [&](const TextureBinding& binding, bool write) {
						cache.GetImage(binding.image_id)
						    .Transit(vk::ImageLayout::eGeneral,
						             write ? vk::AccessFlagBits2::eShaderWrite
						                   : vk::AccessFlagBits2::eShaderRead,
						             {}, command);
					};
					transit(source_binding, false);
					transit(depth_binding, false);
					transit(motion_binding, false);
					if (with_exposure) {
						transit(exposure_binding, false);
					}
					transit(storage_binding, true);
					const auto add_dlss_ref = [&](const Dlss::Resource& r, bool write) {
						vk::ImageSubresourceRange range {vk::ImageAspectFlags {r.range.aspectMask},
						                                 r.range.baseMipLevel, r.range.levelCount,
						                                 r.range.baseArrayLayer, r.range.layerCount};
						if (r.format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
						    r.format == VK_FORMAT_D24_UNORM_S8_UINT ||
						    r.format == VK_FORMAT_D16_UNORM_S8_UINT) {
							range.aspectMask |= vk::ImageAspectFlagBits::eStencil;
						}
						refs[ref_count++] = {vk::Image {r.image}, range, vk::ImageLayout::eGeneral, write};
					};
					add_dlss_ref(inputs.color, false);
					add_dlss_ref(inputs.depth, false);
					add_dlss_ref(inputs.motion, false);
					if (with_exposure) {
						add_dlss_ref(*inputs.exposure, false);
					}
					add_dlss_ref(inputs.output, true);
					UpscalerPreBarrier(command, refs.data(), ref_count);
				}
				DrainGpuThreadCommands(); // see CreateFeature above
				if (Dlss::Evaluate(command, g_dlss.feature, frame, inputs, reset)) {
					stat_dlss.fetch_add(1, std::memory_order_relaxed);
					if (!merge_barriers) {
						UpscalerPostBarrier(command, refs.data(), ref_count);
					}
					// The panel names the preset from the real render / output ratio.
					PerformanceOverlayRecordPssr(PssrUpscaler::Dlss,
					                             UpscaleQualityFromSizes(frame.width, slots[output].width),
					                             frame.width, frame.height, slots[output].width,
					                             slots[output].height);
					buffer.InvalidateGraphicsState();
					cache.MarkGpuWritten(storage_binding.image_id);
					dispatch_frame_gen(reset);
					return;
				}
				g_dlss.refused = 8;
				buffer.InvalidateGraphicsState();
			} else {
				stat_take.fetch_add(1, std::memory_order_relaxed);
			}
		}
	}

	// AMD FSR (KYTY_FSR_DIR, fsr.cpp, PORTHEON 2026-11-14): the same requests as DLSS, through AMD's
	// runtime. Only one of the two runs in a session (fsr.cpp stays off when KYTY_DLSS_DIR is set).
	if (Fsr::Active()) {
		const auto& p = request.params;
		static std::atomic<uint32_t> fsr_all {0}, fsr_done {0}, fsr_gate {0}, fsr_plain {0}, fsr_take {0};
		// Every 1800 requests (at the start of request 1801, 3601, ...): how many FSR took and why the
		// others went linear (the current request's numbers).
		if (const uint32_t seen = fsr_all.fetch_add(1, std::memory_order_relaxed); seen != 0 && seen % 1800 == 0) {
			std::printf("FSR: of 1800 requests %u upscaled; left linear: %u by the request's shape "
			            "(version %u colour %d output %d slots 2/3 %d/%d refused %u), %u not plain "
			            "(reset/encoding 0x%08x flags 0x%x motion offset %u,%u origin %u,%u), %u by size or "
			            "view; last render %ux%u\n",
			            fsr_done.exchange(0), fsr_gate.exchange(0), request.version, color, output,
			            slots[2].valid ? 1 : 0, slots[3].valid ? 1 : 0, g_fsr.refused, fsr_plain.exchange(0),
			            p[kReset], p[kFlags], p[kMotionOffset], p[kMotionOffset + 1], p[kX], p[kY],
			            fsr_take.exchange(0), p[kWidth], p[kHeight]);
			std::fflush(stdout);
		}
		// The gate DLSS uses: PSSR2, colour in slot 1, output in slot 0, motion vectors (slot 2) and
		// depth (slot 3).
		if (!(request.version == Pssr::Version && color == 1 && output == 0 && slots[2].valid &&
		      slots[3].valid && g_fsr.refused < 8)) {
			fsr_gate.fetch_add(1, std::memory_order_relaxed);
		} else {
			const uint32_t flags = p[kFlags];
			// Plain motion vectors, and (FFX has no subrect origin) the render size at the colour
			// image's top left corner.
			const bool plain = ((p[kReset] >> 16u) & 0xffu) == 0 && (flags & 4u) == 0 &&
			                   p[kMotionOffset] == 0 && p[kMotionOffset + 1] == 0 && p[kX] == 0 &&
			                   p[kY] == 0;
			Fsr::Frame frame {};
			frame.width  = p[kWidth];
			frame.height = p[kHeight];
			// KYTY_FSR_<name>: float factors for tests (default 1), as KYTY_DLSS_<name>.
			static const float jitter_x = Factor(KYTY_GETENV("KYTY_FSR_JITTER_X"));
			static const float jitter_y = Factor(KYTY_GETENV("KYTY_FSR_JITTER_Y"));
			static const float motion_x = Factor(KYTY_GETENV("KYTY_FSR_MOTION_X"));
			static const float motion_y = Factor(KYTY_GETENV("KYTY_FSR_MOTION_Y"));
			frame.jitter[0]       = AsFloat(p[kJitter]) * jitter_x;
			frame.jitter[1]       = AsFloat(p[kJitter + 1]) * jitter_y;
			frame.motion_scale[0] = AsFloat(p[kMotionScale]) * motion_x;
			frame.motion_scale[1] = AsFloat(p[kMotionScale + 1]) * motion_y;
			// Passed exactly as the game sends it (mostly 0.001); FFX needs > 0, so 0 means 1.0 as
			// for DLSS.
			const float pre_exposure = AsFloat(p[kPreExposure]);
			frame.pre_exposure       = pre_exposure > 0.0f ? pre_exposure : 1.0f;
			const float near_plane   = AsFloat(p[kNear]);
			const float far_plane    = AsFloat(p[kFar]);
			if (near_plane > 0.0f && far_plane > near_plane && far_plane < 1.0e30f) {
				frame.near_plane = near_plane;
				frame.far_plane  = far_plane;
			}
			// KYTY_FSR_DEPTH: 0 forward, 1 reverse; KYTY_FSR_EXPOSURE: 0 the game's exposure image,
			// 1 FSR's own; default the request's flags (tests, as the KYTY_DLSS_ ones).
			static const char* depth_text    = KYTY_GETENV("KYTY_FSR_DEPTH");
			static const char* exposure_text = KYTY_GETENV("KYTY_FSR_EXPOSURE");
			frame.reverse_depth = depth_text != nullptr && depth_text[0] != 0 ? depth_text[0] == '1'
			                                                                   : (flags & 1u) != 0;
			frame.auto_exposure = exposure_text != nullptr && exposure_text[0] != 0
			                          ? exposure_text[0] == '1'
			                          : (flags & 2u) != 0 || !slots[4].valid;
			static std::atomic<uint32_t> described {0};
			if (described.fetch_add(1, std::memory_order_relaxed) < 3) {
				std::printf("FSR request: render %ux%u at %u,%u jitter %.3f,%.3f motion scale %.2f,%.2f "
				            "pre-exposure %.4f near %.3f far %.1f flags 0x%x reset/encoding 0x%08x motion %ux%u "
				            "depth %ux%u exposure %d %s\n",
				            frame.width, frame.height, p[kX], p[kY], frame.jitter[0], frame.jitter[1],
				            frame.motion_scale[0], frame.motion_scale[1], frame.pre_exposure,
				            frame.near_plane, frame.far_plane, flags, p[kReset], slots[2].width,
				            slots[2].height, slots[3].width, slots[3].height, slots[4].valid ? 1 : 0,
				            plain ? "" : "(not plain: linear)");
				std::fflush(stdout);
			}
			if (!plain) {
				fsr_plain.fetch_add(1, std::memory_order_relaxed);
			} else if (frame.width == 0 || frame.height == 0 || frame.width > slots[color].width ||
			           frame.height > slots[color].height || frame.width > slots[output].width ||
			           frame.height > slots[output].height) {
				fsr_take.fetch_add(1, std::memory_order_relaxed);
			} else {
				const auto storage_binding  = resolve(slots[output], true);
				const auto motion_binding   = resolve(slots[2]);
				const auto depth_binding    = resolve(slots[3]);
				const bool with_exposure    = slots[4].valid && !frame.auto_exposure;
				const auto exposure_binding = with_exposure ? resolve(slots[4]) : TextureBinding {};
				// AMD's runtime makes its own views of mip 0, layer 0: the image handle, its size and
				// format (the backing one for depth, whose image has no other view format; the view's
				// otherwise, e.g. 11_11_10 float colour in a 10_10_10_2 image).
				bool       whole    = true;
				const auto image_of = [&](const TextureBinding& binding, const PssrSlot& slot) {
					auto&       image = cache.GetImage(binding.image_id);
					const auto& view  = binding.desc.view_info;
					// (An image smaller than the request says would be read past its end.)
					whole = whole && view.base_level == 0 && view.base_layer == 0 && image.info.samples <= 1 &&
					        image.info.extent.width >= slot.width && image.info.extent.height >= slot.height;
					Fsr::Image out {};
					out.image   = static_cast<VkImage>(image.backing.image);
					out.depth   = image.info.IsDepth();
					out.format  = static_cast<VkFormat>(out.depth ? image.backing.format : view.format);
					out.stencil = out.depth && (out.format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
					                            out.format == VK_FORMAT_D24_UNORM_S8_UINT ||
					                            out.format == VK_FORMAT_D16_UNORM_S8_UINT);
					out.width   = slot.width;
					out.height  = slot.height;
					return out;
				};
				Fsr::Image  exposure {};
				Fsr::Inputs inputs {image_of(source_binding, slots[color]), image_of(depth_binding, slots[3]),
				                    image_of(motion_binding, slots[2]), nullptr,
				                    image_of(storage_binding, slots[output])};
				if (with_exposure) {
					exposure        = image_of(exposure_binding, slots[4]);
					inputs.exposure = &exposure;
				}
				static std::atomic<uint32_t> listed {0};
				if (listed.fetch_add(1, std::memory_order_relaxed) < 2) {
					const auto name = [](VkFormat format) { return vk::to_string(static_cast<vk::Format>(format)); };
					std::printf("FSR inputs: colour %s %ux%u, depth %s%s %ux%u, motion %s %ux%u, exposure %s, "
					            "output %s %ux%u%s\n",
					            name(inputs.color.format).c_str(), inputs.color.width, inputs.color.height,
					            name(inputs.depth.format).c_str(), inputs.depth.stencil ? " (with stencil)" : "",
					            inputs.depth.width, inputs.depth.height, name(inputs.motion.format).c_str(),
					            inputs.motion.width, inputs.motion.height,
					            with_exposure ? name(exposure.format).c_str() : "none (FSR's own)",
					            name(inputs.output.format).c_str(), inputs.output.width, inputs.output.height,
					            whole ? "" : " (not a whole image: linear)");
					std::fflush(stdout);
				}
				if (!whole) {
					fsr_take.fetch_add(1, std::memory_order_relaxed);
				} else {
					bool reset = (p[kReset] & 0xffu) != 0;
					if (!Fsr::Takes(g_fsr.context, inputs.output.width, inputs.output.height, frame.reverse_depth,
					                frame.auto_exposure)) {
						if (g_fsr.context != nullptr) {
							m_context.GetCommandScheduler().DeferOperation(
							    [context = g_fsr.context] { Fsr::Release(context); });
							g_fsr.context = nullptr;
						}
						// AMD's runtime works with its own Vulkan functions: what the record thread still
						// holds reaches the buffer first (as for NGX above).
						buffer.EndRendering();
						DrainGpuThreadCommands();
						g_fsr.context = Fsr::Create(frame.width, frame.height, inputs.output.width,
						                            inputs.output.height, frame.reverse_depth, frame.auto_exposure);
						reset = true;
						if (g_fsr.context == nullptr) {
							g_fsr.refused = 8;
						}
					}
					if (g_fsr.context != nullptr) {
						buffer.EndRendering();
						const auto command = buffer.Handle();
						const bool merge_barriers = UpscalerBarrierMergeOn();
						std::array<UpscalerImageRef, 5> refs {};
						uint32_t                        ref_count = 0;
						if (merge_barriers) {
							std::vector<vk::ImageMemoryBarrier2> barriers;
							barriers.reserve(5);
							CollectUpscalerBarriers(cache.GetImage(source_binding.image_id), vk::ImageLayout::eShaderReadOnlyOptimal, false, command, barriers);
							CollectUpscalerBarriers(cache.GetImage(depth_binding.image_id), vk::ImageLayout::eShaderReadOnlyOptimal, false, command, barriers);
							CollectUpscalerBarriers(cache.GetImage(motion_binding.image_id), vk::ImageLayout::eShaderReadOnlyOptimal, false, command, barriers);
							if (with_exposure) {
								CollectUpscalerBarriers(cache.GetImage(exposure_binding.image_id), vk::ImageLayout::eShaderReadOnlyOptimal, false, command, barriers);
							}
							CollectUpscalerBarriers(cache.GetImage(storage_binding.image_id), vk::ImageLayout::eGeneral, true, command, barriers);
							if (!barriers.empty()) {
								vk::DependencyInfo dependency {};
								dependency.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
								dependency.pImageMemoryBarriers    = barriers.data();
								DrainStats::NoteBarrier2("upscaler", dependency);
								command.pipelineBarrier2(dependency);
							}
							GpuZones::Mark(command, DrainStats::Zone::Blit);
						} else {
							const auto transit = [&](const TextureBinding& binding, bool write) {
								cache.GetImage(binding.image_id)
								    .Transit(write ? vk::ImageLayout::eGeneral : vk::ImageLayout::eShaderReadOnlyOptimal,
								             write ? vk::AccessFlagBits2::eShaderWrite : vk::AccessFlagBits2::eShaderRead,
								             {}, command);
							};
							transit(source_binding, false);
							transit(depth_binding, false);
							transit(motion_binding, false);
							if (with_exposure) {
								transit(exposure_binding, false);
							}
							transit(storage_binding, true);
							const auto add_fsr_ref = [&](const Fsr::Image& r, bool write) {
								const vk::ImageAspectFlags aspect =
								    r.depth ? (r.stencil ? (vk::ImageAspectFlagBits::eDepth |
								                            vk::ImageAspectFlagBits::eStencil)
								                         : vk::ImageAspectFlags {vk::ImageAspectFlagBits::eDepth})
								            : vk::ImageAspectFlags {vk::ImageAspectFlagBits::eColor};
								refs[ref_count++] = {vk::Image {r.image}, {aspect, 0, 1, 0, 1},
								                     write ? vk::ImageLayout::eGeneral
								                           : vk::ImageLayout::eShaderReadOnlyOptimal,
								                     write};
							};
							add_fsr_ref(inputs.color, false);
							add_fsr_ref(inputs.depth, false);
							add_fsr_ref(inputs.motion, false);
							if (with_exposure) {
								add_fsr_ref(*inputs.exposure, false);
							}
							add_fsr_ref(inputs.output, true);
							UpscalerPreBarrier(command, refs.data(), ref_count);
						}
						DrainGpuThreadCommands(); // AMD's runtime records straight into the buffer
						if (Fsr::Dispatch(command, g_fsr.context, frame, inputs, reset)) {
							fsr_done.fetch_add(1, std::memory_order_relaxed);
							if (!merge_barriers) {
								UpscalerPostBarrier(command, refs.data(), ref_count);
							}
							PerformanceOverlayRecordPssr(
							    Fsr::IsFsr4(g_fsr.context) ? PssrUpscaler::Fsr4 : PssrUpscaler::Fsr3,
							    UpscaleQualityFromSizes(frame.width, slots[output].width), frame.width,
							    frame.height, slots[output].width, slots[output].height);
							buffer.InvalidateGraphicsState();
							cache.MarkGpuWritten(storage_binding.image_id);
							dispatch_frame_gen(reset);
							return;
						}
						g_fsr.refused = 8;
						buffer.InvalidateGraphicsState();
					}
				}
			}
		}
	}

	// Drawn through views in the T# formats: the host image can have another base format (the title:
	// the colour input is written as 11_11_10 float into an image created as 10_10_10_2 unorm,
	// which vkCmdBlitImage decoded as unorm - false colours, 2026-10-29).
	const auto source_view = cache.FindTexture(source_binding.image_id, source_binding.desc);
	buffer.EndRendering();
	cache.GetBlitHelper().ScaleColor(buffer.Handle(), source, source_view,
	                                 {slots[color].width, slots[color].height}, target,
	                                 slots[output].format, {slots[output].width, slots[output].height});
	// The stretch: the engine's own stand-in when no upscaler was asked for, or a fallback when DLSS
	// or FSR was asked for (UFC6.exe sets KYTY_DLSS_DIR / KYTY_FSR_DIR only for an upscaler preset)
	// but did not take this request or never started (the "DLSS:" / "FSR:" lines say why).
	static const bool upscaler_asked = [] {
		const char* dlss = KYTY_GETENV("KYTY_DLSS_DIR");
		const char* fsr  = KYTY_GETENV("KYTY_FSR_DIR");
		return (dlss != nullptr && dlss[0] != 0) || (fsr != nullptr && fsr[0] != 0);
	}();
	PerformanceOverlayRecordPssr(Dlss::Capabilities() != nullptr || Fsr::Active() || upscaler_asked
	                                 ? PssrUpscaler::LinearFallback
	                                 : PssrUpscaler::Linear,
	                             UpscaleQuality::Unknown, slots[color].width, slots[color].height,
	                             slots[output].width, slots[output].height);
	buffer.InvalidateGraphicsState();
	cache.MarkGpuWritten(target_binding.image_id);
	dispatch_frame_gen(false);
}

} // namespace Libs::Graphics
