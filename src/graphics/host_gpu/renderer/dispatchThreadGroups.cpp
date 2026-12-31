// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/dispatchThreadGroups.h"

#include "common/alignment.h"
#include "common/assert.h"
#include "common/switches.h"
#include "gpu_tiler_shaders/dispatch_thread_groups_spv.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/engineSets.h"
#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstring>

namespace Libs::Graphics {

namespace {

// Mirrors the push-constant block of dispatch_thread_groups.comp.
struct ShaderParams {
	uint32_t arguments_word;
	uint32_t output_word;
	uint32_t group_size_x;
	uint32_t group_size_y;
	uint32_t group_size_z;
	uint32_t extent_word;
	uint32_t max_groups;
	uint32_t shader_low;
};

// KYTY_TC_BARRIER_NARROW=1 (cloud-35): narrow DispatchThreadGroups pre-barrier from eAllCommands
// to exact buffer-accessing/writing stages (excluding ROP color/depth stages).
bool TcBarrierNarrowOn() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_TC_BARRIER_NARROW");
		return text != nullptr && text[0] == '1';
	}();
	return enabled;
}

// KYTY_TC_IN_CHAIN=1 (cloud-35): also make prior writes visible to eDrawIndirect on emit_before
// so CommandBuffer::SetIndirectArgsVisible() is sound for both thread-count and non-thread-count
// indirect dispatches later in the same compute chain.
bool TcInChainOn() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_TC_IN_CHAIN");
		return text != nullptr && text[0] == '1';
	}();
	return enabled;
}

void NoteTcBeforeNarrow(bool merged) {
	thread_local uint64_t                              merged_count   = 0;
	thread_local uint64_t                              unmerged_count = 0;
	thread_local std::chrono::steady_clock::time_point next_print {};
	if (merged) {
		merged_count++;
	} else {
		unmerged_count++;
	}
	const auto now = std::chrono::steady_clock::now();
	if (next_print == std::chrono::steady_clock::time_point {}) {
		next_print = now + std::chrono::seconds(5);
		return;
	}
	if (now >= next_print) {
		next_print = now + std::chrono::seconds(5);
		std::printf("tc-barrier-narrow: before_merged=%" PRIu64 " before_unmerged=%" PRIu64 "\n",
		            merged_count, unmerged_count);
		std::fflush(stdout);
	}
}

} // namespace

DispatchThreadGroups::DispatchThreadGroups(GraphicContext& graphics, CommandScheduler& scheduler)
    : m_graphics(graphics),
      m_report(std::make_unique<Buffer>(graphics, scheduler, MemoryUsage::Download, 0, AllFlags, 16)) {
	std::memset(m_report->Mapped().data(), 0, 16);
	m_report->Flush(0, 16);
	const vk::DescriptorSetLayoutBinding bindings[] {
	    {0, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
	    {1, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
	    {2, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
	    {3, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute, nullptr},
	};
	vk::DescriptorSetLayoutCreateInfo layout_info {};
	layout_info.flags        = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR;
	layout_info.bindingCount = std::size(bindings);
	layout_info.pBindings    = bindings;
	RequireVulkanSuccess(
	    graphics.device.createDescriptorSetLayout(&layout_info, nullptr, &m_descriptor_layout),
	    "create dispatch thread groups descriptor layout");

	const vk::PushConstantRange push_range {vk::ShaderStageFlagBits::eCompute, 0,
	                                        sizeof(ShaderParams)};
	vk::PipelineLayoutCreateInfo pipeline_layout_info {};
	pipeline_layout_info.setLayoutCount         = 1;
	pipeline_layout_info.pSetLayouts            = &m_descriptor_layout;
	pipeline_layout_info.pushConstantRangeCount = 1;
	pipeline_layout_info.pPushConstantRanges    = &push_range;
	RequireVulkanSuccess(graphics.device.createPipelineLayout(&pipeline_layout_info, nullptr,
	                                                          &m_pipeline_layout),
	                     "create dispatch thread groups pipeline layout");

	const auto module = CompileSPV(DISPATCH_THREAD_GROUPS_SPV, graphics.device);
	vk::PipelineShaderStageCreateInfo stage {};
	stage.stage  = vk::ShaderStageFlagBits::eCompute;
	stage.module = module;
	stage.pName  = "main";
	vk::ComputePipelineCreateInfo pipeline_info {};
	pipeline_info.stage  = stage;
	pipeline_info.layout = m_pipeline_layout;
	const auto result =
	    graphics.device.createComputePipelines(nullptr, 1, &pipeline_info, nullptr, &m_pipeline);
	graphics.device.destroyShaderModule(module, nullptr);
	RequireVulkanSuccess(result, "create dispatch thread groups pipeline");
	SetVulkanObjectNameF(graphics.device, m_pipeline, "Kyty.DispatchThreadGroups");
}

DispatchThreadGroups::~DispatchThreadGroups() {
	if (m_pipeline != nullptr) {
		m_graphics.device.destroyPipeline(m_pipeline, nullptr);
	}
	if (m_pipeline_layout != nullptr) {
		m_graphics.device.destroyPipelineLayout(m_pipeline_layout, nullptr);
	}
	if (m_descriptor_layout != nullptr) {
		m_graphics.device.destroyDescriptorSetLayout(m_descriptor_layout, nullptr);
	}
}

void DispatchThreadGroups::Record(vk::CommandBuffer command, const Buffer& arguments,
                                  uint64_t arguments_offset, const Buffer& output,
                                  uint64_t output_offset, const std::array<uint32_t, 3>& group_size,
                                  const vk::DescriptorBufferInfo& extent, uint32_t extent_dword,
                                  uint32_t max_groups, uint64_t shader_hash, bool merge_barriers,
                                  bool emit_before, bool emit_after) {
	ReportClipped();
	const auto alignment = m_graphics.StorageMinAlignment();
	EXIT_IF(arguments_offset % sizeof(uint32_t) != 0 || output_offset % sizeof(uint32_t) != 0);
	const auto arguments_binding = Common::AlignDown(arguments_offset, alignment);
	const auto output_binding    = Common::AlignDown(output_offset, alignment);
	const auto arguments_size    = arguments_offset - arguments_binding + ArgumentsSize;
	const auto output_size       = output_offset - output_binding + OutputSize;
	EXIT_IF(arguments_binding > arguments.Size() ||
	        arguments_size > arguments.Size() - arguments_binding ||
	        output_binding > output.Size() || output_size > output.Size() - output_binding);

	// The game's dispatch wrote the arguments earlier in this queue, and an earlier dispatch may
	// still read a slot this ring is reusing.
	if (emit_before) {
		vk::MemoryBarrier2 before {};
		if (TcBarrierNarrowOn()) {
			constexpr vk::PipelineStageFlags2 kBufferWriteStages =
			    vk::PipelineStageFlagBits2::eVertexShader |
			    vk::PipelineStageFlagBits2::eTessellationControlShader |
			    vk::PipelineStageFlagBits2::eTessellationEvaluationShader |
			    vk::PipelineStageFlagBits2::eGeometryShader |
			    vk::PipelineStageFlagBits2::eFragmentShader |
			    vk::PipelineStageFlagBits2::eComputeShader |
			    vk::PipelineStageFlagBits2::eTransfer;
			constexpr vk::PipelineStageFlags2 kBufferAccessStages =
			    kBufferWriteStages | vk::PipelineStageFlagBits2::eVertexInput |
			    vk::PipelineStageFlagBits2::eDrawIndirect;
			// ROP (color/depth attachment) stages never read or write Vulkan buffers; image
			// attachment-to-storage transitions carry their own Image::Transit barriers.
			before.srcStageMask = merge_barriers ? kBufferAccessStages : kBufferWriteStages;
			before.srcAccessMask =
			    merge_barriers
			        ? (vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite |
			           vk::AccessFlagBits2::eUniformRead |
			           vk::AccessFlagBits2::eVertexAttributeRead |
			           vk::AccessFlagBits2::eIndexRead |
			           vk::AccessFlagBits2::eIndirectCommandRead |
			           vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite)
			        : (vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eTransferWrite);
			NoteTcBeforeNarrow(merge_barriers);
		} else {
			before.srcStageMask = vk::PipelineStageFlagBits2::eAllCommands;
			// KYTY_THREADCOUNT_MERGE: reads too, so this barrier also stands in for the dispatch's own
			// write-hazard barrier (AllCommands read/write -> compute) that the caller then skips.
			before.srcAccessMask = merge_barriers
			                           ? (vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite)
			                           : vk::AccessFlagBits2::eMemoryWrite;
		}
		before.dstStageMask  = vk::PipelineStageFlagBits2::eComputeShader;
		before.dstAccessMask = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
		if (TcInChainOn()) {
			before.dstStageMask |= vk::PipelineStageFlagBits2::eDrawIndirect;
			before.dstAccessMask |= vk::AccessFlagBits2::eIndirectCommandRead;
		}
		vk::DependencyInfo dependency {};
		dependency.memoryBarrierCount = 1;
		dependency.pMemoryBarriers    = &before;
		DrainStats::NoteBarrier2("dispatch thread-count pass", dependency);
		command.pipelineBarrier2(dependency);
	}

	// The shader data is uploaded at a storage-aligned offset (NativeUpload). Without an extent the
	// output stands in for the unused binding.
	const bool with_extent = extent.buffer != nullptr;
	EXIT_IF(with_extent && (extent.offset % alignment != 0 ||
	                        (uint64_t {extent_dword} + 3u) * sizeof(uint32_t) > extent.range));
	const vk::DescriptorBufferInfo infos[] {
	    {arguments.Handle(), arguments_binding, arguments_size},
	    {output.Handle(), output_binding, output_size},
	    with_extent ? extent : vk::DescriptorBufferInfo {output.Handle(), output_binding, output_size},
	    {m_report->Handle(), 0, m_report->Size()},
	};
	std::array<vk::WriteDescriptorSet, 4> writes {};
	for (uint32_t index = 0; index < writes.size(); ++index) {
		writes[index].dstBinding      = index;
		writes[index].descriptorCount = 1;
		writes[index].descriptorType  = vk::DescriptorType::eStorageBuffer;
		writes[index].pBufferInfo     = &infos[index];
	}
	const ShaderParams shader_params {
	    .arguments_word =
	        static_cast<uint32_t>((arguments_offset - arguments_binding) / sizeof(uint32_t)),
	    .output_word  = static_cast<uint32_t>((output_offset - output_binding) / sizeof(uint32_t)),
	    .group_size_x = std::max(group_size[0], 1u),
	    .group_size_y = std::max(group_size[1], 1u),
	    .group_size_z = std::max(group_size[2], 1u),
	    .extent_word  = with_extent ? extent_dword : UINT32_MAX,
	    .max_groups   = max_groups,
	    .shader_low   = static_cast<uint32_t>(shader_hash),
	};
	command.bindPipeline(vk::PipelineBindPoint::eCompute, m_pipeline);
	PushEngineSet(command, vk::PipelineBindPoint::eCompute, m_pipeline_layout, writes);
	command.pushConstants(m_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0,
	                      sizeof(shader_params), &shader_params);
	command.dispatch(1, 1, 1);

	if (emit_after) {
		RecordPostBarrier(command, merge_barriers, with_extent);
	}
}

void DispatchThreadGroups::RecordPostBarrier(vk::CommandBuffer command, bool merge_barriers,
                                             bool with_extent) {
	vk::MemoryBarrier2 after {};
	after.srcStageMask         = vk::PipelineStageFlagBits2::eComputeShader;
	after.srcAccessMask        = vk::AccessFlagBits2::eShaderWrite;
	after.dstStageMask         = vk::PipelineStageFlagBits2::eDrawIndirect;
	after.dstAccessMask        = vk::AccessFlagBits2::eIndirectCommandRead;
	if (!merge_barriers || with_extent) {
		after.dstStageMask |= vk::PipelineStageFlagBits2::eComputeShader;
		after.dstAccessMask |= vk::AccessFlagBits2::eShaderStorageRead;
	}
	vk::DependencyInfo dependency {};
	dependency.memoryBarrierCount = 1;
	dependency.pMemoryBarriers = &after;
	DrainStats::NoteBarrier2("dispatch thread-count pass", dependency);
	command.pipelineBarrier2(dependency);
}

// The report is read as the GPU left it by now (an earlier dispatch's pass, maybe a frame late):
// a line at the first cut and at every tenfold count.
void DispatchThreadGroups::ReportClipped() {
	if (!m_report->IsCoherent()) {
		m_report->Invalidate(0, 8);
	}
	uint32_t words[2] {};
	std::memcpy(words, m_report->Mapped().data(), sizeof(words));
	if (words[0] == m_reported || (m_reported != 0 && words[0] < m_reported * 10u)) {
		return;
	}
	m_reported = words[0];
	std::printf("dispatch-groups: %u indirect dispatches asked more groups than their LDS binding holds "
	            "and were cut down (last: shader ...%08x)\n",
	            words[0], words[1]);
	std::fflush(stdout);
}

} // namespace Libs::Graphics
