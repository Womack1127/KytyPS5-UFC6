// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/pipeline/shaderResourceBarrier.h"

#include "common/assert.h"
#include "common/switches.h"
#include "graphics/host_gpu/portability.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/shader/shader.h"
#include "graphics/shader/shaderBindings.h"

#include <cstdlib>
#include <cstring>

namespace Libs::Graphics {

vk::ShaderStageFlagBits NativeShaderStage(ShaderType stage) {
	switch (stage) {
		case ShaderType::Local:
		case ShaderType::Vertex: return vk::ShaderStageFlagBits::eVertex;
		case ShaderType::Mesh: return vk::ShaderStageFlagBits::eMeshEXT;
		case ShaderType::TessellationControl: return vk::ShaderStageFlagBits::eTessellationControl;
		case ShaderType::TessellationEvaluation:
			return vk::ShaderStageFlagBits::eTessellationEvaluation;
		case ShaderType::Pixel: return vk::ShaderStageFlagBits::eFragment;
		case ShaderType::Compute: return vk::ShaderStageFlagBits::eCompute;
		default: EXIT("unknown native shader stage\n");
	}
}

vk::PipelineStageFlags ShaderPipelineStages(vk::ShaderStageFlags stages) {
	vk::PipelineStageFlags result = {};
	if (stages & vk::ShaderStageFlagBits::eVertex) {
		result |= vk::PipelineStageFlagBits::eVertexShader;
	}
	if (stages & vk::ShaderStageFlagBits::eMeshEXT) {
		result |= vk::PipelineStageFlagBits::eMeshShaderEXT;
	}
	if (stages & vk::ShaderStageFlagBits::eTessellationControl) {
		result |= vk::PipelineStageFlagBits::eTessellationControlShader;
	}
	if (stages & vk::ShaderStageFlagBits::eTessellationEvaluation) {
		result |= vk::PipelineStageFlagBits::eTessellationEvaluationShader;
	}
	if (stages & vk::ShaderStageFlagBits::eFragment) {
		result |= vk::PipelineStageFlagBits::eFragmentShader;
	}
	if (stages & vk::ShaderStageFlagBits::eCompute) {
		result |= vk::PipelineStageFlagBits::eComputeShader;
	}
	EXIT_IF(!result);
	return result;
}

vk::MemoryBarrier MakeShaderWriteDependency() {
	vk::MemoryBarrier barrier {};
	barrier.srcAccessMask = vk::AccessFlagBits::eShaderWrite;
	barrier.dstAccessMask = vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite |
	                        vk::AccessFlagBits::eVertexAttributeRead |
	                        vk::AccessFlagBits::eIndexRead | vk::AccessFlagBits::eUniformRead |
	                        vk::AccessFlagBits::eTransferRead | vk::AccessFlagBits::eTransferWrite |
	                        vk::AccessFlagBits::eColorAttachmentRead |
	                        vk::AccessFlagBits::eColorAttachmentWrite;
	return barrier;
}

static bool ShaderBarrierNarrowOn() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_SHADER_BARRIER_NARROW");
		return text != nullptr && text[0] == '1';
	}();
	if (!enabled || !Portability::Allow(Portability::Switch::ShaderBarrierNarrow)) {
		return false;
	}
	static FileSwitch off(KYTY_GETENV("KYTY_SHADER_BARRIER_NARROW_OFF_FILE"), "shader-barrier");
	return !off.Exists();
}

vk::MemoryBarrier MakeShaderAccessDependency() {
	vk::MemoryBarrier barrier {};
	if (ShaderBarrierNarrowOn()) {
		barrier.srcAccessMask = vk::AccessFlagBits::eShaderWrite;
		barrier.dstAccessMask = LaterAccessOr(
		    LaterSite::Dispatch,
		    vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite |
		        vk::AccessFlagBits::eVertexAttributeRead | vk::AccessFlagBits::eIndexRead |
		        vk::AccessFlagBits::eUniformRead | vk::AccessFlagBits::eIndirectCommandRead |
		        vk::AccessFlagBits::eTransferRead | vk::AccessFlagBits::eTransferWrite |
		        vk::AccessFlagBits::eColorAttachmentRead | vk::AccessFlagBits::eColorAttachmentWrite |
		        vk::AccessFlagBits::eDepthStencilAttachmentRead |
		        vk::AccessFlagBits::eDepthStencilAttachmentWrite);
	} else {
		barrier.srcAccessMask = vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite;
		barrier.dstAccessMask =
		    LaterAccessOr(LaterSite::Dispatch, vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite);
	}
	return barrier;
}

vk::MemoryBarrier MakeShaderWriteHazardDependency() {
	vk::MemoryBarrier barrier {};
	barrier.srcAccessMask = ShaderBarrierNarrowOn()
	                            ? (vk::AccessFlagBits::eShaderWrite | vk::AccessFlagBits::eTransferWrite |
	                               vk::AccessFlagBits::eColorAttachmentWrite |
	                               vk::AccessFlagBits::eDepthStencilAttachmentWrite)
	                            : (vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite);
	barrier.dstAccessMask = vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite;
	return barrier;
}

vk::BufferMemoryBarrier MakeGdsDependency(vk::Buffer buffer) {
	EXIT_IF(buffer == nullptr);

	vk::BufferMemoryBarrier barrier {};
	barrier.srcAccessMask = vk::AccessFlagBits::eHostWrite | vk::AccessFlagBits::eTransferWrite |
	                        vk::AccessFlagBits::eShaderWrite;
	barrier.dstAccessMask = vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.buffer              = buffer;
	barrier.offset              = 0;
	barrier.size                = VK_WHOLE_SIZE;
	return barrier;
}

uint32_t GlobalBarrierLiteLevel() noexcept {
	static const uint32_t level = [] {
		const char* text = KYTY_GETENV("KYTY_GLOBAL_BARRIER_LITE");
		return text != nullptr ? static_cast<uint32_t>(std::strtoul(text, nullptr, 10)) : 0u;
	}();
	// KYTY_DEBUG_AB=barrierlite: full barriers again in the ab=off windows (in-run comparison), or
	// level KYTY_GLOBAL_BARRIER_LITE_AB_OFF there (2 against 1).
	static const bool     ab        = AbSelected("barrierlite");
	static const uint32_t off_level = [] {
		const char* text = KYTY_GETENV("KYTY_GLOBAL_BARRIER_LITE_AB_OFF");
		return text != nullptr ? static_cast<uint32_t>(std::strtoul(text, nullptr, 10)) : 0u;
	}();
	if (!Portability::Allow(Portability::Switch::GlobalBarrierLite)) {
		return 0u;
	}
	return ab && AbFeatureOff() ? off_level : level;
}

bool GlobalBarrierLiteEnabled() noexcept {
	return GlobalBarrierLiteLevel() != 0;
}

bool HasShaderBufferWrites(const ShaderStageRuntime& runtime) {
	EXIT_IF(!runtime);
	const auto& program   = *runtime.program;
	const auto& resources = *runtime.resources;
	EXIT_IF(resources.buffers.size() != program.info.buffers.size());
	// Address writes reach memory outside the bound descriptors (upstream 70668fbd9). With
	// KYTY_GLOBAL_BARRIER_LITE the game's flush events no longer order them with a full barrier,
	// so such a draw defers its own write barrier like a descriptor-writing one.
	bool has_writes = GlobalBarrierLiteEnabled() && program.has_address_writes;
	for (uint32_t i = 0; i < program.info.buffers.size(); i++) {
		if (!program.info.buffers[i].written) {
			continue;
		}
		const auto& value = resources.buffers[i];
		EXIT_IF(value.dword_count < 4);
		ShaderBufferResource descriptor;
		std::memcpy(descriptor.fields, value.dwords.data(), sizeof(descriptor.fields));
		// A zero stride means byte addressing. For either addressing mode a nonzero record
		// count is exactly the condition for a nonempty descriptor range.
		has_writes |= descriptor.Base48() != 0 && descriptor.NumRecords() != 0;
	}
	return has_writes;
}

void ShaderAccessBarrier(vk::CommandBuffer vk_buffer, vk::PipelineStageFlags source_stages) {
	EXIT_IF(vk_buffer == nullptr || !source_stages);
	const auto barrier = MakeShaderAccessDependency();
	const auto dst_stages = ShaderBarrierNarrowOn()
	                            ? (vk::PipelineStageFlagBits::eDrawIndirect |
	                               vk::PipelineStageFlagBits::eComputeShader |
	                               vk::PipelineStageFlagBits::eAllGraphics |
	                               vk::PipelineStageFlagBits::eTransfer)
	                            : vk::PipelineStageFlags {vk::PipelineStageFlagBits::eAllCommands};
	vk_buffer.pipelineBarrier(source_stages, dst_stages, vk::DependencyFlags {}, 1, &barrier, 0,
	                          nullptr, 0, nullptr);
}

void ShaderWriteHazardBarrier(vk::CommandBuffer      vk_buffer,
                              vk::PipelineStageFlags destination_stages) {
	EXIT_IF(vk_buffer == nullptr || !destination_stages);
	const auto barrier = MakeShaderWriteHazardDependency();
	const auto src_stages = ShaderBarrierNarrowOn()
	                            ? (vk::PipelineStageFlagBits::eComputeShader |
	                               vk::PipelineStageFlagBits::eAllGraphics |
	                               vk::PipelineStageFlagBits::eTransfer)
	                            : vk::PipelineStageFlags {vk::PipelineStageFlagBits::eAllCommands};
	vk_buffer.pipelineBarrier(src_stages, destination_stages, vk::DependencyFlags {}, 1, &barrier,
	                          0, nullptr, 0, nullptr);
}

void ShaderWriteBarrier(vk::CommandBuffer vk_buffer, vk::PipelineStageFlags source_stages) {
	EXIT_IF(vk_buffer == nullptr || !source_stages);
	const auto barrier = MakeShaderWriteDependency();
	vk_buffer.pipelineBarrier(source_stages,
	                          vk::PipelineStageFlagBits::eComputeShader |
	                              vk::PipelineStageFlagBits::eAllGraphics |
	                              vk::PipelineStageFlagBits::eTransfer,
	                          vk::DependencyFlags {}, 1, &barrier, 0, nullptr, 0, nullptr);
}

} // namespace Libs::Graphics
