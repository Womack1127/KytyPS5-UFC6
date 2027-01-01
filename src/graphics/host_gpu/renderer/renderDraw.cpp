// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/hitStats.h"
#include "graphics/host_gpu/renderer/forkJoin.h"
#include "graphics/host_gpu/renderer/passCensus.h"
#include "graphics/host_gpu/renderer/renderDraw.h"

#include "common/assert.h"
#include "common/common.h"
#include "common/debugCounters.h"
#include "common/emulatorConfig.h"
#include "common/file.h"
#include "common/logging/log.h"
#include "common/profiler.h"
#include "common/stringUtils.h"
#include "common/threads.h"
#include "common/switches.h"
#include "graphics/guest_gpu/gpu_defs.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/guest_gpu/hardwareContext.h"
#include "graphics/guest_gpu/tile.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/colorRenderTarget.h"
#include "graphics/host_gpu/renderer/crowd.h"
#include "graphics/host_gpu/renderer/threadSampler.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/depthRenderTarget.h"
#include "graphics/host_gpu/renderer/drawTemplateCounts.h"
#include "graphics/host_gpu/renderer/frameCensus.h"
#include "graphics/host_gpu/handleRegistry.h"
#include "graphics/host_gpu/renderer/gpuZones.h"
#include "graphics/host_gpu/renderer/hotPathLocks.h"
#include "graphics/host_gpu/renderer/hudDrawCounts.h"
#include "graphics/host_gpu/renderer/image/textureCommon.h"
#include "graphics/host_gpu/renderer/meshDispatch.h"
#include "graphics/host_gpu/renderer/dispatchThreadGroups.h"
#include "graphics/host_gpu/renderer/meshIndirect.h"
#include "graphics/host_gpu/renderer/pipeline/pipelineCache.h"
#include "graphics/host_gpu/renderer/pipeline/shaderResourceBarrier.h"
#include "graphics/host_gpu/renderer/render.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/shader/recompiler/BufferFormat.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"
#include "graphics/shader/recompiler/ir/passes/BindingLayout.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/shader.h"
#include "graphics/presentation/renderDoc.h"
#include "kernel/eventQueue.h"
#include "kernel/memory.h"
#include "kernel/pthread.h"
#include "libs/errno.h"

#include <fmt/format.h>
#include <xxhash.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Libs::Graphics {

namespace {
inline uint64_t ActiveCxWrites() noexcept {
	return t_render_cx_writes_override_active ? t_render_cx_writes_override
	                                          : HW::g_context_register_writes;
}
} // namespace

// graphicsRun.cpp: prints the GPU thread's last PM4 packets (KYTY_DEBUG_MRT_SHADER).
void DebugDumpRecentPm4();

std::pair<int32_t, uint32_t> ResolveDrawOffsets(uint32_t index_offset,
	                                           const ShaderVertexInputInfo& vs_input_info) {
	auto     vertex_offset   = static_cast<int32_t>(index_offset);
	uint32_t instance_offset = 0;
	if (!vs_input_info.fetch_embedded) {
		return {vertex_offset, instance_offset};
	}

	EXIT_IF(!vs_input_info.stage);
	const auto& program   = *vs_input_info.stage.program;
	const auto& resources = *vs_input_info.stage.resources;
	if (index_offset == 0 &&
	    program.info.vertex_offset_sgpr >= static_cast<int32_t>(program.user_data_base)) {
		const auto index =
		    static_cast<uint32_t>(program.info.vertex_offset_sgpr) - program.user_data_base;
		if (index < resources.user_data.size()) {
			vertex_offset = static_cast<int32_t>(resources.user_data[index]);
		}
	}
	if (program.info.instance_offset_sgpr >= static_cast<int32_t>(program.user_data_base)) {
		const auto index =
		    static_cast<uint32_t>(program.info.instance_offset_sgpr) - program.user_data_base;
		if (index < resources.user_data.size()) {
			instance_offset = resources.user_data[index];
		}
	}

	return {vertex_offset, instance_offset};
}

static std::atomic<uint32_t> g_draw_state_log_count   = 0;
static std::atomic<uint32_t> g_draw_input_log_count   = 0;
static std::atomic<uint32_t> g_mrt_state_log_count    = 0;

// Debug: KYTY_DEBUG_DRAW_LOG=<pixel shader hash> prints each draw with that pixel shader: its
// geometry, and for a draw with GPU-written arguments the counts the conversion pass wrote, read
// back from the draw-record ring once the GPU is done with them.
namespace DrawLog {

struct Pending {
	const uint8_t*                        output = nullptr;
	uint64_t                              draw   = 0;
	std::chrono::steady_clock::time_point recorded;
};

static uint64_t Hash() {
	static const uint64_t hash = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_DRAW_LOG");
		return text != nullptr ? std::strtoull(text, nullptr, 16) : uint64_t {0};
	}();
	return hash;
}

static double Seconds() {
	static const auto start = std::chrono::steady_clock::now();
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

static std::vector<Pending>& PendingOutputs() {
	static std::vector<Pending> pending;
	return pending;
}

// Prints the GPU-written counts of draws recorded long enough ago. The ring holds 4 MiB of
// records, far more than a second of draws, so a slot is still intact then.
static void Flush() {
	auto&      pending = PendingOutputs();
	const auto now     = std::chrono::steady_clock::now();
	std::erase_if(pending, [&](const Pending& item) {
		if (now - item.recorded < std::chrono::milliseconds(250)) {
			return false;
		}
		uint32_t record[7] {};
		uint32_t command[3] {};
		std::memcpy(record, item.output + MeshIndirectArgs::RecordOffset, sizeof(record));
		std::memcpy(command, item.output + MeshIndirectArgs::CommandOffset, sizeof(command));
		// A plain (not mesh-emulated) draw's record is its VkDrawIndexedIndirectCommand.
		std::printf("draw-log gpu: draw=%" PRIu64 " index_count=%u first_instance=%u groups=%u "
		            "instances=%u z=%u plain_instances=%u plain_first_index=%u "
		            "plain_vertex_offset=%d plain_first_instance=%u\n",
		            item.draw, record[0], record[2], command[0], command[1], command[2], record[1],
		            record[2], static_cast<int32_t>(record[3]), record[4]);
		return true;
	});
}

// FNV-1a fingerprints of what can differ between draws of one shader pair.
static uint32_t HashWords(const uint32_t* words, size_t count, uint32_t hash = 2166136261u) {
	for (size_t i = 0; i < count; i++) {
		hash = (hash ^ words[i]) * 16777619u;
	}
	return hash;
}

static uint32_t HashDescriptors(const std::vector<ShaderRecompiler::IR::DescriptorValue>& values) {
	uint32_t hash = 2166136261u;
	for (const auto& value: values) {
		hash = HashWords(value.dwords.data(), value.dword_count, hash);
	}
	return hash;
}

static void PrintStageKeys(const char* tag, const ShaderStageRuntime& stage) {
	if (!stage) {
		return;
	}
	const auto& r = *stage.resources;
	std::printf(" %s_ud=%08x %s_buf=%08x %s_img=%08x %s_smp=%08x %s_srt=%08x", tag,
	            HashWords(r.user_data.data(), r.user_data.size()), tag, HashDescriptors(r.buffers),
	            tag, HashDescriptors(r.images), tag, HashDescriptors(r.samplers), tag,
	            HashWords(r.flattened_srt.data(), r.flattened_srt.size()));
}

// KYTY_DEBUG_DRAW_STATS=1 prints, every 5 s, the draws per second and the rendering restarts and
// barriers they caused, overall and for the pixel shaders causing the most, to find draw patterns
// that stall the GPU (like the sand trail's).
static bool StatsEnabled() {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_DRAW_STATS") != nullptr;
	return enabled;
}

struct ShaderTotals {
	uint64_t vertex   = 0;
	uint64_t draws    = 0;
	uint64_t restarts = 0;
	uint64_t barriers = 0;
};

static void Account(uint64_t pixel, uint64_t vertex, uint64_t restarts, uint64_t barriers) {
	static std::unordered_map<uint64_t, ShaderTotals> totals;
	static auto window_start = std::chrono::steady_clock::now();
	auto&       entry        = totals[pixel];
	entry.vertex             = vertex;
	entry.draws++;
	entry.restarts += restarts;
	entry.barriers += barriers;
	const auto now = std::chrono::steady_clock::now();
	if (now - window_start < std::chrono::seconds(5)) {
		return;
	}
	const double seconds = std::chrono::duration<double>(now - window_start).count();
	std::vector<std::pair<uint64_t, ShaderTotals>> rows(totals.begin(), totals.end());
	ShaderTotals all;
	for (const auto& [hash, row]: rows) {
		all.draws += row.draws;
		all.restarts += row.restarts;
		all.barriers += row.barriers;
	}
	std::printf("draw-stats: %.1fs draws/s=%.0f restarts/s=%.0f barriers/s=%.0f shaders=%zu\n",
	            seconds, all.draws / seconds, all.restarts / seconds, all.barriers / seconds,
	            rows.size());
	const auto print_top = [&](const char* order, auto&& key) {
		std::ranges::sort(rows, [&](const auto& a, const auto& b) { return key(a.second) > key(b.second); });
		for (size_t i = 0; i < std::min<size_t>(rows.size(), 6); i++) {
			const auto& [hash, row] = rows[i];
			std::printf("draw-stats   by-%s ps=%016" PRIx64 " vs=%016" PRIx64
			            " draws/s=%.0f restarts/s=%.0f barriers/s=%.0f\n",
			            order, hash, row.vertex, row.draws / seconds, row.restarts / seconds,
			            row.barriers / seconds);
		}
	};
	print_top("stalls", [](const ShaderTotals& row) { return row.restarts + row.barriers; });
	print_top("draws", [](const ShaderTotals& row) { return row.draws; });
	totals.clear();
	window_start = now;
}

} // namespace DrawLog

// Debug: KYTY_DEBUG_DEPTH_OVERRIDE=<pixel shader hash>:<letters>[,...] turns tests off for the
// draws with that pixel shader: d the depth test and write, s the stencil test, b the depth bounds
// test. It tells a defect from rejected fragments (the test's inputs are wrong) from one in the
// fragments themselves.
enum : uint32_t { DepthOverrideDepth = 1, DepthOverrideStencil = 2, DepthOverrideBounds = 4 };

static uint32_t DebugDepthOverride(uint64_t pixel_hash) {
	static const std::vector<std::pair<uint64_t, uint32_t>> entries = [] {
		std::vector<std::pair<uint64_t, uint32_t>> list;
		for (const char* text = KYTY_GETENV("KYTY_DEBUG_DEPTH_OVERRIDE"); text != nullptr;) {
			char*      end  = nullptr;
			const auto hash = std::strtoull(text, &end, 16);
			if (end == text || *end != ':') {
				break;
			}
			uint32_t tests = 0;
			for (text = end + 1; *text != '\0' && *text != ','; text++) {
				tests |= *text == 'd' ? DepthOverrideDepth
				         : *text == 's' ? DepthOverrideStencil
				         : *text == 'b' ? DepthOverrideBounds
				                        : 0u;
			}
			list.emplace_back(hash, tests);
			text = *text == ',' ? text + 1 : nullptr;
		}
		return list;
	}();
	for (const auto& [hash, tests]: entries) {
		if (hash == pixel_hash) {
			return tests;
		}
	}
	return 0;
}

static std::atomic<uint32_t> g_framebuffer_skip_log_count = 0;

static float ConvertPolygonOffsetConstantFactor(float guest_factor, const HW::PolyOffset& offset,
                                                vk::Format host_depth_format) {
	if (offset.db_is_float_fmt) {
		return guest_factor;
	}

	int host_depth_bits = 0;
	switch (host_depth_format) {
		case vk::Format::eD16Unorm:
		case vk::Format::eD16UnormS8Uint: host_depth_bits = 16; break;
		case vk::Format::eD24UnormS8Uint: host_depth_bits = 24; break;
		default:
			// A fixed-point guest bias cannot be represented exactly by a floating-point host
			// attachment without VK_EXT_depth_bias_control.
			return guest_factor;
	}
	return std::ldexp(guest_factor, host_depth_bits + offset.neg_num_db_bits);
}

static const char* RenderColorTypeName(const RenderColorInfo& color) {
	return color.image_id ? "RenderTexture" : "NoColorOutput";
}

static void LogFramebufferSkip(const char* draw_name, const RenderColorInfo& color,
                               const RenderDepthInfo& depth, const CommandBuffer& buffer,
                               uint32_t index_count, uint32_t flags) {
	const auto& ctx  = buffer.GetRegisters();
	const auto& ucfg = buffer.GetUserConfig();
	if (!graphics_debug_dump_enabled()) {
		return;
	}

	auto log_id = g_framebuffer_skip_log_count.fetch_add(1, std::memory_order_relaxed);
	if (log_id >= 128) {
		return;
	}

	LOGF(
	    "DrawFramebufferSkip[%u]: %s color=%s color_addr=0x%010" PRIx64 " color_size=0x%016" PRIx64
	    " color_image=%s depth_format=%s depth_image=%s depth_vaddr_num=%d target_mask=0x%08" PRIx32
	    " prim=%u index_count=%u flags=0x%08" PRIx32 "\n",
	    log_id, draw_name, RenderColorTypeName(color), color.desc.info.data.address,
	    color.desc.info.data.size, color.image_id ? "yes" : "no",
	    vk::to_string(depth.desc.view_info.format).c_str(), depth.image_id ? "yes" : "no",
	    static_cast<int>(!depth.desc.info.data.Empty()) +
	        static_cast<int>(depth.desc.info.HasStencil()),
	    ctx.GetRenderTargetMask(), static_cast<uint32_t>(ucfg.GetPrimType()), index_count, flags);
}

static void LogMrtState(const char* draw_name, const CommandBuffer& buffer,
                        const ShaderPixelInputInfo& ps_input_info) {
	const auto& ctx            = buffer.GetRegisters();
	const auto& sh_regs        = ctx.GetShaderRegisters();
	const auto  rt_mask        = ctx.GetRenderTargetMask();
	const auto  cb_shader_mask = sh_regs.m_cbShaderMask;
	const auto& bc0            = ctx.GetBlendControl(0);

	auto log_id = g_mrt_state_log_count.fetch_add(1);
	if (log_id >= 32) {
		return;
	}

	LOGF("MrtState[%u]: %s rt_mask=0x%08" PRIx32 " cb_shader_mask=0x%08" PRIx32
	     " blend0=%s src=%u dst=%u alpha_src=%u alpha_dst=%u sep_alpha=%s\n",
	     log_id, draw_name, rt_mask, cb_shader_mask, bc0.enable ? "true" : "false",
	     bc0.color_srcblend, bc0.color_destblend, bc0.alpha_srcblend, bc0.alpha_destblend,
	     bc0.separate_alpha_blend ? "true" : "false");

	for (uint32_t i = 0; i < 8; i++) {
		const auto& rt  = ctx.GetRenderTarget(i);
		const auto& bc  = ctx.GetBlendControl(i);
		const auto  ctm = (rt_mask >> (i * 4u)) & 0x0fu;
		const auto  csm = (cb_shader_mask >> (i * 4u)) & 0x0fu;

		if (rt.base.addr == 0 && ps_input_info.target_output_mode[i] == 0 && ctm == 0 && csm == 0 &&
		    !bc.enable) {
			continue;
		}

		LOGF("MrtState[%u]: slot=%u addr=0x%010" PRIx64
		     " target_mask=0x%x shader_mask=0x%x out_mode=%u"
		     " fmt=0x%08" PRIx32 " nfmt=0x%08" PRIx32 " order=0x%08" PRIx32
		     " width=%u height=%u tile=%u"
		     " blend=%s src=%u dst=%u alpha_src=%u alpha_dst=%u\n",
		     log_id, i, rt.base.addr, ctm, csm, ps_input_info.target_output_mode[i],
		     static_cast<uint32_t>(rt.info.format), static_cast<uint32_t>(rt.info.channel_type),
		     static_cast<uint32_t>(rt.info.channel_order), rt.attrib2.width + 1,
		     rt.attrib2.height + 1, static_cast<uint32_t>(rt.attrib3.tile_mode),
		     bc.enable ? "true" : "false", bc.color_srcblend, bc.color_destblend, bc.alpha_srcblend,
		     bc.alpha_destblend);
	}
}

static void LogDrawTargetState(const char* draw_name, const RenderColorInfo& color,
                               const RenderDepthInfo& depth, const CommandBuffer& buffer,
                               const ShaderPixelInputInfo& ps_input_info, uint32_t index_count,
                               uint32_t flags) {
	const auto& ctx  = buffer.GetRegisters();
	const auto& ucfg = buffer.GetUserConfig();
	if (!color.image_id) {
		return;
	}

	auto log_id = g_draw_state_log_count.fetch_add(1);
	if (log_id >= 192) {
		return;
	}

	const auto& cc             = ctx.GetColorControl();
	const auto& bc             = ctx.GetBlendControl(color.target_slot);
	const auto& dc             = ctx.GetDepthControl();
	const auto& vp             = ctx.GetScreenViewport();
	const auto& vp0            = vp.viewports[0];
	const auto& ps_resources   = ps_input_info.stage.program->info;
	const auto  sampled_images = std::count_if(
	    ps_resources.images.begin(), ps_resources.images.end(), [](const auto& image) {
		    return image.resource_class == ShaderRecompiler::IR::ImageResourceClass::Sampled;
	    });

	const auto extent = color.Extent();
	const auto sc     = calc_final_scissor(vp, ctx.GetScanModeControl(), extent, 0);

	LOGF(
	    "DrawTargetState[%u]: frame=%d %s target=%s addr=0x%010" PRIx64
	    " extent=%ux%u prim=%u index_count=%u flags=0x%08" PRIx32 " color_mask=0x%08" PRIx32
	    " cc_mode=%u cc_op=0x%02x"
	    " blend=%s src=%u dst=%u comb=%u ps_tex=%d sampled=%d storage=%d ps_kill=%s target_mode0=%u"
	    " depth_test=%s depth_write=%s depth_func=%u depth_clear=%s viewport=(%.1f,%.1f %.1fx%.1f) "
	    "scissor=(%d,%d)-(%d,%d)\n",
	    log_id, buffer.GetContext().GetGpu().GetFrameNum(), draw_name, RenderColorTypeName(color),
	    color.desc.info.data.address, extent.width, extent.height,
	    static_cast<uint32_t>(ucfg.GetPrimType()), index_count, flags, ctx.GetRenderTargetMask(),
	    cc.mode, cc.op,
	    bc.enable ? "true" : "false", bc.color_srcblend, bc.color_destblend, bc.color_comb_fcn,
	    static_cast<int>(ps_resources.images.size()), static_cast<int>(sampled_images),
	    static_cast<int>(ps_resources.images.size() - sampled_images),
	    ps_input_info.ps_pixel_kill_enable ? "true" : "false", ps_input_info.target_output_mode[0],
	    dc.z_enable ? "true" : "false", dc.z_write_enable ? "true" : "false", dc.zfunc,
	    depth.depth_clear_enable ? "true" : "false", vp0.xoffset - vp0.xscale,
	    vp0.yoffset - vp0.yscale, vp0.xscale * 2.0f, vp0.yscale * 2.0f, sc.left, sc.top, sc.right,
	    sc.bottom);

	LogMrtState(draw_name, buffer, ps_input_info);
}

static void LogDrawInputState(const CommandBuffer& buffer, const RenderColorInfo& color,
                              const ShaderVertexInputInfo& vs_input_info,
                              uint32_t index_type_and_size, uint32_t index_count,
                              const void* index_addr) {
	auto log_id = g_draw_input_log_count.fetch_add(1);
	if (log_id >= 64) {
		return;
	}

	LOGF("DrawInputState[%u]: frame=%d target=%s addr=0x%010" PRIx64
	     " index_type=%u index_count=%u index_addr=0x%016" PRIx64
	     " vs_resources=%d vs_buffers=%d\n",
	     log_id, buffer.GetContext().GetGpu().GetFrameNum(), RenderColorTypeName(color),
	     color.desc.info.data.address, index_type_and_size, index_count,
	     reinterpret_cast<uint64_t>(index_addr), vs_input_info.resources_num,
	     vs_input_info.buffers_num);

	for (int bi = 0; bi < vs_input_info.buffers_num; bi++) {
		const auto& b = vs_input_info.buffers[bi];
		LOGF("DrawInputState[%u]: vb[%d] addr=0x%010" PRIx64
		     " stride=%u records=%u fetch_index=%u\n",
		     log_id, bi, b.addr, b.stride, b.num_records, b.fetch_index);

		const auto* bytes = reinterpret_cast<const uint8_t*>(b.addr);
		if (bytes != nullptr && b.stride != 0) {
			const uint32_t records = std::min<uint32_t>(b.num_records, 4u);
			for (uint32_t rec = 0; rec < records; rec++) {
				const auto* rec_bytes = bytes + static_cast<uint64_t>(rec) * b.stride;
				const auto  dword_num = std::min<uint32_t>(b.stride / 4u, 12u);
				uint32_t    raw[12]   = {};
				float       flt[12]   = {};
				for (uint32_t i = 0; i < dword_num; i++) {
					std::memcpy(&raw[i], rec_bytes + i * 4u, sizeof(raw[i]));
					std::memcpy(&flt[i], rec_bytes + i * 4u, sizeof(flt[i]));
				}
				LOGF("DrawInputState[%u]: vb[%d].rec[%u] stride=%u dwords=%u raw=%08" PRIx32
				     " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32
				     " %08" PRIx32 " %08" PRIx32 " %08" PRIx32
				     " f=(%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f)\n",
				     log_id, bi, rec, b.stride, dword_num, raw[0], raw[1], raw[2], raw[3], raw[4],
				     raw[5], raw[6], raw[7], raw[8], flt[0], flt[1], flt[2], flt[3], flt[4], flt[5],
				     flt[6], flt[7], flt[8]);

				for (int ai = 0; ai < vs_input_info.resources_num; ai++) {
					const auto& r  = vs_input_info.resources[ai];
					const auto& rd = vs_input_info.resources_dst[ai];
					if (rd.buffer_index != bi) {
						continue;
					}
					const auto offset = static_cast<uint32_t>(r.Base48() - b.addr);
					if (offset + 4u <= b.stride &&
					    r.Format() == Prospero::BufferFormat::k8_8_8_8UNorm) {
						uint32_t packed = 0;
						std::memcpy(&packed, rec_bytes + offset, sizeof(packed));
						const auto r8 = (packed >> 0u) & 0xffu;
						const auto g8 = (packed >> 8u) & 0xffu;
						const auto b8 = (packed >> 16u) & 0xffu;
						const auto a8 = (packed >> 24u) & 0xffu;
						LOGF("DrawInputState[%u]: vb[%d].rec[%u].attr[%d] dst=v%d fmt=56 "
						     "rgba8=%02" PRIx32 "%02" PRIx32 "%02" PRIx32 "%02" PRIx32
						     " rgba=(%.3f,%.3f,%.3f,%.3f)\n",
						     log_id, bi, rec, ai, rd.register_start, r8, g8, b8, a8,
						     static_cast<double>(r8) / 255.0, static_cast<double>(g8) / 255.0,
						     static_cast<double>(b8) / 255.0, static_cast<double>(a8) / 255.0);
					}
				}
			}
		}

		for (int ai = 0; ai < vs_input_info.resources_num; ai++) {
			const auto& r  = vs_input_info.resources[ai];
			const auto& rd = vs_input_info.resources_dst[ai];
			if (rd.buffer_index != bi) {
				continue;
			}
			LOGF("DrawInputState[%u]: attr[%d] offset=%u dst=v%d regs=%d fetch_index=%u "
			     "sharp=%08" PRIx32 " %08" PRIx32 " %08" PRIx32 " %08" PRIx32 "\n",
			     log_id, ai, static_cast<uint32_t>(r.Base48() - b.addr), rd.register_start,
			     rd.registers_num, rd.fetch_index, r.fields[0], r.fields[1], r.fields[2], r.fields[3]);
		}
	}
}

// KYTY_DEBUG_RESOLUTION=1 prints, every 3 s, the viewport sizes drawn most often (with the size of
// their render target) and the GPU timestamp scale, to see the render resolution a game with dynamic
// resolution picks.
// The info display's counts (see HudStats): draws, and the viewport size drawn most often in the
// last second that is not square (shadow maps are).
// HudCountDrawLocked: every drawing thread under one lock (KYTY_LOCKED_HOT_PATH=1).
static void HudCountDrawLocked(float width, float height) {
	static std::map<uint64_t, uint64_t> counts;
	static uint64_t                     draws        = 0;
	static auto                         window_start = std::chrono::steady_clock::now();
	// KYTY_FORK_DRAWS: the fork worker counts its draws here beside the GPU thread.
	static std::mutex            fork_mutex;
	std::unique_lock<std::mutex> fork_lock(fork_mutex, std::defer_lock);
	if (g_fork_on) [[unlikely]] {
		fork_lock.lock();
	}
	const auto w = static_cast<uint32_t>(std::lround(std::fabs(width)));
	const auto h = static_cast<uint32_t>(std::lround(std::fabs(height)));
	draws++;
	if (w >= 640 && h >= 360 && w != h) {
		counts[uint64_t {w} << 32u | h]++;
	}
	const auto now = std::chrono::steady_clock::now();
	if (now - window_start < std::chrono::seconds(1)) {
		return;
	}
	const auto top = std::ranges::max_element(
	    counts, [](const auto& a, const auto& b) { return a.second < b.second; });
	g_hud.render_size.store(top != counts.end() ? top->first : 0, std::memory_order_relaxed);
	g_hud.draws_per_second.store(static_cast<uint64_t>(
	                                 static_cast<double>(draws) /
	                                 std::chrono::duration<double>(now - window_start).count()),
	                             std::memory_order_relaxed);
	counts.clear();
	draws        = 0;
	window_start = now;
}

static void HudCountDraw(float width, float height) {
	if (LockedHotPath()) [[unlikely]] {
		HudCountDrawLocked(width, height);
		return;
	}
	const auto w = static_cast<uint32_t>(std::lround(std::fabs(width)));
	const auto h = static_cast<uint32_t>(std::lround(std::fabs(height)));
	const uint64_t size = w >= 640 && h >= 360 && w != h ? uint64_t {w} << 32u | h : 0u;
	if (ForkWorker()) [[unlikely]] {
		t_fork->draw_counts.Viewport(size); // Counts when the draw stands (DrawForker::Finish).
		return;
	}
	g_hud_draws.Count(size);
	static auto     window_start = std::chrono::steady_clock::now();
	static uint32_t calls        = 0;
	if ((++calls & 15u) != 0) {
		return; // The clock costs as much as the counting: once in 16 of its draws is soon enough.
	}
	const auto now = std::chrono::steady_clock::now();
	if (now - window_start < std::chrono::seconds(1)) {
		return;
	}
	const auto window = g_hud_draws.Take();
	g_hud.render_size.store(window.size, std::memory_order_relaxed);
	g_hud.draws_per_second.store(static_cast<uint64_t>(
	                                 static_cast<double>(window.draws) /
	                                 std::chrono::duration<double>(now - window_start).count()),
	                             std::memory_order_relaxed);
	window_start = now;
}

// A draw command for the card was recorded. One of a fork worker counts when it stands (DrawForker::Finish): the ones
// thrown away are done, and counted, by the graphics thread.
static void CountCardDraw(uint32_t instances) {
	if (ForkWorker()) [[unlikely]] {
		t_fork->draw_counts.Draw(instances);
		return;
	}
	Common::DebugCounters::Add(Common::DebugCounters::Counter::Draws);
	Common::DebugCounters::Add(Common::DebugCounters::Counter::DrawInstances, instances);
}

// The same draw, in the frame that KYTY_GT_WHERE takes apart (FrameCensus::Taking): directly behind CountCardDraw.
static void NoteFrameDraw(const FrameCensus::Draw& draw, std::span<const uint64_t> colors, std::span<const uint64_t> buffers) {
	if (ForkWorker()) [[unlikely]] {
		t_fork->draw_counts.Frame().Add(draw, colors, buffers);
		return;
	}
	FrameCensus::g_census.Now().Add(draw, colors, buffers);
}

static void DebugResolution(float width, float height, uint32_t target_width,
                            uint32_t target_height) {
	if (g_hud.active.load(std::memory_order_relaxed)) [[unlikely]] {
		HudCountDraw(width, height);
	}
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_RESOLUTION") != nullptr;
	if (!enabled) [[likely]] {
		return;
	}
	if (ForkWorker()) [[unlikely]] {
		return; // The map below is the GPU thread's; the debug line counts its draws only.
	}
	static std::map<std::array<uint32_t, 4>, uint64_t> counts;
	static auto window_start = std::chrono::steady_clock::now();
	const auto  w            = static_cast<uint32_t>(std::lround(std::fabs(width)));
	const auto  h            = static_cast<uint32_t>(std::lround(std::fabs(height)));
	if (w >= 640 && h >= 360) {
		counts[{w, h, target_width, target_height}]++;
	}
	const auto now = std::chrono::steady_clock::now();
	if (now - window_start < std::chrono::seconds(3)) {
		return;
	}
	std::vector<std::pair<std::array<uint32_t, 4>, uint64_t>> rows(counts.begin(), counts.end());
	std::ranges::sort(rows, [](const auto& a, const auto& b) { return a.second > b.second; });
	std::printf("resolution: scale=%u%%", Config::GetGpuTimestampScalePercent());
	for (size_t i = 0; i < std::min<size_t>(rows.size(), 5); i++) {
		const auto& [key, count] = rows[i];
		std::printf("  %ux%u in %ux%u: %" PRIu64, key[0], key[1], key[2], key[3], count);
	}
	std::printf("\n");
	std::fflush(stdout);
	counts.clear();
	window_start = now;
}

// KYTY_DEBUG_STATE_FILTER=0 records every draw's full graphics state, for A/B runs.
static bool GraphicsStateFilterEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_STATE_FILTER");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

static bool ContextUnchanged(uint64_t writes, uint64_t hash, uint64_t current_hash);

// KYTY_DYNAMIC_STATE_CHAIN=1 (toggle via KYTY_DYNAMIC_STATE_CHAIN_OFF_FILE): skip
// recomputing viewports/scissors/depth/stencil/color-write dynamic state when context
// registers, framebuffer extent, color mask, VS program, and depth flags are unchanged.
static bool DynamicStateChainEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DYNAMIC_STATE_CHAIN");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	static FileSwitch off(KYTY_GETENV("KYTY_DYNAMIC_STATE_CHAIN_OFF_FILE"), "dynamic-state-chain");
	return enabled && !off.Exists();
}

static void SetGraphicsDynamicParams(const CommandBuffer& buffer, vk::CommandBuffer vk_buffer,
                                     const ShaderVertexInputInfo& vs_input_info,
                                     const RenderDepthInfo& depth, const RenderState& rendering) {
	KYTY_PROFILER_FUNCTION();

	const auto& ctx   = buffer.GetRegisters();
	auto&       known = buffer.GetGraphicsState();
	uint32_t    color_mask = 0;
	for (uint32_t slot = 0; slot < rendering.num_color_attachments; slot++) {
		if (rendering.color_attachments[slot].image_view != nullptr) {
			color_mask |= 1u << slot;
		}
	}
	const bool dyn_chain = DynamicStateChainEnabled() && GraphicsStateFilterEnabled() &&
	                       !DynamicDepthBoundsEnabled();
	const uint64_t cx_hash = dyn_chain ? ctx.ContentHash() : 0u;
	if (dyn_chain && known.fixed_valid &&
	    ContextUnchanged(known.dynamic_cx_writes, known.dynamic_cx_hash, cx_hash) &&
	    known.dynamic_vs_program == vs_input_info.stage.program &&
	    known.dynamic_width == rendering.width && known.dynamic_height == rendering.height &&
	    known.dynamic_color_count == rendering.num_color_attachments &&
	    known.dynamic_color_mask == color_mask &&
	    known.dynamic_depth_format == depth.desc.view_info.format &&
	    known.depth_test == (depth.depth_test_enable ? VK_TRUE : VK_FALSE) &&
	    known.depth_write == (depth.depth_write_enable ? VK_TRUE : VK_FALSE) &&
	    known.depth_compare == depth.depth_compare_op &&
	    known.stencil_test == (depth.stencil_test_enable ? VK_TRUE : VK_FALSE)) {
		return;
	}
	const auto&        vp  = ctx.GetScreenViewport();
	const vk::Extent2D framebuffer_extent {rendering.width, rendering.height};
	const auto& outputs = vs_input_info.stage.program->info.outputs;
	const bool  indexed_viewports =
	    std::any_of(outputs.begin(), outputs.end(), [](const auto& output) {
		    return output.kind == ShaderRecompiler::IR::StageOutputKind::ViewportIndex;
	    });
	constexpr uint32_t viewport_slots = std::size(HW::ScreenViewport {}.viewports);
	std::array<vk::Viewport, viewport_slots> viewports {};
	std::array<vk::Rect2D, viewport_slots>   scissors {};
	const uint32_t viewport_count = indexed_viewports ? viewport_slots : 1;
	for (uint32_t i = 0; i < viewport_count; i++) {
		const auto& guest    = vp.viewports[i];
		auto&       viewport = viewports[i];
		if (ctx.GetClipControl().clip_disable) {
			const auto& limits = buffer.GetGraphics().GetPhysicalDeviceProperties().limits;
			viewport.width  = static_cast<float>(std::min(limits.maxViewportDimensions[0], 16384u));
			viewport.height = static_cast<float>(std::min(limits.maxViewportDimensions[1], 16384u));
		} else {
			viewport.x      = guest.xoffset - guest.xscale;
			viewport.y      = guest.yoffset - guest.yscale;
			viewport.width  = guest.xscale * 2.0f;
			viewport.height = guest.yscale * 2.0f;
		}
		viewport.minDepth =
		    guest.zoffset - (ctx.GetClipControl().dx_clip_space ? 0.0f : guest.zscale);
		viewport.maxDepth = guest.zscale + guest.zoffset;

		const auto final_scissor =
		    calc_final_scissor(vp, ctx.GetScanModeControl(), framebuffer_extent, i);
		auto& scissor  = scissors[i];
		scissor.offset = {final_scissor.left, final_scissor.top};
		scissor.extent = {static_cast<uint32_t>(final_scissor.right - final_scissor.left),
		                  static_cast<uint32_t>(final_scissor.bottom - final_scissor.top)};
		if (viewport.width == 0.0f) {
			// Keep empty slots at their guest index; Vulkan requires a positive viewport width.
			viewport.width = 1.0f;
			scissor.extent = {0, 0};
		}
	}
	DebugResolution(viewports[0].width, viewports[0].height, rendering.width, rendering.height);
	// Consecutive draws mostly repeat their state: only changed values are recorded (see
	// CommandBuffer::GraphicsState).
	if (!GraphicsStateFilterEnabled()) {
		buffer.InvalidateGraphicsState();
	}
	static_assert(CommandBuffer::GraphicsState::ViewportSlots == viewport_slots);
	if (known.viewport_count != viewport_count ||
	    !std::equal(viewports.begin(), viewports.begin() + viewport_count,
	                known.viewports.begin())) {
		vk_buffer.setViewportWithCount(viewport_count, viewports.data());
		known.viewport_count = viewport_count;
		known.viewports      = viewports;
	}
	if (known.scissor_count != viewport_count ||
	    !std::equal(scissors.begin(), scissors.begin() + viewport_count, known.scissors.begin())) {
		vk_buffer.setScissorWithCount(viewport_count, scissors.data());
		known.scissor_count = viewport_count;
		known.scissors      = scissors;
	}

	float line_width = ctx.GetLineWidth();
	if (line_width != 1.0f) {
		static bool logged = false;
		if (!logged) {
			LOGF("Render: temporary: clamping Vulkan line width %f to 1.0 because wideLines is "
			     "not enabled\n",
			     line_width);
			logged = true;
		}
		line_width = 1.0f;
	}
	const auto&      blend = ctx.GetBlendColor();
	const std::array blend_constants {blend.red, blend.green, blend.blue, blend.alpha};
	const vk::Bool32 depth_test  = depth.depth_test_enable ? VK_TRUE : VK_FALSE;
	const vk::Bool32 depth_write = depth.depth_write_enable ? VK_TRUE : VK_FALSE;

	const auto& mode              = ctx.GetModeControl();
	const auto& poly_offset       = ctx.GetPolyOffset();
	const bool  use_front         = mode.poly_offset_front_enable && !mode.cull_front;
	const bool  use_back          = mode.poly_offset_back_enable && !mode.cull_back;
	const bool  depth_bias_enable = use_front || use_back;
	const vk::Bool32 depth_bias   = depth_bias_enable ? VK_TRUE : VK_FALSE;
	const vk::Bool32 stencil_test = depth.stencil_test_enable ? VK_TRUE : VK_FALSE;

	const bool fixed_valid = known.fixed_valid;
	if (!fixed_valid || known.line_width != line_width) {
		vk_buffer.setLineWidth(line_width);
	}
	if (!fixed_valid || known.blend_constants != blend_constants) {
		vk_buffer.setBlendConstants(blend_constants.data());
	}
	if (!fixed_valid || known.depth_test != depth_test) {
		vk_buffer.setDepthTestEnable(depth_test);
	}
	if (!fixed_valid || known.depth_write != depth_write) {
		vk_buffer.setDepthWriteEnable(depth_write);
	}
	if (!fixed_valid || known.depth_compare != depth.depth_compare_op) {
		vk_buffer.setDepthCompareOp(depth.depth_compare_op);
	}
	if (!fixed_valid || known.depth_bias != depth_bias) {
		vk_buffer.setDepthBiasEnable(depth_bias);
	}
	if (!fixed_valid || known.stencil_test != stencil_test) {
		vk_buffer.setStencilTestEnable(stencil_test);
	}
	if (DynamicDepthBoundsEnabled()) {
		vk_buffer.setDepthBoundsTestEnable(depth.depth_bounds_test_enable ? VK_TRUE : VK_FALSE);
		if (depth.depth_bounds_test_enable) {
			vk_buffer.setDepthBounds(depth.depth_min_bounds, depth.depth_max_bounds);
		}
	}
	known.fixed_valid     = true;
	known.line_width      = line_width;
	known.blend_constants = blend_constants;
	known.depth_test      = depth_test;
	known.depth_write     = depth_write;
	known.depth_compare   = depth.depth_compare_op;
	known.depth_bias      = depth_bias;
	known.stencil_test    = stencil_test;

	if (depth_bias_enable) {
		// Vulkan has one bias for both faces. Prefer a visible front face when both are enabled.
		const float guest_constant_factor =
		    use_front ? poly_offset.front_offset : poly_offset.back_offset;
		const float constant_factor = ConvertPolygonOffsetConstantFactor(
		    guest_constant_factor, poly_offset, depth.desc.view_info.format);
		const float slope_factor =
		    (use_front ? poly_offset.front_scale : poly_offset.back_scale) / 16.0f;
		const std::array bias {constant_factor, poly_offset.clamp, slope_factor};
		if (!known.bias_valid || known.bias != bias) {
			vk_buffer.setDepthBias(constant_factor, poly_offset.clamp, slope_factor);
			known.bias_valid = true;
			known.bias       = bias;
		}
	}

	if (depth.stencil_test_enable) {
		const auto set_stencil = [&](vk::StencilFaceFlagBits face, const vk::StencilOpState& state,
		                             vk::StencilOpState& recorded) {
			if (known.stencil_valid && recorded == state) {
				return;
			}
			vk_buffer.setStencilOp(face, state.failOp, state.passOp, state.depthFailOp, state.compareOp);
			vk_buffer.setStencilCompareMask(face, state.compareMask);
			vk_buffer.setStencilWriteMask(face, state.writeMask);
			vk_buffer.setStencilReference(face, state.reference);
			recorded = state;
		};
		set_stencil(vk::StencilFaceFlagBits::eFront, depth.stencil_front, known.stencil[0]);
		set_stencil(vk::StencilFaceFlagBits::eBack, depth.stencil_back, known.stencil[1]);
		known.stencil_valid = true;
	}

#if defined(__APPLE__)
	// MoltenVK has no VK_EXT_color_write_enable; the pipeline is created without the
	// eColorWriteEnableEXT dynamic state and relies on the static colorWriteMask instead.
#else
	std::array<vk::Bool32, RENDER_COLOR_ATTACHMENTS_MAX> enable {};
	for (uint32_t slot = 0; slot < rendering.num_color_attachments; slot++) {
		enable[slot] = rendering.color_attachments[slot].image_view != nullptr;
	}
	if (rendering.num_color_attachments != 0) {
		if (known.color_write_count != rendering.num_color_attachments ||
		    !std::equal(enable.begin(), enable.begin() + rendering.num_color_attachments,
		                known.color_write.begin())) {
			vk_buffer.setColorWriteEnableEXT(rendering.num_color_attachments, enable.data());
			known.color_write_count = rendering.num_color_attachments;
			known.color_write       = enable;
		}
	} else {
		// A pipeline without color attachments keeps color write enables static; binding it
		// replaces the recorded ones.
		known.color_write_count = 0;
	}
#endif
	if (dyn_chain) {
		known.dynamic_cx_writes    = ActiveCxWrites();
		known.dynamic_cx_hash      = cx_hash;
		known.dynamic_vs_program   = vs_input_info.stage.program;
		known.dynamic_width        = rendering.width;
		known.dynamic_height       = rendering.height;
		known.dynamic_color_count  = rendering.num_color_attachments;
		known.dynamic_color_mask   = color_mask;
		known.dynamic_depth_format = depth.desc.view_info.format;
	}
}

static bool DrawHasValidVertexShader(const HW::Shader& sh_ctx) {

	const auto& vs = sh_ctx.GetVs();
	return vs.es_regs.data_addr != 0;
}

// KYTY_DEBUG_DRAW_REPEAT=1 prints, every 120 flips, how many draws a record kept across frames
// could replay (the Demon's Souls fork's draw records, keyed by the shader addresses and the user
// data registers): the share whose key the previous frame drew, one of the last four frames drew,
// and two of them drew (a record stored on the second sighting), and as an upper bound the share
// whose shader addresses alone the previous frame drew. Unlike KYTY_DEBUG_FRAME_REPEAT it counts
// draws, not stages, and needs no KYTY_DEBUG_DRAW_PHASES.
static bool DrawRepeatEnabled() {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_DRAW_REPEAT") != nullptr;
	return enabled;
}
// Whether anybody wants to know that a draw is behind the caches' tests: it, or KYTY_GT_WHERE.
static bool DrawTestsWatched() {
	static const bool watched = DrawRepeatEnabled() || GtWhere::On();
	return watched;
}

struct DrawRepeat {
	static constexpr size_t Frames = 4;

	std::mutex                                       mutex;
	std::array<std::unordered_set<uint64_t>, Frames> keys;
	std::array<std::unordered_set<uint64_t>, Frames> shaders;
	size_t                                           current         = 0;
	uint64_t                                         draws           = 0;
	uint64_t                                         previous        = 0;
	uint64_t                                         recent          = 0;
	uint64_t                                         second_sighting = 0;
	uint64_t                                         shaders_only    = 0;
	uint64_t                                         flips           = 0;
};
static DrawRepeat g_draw_repeat;

static uint64_t HashUserSgprs(const HW::UserSgprInfo& sgprs, uint64_t hash) {
	for (uint32_t i = 0; i < sgprs.count && i < static_cast<uint32_t>(HW::UserSgprInfo::SGPRS_MAX);
	     i++) {
		hash = (hash ^ sgprs.value[i]) * 0x100000001b3ull;
	}
	return (hash ^ sgprs.count) * 0x100000001b3ull;
}

static void NoteDrawRepeat(const HW::Shader& sh_ctx) {
	const auto& vs = sh_ctx.GetVs();
	const auto& ps = sh_ctx.GetPs();
	uint64_t    shader_key = 0xcbf29ce484222325ull;
	for (const uint64_t addr: {vs.es_regs.data_addr, vs.gs_regs.data_addr, vs.hs_regs.data_addr,
	                           ps.ps_regs.data_addr}) {
		shader_key = (shader_key ^ addr) * 0x100000001b3ull;
	}
	uint64_t key = HashUserSgprs(vs.hs_user_sgpr, shader_key);
	key          = HashUserSgprs(vs.gs_user_sgpr, key);
	key          = HashUserSgprs(ps.ps_user_sgpr, key);

	auto&           state = g_draw_repeat;
	std::lock_guard lock(state.mutex);
	const size_t    last  = (state.current + DrawRepeat::Frames - 1) % DrawRepeat::Frames;
	uint32_t        seen  = 0;
	for (size_t i = 0; i < DrawRepeat::Frames; i++) {
		if (i != state.current && state.keys[i].contains(key)) {
			seen++;
		}
	}
	state.draws++;
	state.previous += state.keys[last].contains(key) ? 1 : 0;
	state.recent += seen != 0 ? 1 : 0;
	state.second_sighting += seen >= 2 ? 1 : 0;
	state.shaders_only += state.shaders[last].contains(shader_key) ? 1 : 0;
	state.keys[state.current].insert(key);
	state.shaders[state.current].insert(shader_key);
}

// A draw is behind the caches' tests. (From the render lock to here they were asked; up to the program look-up only registers are.)
static void NoteDrawTests(const HW::Shader& sh_ctx) {
	GtWhere::Mark(GtWhere::Tests);
	if (DrawRepeatEnabled()) {
		NoteDrawRepeat(sh_ctx); // A lock and hash sets: for its own switch only, never for KYTY_GT_WHERE.
	}
}

void DrawRepeatFlip() {
	if (!DrawRepeatEnabled()) {
		return;
	}
	auto&           state = g_draw_repeat;
	std::lock_guard lock(state.mutex);
	if (++state.flips % 120 == 0 && state.draws != 0) {
		const auto percent = [&](uint64_t count) {
			return 100.0 * static_cast<double>(count) / static_cast<double>(state.draws);
		};
		std::printf("draw-repeat: draws/frame=%llu key in previous frame=%.1f%% in last 4 frames=%.1f%% "
		            "in 2 of them=%.1f%% shaders only, previous frame=%.1f%%\n",
		            static_cast<unsigned long long>(state.draws / 120), percent(state.previous),
		            percent(state.recent), percent(state.second_sighting),
		            percent(state.shaders_only));
		std::fflush(stdout);
		state.draws = state.previous = state.recent = state.second_sighting = state.shaders_only = 0;
	}
	state.current = (state.current + 1) % DrawRepeat::Frames;
	state.keys[state.current].clear();
	state.shaders[state.current].clear();
}

static bool PixelShaderHasDepthOrCoverageSideEffects(const HW::ShaderRegisters& sh_regs) {
	const auto& db = sh_regs.db_shader_control;
	return db.shader_kill_enable || db.shader_z_export_enable || db.shader_mask_export_enable ||
	       db.shader_dual_export_enable || db.shader_execute_on_noop || sh_regs.AlphaToMask();
}

// The constructor leaves vertex_info unconstructed: GetGraphicsPrograms constructs the entries it
// uses (ResetVertexInputInfo) before any use. Constructing all three on every draw cost the GPU
// thread about 1.5% in Sky Garden. Likewise only color_info's first color_constructed entries are
// constructed (PrepareDrawRenderState constructs each before resolving a target into it): a draw
// uses one or two of the eight, and each carries a whole image description.
struct DrawRenderState {
	DrawRenderState() { std::construct_at(&color_info[0]); }
	RenderDepthInfo       depth_info {};
	union {
		RenderColorInfo color_info[RENDER_COLOR_ATTACHMENTS_MAX];
	};
	uint32_t              color_constructed = 1;
	uint32_t              color_count       = 0;
	bool                  ps_active         = true;
	union {
		std::array<ShaderVertexInputInfo, 3> vertex_info;
	};
	union {
		ShaderPixelInputInfo ps_input_info;
	};
	// Point into the taken SpeculatedDraw's prepared inputs when KYTY_REFRESH_INPLACE_INPUTS is on,
	// or into vertex_info / ps_input_info above on the miss/copy path.
	const ShaderVertexInputInfo* vertex_info_ptr   = nullptr;
	const ShaderPixelInputInfo*  ps_input_info_ptr = nullptr;
	PipelineCache::GraphicsPrograms programs {};

	[[nodiscard]] const ShaderVertexInputInfo& VertexInfo(uint32_t i = 0) const noexcept {
		return vertex_info_ptr[i];
	}
	[[nodiscard]] const ShaderPixelInputInfo& PsInputInfo() const noexcept {
		return *ps_input_info_ptr;
	}
};
static_assert(std::is_trivially_destructible_v<ShaderVertexInputInfo>);
static_assert(std::is_trivially_destructible_v<ShaderPixelInputInfo>);
static_assert(std::is_trivially_destructible_v<RenderColorInfo>);

struct DrawCallInfo {
	CommandBufferDebugOp debug_op       = CommandBufferDebugOp::DrawIndex;
	uint32_t             index_count    = 0;
	uint32_t             instance_count = 0;
	uint32_t             first_instance = 0;
	// Guest address of GPU-written DrawIndexedIndirectArgs. When set, the counts above are
	// placeholders and the mesh draw is built on the GPU (see MeshIndirectArgs).
	uint64_t             indirect_args  = 0;

	[[nodiscard]] bool IsIndexed() const { return debug_op == CommandBufferDebugOp::DrawIndex; }
	[[nodiscard]] const char* Name() const { return IsIndexed() ? "DrawIndex" : "DrawIndexAuto"; }
};

// KYTY_VERIFY_DEPTH_REUSE=1: a draw that keeps its depth target's view acquires it anyway and
// reports what the full acquisition changed or returned differently (see IsDepthTargetCurrent).
static bool VerifyDepthReuse() {
	static const bool enabled = KYTY_GETENV("KYTY_VERIFY_DEPTH_REUSE") != nullptr;
	return enabled;
}

static void CheckDepthReuse(TextureCache& cache, const RenderDepthInfo& depth,
                            vk::ImageView kept) {
	const auto& image           = cache.GetImage(depth.image_id);
	const bool  gpu_modified    = image.IsGpuModified();
	const bool  depth_target    = image.usage.depth_target;
	const bool  buffer_modified = image.IsBufferModified();
	const bool  cpu_dirty       = image.IsCpuDirty();
	const auto  stencil         = image.info.stencil;
	const auto  metadata        = image.info.metadata;
	const auto  meta_generation = cache.SurfaceMetaGeneration();
	const auto  set_generation  = cache.ImageGeneration(depth.image_id);
	// The stencil record (KYTY_STENCIL_RECORD_FAST): what FindDepthTarget's AssociateStencil and
	// RefreshImage would change there.
	const auto  stencil_id      = image.last_stencil_id;
	const auto  stencil_state   = [&] {
		const auto* record = depth.desc.info.HasStencil() ? cache.PeekImage(stencil_id)
		                                                        : nullptr;
		return record == nullptr
		           ? std::array<uint64_t, 6> {}
		           : std::array<uint64_t, 6> {record->IsCpuDirty() ? 1u : 0u,
		                                      record->IsBufferModified() ? 2u : 0u, record->track_addr,
		                                      record->track_addr_end, record->alone_generation,
		                                      record->depth_id.index + 1u};
	};
	const auto  stencil_before  = stencil_state();
	const auto  view            = cache.FindDepthTarget(depth.image_id, depth.desc);
	const auto& after           = cache.GetImage(depth.image_id);
	const char* field           = nullptr;
	if (view != kept) {
		field = "view";
	} else if (after.IsGpuModified() != gpu_modified || after.usage.depth_target != depth_target) {
		field = "gpu-modified or usage";
	} else if (after.IsBufferModified() != buffer_modified || after.IsCpuDirty() != cpu_dirty) {
		field = "dirty state";
	} else if (!(after.info.stencil == stencil) || !(after.info.metadata == metadata)) {
		field = "stencil or metadata";
	} else if (cache.SurfaceMetaGeneration() != meta_generation ||
	           cache.ImageGeneration(depth.image_id) != set_generation) {
		field = "surface metadata or image set";
	} else if (cache.GetImage(depth.image_id).last_stencil_id != stencil_id ||
	           stencil_state() != stencil_before) {
		field = "stencil record";
	}
	static std::atomic<uint64_t> checked {0};
	static std::atomic<uint64_t> missed {0};
	const auto count = checked.fetch_add(1, std::memory_order_relaxed) + 1;
	if (field != nullptr && missed.fetch_add(1, std::memory_order_relaxed) < 32) {
		std::printf("depth-reuse verify: 0x%016" PRIx64 " kept view would have missed a change: %s\n",
		            image.info.data.address, field);
	}
	if (count % 100000 == 0) {
		std::printf("depth-reuse verify: reuses=%" PRIu64 " missed=%" PRIu64 "\n", count,
		            missed.load(std::memory_order_relaxed));
		std::fflush(stdout);
	}
}

RenderState RenderExecutor::AcquireRenderTargets(CommandBuffer& buffer, RenderColorInfo* colors,
                                                 uint32_t color_count, RenderDepthInfo& depth,
                                                 vk::ImageAspectFlags& feedback_aspects,
                                                 std::span<PreparedBindings* const> stages) {
	KYTY_PROFILER_FUNCTION();
	EXIT_IF(colors == nullptr || color_count > RENDER_COLOR_ATTACHMENTS_MAX);
	feedback_aspects = {};
	auto&       cache = m_context.GetTextureCache();
	RenderState state {};
	state.width                 = std::numeric_limits<uint32_t>::max();
	state.height                = std::numeric_limits<uint32_t>::max();
	state.num_layers            = std::numeric_limits<uint32_t>::max();
	state.num_color_attachments = 0;
	for (uint32_t i = 0; i < color_count; i++) {
		auto& target = colors[i];
		EXIT_IF(!target.image_id);
		const auto owner = cache.m_slot_images.try_get(target.image_id);
		if (owner == nullptr || (!owner->registered && !owner->info.data.Empty()) ||
		    owner->binding.needs_rebind) {
			EXIT("color target changed after render-state discovery\n");
		}
		// An image adopted as a stencil record while it was only sampled, now bound as color: the
		// block is a color target again, so it stops standing in for the depth's stencil plane
		// (the depth image gets a fresh record at its next acquisition).
		if (owner->depth_id) [[unlikely]] {
			static std::atomic<uint32_t> detached {0};
			if (detached.fetch_add(1, std::memory_order_relaxed) < 8) {
				std::printf("TextureCache: color target 0x%016" PRIx64 " %ux%u detached from a depth's stencil\n",
				            owner->info.data.address, owner->info.extent.width,
				            owner->info.extent.height);
				std::fflush(stdout);
			}
			owner->depth_id             = {};
			owner->stencil_subresources = {};
		}
		// A clean target the previous draw acquired keeps its view (see IsRenderTargetCurrent).
		auto&         acquired = m_color_target_sources.at(target.target_slot);
		vk::ImageView image_view;
		if (TargetReuseEnabled() && acquired.view_image == target.image_id &&
		    acquired.view_info == target.desc.view_info &&
		    cache.IsRenderTargetCurrent(target.image_id, acquired.view_generation)) {
			image_view = acquired.view;
		} else {
			const auto generation    = cache.ImageGeneration(target.image_id);
			image_view               = cache.FindRenderTarget(target.image_id, target.desc);
			acquired.view            = image_view;
			acquired.view_image      = target.image_id;
			acquired.view_info       = target.desc.view_info;
			acquired.view_generation = generation;
		}
		auto& image = cache.GetImage(target.image_id);
		EXIT_IF(image.backing.samples != target.desc.info.samples || image_view == nullptr);
		const auto& view   = target.desc.view_info;
		const auto  layout = image.Lane().is_bound ? vk::ImageLayout::eGeneral
		                                            : vk::ImageLayout::eColorAttachmentOptimal;
		image.Lane().attachment_layout = layout;
		image.Lane().attachment_access =
		    vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite;
		image.Transit(layout, image.Lane().attachment_access,
		              ImageSubresourceRange {view.base_level, view.level_count, view.base_layer,
		                                     view.layer_count},
		              buffer.Handle());
		const auto extent       = target.Extent();
		state.width             = std::min(state.width, extent.width);
		state.height            = std::min(state.height, extent.height);
		state.num_layers        = std::min(state.num_layers, view.layer_count);
		state.num_color_attachments = std::max(state.num_color_attachments, target.target_slot + 1);
		auto& attachment            = state.color_attachments[target.target_slot];
		attachment.image_view   = image_view;
		attachment.image_layout = layout;
	}
	if (depth.image_id) {
		const auto owner = cache.m_slot_images.try_get(depth.image_id);
		if (owner == nullptr || !owner->registered || owner->binding.needs_rebind) {
			EXIT("depth target changed after render-state discovery\n");
		}
		// The value a clear pending in the HTile stands for, for TextureCache::ResolveDepthOverlap.
		auto clear_value = std::atomic_ref(cache.GetImage(depth.image_id).htile_clear_value);
		if (clear_value.load(std::memory_order_relaxed) != depth.depth_clear_value) {
			clear_value.store(depth.depth_clear_value, std::memory_order_relaxed);
		}
		// A clean depth target the previous draw acquired keeps its view (see
		// IsDepthTargetCurrent). KYTY_DEBUG_AB=depthreuse acquires it every draw in every other
		// window.
		static const bool depth_ab = AbSelected("depthreuse");
		auto&             acquired = m_depth_target_source;
		vk::ImageView     image_view;
		if (TargetReuseEnabled() && !(depth_ab && AbFeatureOff()) &&
		    acquired.view_image == depth.image_id && acquired.view_info == depth.desc.view_info &&
		    cache.IsDepthTargetCurrent(depth.image_id, acquired.view_generation,
		                               acquired.view_meta_generation, depth.desc)) {
			image_view = acquired.view;
			if (VerifyDepthReuse()) [[unlikely]] {
				CheckDepthReuse(cache, depth, image_view);
			}
		} else {
			// Both generations from before the acquisition: its own changes make the next draw
			// acquire again rather than trust a state it did not check.
			const auto generation      = cache.ImageGeneration(depth.image_id);
			const auto meta_generation = cache.SurfaceMetaGeneration();
			image_view                 = cache.FindDepthTarget(depth.image_id, depth.desc);
			acquired.view              = image_view;
			acquired.view_image        = depth.image_id;
			acquired.view_info         = depth.desc.view_info;
			acquired.view_generation   = generation;
			acquired.view_meta_generation = meta_generation;
		}
		const auto& metadata   = depth.desc.info.metadata;
		if (metadata.kind == ImageMetadataKind::Htile && depth.depth_clear_enable &&
		    !cache.ClearMeta(metadata.range.address)) {
			EXIT("failed to acquire HTile metadata for a depth clear\n");
		}
		// KYTY_HTILE_LATE_CLEAR=1: an HTile fill that ran before this surface was known as HTile
		// (see TextureCache::NotePendingHtileFill) clears it now. The stencil is cleared too when
		// it lives in the HTile and the fill's SMEM (bits 9:8) is 0; only such a verified fill
		// clears the stencil, never the other HTile clear paths.
		static const bool late_clear = KYTY_GETENV("KYTY_HTILE_LATE_CLEAR") != nullptr;
		bool              late_stencil_clear = false;
		bool              late_taken         = false;
		if (late_clear && metadata.kind == ImageMetadataKind::Htile) {
			if (const auto value =
			        cache.TakePendingHtileFill(metadata.range.address, metadata.range.size)) {
				const bool cleared = cache.ClearMeta(metadata.range.address);
				late_taken         = cleared;
				late_stencil_clear = cleared && metadata.stencil_compressed && ((*value >> 8u) & 3u) == 0;
				// The first few always go to the log: the case depends on where the game places
				// its depth surfaces, so a user's session is the evidence that it happened.
				// Also the first take of each HTile address (up to 64), so a fight's surfaces show up
				// after the menu used up the first few lines.
				static std::atomic<uint32_t> taken {0};
				static std::mutex            seen_lock;
				static std::vector<uint64_t> seen;
				bool                         first_here = false;
				{
					std::scoped_lock seen_guard {seen_lock};
					if (seen.size() < 64 &&
					    std::find(seen.begin(), seen.end(), metadata.range.address) == seen.end()) {
						seen.push_back(metadata.range.address);
						first_here = true;
					}
				}
				if (FramePassesRecording() || first_here ||
				    taken.fetch_add(1, std::memory_order_relaxed) < 8) [[unlikely]] {
					std::printf("frame-pass pending-htile taken htile=0x%" PRIx64 "+0x%" PRIx64
					            " value=%08x cleared=%d stencil=%d\n",
					            metadata.range.address, metadata.range.size, *value, cleared ? 1 : 0,
					            late_stencil_clear ? 1 : 0);
					std::fflush(stdout);
				}
				static std::atomic<uint32_t> missing {0};
				if (!cleared && missing.fetch_add(1, std::memory_order_relaxed) < 4) {
					std::printf("Warning: late HTile clear of 0x%" PRIx64 " found no HTile entry\n",
					            metadata.range.address);
					std::fflush(stdout);
				}
			}
		}
		const bool meta_clear =
		    metadata.kind == ImageMetadataKind::Htile &&
		    cache.IsMetaCleared(metadata.range.address, depth.desc.view_info.base_layer);
		depth.depth_load_clear_enable = depth.depth_clear_enable || meta_clear;
		// The fill behind an HTile clear may have cleared the stencil too (TextureCache::ClearMeta).
		// Taken with the depth clear state, so only the first bind after the fill clears it.
		bool meta_stencil_clear = false;
		if (meta_clear && metadata.stencil_compressed) {
			meta_stencil_clear =
			    cache.TakeMetaStencilClear(metadata.range.address, depth.desc.view_info.base_layer);
			static std::atomic<uint32_t> logs {0};
			if (logs.fetch_add(1, std::memory_order_relaxed) < 8) [[unlikely]] {
				std::printf("htile-stencil-clear: htile=0x%" PRIx64 " depth=0x%" PRIx64 " %ux%u slice %u -> %s\n",
				            metadata.range.address, depth.desc.info.data.address,
				            depth.desc.info.extent.width, depth.desc.info.extent.height,
				            depth.desc.view_info.base_layer, meta_stencil_clear ? "stencil cleared" : "stencil kept");
				std::fflush(stdout);
			}
		}
		depth.stencil_load_clear_enable =
		    depth.stencil_clear_enable || late_stencil_clear || meta_stencil_clear;
		if (FlightRecorderEnabled()) [[unlikely]] {
			const auto& info = depth.desc.info;
			FlightRecorderDepthBind(static_cast<uint32_t>(depth.image_id.index), info.data.address,
			                        info.extent.width, info.extent.height, depth.depth_clear_enable, meta_clear,
			                        late_taken);
		}
		if (meta_clear &&
		    !cache.TouchMeta(metadata.range.address, depth.desc.view_info.base_layer, false)) {
			EXIT("failed to consume HTile clear state\n");
		}
		auto& image = cache.GetImage(depth.image_id);
		EXIT_IF(image_view == nullptr || image.backing.samples != depth.desc.info.samples);
		const auto draw_writes = depth.AttachmentWriteAspects();
		vk::ImageAspectFlags sampled_aspects;
		if (image.Lane().is_bound) {
			for (const auto* stage: stages) {
				for (const auto& binding: stage->images) {
					if (binding.image_id != depth.image_id ||
					    binding.desc.type != TextureCache::BindingType::Texture) continue;
					const auto native =
					    std::ranges::find(image.views, binding.image_view, &CachedImageView::view);
					EXIT_IF(native == image.views.end());
					sampled_aspects |= native->info.aspect;
					feedback_aspects |= DepthFeedbackAspects(draw_writes, depth.desc.view_info,
					                                         native->info);
				}
			}
		}
		if (feedback_aspects && !m_context.GetGraphics().attachment_feedback_loop_enabled) {
			EXIT("depth attachment feedback loop is not supported by the host\n");
		}
		auto layout = depth_attachment_layout(depth);
		if (sampled_aspects & ~DepthReadableAspects(layout)) {
			layout = m_context.GetGraphics().attachment_feedback_loop_enabled
			             ? vk::ImageLayout::eAttachmentFeedbackLoopOptimalEXT
			             : vk::ImageLayout::eGeneral;
		}
		// The attachment store writes even when guest depth/stencil tests do not.
		auto access = vk::AccessFlagBits2::eDepthStencilAttachmentRead |
		              vk::AccessFlagBits2::eDepthStencilAttachmentWrite;
		// A draw that samples the depth image without writing what it samples also reads it as a
		// texture: request that access now, as the descriptors will. Otherwise the state flips
		// between attachment and attachment-plus-shader-read, and each flip records a barrier and
		// ends the rendering instance, twice per draw (Astro Bot draws its sand trail as hundreds of
		// two-point draws a frame that sample depth). Entering this state from any other still
		// records the barrier that orders earlier depth writes before the reads.
		if (sampled_aspects && !feedback_aspects) {
			access |= vk::AccessFlagBits2::eShaderRead;
		}
		image.Lane().attachment_layout = layout;
		image.Lane().attachment_access = access;
		const auto& view                = depth.desc.view_info;
		image.Transit(layout, access,
		              ImageSubresourceRange {view.base_level, view.level_count, view.base_layer,
		                                     view.layer_count},
		              buffer.Handle());
		state.width               = std::min(state.width, depth.desc.info.extent.width);
		state.height              = std::min(state.height, depth.desc.info.extent.height);
		state.num_layers          = std::min(state.num_layers, view.layer_count);
		const auto aspects        = ImageViewOps::DepthAspectMask(depth.desc.view_info.format);
		auto&      attachment     = state.depth_stencil_attachment;
		attachment.image_view     = image_view;
		attachment.image_layout   = layout;
		attachment.clear_value[0] = std::bit_cast<uint32_t>(depth.depth_clear_value);
		attachment.clear_value[1] = depth.stencil_clear_value;
		attachment.has_depth      = static_cast<bool>(aspects & vk::ImageAspectFlagBits::eDepth);
		attachment.depth_clear    = depth.depth_load_clear_enable;
		attachment.has_stencil    = static_cast<bool>(aspects & vk::ImageAspectFlagBits::eStencil);
		attachment.stencil_clear  = depth.stencil_load_clear_enable;
	}
	if (color_count == 0 && !depth.image_id) {
		const auto& limits = buffer.GetGraphics().GetPhysicalDeviceProperties().limits;
		state.width        = limits.maxFramebufferWidth;
		state.height       = limits.maxFramebufferHeight;
	}
	if (state.num_layers == std::numeric_limits<uint32_t>::max()) {
		state.num_layers = 1;
	}
	EXIT_IF(state.width == 0 || state.height == 0 || state.num_layers == 0 ||
	        state.width == std::numeric_limits<uint32_t>::max() ||
	        state.height == std::numeric_limits<uint32_t>::max());
	return state;
}

// KYTY_RT_STATE_CHAIN=1 (cloud-29b): a draw that took the chain's targets (TakeDrawChain) takes the
// render state AcquireRenderTargets gave the chain's draw before it, when AcquireRenderTargets would
// now keep every view (the reuse checks it makes itself), record no barrier (each target still in
// the layout and access it leaves), find no clear (no metadata or clear state change) and see no
// feedback (no target sampled). KYTY_VERIFY_RT_STATE_CHAIN=1 acquires as well and compares.
static bool RtStateChainEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_RT_STATE_CHAIN");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

static bool VerifyRtStateChain() {
	static const bool verify = KYTY_GETENV("KYTY_VERIFY_RT_STATE_CHAIN") != nullptr;
	return verify;
}

bool RenderExecutor::TakeChainRenderState(DrawRenderState& state, RenderState& rendering) {
	const auto& chain = m_draw_chain;
	if (!RtStateChainEnabled() || !m_draw_chain_taken || !chain.valid || !chain.render_state_valid ||
	    !TargetReuseEnabled() || FlightRecorderEnabled() || state.color_count != chain.color_count) {
		return false;
	}
	static const bool depth_ab = AbSelected("depthreuse");
	auto&             cache    = m_context.GetTextureCache();
	if (cache.SurfaceMetaGeneration() != chain.surface_meta_generation ||
	    cache.MetaClearGeneration() != chain.meta_clear_generation || cache.HasPendingHtileFills()) {
		return false;
	}
	constexpr auto ColorAccess =
	    vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite;
	for (uint32_t i = 0; i < state.color_count; i++) {
		const auto& target = state.color_info[i];
		const auto& kept   = chain.colors[i];
		if (target.image_id != kept.image_id || target.target_slot != kept.target_slot ||
		    !(target.desc.view_info == kept.desc.view_info)) {
			return false;
		}
		const auto* image = cache.m_slot_images.try_get(target.image_id);
		const auto& acquired = m_color_target_sources.at(target.target_slot);
		if (image == nullptr || !image->registered || image->binding.needs_rebind ||
		    image->Lane().is_bound || image->depth_id ||
		    image->backing.state.layout != chain.color_layouts[i] ||
		    image->backing.state.access_mask != ColorAccess || !image->backing.subresource_states.empty() ||
		    acquired.view_image != target.image_id || !(acquired.view_info == target.desc.view_info) ||
		    !cache.IsRenderTargetCurrent(target.image_id, acquired.view_generation)) {
			return false;
		}
	}
	auto& depth = state.depth_info;
	if (depth.image_id != chain.depth.image_id) {
		return false;
	}
	if (depth.image_id) {
		const auto* image    = cache.m_slot_images.try_get(depth.image_id);
		const auto& acquired = m_depth_target_source;
		if (!(depth.desc.view_info == chain.depth.desc.view_info) || depth.depth_clear_enable ||
		    depth.stencil_clear_enable || (depth_ab && AbFeatureOff()) || image == nullptr ||
		    !image->registered || image->binding.needs_rebind || image->Lane().is_bound ||
		    image->backing.state.layout != chain.depth_layout ||
		    image->backing.state.access_mask != chain.depth_access ||
		    !image->backing.subresource_states.empty() || acquired.view_image != depth.image_id ||
		    !(acquired.view_info == depth.desc.view_info) ||
		    !cache.IsDepthTargetCurrent(depth.image_id, acquired.view_generation,
		                                acquired.view_meta_generation, depth.desc)) {
			return false;
		}
	}
	// What AcquireRenderTargets would set on this path.
	for (uint32_t i = 0; i < state.color_count; i++) {
		auto& image                     = cache.GetImage(state.color_info[i].image_id);
		image.Lane().attachment_layout = chain.color_layouts[i];
		image.Lane().attachment_access = ColorAccess;
	}
	if (depth.image_id) {
		auto& image                     = cache.GetImage(depth.image_id);
		image.Lane().attachment_layout = chain.depth_layout;
		image.Lane().attachment_access = chain.depth_access;
		depth.depth_load_clear_enable   = false;
		depth.stencil_load_clear_enable = false;
	}
	rendering = chain.render_state;
	return true;
}

// After a full AcquireRenderTargets in a draw that took or recorded the chain: keeps its result for
// the chain's next draws, unless it cleared or saw feedback (those depend on more than the chain).
void RenderExecutor::RecordChainRenderState(const DrawRenderState& state, const RenderState& rendering,
                                            vk::ImageAspectFlags feedback_aspects) {
	auto& chain = m_draw_chain;
	if (!RtStateChainEnabled() || !m_draw_chain_own || !chain.valid) {
		return;
	}
	chain.render_state_valid = false;
	const auto& depth        = state.depth_info;
	if (feedback_aspects || (depth.image_id && (depth.depth_load_clear_enable ||
	                                            depth.stencil_load_clear_enable))) {
		return;
	}
	auto& cache = m_context.GetTextureCache();
	for (uint32_t i = 0; i < state.color_count; i++) {
		chain.color_layouts[i] = rendering.color_attachments[state.color_info[i].target_slot].image_layout;
	}
	if (depth.image_id) {
		const auto& image  = cache.GetImage(depth.image_id);
		chain.depth_layout = image.Lane().attachment_layout;
		chain.depth_access = image.Lane().attachment_access;
	}
	chain.render_state            = rendering;
	chain.surface_meta_generation = cache.SurfaceMetaGeneration();
	chain.meta_clear_generation   = cache.MetaClearGeneration();
	chain.render_state_valid      = true;
}

void RenderExecutor::CheckChainRenderState(CommandBuffer& buffer, const DrawRenderState& state,
                                           const RenderState&                 rendering,
                                           std::span<PreparedBindings* const> stages) {
	std::array<RenderColorInfo, RENDER_COLOR_ATTACHMENTS_MAX> colors;
	std::copy_n(state.color_info, state.color_count, colors.begin());
	auto                 depth = state.depth_info;
	vk::ImageAspectFlags feedback;
	const auto check =
	    AcquireRenderTargets(buffer, colors.data(), state.color_count, depth, feedback, stages);
	bool       differ = feedback || check.width != rendering.width || check.height != rendering.height ||
	              check.num_layers != rendering.num_layers ||
	              check.num_color_attachments != rendering.num_color_attachments ||
	              depth.depth_load_clear_enable != state.depth_info.depth_load_clear_enable ||
	              depth.stencil_load_clear_enable != state.depth_info.stencil_load_clear_enable;
	for (uint32_t i = 0; !differ && i < rendering.num_color_attachments; i++) {
		differ = check.color_attachments[i].image_view != rendering.color_attachments[i].image_view ||
		         check.color_attachments[i].image_layout != rendering.color_attachments[i].image_layout;
	}
	if (!differ && state.depth_info.image_id) {
		const auto& a = check.depth_stencil_attachment;
		const auto& b = rendering.depth_stencil_attachment;
		differ = a.image_view != b.image_view || a.image_layout != b.image_layout ||
		         a.depth_clear != b.depth_clear || a.stencil_clear != b.stencil_clear ||
		         a.clear_value != b.clear_value;
	}
	static uint64_t checked = 0;
	static uint64_t differs = 0;
	checked++;
	if (differ && differs++ < 16) {
		std::printf("rt-state-chain verify: the chain's render state differs from an acquisition\n");
		std::fflush(stdout);
	}
	if (checked % 100000 == 0) {
		std::printf("rt-state-chain verify: checked=%" PRIu64 " differ=%" PRIu64 "\n", checked, differs);
		std::fflush(stdout);
	}
}

// Slots the render target and shader masks let a draw write, whatever their export format.
static uint32_t DrawColorWriteMask(const HW::Context& ctx) {
	const auto& sh_regs    = ctx.GetShaderRegisters();
	const auto  write_mask = ctx.GetRenderTargetMask() & sh_regs.m_cbShaderMask;
	uint32_t    mask       = 0;
	for (uint32_t slot = 0; slot < RENDER_COLOR_ATTACHMENTS_MAX; slot++) {
		if (render_target_mask_slot(write_mask, slot) != 0) {
			mask |= 1u << slot;
		}
	}
	return mask;
}

// The writable slots that also have a nonzero SPI_SHADER_COL_FORMAT: whether the pixel shader
// runs for its colour outputs, and which export mappings it is compiled with.
static uint32_t DrawColorOutputMask(const HW::Context& ctx) {
	const auto& sh_regs     = ctx.GetShaderRegisters();
	const auto  write_mask  = DrawColorWriteMask(ctx);
	uint32_t    output_mask = 0;
	for (uint32_t slot = 0; slot < RENDER_COLOR_ATTACHMENTS_MAX; slot++) {
		if (sh_regs.target_output_mode[slot] != 0 && (write_mask & (1u << slot)) != 0) {
			output_mask |= 1u << slot;
		}
	}
	return output_mask;
}

// Slots that write the same surface as a lower writable slot, each with its own channels: ASTRO
// BOT's foliage interaction stamps write RG (blended) through MRT0 and BA through MRT1 of one
// surface. Vulkan leaves two attachments on one image undefined (the driver lost the stamps), so such
// a draw runs once per slot, each pass binding one attachment and keeping its blend and mask.
// KYTY_DEBUG_MRT_SPLIT=0 binds them together as before.
static uint32_t AliasedColorSlots(const HW::Context& ctx) {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_MRT_SPLIT");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	if (!enabled) {
		return 0;
	}
	const auto writable = DrawColorWriteMask(ctx);
	uint32_t   aliased  = 0;
	for (uint32_t later = 1; later < RENDER_COLOR_ATTACHMENTS_MAX; later++) {
		if ((writable & (1u << later)) == 0) {
			continue;
		}
		const auto later_addr = ctx.GetRenderTarget(later).base.addr;
		const auto later_mask = render_target_mask_slot(ctx.GetRenderTargetMask(), later);
		for (uint32_t first = 0; first < later; first++) {
			if ((writable & (1u << first)) != 0 && later_addr != 0 &&
			    ctx.GetRenderTarget(first).base.addr == later_addr &&
			    (render_target_mask_slot(ctx.GetRenderTargetMask(), first) & later_mask) == 0) {
				aliased |= 1u << later;
				break;
			}
		}
	}
	return aliased;
}

enum class CbColorMode : uint8_t {
	Disable            = 0,
	Normal             = 1,
	EliminateFastClear = 2,
	Resolve            = 3,
	FmaskDecompress    = 5,
	DccDecompress      = 6,
};

// KYTY_CB_METADATA_MATERIALIZE=0 drops fast-clear-eliminate and DCC-decompress operations as before.
static bool MetadataColorMaterializeEnabled() {
	static const bool enabled = [] {
		const char* value = KYTY_GETENV("KYTY_CB_METADATA_MATERIALIZE");
		return value == nullptr || std::strcmp(value, "0") != 0;
	}();
	return enabled;
}

bool RenderExecutor::ConsumeMetadataColorOperation(CommandBuffer& buffer,
                                                   uint32_t       render_target_slice_offset) {
	const auto& ctx  = buffer.GetRegisters();
	const auto  mode = ctx.GetColorControl().mode;
	// These special modes run color-buffer metadata or decompression operations. The shader is a
	// vehicle for that operation, and its exported color must not be applied as a normal draw.
	// Kyty stores expanded Vulkan images rather than compressed guest surfaces, so no equivalent
	// hardware pass is emitted.
	if (mode != static_cast<uint8_t>(CbColorMode::EliminateFastClear) &&
	    mode != static_cast<uint8_t>(CbColorMode::FmaskDecompress) &&
	    mode != static_cast<uint8_t>(CbColorMode::DccDecompress)) {
		return false;
	}
	// On hardware an eliminate or decompress writes the cleared values into the surface, for
	// readers that carry no metadata (a texture without CMASK or DCC, buffer reads). A pending
	// fast clear is otherwise only written when a draw binds the target, so a surface that is
	// cleared, eliminated and sampled without a draw in between would show its old contents
	// (ASTRO BOT: interaction and water inputs). Resolving the target as an attachment writes it.
	if (mode == static_cast<uint8_t>(CbColorMode::FmaskDecompress) ||
	    !MetadataColorMaterializeEnabled()) {
		return true;
	}
	const auto target_mask = ctx.GetRenderTargetMask();
	for (uint32_t slot = 0; slot < RENDER_COLOR_ATTACHMENTS_MAX; slot++) {
		const auto& rt = ctx.GetRenderTarget(slot);
		if (rt.base.addr == 0 || (slot != 0 && render_target_mask_slot(target_mask, slot) == 0)) {
			continue;
		}
		const bool dcc   = rt.info.dcc_compression_enable && rt.dcc_addr.addr != 0;
		const bool cmask = mode == static_cast<uint8_t>(CbColorMode::EliminateFastClear) &&
		                   rt.info.cmask_fast_clear_enable && rt.cmask.addr != 0;
		if ((dcc || cmask) && rt.attrib3.tile_mode == Prospero::TileMode::kRenderTarget &&
		    rt.attrib.num_samples == 0 && rt.attrib.num_fragments == 0) {
			RenderColorInfo target {};
			ResolveRenderColorTarget(buffer, target, render_target_slice_offset, slot, true, false);
			if (StampTraceEnabled() && target.image_id) [[unlikely]] {
				StampTraceEvent('E', target.desc.info.data.address);
			}
		}
	}
	return true;
}

struct DrawEmitInfo {
	int32_t  vertex_offset = 0;
	uint32_t first_vertex  = 0;
	uint32_t first_instance = 0;
};

struct DrawIndexBufferSource {
	uint64_t      address   = 0;
	const void*   host_data = nullptr;
	uint64_t      size      = 0;
	vk::IndexType type      = vk::IndexType::eUint16;
	uint32_t      guest_element_size = 0;
};

struct PreparedIndexBuffer {
	vk::Buffer     buffer = nullptr;
	vk::DeviceSize offset = 0;
	vk::IndexType  type   = vk::IndexType::eUint16;
	vk::DeviceSize size   = 0;
};

static uint64_t VertexBufferDescriptorSize(int binding, const ShaderVertexInputInfo& info) {
	const auto& buffer = info.buffers[binding];
	if (buffer.stride != 0 || buffer.num_records == 0) {
		return static_cast<uint64_t>(buffer.stride) * buffer.num_records;
	}

	uint64_t size = 0;
	for (int i = 0; i < info.resources_num; i++) {
		if (info.resources_dst[i].buffer_index != binding) {
			continue;
		}
		const auto& resource = info.resources[i];
		// RDNA2 OOB_SELECT=2 only checks NumRecords != 0. A constant attribute still
		// fetches its entire format; NumRecords is not a byte count in this mode.
		const uint64_t extent = resource.OutOfBounds() == 2
		                            ? resource.Base48() - buffer.addr +
		                                  ShaderRecompiler::Format::GetFormatInfo(resource.Format()).byte_size
		                            : buffer.num_records;
		size = std::max(size, extent);
	}
	return size;
}

// Trivial on purpose: AcquireVertexBuffers keeps RES_MAX of them on the stack and writes only
// the ones it uses (zeroing all of them showed as memset on the GPU thread).
struct VertexBufferRange {
	uint64_t base_address;
	uint64_t requested_end;
	uint64_t acquired_end;
	Buffer*  buffer;
	uint64_t buffer_offset;

	[[nodiscard]] uint64_t RequestedSize() const { return requested_end - base_address; }
};

struct PreparedVertexBuffers {
	static constexpr uint32_t MaxBuffers = ShaderVertexInputInfo::RES_MAX;

	// Only the first `count` entries are set.
	std::array<vk::Buffer, MaxBuffers>     buffers;
	std::array<vk::DeviceSize, MaxBuffers> offsets;
	std::array<vk::DeviceSize, MaxBuffers> sizes;
	uint32_t                               count = 0;
};

// KYTY_VB_IB_CACHE=1 (toggle via KYTY_VB_IB_CACHE_OFF_FILE): cache clean read-only VB/IB
// acquisitions via BufferCache::KeepReadBinding and filter redundant vkCmdBindVertexBuffers2/IndexBuffer.
static bool VbIbCacheEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_VB_IB_CACHE");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	static FileSwitch off(KYTY_GETENV("KYTY_VB_IB_CACHE_OFF_FILE"), "vb-ib-cache");
	return enabled && !off.Exists();
}

static bool VbIbCacheV2Enabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_VB_IB_CACHE_V2");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	static FileSwitch off(KYTY_GETENV("KYTY_VB_IB_CACHE_OFF_FILE"), "vb-ib-cache");
	return enabled && !off.Exists();
}

static uint32_t VbIbCacheSlot(uint64_t address, uint64_t size, size_t mask) noexcept {
	const uint64_t x = (address >> 4u) ^ (size * 0x9e3779b97f4a7c15ull);
	return static_cast<uint32_t>((x ^ (x >> 17u) ^ (x >> 31u)) & mask);
}

// Fills `prepared` in place: it is three RES_MAX arrays, which a returned copy moved per draw.
template <typename RangeCache>
static void AcquireVertexBuffers(CommandBuffer& buffer, const ShaderVertexInputInfo& vs_input_info,
                                 PreparedVertexBuffers& prepared, RangeCache& range_cache) {
	KYTY_PROFILER_FUNCTION();
	EXIT_IF(vs_input_info.buffers_num < 0 ||
	        vs_input_info.buffers_num > ShaderVertexInputInfo::RES_MAX);

	// Collect the non-empty guest vertex ranges.
	std::array<uint64_t, ShaderVertexInputInfo::RES_MAX>          sizes;
	std::array<VertexBufferRange, ShaderVertexInputInfo::RES_MAX> ranges;
	uint32_t                                                      range_count = 0;
	for (int i = 0; i < vs_input_info.buffers_num; i++) {
		const auto& vertex = vs_input_info.buffers[i];
		const auto  size   = VertexBufferDescriptorSize(i, vs_input_info);
		sizes[i]           = size;
		if (size == 0) {
			continue;
		}
		if (vertex.addr == 0 || size > UINT64_MAX - vertex.addr) {
			EXIT("invalid vertex buffer range: addr=0x%016" PRIx64 " size=0x%016" PRIx64 "\n",
			     vertex.addr, size);
		}
		ranges[range_count++] = {vertex.addr, vertex.addr + size, 0, nullptr, 0};
	}

	std::sort(ranges.begin(), ranges.begin() + range_count,
	          [](const VertexBufferRange& left, const VertexBufferRange& right) {
		          return left.base_address < right.base_address;
	          });

	// Merge overlapping or touching ranges before acquiring host buffers.
	std::array<VertexBufferRange, ShaderVertexInputInfo::RES_MAX> merged_ranges;
	uint32_t                                                      merged_count = 0;
	for (uint32_t i = 0; i < range_count; i++) {
		const auto& range = ranges[i];
		if (merged_count != 0 &&
		    merged_ranges[merged_count - 1].requested_end >= range.base_address) {
			merged_ranges[merged_count - 1].requested_end =
			    std::max(merged_ranges[merged_count - 1].requested_end, range.requested_end);
			continue;
		}
		merged_ranges[merged_count++] = {range.base_address, range.requested_end, 0, nullptr, 0};
	}

	auto&      cache    = buffer.GetContext().GetBufferCache();
	const bool v2       = VbIbCacheV2Enabled();
	const bool caching  = v2 || VbIbCacheEnabled();
	const auto map_gen  = caching ? Libs::LibKernel::Memory::RangeMapGeneration() + 1u : 0u;
	uint64_t   buf_set  = caching ? cache.BufferSetGeneration() : 0u;
	uint64_t   dirty_g  = v2 ? cache.CpuDirtyGeneration() : 0u;
	const auto gc_tick  = v2 ? cache.GcTick() + 1u : 0u;
	const auto mask     = range_cache.size() - 1u;
	std::array<vk::Buffer, ShaderVertexInputInfo::RES_MAX> merged_handles {};
	for (uint32_t i = 0; i < merged_count; i++) {
		auto&      range = merged_ranges[i];
		const auto req   = range.RequestedSize();
		if (caching) {
			auto& entry = range_cache[VbIbCacheSlot(range.base_address, req, mask)];
			if (entry.map_generation == map_gen &&
			    entry.address == range.base_address && entry.requested_size == req &&
			    entry.handle != nullptr &&
			    (entry.buffer_set == buf_set ||
			     (v2 && cache.IsBufferAlive(entry.id, entry.address, entry.clamped_size) &&
			      ((entry.buffer_set = buf_set), true)))) {
				bool hit = false;
				if (v2 && entry.cpu_dirty_gen == dirty_g && dirty_g != 0) {
					if (entry.lru_gc_tick != gc_tick) [[unlikely]] {
						cache.TouchBufferById(entry.id);
						entry.lru_gc_tick = gc_tick;
					}
					hit = true;
				} else {
					if (v2) {
						dirty_g = cache.CpuDirtyGeneration();
					}
					if (cache.KeepReadBinding(entry.id, entry.address, entry.clamped_size)) {
						if (v2) {
							entry.cpu_dirty_gen = dirty_g;
							entry.lru_gc_tick   = gc_tick;
						}
						hit = true;
					}
				}
				if (hit) {
					range.acquired_end  = range.base_address + entry.clamped_size;
					merged_handles[i]   = entry.handle;
					range.buffer_offset = entry.offset;
					continue;
				}
			}
		}
		const GtWhere::BufferPart place_of_miss(GtWhere::BufferVertex); // KYTY_GT_WHERE
		if (place_of_miss.On()) [[unlikely]] {
			GtWhere::Add(GtWhere::VertexMisses, 1u);
		}
		// PPSA20298
		const auto size = Libs::LibKernel::Memory::ClampRangeSize(range.base_address, req);
		range.acquired_end = range.base_address + size;
		if (caching) {
			const auto id             = cache.FindBuffer(range.base_address, size);
			const auto [host, offset] = cache.ObtainBuffer(range.base_address, size, false, false, id);
			buf_set                   = cache.BufferSetGeneration();
			merged_handles[i]         = host->Handle();
			range.buffer_offset       = offset;
			if (cache.IsBufferHandle(id, merged_handles[i])) {
				auto& entry          = range_cache[VbIbCacheSlot(range.base_address, req, mask)];
				entry.address        = range.base_address;
				entry.requested_size = req;
				entry.clamped_size   = size;
				entry.id             = id;
				entry.handle         = merged_handles[i];
				entry.offset         = offset;
				entry.map_generation = map_gen;
				entry.buffer_set     = buf_set;
				entry.cpu_dirty_gen  = 0;
				entry.lru_gc_tick    = gc_tick;
			}
		} else {
			const auto [host, offset] = cache.ObtainBuffer(range.base_address, size, false);
			merged_handles[i]         = host->Handle();
			range.buffer_offset       = offset;
		}
	}

	// Rebuild slot bindings, offsetting non-empty slots into their acquired merged range.
	prepared.count         = static_cast<uint32_t>(vs_input_info.buffers_num);
	vk::Buffer null_buffer = nullptr;
	for (int i = 0; i < vs_input_info.buffers_num; i++) {
		const auto& vertex = vs_input_info.buffers[i];
		const auto  size   = sizes[i];
		if (size == 0) {
			if (null_buffer == nullptr) {
				null_buffer = cache.GetBuffer(NULL_BUFFER_ID).Handle();
			}
			prepared.buffers[i] = null_buffer;
			prepared.offsets[i] = 0;
			prepared.sizes[i]   = 0;
			continue;
		}

		const auto range = std::find_if(merged_ranges.begin(), merged_ranges.begin() + merged_count,
		                                [&](const VertexBufferRange& value) {
			                                return vertex.addr >= value.base_address &&
			                                       vertex.addr < value.acquired_end;
		                                });
		if (range == merged_ranges.begin() + merged_count) {
			EXIT("vertex buffer address is outside the acquired range: addr=0x%016" PRIx64 "\n",
			     vertex.addr);
		}

		const auto merged_index = static_cast<size_t>(range - merged_ranges.begin());
		prepared.buffers[i]     = merged_handles[merged_index];
		prepared.offsets[i] = range->buffer_offset + vertex.addr - range->base_address;
		prepared.sizes[i]   = std::min(size, range->acquired_end - vertex.addr);
	}
}

static void SetDrawDebugPhase(CommandBuffer& buffer, uint64_t submit_id, const DrawCallInfo& draw,
                              uint32_t phase) {
	buffer.SetDebugInfo(static_cast<uint32_t>(draw.debug_op), submit_id, phase, draw.index_count, 0,
	                    draw.instance_count, draw.first_instance);
}

static bool GetDrawTopology(const HW::UserConfig& ucfg, vk::PrimitiveTopology& topology) {

	topology = vk::PrimitiveTopology::ePointList;

	switch (ucfg.GetPrimType()) {
		case Prospero::PrimitiveType::kNone: return false;
		case Prospero::PrimitiveType::kPointList:
			topology = vk::PrimitiveTopology::ePointList;
			break;
		case Prospero::PrimitiveType::kLineList: topology = vk::PrimitiveTopology::eLineList; break;
		case Prospero::PrimitiveType::kLineStrip:
			topology = vk::PrimitiveTopology::eLineStrip;
			break;
		case Prospero::PrimitiveType::kTriList:
			topology = vk::PrimitiveTopology::eTriangleList;
			break;
		case Prospero::PrimitiveType::kTriFan:
		case Prospero::PrimitiveType::kPolygon:
			topology = vk::PrimitiveTopology::eTriangleFan;
			break;
		case Prospero::PrimitiveType::kTriStrip:
			topology = vk::PrimitiveTopology::eTriangleStrip;
			break;
		case Prospero::PrimitiveType::kPatch:
			if (!Config::TessellationEnabled()) return false;
			[[fallthrough]];
		case Prospero::PrimitiveType::kRectList:
		case Prospero::PrimitiveType::kRectListLegacy:
			topology = vk::PrimitiveTopology::ePatchList;
			break;
		case Prospero::PrimitiveType::kQuadListLegacy:
			topology = vk::PrimitiveTopology::eTriangleFan;
			break;
		default: {
			static std::atomic_bool logged = false;
			if (!logged.exchange(true, std::memory_order_relaxed)) {
				std::printf("Skipping draw with unknown primitive type: %u\n",
				            static_cast<uint32_t>(ucfg.GetPrimType()));
			}
			return false;
		}
	}

	return true;
}

static bool ResolvePrimitiveRestart(const CommandBuffer& buffer,
                                    const DrawIndexBufferSource& source) {
	const auto control = buffer.GetUserConfig().GetPrimitiveResetControl();
	EXIT_NOT_IMPLEMENTED((control & ~0x3u) != 0);
	if ((control & 0x1u) == 0) {
		return false;
	}
	switch (buffer.GetUserConfig().GetPrimType()) {
		case Prospero::PrimitiveType::kLineStrip:
		case Prospero::PrimitiveType::kTriFan:
		case Prospero::PrimitiveType::kTriStrip: break;
		default: return false;
	}

	const auto element_size = source.guest_element_size;
	const auto index_mask   = UINT32_MAX >> ((4 - element_size) * 8);
	const auto reset_index  = buffer.GetRegisters().GetPrimitiveResetIndex();
	if ((control & 0x2u) != 0 && (reset_index & ~index_mask) != 0) {
		return false;
	}
	const auto restart_index = reset_index & index_mask;
	if (restart_index == index_mask) {
		// Use native restart; the 8-bit path widens its marker to 0xffff.
		return true;
	}

	// The scan below reads guest memory.
	if (ForkBailHard("restart scan")) [[unlikely]] {
		return false;
	}
	// A game can set a custom reset value without using it in the index buffer.
	// Keep restart off in that case; fail if we actually find the value.
	// Scan before preparing draw resources: readback can restart the command buffer.
	EXIT_NOT_IMPLEMENTED(source.address == 0);
	const auto* indices = reinterpret_cast<const uint8_t*>(source.address);
	for (uint64_t offset = 0; offset < source.size; offset += element_size) {
		uint32_t index = 0;
		std::memcpy(&index, indices + offset, element_size);
		EXIT_NOT_IMPLEMENTED(index == restart_index);
	}
	return false;
}

// Asynchronous pipelines never skip a draw into a small color target (at most
// KYTY_ASYNC_SMALL_TARGET pixels, default 256x256; 0 turns this off): such targets are lookup tables
// and exposure-style state a title draws once or carries across frames, so one skipped draw leaves
// them uninitialized for good (UFC 6: 128x128 LUT at startup -> white or black 3D menu). Waiting
// for their pipeline costs a one-time hitch.
static bool IsSmallTarget(uint32_t width, uint32_t height) {
	static const uint64_t limit = [] {
		const char* text = KYTY_GETENV("KYTY_ASYNC_SMALL_TARGET");
		return text != nullptr ? std::strtoull(text, nullptr, 10) : uint64_t {256u * 256u};
	}();
	return static_cast<uint64_t>(width) * height <= limit;
}

static bool DrawsSmallTarget(const HW::Context& ctx, uint32_t color_output_mask) {
	for (uint32_t slot = 0; slot < RENDER_COLOR_ATTACHMENTS_MAX; slot++) {
		const auto& rt = ctx.GetRenderTarget(slot);
		if ((color_output_mask & (1u << slot)) != 0 && rt.base.addr != 0 &&
		    IsSmallTarget(rt.attrib2.width + 1, rt.attrib2.height + 1)) {
			return true;
		}
	}
	return false;
}

static void RefreshShaders(CommandBuffer& buffer, const DrawCallInfo& draw,
                           uint32_t color_output_mask, DrawRenderState& state) {
	KYTY_PROFILER_FUNCTION();
	auto& ctx    = buffer.GetRegisters();
	auto& sh_ctx = buffer.GetShaders();

	const auto& vertex_shader_info = sh_ctx.GetVs();
	const auto& pixel_shader_info  = sh_ctx.GetPs();
	const auto& shader_regs        = ctx.GetShaderRegisters();

	state.programs = {};
	std::array<Prospero::ColorComponentMapping, RENDER_COLOR_ATTACHMENTS_MAX>
	    target_export_mapping {};
	if (state.ps_active) {
		for (uint32_t mask = color_output_mask; mask != 0; mask &= mask - 1u) {
			const uint32_t slot = static_cast<uint32_t>(std::countr_zero(mask));
			const auto&    rt   = ctx.GetRenderTarget(slot);
			if (rt.base.addr != 0) {
				target_export_mapping[slot] =
				    TextureGetRenderTargetFormat(rt.info.format, rt.info.channel_type,
				                                 rt.info.channel_order)
				        .export_mapping;
			}
		}
	}
	auto& pipeline_cache = buffer.GetContext().GetPipelineCache();
	if (draw.IsIndexed()) {
		LogDrawPhase(draw.Name(), "GetGraphicsPrograms");
	}
	DrainStats::SlowLookupTimer compile_timer(DrainStats::Kind::ShaderCompile);
	g_draw_phases.Mark(DrawPhaseTimer::Setup);
	state.programs = pipeline_cache.GetGraphicsPrograms(
	    vertex_shader_info, pixel_shader_info, shader_regs, ctx, buffer.GetUserConfig(),
	    target_export_mapping, state.ps_active, state.vertex_info, state.ps_input_info,
	    Config::AsyncPipelinesEnabled() && !DrawsSmallTarget(ctx, color_output_mask)
	        ? ProgramWait::Defer
	        : ProgramWait::Wait,
	    &state.vertex_info_ptr, &state.ps_input_info_ptr);
}

// KYTY_DRAW_CHAIN=0 resolves every indexed draw's targets; KYTY_DEBUG_AB=chain alternates.
static bool DrawChainEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DRAW_CHAIN");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	static const bool ab = AbSelected("chain");
	return enabled && !(ab && AbFeatureOff());
}

// KYTY_VERIFY_DRAW_CHAIN=1: a draw taking the chain's targets also resolves them and reports
// what came out differently.
static bool VerifyDrawChain() {
	static const bool enabled = KYTY_GETENV("KYTY_VERIFY_DRAW_CHAIN") != nullptr;
	return enabled;
}

static void ReportDrawChainCheck(const DrawRenderState& taken, const DrawRenderState& resolved) {
	const char* field = nullptr;
	if (taken.color_count != resolved.color_count) {
		field = "color count";
	}
	for (uint32_t i = 0; field == nullptr && i < taken.color_count; i++) {
		const auto& a = taken.color_info[i];
		const auto& b = resolved.color_info[i];
		if (a.image_id != b.image_id || a.target_slot != b.target_slot ||
		    !(a.desc.view_info == b.desc.view_info) || !(a.desc.info.data == b.desc.info.data) ||
		    a.guest_mip_level != b.guest_mip_level || a.guest_array_layer != b.guest_array_layer) {
			field = "color target";
		}
	}
	const auto& a = taken.depth_info;
	const auto& b = resolved.depth_info;
	if (field == nullptr &&
	    (a.image_id != b.image_id || (a.image_id && !(a.desc.view_info == b.desc.view_info)) ||
	     a.depth_test_enable != b.depth_test_enable || a.depth_write_enable != b.depth_write_enable ||
	     a.depth_compare_op != b.depth_compare_op || a.depth_clear_enable != b.depth_clear_enable ||
	     a.depth_clear_value != b.depth_clear_value ||
	     a.depth_bounds_test_enable != b.depth_bounds_test_enable ||
	     a.stencil_test_enable != b.stencil_test_enable ||
	     a.stencil_clear_enable != b.stencil_clear_enable || !(a.stencil_front == b.stencil_front) ||
	     !(a.stencil_back == b.stencil_back))) {
		field = "depth target";
	}
	static std::atomic<uint64_t> checked {0};
	static std::atomic<uint64_t> missed {0};
	const auto                   count = checked.fetch_add(1, std::memory_order_relaxed) + 1;
	if (field != nullptr && missed.fetch_add(1, std::memory_order_relaxed) < 32) {
		std::printf("draw-chain verify: taken targets differ: %s\n", field);
	}
	if (count % 100000 == 0) {
		std::printf("draw-chain verify: draws=%" PRIu64 " missed=%" PRIu64 "\n", count,
		            missed.load(std::memory_order_relaxed));
		std::fflush(stdout);
	}
}

// KYTY_CHAIN_CONTENT_HASH=1: the draw and pipeline chains also hold when context registers were
// written since, but every one holds the value it held (equal HW::Context::ContentHash): the title
// writes the same values again between its draws. KYTY_DEBUG_AB=cxhash alternates.
static bool ChainContentHashEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_CHAIN_CONTENT_HASH");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	static const bool ab = AbSelected("cxhash");
	return enabled && !(ab && AbFeatureOff());
}

// No context register changed since a chain took `writes` and `hash` (see above).
static bool ContextUnchanged(uint64_t writes, uint64_t hash, uint64_t current_hash) {
	return writes == ActiveCxWrites() ||
	       (ChainContentHashEnabled() && hash == current_hash);
}

// Records the targets an indexed draw resolved, when each came from a lookup ResolveRender*Target
// can repeat (its source has a generation and holds the same image).
void RenderExecutor::RecordDrawChain(uint32_t slice_offset, uint32_t mrt_mask, uint64_t cx_hash,
                                     const DrawRenderState& state) {
	auto& chain = m_draw_chain;
	chain.valid = false;
	if (!DrawChainEnabled()) {
		return;
	}
	for (uint32_t i = 0; i < state.color_count; i++) {
		const auto& target = state.color_info[i];
		const auto& source = m_color_target_sources.at(target.target_slot);
		if (source.generation == 0 || source.target.image_id != target.image_id ||
		    (source.overlap && !TextureCache::OverlapTargetsEnabled())) {
			return;
		}
		chain.colors[i]            = target;
		chain.color_base_layers[i] = source.metadata_base_layer;
	}
	if (state.depth_info.image_id) {
		const auto& source = m_depth_target_source;
		if (source.generation == 0 || source.image_id != state.depth_info.image_id ||
		    (source.overlap && !TextureCache::OverlapTargetsEnabled())) {
			return;
		}
		chain.depth_base_layer = source.metadata_base_layer;
	}
	chain.depth        = state.depth_info;
	chain.color_count  = state.color_count;
	chain.cx_writes    = ActiveCxWrites();
	chain.cx_hash      = cx_hash;
	chain.slice_offset = slice_offset;
	chain.color_filter = m_color_slot_filter;
	chain.mrt_mask     = mrt_mask;
	chain.targets            = m_context.GetTextureCache().CurrentTargetState();
	chain.render_state_valid = false;
	chain.valid              = true;
}

// The chain's targets for a draw after it: no context register changed, so the same registers
// would resolve again, and with the same target state (no image registered or unregistered, the
// same tick and GC tick) every lookup would find the same image and touch nothing; only a color
// clear could still have to be applied (IsColorClearCurrent).
static bool ChainStatsEnabled();

// KYTY_DEBUG_CHAIN_STATS=1: why TakeDrawChain refused, every 5 s ("chain-refused").
static void NoteChainOutcome(uint32_t reason) {
	static constexpr std::array<const char*, 10> Names {"taken",   "invalid", "cx-write", "slots",
	                                                    "image-set", "tick",  "gc-tick",  "clear",
	                                                    "disabled", "taken-by-hash"};
	static std::array<uint64_t, Names.size()> counts {};
	static auto                               start = std::chrono::steady_clock::now();
	counts[reason]++;
	if (std::chrono::steady_clock::now() - start < std::chrono::seconds(5)) {
		return;
	}
	start = std::chrono::steady_clock::now();
	uint64_t total = 0;
	for (const auto n: counts) {
		total += n;
	}
	std::string line = fmt::format("chain-refused: draws={}", total);
	for (size_t i = 0; i < Names.size(); i++) {
		line += fmt::format(" {}%={:.1f}", Names[i], 100.0 * static_cast<double>(counts[i]) / static_cast<double>(total));
	}
	std::printf("%s\n", line.c_str());
	std::fflush(stdout);
	counts.fill(0);
}

bool RenderExecutor::TakeDrawChain(uint32_t slice_offset, uint32_t mrt_mask, uint64_t cx_hash,
                                   DrawRenderState& state) {
	auto&      chain  = m_draw_chain;
	const auto refuse = [&](uint32_t reason) {
		if (g_draw_phases.Marking()) [[unlikely]] {
			if (g_draw_phases.Placing()) { // KYTY_GT_WHERE
				GtWhere::Add(static_cast<GtWhere::Counter>(GtWhere::RefusedNone + reason - 1u), 1u);
			}
			if (g_draw_phases.Active() && ChainStatsEnabled()) {
				NoteChainOutcome(reason);
			}
		}
		return false;
	};
	if (!DrawChainEnabled()) {
		return refuse(8);
	}
	if (!chain.valid) {
		return refuse(1);
	}
	if (!ContextUnchanged(chain.cx_writes, chain.cx_hash, cx_hash)) {
		return refuse(2);
	}
	const bool by_hash = chain.cx_writes != ActiveCxWrites();
	if (chain.slice_offset != slice_offset || chain.color_filter != m_color_slot_filter ||
	    chain.mrt_mask != mrt_mask) {
		return refuse(3);
	}
	auto& cache = m_context.GetTextureCache();
	if (const auto current = cache.CurrentTargetState(); !(current == chain.targets)) {
		return refuse(current.image_set != chain.targets.image_set ? 4
		              : current.tick != chain.targets.tick         ? 5
		                                                           : 6);
	}
	for (uint32_t i = 0; i < chain.color_count; i++) {
		const auto& target = chain.colors[i];
		if (!cache.IsColorClearCurrent(target.image_id, target.desc, chain.color_base_layers[i])) {
			return refuse(7);
		}
	}
	if (chain.depth.image_id &&
	    !cache.IsColorClearCurrent(chain.depth.image_id, chain.depth.desc, chain.depth_base_layer)) {
		return refuse(7);
	}
	if (g_draw_phases.Active() && ChainStatsEnabled()) [[unlikely]] {
		NoteChainOutcome(by_hash ? 9 : 0);
	}
	for (uint32_t i = 0; i < chain.color_count; i++) {
		if (i == state.color_constructed) {
			std::construct_at(&state.color_info[state.color_constructed++]);
		}
		state.color_info[i] = chain.colors[i];
		BindRenderTarget(chain.colors[i].image_id);
	}
	state.color_count = chain.color_count;
	state.depth_info  = chain.depth;
	if (chain.depth.image_id) {
		BindRenderTarget(chain.depth.image_id);
	}
	return true;
}

// KYTY_DRAW_MEMO=1: indexed draws repeat byte for byte from frame to frame (the title: 90 % of ~4500).
// Such a draw takes what the same draw prepared in an earlier frame instead of
// resolving its targets, preparing its stage bindings and looking its pipeline up again: it is
// keyed after RefreshShaders by the context register content hash, both stages' programs and
// resource snapshots, the slice offset and the color slots, and each part it takes is checked as
// the per-draw reuse paths check theirs: targets by RefindImage, images as a kept image group
// (ImageGroupStandsOrRevalidates), each buffer by BufferCache::KeepReadBinding (else obtained
// anew), the pipeline by the pipeline chain key. Draws whose stages write memory, read through
// addresses, use bindless heaps, GDS or table blocks are not kept. Off by default.
// KYTY_VERIFY_DRAW_MEMO=1 also prepares every taken draw the normal way, reports differences
// ("draw-memo verify") and draws with the normal results.
static bool DrawMemoEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DRAW_MEMO");
		return text != nullptr && std::strcmp(text, "1") == 0;
	}();
	return enabled;
}

static bool VerifyDrawMemo() {
	static const bool enabled = KYTY_GETENV("KYTY_VERIFY_DRAW_MEMO") != nullptr;
	return enabled;
}

// (Written at a flip, read by every thread that draws.)
static std::atomic<uint64_t> g_draw_memo_frame {1};

struct DrawMemoStats {
	enum Miss : uint32_t {
		Taken,
		NotIndexed,   // DrawAuto, GPU-written arguments or an aliased slot pass.
		Stages,       // Tessellation or mesh stages.
		Writes,       // A stage writes buffers or images, or reads through addresses.
		Bindless,     // Bindless heaps, GDS, table blocks, indirect or image-aliased buffers.
		NoEntry,
		Targets,      // A target no longer resolves to the recorded image.
		Images,       // A stage's kept images no longer stand.
		Count
	};
	static constexpr std::array<const char*, Count> Names {
	    "taken", "not-indexed", "stages", "writes", "bindless", "no-entry", "targets", "images"};
	enum Refusal : uint32_t { Recorded, TargetSource, DepthSource, Pipeline, Stage, RefusalCount };
	static constexpr std::array<const char*, RefusalCount> RefusalNames {
	    "recorded", "target-source", "depth-source", "pipeline", "stage"};
	std::array<uint64_t, Count>        misses {};
	std::array<uint64_t, RefusalCount> refusals {};
	uint64_t buffers_obtained = 0;
	uint64_t buffers_texel    = 0;
	uint64_t buffers_moved    = 0;
	uint64_t buffers_fresh    = 0;
	uint64_t buffers_images   = 0;
	uint64_t buffers_dirty    = 0;
	uint64_t pipelines_taken  = 0;
	uint64_t verified         = 0;
	uint64_t verify_differ    = 0;
	uint64_t evicted          = 0;
	uint64_t calls            = 0;
	std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
};
static DrawMemoStats g_draw_memo_stats;

static void StructRepeatOnFlip() noexcept;

void DrawMemoFlip() noexcept {
	g_draw_memo_frame.fetch_add(1, std::memory_order_relaxed);
	StructRepeatOnFlip();
}

static std::string DrawMemoKeyRepeatLine();

static void PrintDrawMemoStats(size_t entries) {
	auto& stats = g_draw_memo_stats;
	if ((++stats.calls & 4095u) != 0 ||
	    std::chrono::steady_clock::now() - stats.start < std::chrono::seconds(5)) {
		return;
	}
	uint64_t lookups = 0;
	for (const auto count: stats.misses) {
		lookups += count;
	}
	const auto taken = std::max<uint64_t>(stats.misses[DrawMemoStats::Taken], 1);
	std::string line = fmt::format("draw-memo: lookups={} entries={}", lookups, entries);
	for (uint32_t i = 0; i < DrawMemoStats::Count; i++) {
		line += fmt::format(" {}%={:.1f}", DrawMemoStats::Names[i],
		                    100.0 * static_cast<double>(stats.misses[i]) /
		                        static_cast<double>(std::max<uint64_t>(lookups, 1)));
	}
	line += fmt::format(" | buffers obtained/taken={:.2f} texel/taken={:.2f} moved/taken={:.2f} "
	                    "pipelines taken={:.1f}%",
	                    static_cast<double>(stats.buffers_obtained) / static_cast<double>(taken),
	                    static_cast<double>(stats.buffers_texel) / static_cast<double>(taken),
	                    static_cast<double>(stats.buffers_moved) / static_cast<double>(taken),
	                    100.0 * static_cast<double>(stats.pipelines_taken) / static_cast<double>(taken));
	line += fmt::format(" (fresh={:.2f} images={:.2f} dirty={:.2f})",
	                    static_cast<double>(stats.buffers_fresh) / static_cast<double>(taken),
	                    static_cast<double>(stats.buffers_images) / static_cast<double>(taken),
	                    static_cast<double>(stats.buffers_dirty) / static_cast<double>(taken));
	line += " | record:";
	for (uint32_t i = 0; i < DrawMemoStats::RefusalCount; i++) {
		line += fmt::format(" {}={}", DrawMemoStats::RefusalNames[i], stats.refusals[i]);
	}
	line += fmt::format(" evicted={}", stats.evicted);
	if (VerifyDrawMemo()) {
		line += fmt::format(" | verify: checked={} differ={}", stats.verified, stats.verify_differ);
	}
	line += DrawMemoKeyRepeatLine();
	std::printf("%s\n", line.c_str());
	std::fflush(stdout);
	const auto verified = stats.verified;
	const auto differ   = stats.verify_differ;
	stats               = {};
	stats.verified      = verified;
	stats.verify_differ = differ;
}

// Why a stage cannot be kept, or Taken when it can: the memo repeats no memory writes and none
// of the per-draw lookups bindless heaps, GDS, table blocks or buffers chosen through other
// buffers need.
static DrawMemoStats::Miss DrawMemoStageMiss(const ShaderStageRuntime& runtime) {
	const auto& program  = *runtime.program;
	const auto& snapshot = *runtime.resources;
	if (program.info.uses_dma || program.has_address_writes) {
		return DrawMemoStats::Writes;
	}
	for (const auto& resource: program.info.buffers) {
		if (resource.written) {
			return DrawMemoStats::Writes;
		}
		if (resource.indirect_root != ShaderRecompiler::IR::BufferResource::NoIndirectBuffer ||
		    !resource.indirect_resources.empty() ||
		    resource.image_alias != ShaderRecompiler::IR::BufferResource::NoImageAlias) {
			return DrawMemoStats::Bindless;
		}
	}
	for (const auto& resource: program.info.images) {
		if (resource.written || resource.bindless) {
			return resource.written ? DrawMemoStats::Writes : DrawMemoStats::Bindless;
		}
	}
	if (program.bindings.table || !snapshot.bindless_heaps.empty() ||
	    !snapshot.bindless_sampler_heaps.empty() ||
	    snapshot.uniform_fill.kind != ShaderRecompiler::IR::UniformFillKind::None ||
	    ShaderRecompiler::IR::FindBinding(program.bindings,
	                                      ShaderRecompiler::IR::DescriptorBindingKind::Gds) != nullptr) {
		return DrawMemoStats::Bindless;
	}
	return DrawMemoStats::Taken;
}

// The draw memo's key material, gathered into one buffer and hashed once.
class DrawMemoKeyBytes {
public:
	void Clear() { m_size = 0; }
	void Put(const void* data, size_t bytes) {
		if (m_size + bytes > m_data.size()) {
			m_data.resize(std::max(m_data.size() * 2, m_size + bytes + 4096));
		}
		std::memcpy(m_data.data() + m_size, data, bytes);
		m_size += bytes;
	}
	template <typename T>
	void Put(const T& value) {
		static_assert(std::is_trivially_copyable_v<T>);
		Put(&value, sizeof(value));
	}
	template <typename T>
	void PutVector(const std::vector<T>& values) {
		static_assert(std::is_trivially_copyable_v<T>);
		Put(static_cast<uint64_t>(values.size()));
		Put(values.data(), values.size() * sizeof(T));
	}
	[[nodiscard]] std::array<uint64_t, 2> Hash() const {
		const auto hash = XXH3_128bits(m_data.data(), m_size);
		return {hash.low64, hash.high64};
	}

private:
	std::vector<uint8_t> m_data;
	size_t               m_size = 0;
};

// What the memo's parts derive from a stage's snapshot: its program (layout and permutation) and
// the buffer, image and sampler descriptors. The user data words, the flattened SRT and the
// specialization reads change from frame to frame (ring-buffered constants) but only feed what a
// taken draw redoes anyway: the shader data's user data words (ApplyMemoStage writes them), the
// uploads and CommitBindings' checks. So do buffer base addresses (V# dword 0 and the low 16 bits
// of dword 1): a binding whose buffer moved is obtained anew (ApplyMemoStage).
static void PutDrawMemoStage(DrawMemoKeyBytes& bytes, const ShaderStageRuntime& runtime) {
	static_assert(sizeof(ShaderRecompiler::IR::DescriptorValue) == 9 * sizeof(uint32_t));
	const auto& snapshot = *runtime.resources;
	bytes.Put(reinterpret_cast<uint64_t>(runtime.program));
	bytes.Put(static_cast<uint64_t>(snapshot.buffers.size()));
	for (auto value: snapshot.buffers) {
		if (value.dword_count >= 2) {
			value.dwords[0] = 0;
			value.dwords[1] &= 0xffff0000u;
		}
		bytes.Put(value);
	}
	bytes.PutVector(snapshot.images);
	bytes.PutVector(snapshot.samplers);
}

// KYTY_DEBUG_DRAW_MEMO_KEYS=1: for each part of the key (and parts left out of it), the share of
// keyed draws whose part the previous frame also had: which part keeps a repeated draw from its
// entry. Printed with the draw-memo line.
static bool DrawMemoKeysDebug() {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_DRAW_MEMO_KEYS") != nullptr;
	return enabled;
}

struct DrawMemoKeyRepeat {
	static constexpr std::array<const char*, 9> Names {"key",     "context", "programs", "buffers",
	                                                   "images",  "samplers", "srt",     "user-data",
	                                                   "spec-reads"};
	std::array<std::unordered_set<uint64_t>, Names.size()> previous;
	std::array<std::unordered_set<uint64_t>, Names.size()> current;
	std::array<uint64_t, Names.size()>                     seen {};
	uint64_t                                               draws = 0;
	uint64_t                                               frame = 0;
};
static DrawMemoKeyRepeat g_draw_memo_key_repeat;

static void NoteDrawMemoKeyParts(uint64_t context_hash, uint64_t key,
                                 std::span<const ShaderStageRuntime* const> stages) {
	auto& state = g_draw_memo_key_repeat;
	if (state.frame != g_draw_memo_frame) {
		state.frame = g_draw_memo_frame;
		for (size_t i = 0; i < state.current.size(); i++) {
			state.previous[i].swap(state.current[i]);
			state.current[i].clear();
		}
	}
	std::array<uint64_t, DrawMemoKeyRepeat::Names.size()> parts {key, context_hash};
	for (const auto* stage: stages) {
		if (stage == nullptr) {
			continue;
		}
		const auto& snapshot = *stage->resources;
		const auto  mix      = [](uint64_t& part, const void* data, size_t bytes) {
			part = XXH3_64bits_withSeed(data, bytes, part ^ 0x9E3779B97F4A7C15ull);
		};
		mix(parts[2], &stage->program, sizeof(stage->program));
		mix(parts[3], snapshot.buffers.data(), snapshot.buffers.size() * sizeof(snapshot.buffers[0]));
		mix(parts[4], snapshot.images.data(), snapshot.images.size() * sizeof(snapshot.images[0]));
		mix(parts[5], snapshot.samplers.data(), snapshot.samplers.size() * sizeof(snapshot.samplers[0]));
		mix(parts[6], snapshot.flattened_srt.data(), snapshot.flattened_srt.size() * sizeof(uint32_t));
		mix(parts[7], snapshot.user_data.data(), snapshot.user_data.size() * sizeof(uint32_t));
		for (const auto& [address, size]: snapshot.specialization_reads) {
			const uint64_t words[] {address, size};
			mix(parts[8], words, sizeof(words));
		}
	}
	state.draws++;
	for (size_t i = 0; i < parts.size(); i++) {
		state.seen[i] += state.previous[i].contains(parts[i]) ? 1 : 0;
		state.current[i].insert(parts[i]);
	}
}

static std::string DrawMemoKeyRepeatLine() {
	auto& state = g_draw_memo_key_repeat;
	if (state.draws == 0) {
		return {};
	}
	std::string line = " | in previous frame:";
	for (size_t i = 0; i < state.seen.size(); i++) {
		line += fmt::format(" {}={:.1f}%", DrawMemoKeyRepeat::Names[i],
		                    100.0 * static_cast<double>(state.seen[i]) / static_cast<double>(state.draws));
	}
	state.seen.fill(0);
	state.draws = 0;
	return line;
}

void RenderExecutor::DrawMemoLookup(CommandBuffer& buffer, const DrawCallInfo& draw,
                                    uint32_t slice_offset, uint32_t mrt_mask,
                                    DrawRenderState& state) {
	auto& current = m_draw_memo_draw;
	auto& stats   = g_draw_memo_stats;
	PrintDrawMemoStats(m_draw_memo.size());
	const auto miss = [&](DrawMemoStats::Miss reason) { stats.misses[reason]++; };
	if (!draw.IsIndexed() || draw.indirect_args != 0 || m_color_slot_filter != ~0u) {
		return miss(DrawMemoStats::NotIndexed);
	}
	const auto& vertex = state.VertexInfo(0);
	if (state.programs.VertexStageCount() != 1 || vertex.logical_stage == ShaderType::Mesh) {
		return miss(DrawMemoStats::Stages);
	}
	const std::array<const ShaderStageRuntime*, 2> checked {
	    &vertex.stage, state.ps_active ? &state.PsInputInfo().stage : nullptr};
	for (const auto* stage: checked) {
		if (stage == nullptr) {
			continue;
		}
		if (const auto reason = DrawMemoStageMiss(*stage); reason != DrawMemoStats::Taken) {
			return miss(reason);
		}
	}
	thread_local DrawMemoKeyBytes bytes;
	bytes.Clear();
	bytes.Put(buffer.GetRegisters().ContentHash());
	bytes.Put(uint64_t {slice_offset} | (uint64_t {mrt_mask} << 32u));
	bytes.Put(uint64_t {state.ps_active});
	PutDrawMemoStage(bytes, vertex.stage);
	if (state.ps_active) {
		PutDrawMemoStage(bytes, state.PsInputInfo().stage);
	}
	current.keyed = true;
	current.key   = bytes.Hash();
	if (DrawMemoKeysDebug()) [[unlikely]] {
		NoteDrawMemoKeyParts(buffer.GetRegisters().ContentHash(), current.key[0], checked);
	}
	const auto found = m_draw_memo.find(current.key[0]);
	if (found == m_draw_memo.end() || found->second->key != current.key) {
		return miss(DrawMemoStats::NoEntry);
	}
	auto& entry = *found->second;
	auto& cache = m_context.GetTextureCache();
	for (size_t i = 0; i < entry.colors.size(); i++) {
		const auto& color = entry.colors[i];
		if (!cache.RefindImage(color.image_id, entry.color_generations[i], color.desc,
		                       entry.color_base_layers[i])) {
			return miss(DrawMemoStats::Targets);
		}
	}
	if (entry.depth.image_id &&
	    !cache.RefindImage(entry.depth.image_id, entry.depth_generation, entry.depth.desc,
	                       entry.depth_base_layer)) {
		return miss(DrawMemoStats::Targets);
	}
	for (uint32_t i = 0; i < entry.colors.size(); i++) {
		if (i == state.color_constructed) {
			std::construct_at(&state.color_info[state.color_constructed++]);
		}
		state.color_info[i] = entry.colors[i];
		BindRenderTarget(entry.colors[i].image_id);
	}
	state.color_count = static_cast<uint32_t>(entry.colors.size());
	state.depth_info  = entry.depth;
	if (entry.depth.image_id) {
		BindRenderTarget(entry.depth.image_id);
	}
	entry.frame = g_draw_memo_frame;
	current.hit = &entry;
	// Counted as taken once the stages' images stand too (ExecutePreparedDraw).
}

void RenderExecutor::DrawMemoNoteTargets(uint32_t slice_offset, const DrawRenderState& state) {
	m_draw_memo_pending_valid = false;
	if (!m_draw_memo_draw.keyed) {
		return;
	}
	if (m_draw_memo_pending == nullptr) {
		m_draw_memo_pending = std::make_unique<DrawMemoEntry>();
	}
	auto& entry = *m_draw_memo_pending;
	entry.colors.clear();
	for (uint32_t i = 0; i < state.color_count; i++) {
		const auto& target = state.color_info[i];
		const auto& source = m_color_target_sources.at(target.target_slot);
		if (source.generation == 0 || source.target.image_id != target.image_id || source.overlap ||
		    source.ignore_target_mask || source.exact_format || source.slice_offset != slice_offset) {
			g_draw_memo_stats.refusals[DrawMemoStats::TargetSource]++;
			return;
		}
		entry.colors.push_back(target);
		entry.color_generations[i] = source.generation;
		entry.color_base_layers[i] = source.metadata_base_layer;
	}
	entry.depth            = state.depth_info;
	entry.depth_generation = 0;
	entry.depth_base_layer = 0;
	if (state.depth_info.image_id) {
		const auto& source = m_depth_target_source;
		if (source.generation == 0 || source.image_id != state.depth_info.image_id || source.overlap) {
			g_draw_memo_stats.refusals[DrawMemoStats::DepthSource]++;
			return;
		}
		entry.depth_generation = source.generation;
		entry.depth_base_layer = source.metadata_base_layer;
	}
	m_draw_memo_pending_valid = true;
}

void RenderExecutor::DrawMemoRecord(std::span<PreparedBindings* const> stages,
                                    PipelineCache::Pipeline* pipeline,
                                    const PipelineChainKey&  chain_key) {
	auto& stats = g_draw_memo_stats;
	if (!m_draw_memo_pending_valid) {
		return;
	}
	m_draw_memo_pending_valid = false;
	if (pipeline == nullptr || pipeline->optimize_pending || !chain_key.usable) {
		stats.refusals[DrawMemoStats::Pipeline]++;
		return;
	}
	auto& entry = *m_draw_memo_pending;
	if (stages.size() > entry.stages.size()) {
		stats.refusals[DrawMemoStats::Stage]++;
		return;
	}
	for (size_t s = 0; s < stages.size(); s++) {
		if (!RecordMemoStage(entry.stages[s], *stages[s])) {
			stats.refusals[DrawMemoStats::Stage]++;
			return;
		}
	}
	entry.key         = m_draw_memo_draw.key;
	entry.frame       = g_draw_memo_frame;
	entry.stage_count = static_cast<uint32_t>(stages.size());
	entry.pipeline    = pipeline;
	entry.chain_key   = chain_key;
	// Bounded: every 64 frames, entries no draw took in the last 16 frames go (draws whose
	// descriptors change every frame, a scene that ended).
	static uint64_t swept = 0;
	if (g_draw_memo_frame >= swept + 64 || m_draw_memo.size() >= 32768) {
		swept            = g_draw_memo_frame;
		const uint64_t frame = g_draw_memo_frame;
		std::erase_if(m_draw_memo, [&](const auto& item) { return item.second->frame + 16 < frame; });
		if (m_draw_memo.size() >= 32768) {
			stats.evicted += m_draw_memo.size();
			m_draw_memo.clear();
		}
	}
	auto& slot = m_draw_memo[entry.key[0]];
	// The replaced entry's storage becomes the next pending one.
	std::swap(slot, m_draw_memo_pending);
	stats.refusals[DrawMemoStats::Recorded]++;
}

// KYTY_VERIFY_DRAW_MEMO: the taken parts against what the normal path prepared.
static void ReportDrawMemoCheck(const char* field) {
	auto& stats = g_draw_memo_stats;
	stats.verified++;
	if (field != nullptr && stats.verify_differ++ < 64) {
		std::printf("draw-memo verify: taken %s differ\n", field);
		std::fflush(stdout);
	}
}

static const char* DrawMemoTargetsDiffer(const DrawRenderState& taken, const DrawRenderState& resolved) {
	if (taken.color_count != resolved.color_count) {
		return "color count";
	}
	for (uint32_t i = 0; i < taken.color_count; i++) {
		const auto& a = taken.color_info[i];
		const auto& b = resolved.color_info[i];
		if (a.image_id != b.image_id || a.target_slot != b.target_slot ||
		    !(a.desc.view_info == b.desc.view_info) || !(a.desc.info.data == b.desc.info.data) ||
		    a.guest_mip_level != b.guest_mip_level || a.guest_array_layer != b.guest_array_layer ||
		    a.export_mapping.packed != b.export_mapping.packed) {
			return "color target";
		}
	}
	const auto& a = taken.depth_info;
	const auto& b = resolved.depth_info;
	if (a.image_id != b.image_id || (a.image_id && !(a.desc.view_info == b.desc.view_info)) ||
	    a.depth_test_enable != b.depth_test_enable || a.depth_write_enable != b.depth_write_enable ||
	    a.depth_compare_op != b.depth_compare_op || a.depth_clear_enable != b.depth_clear_enable ||
	    a.depth_clear_value != b.depth_clear_value ||
	    a.depth_bounds_test_enable != b.depth_bounds_test_enable ||
	    a.stencil_test_enable != b.stencil_test_enable ||
	    a.stencil_clear_enable != b.stencil_clear_enable || !(a.stencil_front == b.stencil_front) ||
	    !(a.stencil_back == b.stencil_back)) {
		return "depth target";
	}
	return nullptr;
}

static const char* DrawMemoStageDiffers(const PreparedBindings& taken, const PreparedBindings& normal,
                                        BufferCache& cache) {
	if (taken.images.size() != normal.images.size()) {
		return "image count";
	}
	for (size_t i = 0; i < taken.images.size(); i++) {
		const auto& a = taken.images[i];
		const auto& b = normal.images[i];
		if (a.image_id != b.image_id || a.image_view != b.image_view ||
		    !(a.desc.view_info == b.desc.view_info)) {
			return "image";
		}
	}
	if (taken.samplers != normal.samplers) {
		return "samplers";
	}
	if (taken.buffers.size() != normal.buffers.size()) {
		return "buffer count";
	}
	for (size_t i = 0; i < taken.buffers.size(); i++) {
		const auto& a = taken.buffers[i];
		const auto& b = normal.buffers[i];
		// Two copies of a CPU-written range land at different stream ring offsets.
		const bool stream = b.buffer != nullptr &&
		                    !cache.IsBufferHandle(normal.buffer_sources[i].id, b.buffer);
		if (a.buffer != b.buffer || a.range != b.range || (a.offset != b.offset && !stream)) {
			thread_local std::string detail;
			const auto&              sa = taken.buffer_sources[i];
			const auto&              sb = normal.buffer_sources[i];
			const auto handle = [](vk::Buffer buffer) {
				return reinterpret_cast<uint64_t>(static_cast<VkBuffer>(buffer));
			};
			detail = fmt::format(
			    "buffer {} (shader {:016x}): taken {:x}+{:x}/{:x} from 0x{:x}/{:x} slot={} normal "
			    "{:x}+{:x}/{:x} from 0x{:x}/{:x} slot={}",
			    i, taken.runtime->program->shader_hash, handle(a.buffer), a.offset, a.range,
			    sa.address, sa.size, cache.IsBufferHandle(sa.id, a.buffer) ? 1 : 0, handle(b.buffer),
			    b.offset, b.range, sb.address, sb.size, stream ? 0 : 1);
			return detail.c_str();
		}
	}
	if (taken.shader_data != normal.shader_data) {
		return "shader data";
	}
	return nullptr;
}


// --- Step 1: KYTY_DEBUG_STRUCT_REPEAT=1 (zero behaviour change, < 0.05 us/draw) ---
// Hashes each draw's structural key (programs/pipeline, topology/index type, vertex layout,
// image bindings with id+gen+view+layout, samplers, render targets & state, and non-constant
// buffer ids), excluding constant/SRT buffer addresses and push-constant words.
// Uses flat power-of-2 tables with frame stamps (zero heap allocations, zero per-frame clears).
static bool StructRepeatEnabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_STRUCT_REPEAT");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

struct StructRepeatTracker {
	static constexpr size_t   TableSets     = 8192; // 2-way => 16,384 entries (~384 KiB in L2/L3)
	static constexpr size_t   PartTableSize = 4096; // Direct-mapped per part
	static constexpr uint32_t PartCount     = 7;
	static constexpr std::array<const char*, PartCount> PartNames {
	    "prog", "topo", "vtx", "img", "smp", "rt", "buf"};

	struct Entry {
		uint64_t hash       = 0;
		uint32_t cur_frame  = 0;
		uint32_t prev_frame = 0;
		uint64_t cb_sig     = 0;
		uint32_t cb_count   = 0;
		uint32_t pad        = 0;
	};
	struct PartEntry {
		uint64_t hash       = 0;
		uint32_t cur_frame  = 0;
		uint32_t prev_frame = 0;
	};

	std::vector<Entry>                          table;
	std::array<std::vector<PartEntry>, PartCount> part_tables;
	uint32_t frame        = 1; // 1-based so 0 means never seen.
	uint64_t draws        = 0;
	uint64_t hit_1f       = 0;
	uint64_t hit_4f       = 0;
	uint64_t miss_1f      = 0;
	uint64_t cb_delta_sum = 0;
	uint64_t cb_delta_cnt = 0;
	std::array<uint64_t, PartCount> part_miss {};
	uint64_t combo_miss   = 0;
	uint64_t clock_checks = 0;
	std::chrono::steady_clock::time_point last_print = std::chrono::steady_clock::now();

	void EnsureInit() {
		if (!table.empty()) [[likely]] {
			return;
		}
		table.resize(TableSets * 2u);
		for (auto& pt: part_tables) {
			pt.resize(PartTableSize);
		}
	}

	static inline uint64_t Mix64(uint64_t h, uint64_t v) noexcept {
		v ^= v >> 33u;
		v *= 0xff51afd7ed558ccdull;
		v ^= v >> 33u;
		return (h ^ v) * 0x100000001b3ull;
	}

	void OnFlip() noexcept { frame++; }

	void Record(const DrawRenderState& state, const RenderState& rendering,
	            const PipelineCache::Pipeline& pipeline, vk::PrimitiveTopology topology,
	            vk::IndexType index_type, bool is_indexed, bool prim_restart, uint32_t prim_type,
	            std::span<PreparedBindings* const> stages) {
		EnsureInit();
		constexpr uint64_t kSeed = 0xcbf29ce484222325ull;

		// Part 0: programs & pipeline
		uint64_t p_prog = Mix64(kSeed, reinterpret_cast<uint64_t>(static_cast<VkPipeline>(pipeline.pipeline)));
		p_prog          = Mix64(p_prog, reinterpret_cast<uint64_t>(state.VertexInfo(0).stage.program));
		p_prog          = Mix64(p_prog, state.ps_active
		                                    ? reinterpret_cast<uint64_t>(state.PsInputInfo().stage.program)
		                                    : 0ull);

		// Part 1: topology & index type
		uint64_t p_topo = Mix64(kSeed, static_cast<uint64_t>(topology) |
		                                   (static_cast<uint64_t>(index_type) << 8u) |
		                                   (static_cast<uint64_t>(is_indexed) << 16u) |
		                                   (static_cast<uint64_t>(prim_restart) << 17u) |
		                                   (static_cast<uint64_t>(prim_type) << 24u));

		// Part 2: vertex layout
		const auto& vtx = state.VertexInfo(0);
		uint64_t    p_vtx =
		    Mix64(kSeed, (static_cast<uint64_t>(static_cast<uint32_t>(vtx.buffers_num)) << 32u) |
		                     static_cast<uint32_t>(vtx.resources_num));
		for (int b = 0; b < vtx.buffers_num; b++) {
			p_vtx = Mix64(p_vtx, static_cast<uint64_t>(vtx.buffers[b].stride) |
			                         (static_cast<uint64_t>(vtx.buffers[b].fetch_index != 0) << 32u));
		}
		for (int a = 0; a < vtx.resources_num; a++) {
			const int binding = vtx.resources_dst[a].buffer_index;
			if (binding >= 0 && binding < vtx.buffers_num) {
				const uint32_t off =
				    static_cast<uint32_t>(vtx.resources[a].Base48() - vtx.buffers[binding].addr);
				p_vtx = Mix64(p_vtx, static_cast<uint64_t>(off) |
				                         (static_cast<uint64_t>(static_cast<uint32_t>(binding)) << 32u));
			}
		}

		// Part 3: image bindings (image id + generation + view + layout)
		// Part 4: samplers
		// Part 6: non-constant buffer ids (exclude uniform/constant & SRT addresses)
		uint64_t p_img    = kSeed;
		uint64_t p_smp    = kSeed;
		uint64_t p_buf    = kSeed;
		uint64_t cb_sig   = kSeed;
		uint32_t cb_count = 0;
		for (const auto* stage: stages) {
			const auto& program = *stage->runtime->program;
			for (const auto& img: stage->images) {
				const uint64_t id_gen =
				    static_cast<uint64_t>(img.image_id.index) |
				    (static_cast<uint64_t>(img.image_id.generation) << 32u);
				p_img = Mix64(p_img, id_gen);
				p_img = Mix64(p_img, reinterpret_cast<uint64_t>(static_cast<VkImageView>(img.image_view)) ^
				                         (static_cast<uint64_t>(img.layout) << 56u));
			}
			for (const auto smp: stage->samplers) {
				p_smp = Mix64(p_smp, reinterpret_cast<uint64_t>(static_cast<VkSampler>(smp)));
			}
			for (const auto& binding: program.bindings.descriptors) {
				if (binding.kind == ShaderRecompiler::IR::DescriptorBindingKind::UniformBuffers) {
					for (const auto res: binding.resources) {
						if (res < stage->buffers.size()) {
							const auto& b = stage->buffers[res];
							cb_sig = Mix64(cb_sig, reinterpret_cast<uint64_t>(static_cast<VkBuffer>(b.buffer)) ^
							                           (b.offset * 0x9e3779b97f4a7c15ull) ^ b.range);
							cb_count++;
						}
					}
				} else if (binding.kind == ShaderRecompiler::IR::DescriptorBindingKind::FlattenedSrt ||
				           binding.kind == ShaderRecompiler::IR::DescriptorBindingKind::ShaderData) {
					const auto& b = binding.kind == ShaderRecompiler::IR::DescriptorBindingKind::FlattenedSrt
					                    ? stage->flattened_srt
					                    : stage->shader_data_buffer;
					cb_sig = Mix64(cb_sig, reinterpret_cast<uint64_t>(static_cast<VkBuffer>(b.buffer)) ^
					                           (b.offset * 0x9e3779b97f4a7c15ull) ^ b.range);
					cb_count++;
				} else if (binding.kind == ShaderRecompiler::IR::DescriptorBindingKind::Buffers) {
					for (const auto res: binding.resources) {
						if (res < stage->buffer_sources.size()) {
							const auto bid = stage->buffer_sources[res].id;
							p_buf = Mix64(p_buf, static_cast<uint64_t>(bid.index) |
							                         (static_cast<uint64_t>(bid.generation) << 32u));
						}
						if (res < stage->buffers.size()) {
							const auto& b = stage->buffers[res];
							cb_sig = Mix64(cb_sig, reinterpret_cast<uint64_t>(static_cast<VkBuffer>(b.buffer)) ^
							                           (b.offset * 0x9e3779b97f4a7c15ull) ^ b.range);
							cb_count++;
						}
					}
				}
			}
		}

		// Part 5: render targets and their state
		uint64_t p_rt = Mix64(kSeed, (static_cast<uint64_t>(state.color_count) << 32u) |
		                                 (static_cast<uint64_t>(rendering.num_color_attachments) << 16u) |
		                                 static_cast<uint64_t>(state.depth_info.image_id ? 1u : 0u));
		for (uint32_t i = 0; i < state.color_count; i++) {
			const auto& c   = state.color_info[i];
			const auto& att = rendering.color_attachments[c.target_slot];
			p_rt = Mix64(p_rt, static_cast<uint64_t>(c.image_id.index) |
			                       (static_cast<uint64_t>(c.image_id.generation) << 32u));
			p_rt = Mix64(p_rt, reinterpret_cast<uint64_t>(static_cast<VkImageView>(att.image_view)) ^
			                       (static_cast<uint64_t>(att.image_layout) << 48u) ^
			                       (static_cast<uint64_t>(c.target_slot) << 56u));
		}
		if (state.depth_info.image_id) {
			const auto& d   = state.depth_info;
			const auto& att = rendering.depth_stencil_attachment;
			p_rt = Mix64(p_rt, static_cast<uint64_t>(d.image_id.index) |
			                       (static_cast<uint64_t>(d.image_id.generation) << 32u));
			p_rt = Mix64(p_rt, reinterpret_cast<uint64_t>(static_cast<VkImageView>(att.image_view)) ^
			                       (static_cast<uint64_t>(att.image_layout) << 48u) ^
			                       (static_cast<uint64_t>(d.depth_test_enable) << 56u) ^
			                       (static_cast<uint64_t>(d.depth_write_enable) << 57u) ^
			                       (static_cast<uint64_t>(d.stencil_test_enable) << 58u) ^
			                       (static_cast<uint64_t>(d.depth_compare_op) << 60u));
		}

		const std::array<uint64_t, PartCount> parts {p_prog, p_topo, p_vtx, p_img, p_smp, p_rt, p_buf};
		uint64_t full = kSeed;
		for (const auto p: parts) {
			full = Mix64(full, p);
		}
		if (full == 0) {
			full = 1;
		}

		// Probe 2-way set-associative structural table.
		const size_t base = (full & (TableSets - 1u)) * 2u;
		Entry*       e0   = &table[base];
		Entry*       e1   = &table[base + 1u];
		Entry*       hit  = nullptr;
		if (e0->hash == full) {
			hit = e0;
		} else if (e1->hash == full) {
			hit = e1;
		}

		bool is_hit_1f = false;
		bool is_hit_4f = false;
		if (hit != nullptr) {
			if (hit->cur_frame != frame) {
				hit->prev_frame = hit->cur_frame;
				hit->cur_frame  = frame;
			}
			const uint32_t age = hit->prev_frame != 0 ? (frame - hit->prev_frame) : UINT32_MAX;
			is_hit_1f          = (age == 1u);
			is_hit_4f          = (age <= 4u);
			if (is_hit_4f) {
				// Approximate changed CB count: 0 if cb_sig identical, else estimate from moving slots.
				const uint32_t deltas = (hit->cb_sig == cb_sig) ? 0u : std::min(cb_count, 3u);
				cb_delta_sum += deltas;
				cb_delta_cnt++;
			}
			hit->cb_sig   = cb_sig;
			hit->cb_count = cb_count;
		} else {
			Entry* victim    = (e0->cur_frame <= e1->cur_frame) ? e0 : e1;
			victim->hash     = full;
			victim->cur_frame  = frame;
			victim->prev_frame = 0;
			victim->cb_sig   = cb_sig;
			victim->cb_count = cb_count;
		}

		draws++;
		if (is_hit_1f) {
			hit_1f++;
		} else {
			miss_1f++;
		}
		if (is_hit_4f) {
			hit_4f++;
		}

		// Update per-part tables and attribute 1f misses.
		bool any_part_missed = false;
		for (uint32_t p = 0; p < PartCount; p++) {
			const uint64_t ph = parts[p] != 0 ? parts[p] : 1ull;
			auto&          pe = part_tables[p][ph & (PartTableSize - 1u)];
			bool           part_seen_1f = false;
			if (pe.hash == ph) {
				if (pe.cur_frame != frame) {
					pe.prev_frame = pe.cur_frame;
					pe.cur_frame  = frame;
				}
				part_seen_1f = (pe.prev_frame != 0 && frame - pe.prev_frame == 1u);
			} else {
				pe.hash       = ph;
				pe.cur_frame  = frame;
				pe.prev_frame = 0;
			}
			if (!is_hit_1f && !part_seen_1f) {
				part_miss[p]++;
				any_part_missed = true;
			}
		}
		if (!is_hit_1f && !any_part_missed) {
			combo_miss++;
		}

		if ((++clock_checks & 255u) == 0) {
			const auto now = std::chrono::steady_clock::now();
			if (now - last_print >= std::chrono::seconds(1) && draws != 0) {
				const double inv_d = 100.0 / static_cast<double>(draws);
				const double avg_cb =
				    cb_delta_cnt != 0 ? static_cast<double>(cb_delta_sum) / static_cast<double>(cb_delta_cnt)
				                      : 0.0;
				std::string line = fmt::format(
				    "draw-struct-repeat: draws={} struct-hit-1f={:.1f}% struct-hit-4f={:.1f}% "
				    "avg-cb-deltas={:.2f} | miss-by:",
				    draws, static_cast<double>(hit_1f) * inv_d, static_cast<double>(hit_4f) * inv_d,
				    avg_cb);
				const double inv_m = miss_1f != 0 ? 100.0 / static_cast<double>(miss_1f) : 0.0;
				for (uint32_t p = 0; p < PartCount; p++) {
					line += fmt::format(" {}={:.1f}%", PartNames[p],
					                    static_cast<double>(part_miss[p]) * inv_m);
				}
				line += fmt::format(" combo={:.1f}%\n", static_cast<double>(combo_miss) * inv_m);
				std::fputs(line.c_str(), stdout);
				std::fflush(stdout);
				draws = hit_1f = hit_4f = miss_1f = cb_delta_sum = cb_delta_cnt = combo_miss = 0;
				part_miss.fill(0);
				last_print = now;
			}
		}
	}
};
static StructRepeatTracker g_struct_repeat;

// --- Step 2: KYTY_DRAW_TEMPLATE=1 & KYTY_VERIFY_DRAW_TEMPLATE=1 ---
bool TemplateNullReuseEnabled(); // descriptors.cpp
static bool DrawTemplateSwitchEnabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DRAW_TEMPLATE");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

static bool VerifyDrawTemplateEnabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_VERIFY_DRAW_TEMPLATE");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

// The counts of the "draw-template: " line: one set for each table, see drawTemplateCounts.h.
namespace TemplateCounts = DrawTemplateCounts;
// Tests of the check mode, which alone looks at them: a hit that keeps a buffer although the game has written to it, and one
// that writes down wrongly what it sets.
bool g_draw_template_keeps_dirty = false;
// The game writes its memory in the middle of a check: behind the hit's answer that it keeps this buffer, and (0, 0) between
// these answers and the normal way.
void (*g_draw_template_game_writes)(uint64_t address, uint64_t size) = nullptr;
void (*g_draw_template_leaves_wrong)(CommandBuffer::GraphicsState& left, const CommandBuffer::GraphicsState& before) = nullptr;
static_assert(TemplateCounts::BufReasonCount == RenderExecutor::DrawTemplateBufStats::Count);
static_assert(TemplateCounts::MetaReasonCount == static_cast<uint32_t>(TextureCache::TemplateMetaReason::Count));
static_assert(TemplateCounts::KeyPartCount == RenderExecutor::DrawTemplateKeyParts);
static_assert(TemplateCounts::WorkerLanes == ForkLanes);

void RenderExecutor::DrawTemplateCountsCloser::operator()(TemplateCounts::Thread* counts) const noexcept {
	TemplateCounts::TheBook().Close(counts);
}

// KYTY_VERIFY_DRAW_TEMPLATE=1: the template (`a`) and the normal way (`b`) differ. True when it printed a line of its own.
static bool NoteTemplateDiff(TemplateCounts::Thread& counts, TemplateCounts::Diff diff, const char* what, uint64_t a,
                             uint64_t b) {
	TemplateCounts::TheBook().NameDiff(diff, what);
	counts.AddAt(TemplateCounts::Diffs, diff);
	const uint32_t number = TemplateCounts::TheBook().TakeDiffLine();
	if (number == 0) {
		return false;
	}
	std::printf("draw-template verify-diff #%u: %s: %s (tmpl=0x%" PRIx64 " vs full=0x%" PRIx64 ")\n", number,
	            TemplateCounts::DiffNames[diff], what, a, b);
	std::fflush(stdout);
	return true;
}

static RenderExecutor::DrawTemplateDynamicState ComputeDynamicStateSnapshot(
    const CommandBuffer& buffer, const ShaderVertexInputInfo& vs_input_info,
    const RenderDepthInfo& depth, const RenderState& rendering) {
	RenderExecutor::DrawTemplateDynamicState snap {};
	const auto& ctx     = buffer.GetRegisters();
	const auto& outputs = vs_input_info.stage.program->info.outputs;
	snap.indexed_viewports =
	    std::any_of(outputs.begin(), outputs.end(), [](const auto& output) {
		    return output.kind == ShaderRecompiler::IR::StageOutputKind::ViewportIndex;
	    });
	if (snap.indexed_viewports || DynamicDepthBoundsEnabled()) {
		snap.valid = false;
		return snap;
	}
	const auto&        vp = ctx.GetScreenViewport();
	const vk::Extent2D framebuffer_extent {rendering.width, rendering.height};
	const auto&        guest = vp.viewports[0];
	if (ctx.GetClipControl().clip_disable) {
		const auto& limits   = buffer.GetGraphics().GetPhysicalDeviceProperties().limits;
		snap.viewport.width  = static_cast<float>(std::min(limits.maxViewportDimensions[0], 16384u));
		snap.viewport.height = static_cast<float>(std::min(limits.maxViewportDimensions[1], 16384u));
	} else {
		snap.viewport.x      = guest.xoffset - guest.xscale;
		snap.viewport.y      = guest.yoffset - guest.yscale;
		snap.viewport.width  = guest.xscale * 2.0f;
		snap.viewport.height = guest.yscale * 2.0f;
	}
	snap.viewport.minDepth =
	    guest.zoffset - (ctx.GetClipControl().dx_clip_space ? 0.0f : guest.zscale);
	snap.viewport.maxDepth = guest.zscale + guest.zoffset;

	const auto final_scissor =
	    calc_final_scissor(vp, ctx.GetScanModeControl(), framebuffer_extent, 0);
	snap.scissor.offset = {final_scissor.left, final_scissor.top};
	snap.scissor.extent = {static_cast<uint32_t>(final_scissor.right - final_scissor.left),
	                       static_cast<uint32_t>(final_scissor.bottom - final_scissor.top)};
	if (snap.viewport.width == 0.0f) {
		snap.viewport.width = 1.0f;
		snap.scissor.extent = {0, 0};
	}

	snap.line_width = 1.0f;
	const auto& blend = ctx.GetBlendColor();
	snap.blend_constants = {blend.red, blend.green, blend.blue, blend.alpha};
	snap.depth_test      = depth.depth_test_enable ? VK_TRUE : VK_FALSE;
	snap.depth_write     = depth.depth_write_enable ? VK_TRUE : VK_FALSE;
	snap.depth_compare   = depth.depth_compare_op;
	const auto& mode     = ctx.GetModeControl();
	const auto& poly_off = ctx.GetPolyOffset();
	const bool  use_front = mode.poly_offset_front_enable && !mode.cull_front;
	const bool  use_back  = mode.poly_offset_back_enable && !mode.cull_back;
	const bool  bias_en   = use_front || use_back;
	snap.depth_bias       = bias_en ? VK_TRUE : VK_FALSE;
	if (bias_en) {
		const float guest_const = use_front ? poly_off.front_offset : poly_off.back_offset;
		snap.bias[0] = ConvertPolygonOffsetConstantFactor(guest_const, poly_off,
		                                                  depth.desc.view_info.format);
		snap.bias[1] = poly_off.clamp;
		snap.bias[2] = (use_front ? poly_off.front_scale : poly_off.back_scale) / 16.0f;
	}
	snap.stencil_test = depth.stencil_test_enable ? VK_TRUE : VK_FALSE;
	if (depth.stencil_test_enable) {
		snap.stencil[0] = depth.stencil_front;
		snap.stencil[1] = depth.stencil_back;
	}
	snap.color_write_count = rendering.num_color_attachments;
	for (uint32_t slot = 0; slot < rendering.num_color_attachments; slot++) {
		snap.color_write[slot] = rendering.color_attachments[slot].image_view != nullptr;
	}
	snap.valid = true;
	return snap;
}

// KYTY_DYNAMIC_STATE_CHAIN: the marks (GraphicsState::dynamic_*) say which registers the state on the command buffer was made
// from. A hit sets that state without SetGraphicsDynamicParams, so they are an earlier draw's: the next normal draw with that
// one's registers would keep the hit's viewport, scissor and so on. Without a program it looks at each value again.
static void LeaveDynamicStateMarks(CommandBuffer::GraphicsState& known) noexcept {
	known.dynamic_vs_program = nullptr;
}

// Sets a template's dynamic state and writes down in `known` what the command buffer has then. Record = false: writes down only
// (the check mode asks what a hit would leave behind, CompareWhatIsLeft).
template <bool Record>
static void ApplyTemplateDynamicState(CommandBuffer::GraphicsState& known, vk::CommandBuffer vk_buffer,
                                      const RenderExecutor::DrawTemplateDynamicState& snap) {
	const auto record = [](const auto& commands) {
		if constexpr (Record) {
			commands();
		}
	};
	LeaveDynamicStateMarks(known);
	if (known.viewport_count != 1u || known.viewports[0] != snap.viewport) {
		record([&] { vk_buffer.setViewportWithCount(1u, &snap.viewport); });
		known.viewport_count = 1u;
		known.viewports[0]   = snap.viewport;
	}
	if (known.scissor_count != 1u || known.scissors[0] != snap.scissor) {
		record([&] { vk_buffer.setScissorWithCount(1u, &snap.scissor); });
		known.scissor_count = 1u;
		known.scissors[0]   = snap.scissor;
	}
	const bool fixed_valid = known.fixed_valid;
	if (!fixed_valid || known.line_width != snap.line_width) {
		record([&] { vk_buffer.setLineWidth(snap.line_width); });
	}
	if (!fixed_valid || known.blend_constants != snap.blend_constants) {
		record([&] { vk_buffer.setBlendConstants(snap.blend_constants.data()); });
	}
	if (!fixed_valid || known.depth_test != snap.depth_test) {
		record([&] { vk_buffer.setDepthTestEnable(snap.depth_test); });
	}
	if (!fixed_valid || known.depth_write != snap.depth_write) {
		record([&] { vk_buffer.setDepthWriteEnable(snap.depth_write); });
	}
	if (!fixed_valid || known.depth_compare != snap.depth_compare) {
		record([&] { vk_buffer.setDepthCompareOp(snap.depth_compare); });
	}
	if (!fixed_valid || known.depth_bias != snap.depth_bias) {
		record([&] { vk_buffer.setDepthBiasEnable(snap.depth_bias); });
	}
	if (!fixed_valid || known.stencil_test != snap.stencil_test) {
		record([&] { vk_buffer.setStencilTestEnable(snap.stencil_test); });
	}
	known.fixed_valid     = true;
	known.line_width      = snap.line_width;
	known.blend_constants = snap.blend_constants;
	known.depth_test      = snap.depth_test;
	known.depth_write     = snap.depth_write;
	known.depth_compare   = snap.depth_compare;
	known.depth_bias      = snap.depth_bias;
	known.stencil_test    = snap.stencil_test;

	if (snap.depth_bias == VK_TRUE && (!known.bias_valid || known.bias != snap.bias)) {
		record([&] { vk_buffer.setDepthBias(snap.bias[0], snap.bias[1], snap.bias[2]); });
		known.bias_valid = true;
		known.bias       = snap.bias;
	}
	if (snap.stencil_test == VK_TRUE) {
		const auto set_stencil = [&](vk::StencilFaceFlagBits face, const vk::StencilOpState& st,
		                             vk::StencilOpState& rec) {
			if (known.stencil_valid && rec == st) {
				return;
			}
			record([&] {
				vk_buffer.setStencilOp(face, st.failOp, st.passOp, st.depthFailOp, st.compareOp);
				vk_buffer.setStencilCompareMask(face, st.compareMask);
				vk_buffer.setStencilWriteMask(face, st.writeMask);
				vk_buffer.setStencilReference(face, st.reference);
			});
			rec = st;
		};
		set_stencil(vk::StencilFaceFlagBits::eFront, snap.stencil[0], known.stencil[0]);
		set_stencil(vk::StencilFaceFlagBits::eBack, snap.stencil[1], known.stencil[1]);
		known.stencil_valid = true;
	}
#if !defined(__APPLE__)
	if (snap.color_write_count != 0) {
		if (known.color_write_count != snap.color_write_count ||
		    !std::equal(snap.color_write.begin(), snap.color_write.begin() + snap.color_write_count,
		                known.color_write.begin())) {
			record([&] { vk_buffer.setColorWriteEnableEXT(snap.color_write_count, snap.color_write.data()); });
			known.color_write_count = snap.color_write_count;
			known.color_write       = snap.color_write;
		}
	} else {
		known.color_write_count = 0;
	}
#endif
}

static void AddTemplateBufStats(TemplateCounts::Thread& counts, const RenderExecutor::DrawTemplateBufStats& stats) {
	counts.Add(TemplateCounts::BufKept, stats.kept_clean);
	counts.Add(TemplateCounts::BufSame, stats.same_buf_fast);
	counts.Add(TemplateCounts::BufFull, stats.full_resolve);
	for (uint32_t r = 0; r < TemplateCounts::BufReasonCount; r++) {
		counts.AddAt(TemplateCounts::BufReasons, r, stats.resolve_reasons[r]);
	}
}

// --- KYTY_VERIFY_DRAW_TEMPLATE=1: what a hit would set or record, against what the normal way has just set or recorded for
// the same draw. Not one of these runs without the switch.

static bool SameFloats(const float* a, const float* b, size_t count) noexcept {
	for (size_t i = 0; i < count; i++) { // (The bits: the same NaN is no difference.)
		if (a[i] != b[i] && std::bit_cast<uint32_t>(a[i]) != std::bit_cast<uint32_t>(b[i])) {
			return false;
		}
	}
	return true;
}
static uint64_t FloatPair(float a, float b) noexcept {
	return (uint64_t {std::bit_cast<uint32_t>(a)} << 32u) | std::bit_cast<uint32_t>(b);
}

// `stored`: what ApplyTemplateDynamicState would set. `recorded`: what SetGraphicsDynamicParams has left on the command buffer,
// so nothing is worked out a second time here, and a mistake in ComputeDynamicStateSnapshot shows as well as an old value.
// What is switched off is not compared: then neither way sets it.
static void CompareTemplateDynamicState(TemplateCounts::Thread&                         counts,
                                        const RenderExecutor::DrawTemplateDynamicState& stored,
                                        const CommandBuffer::GraphicsState&             recorded) {
	if (!stored.valid || !recorded.fixed_valid || recorded.viewport_count != 1u || recorded.scissor_count != 1u) {
		NoteTemplateDiff(counts, TemplateCounts::DiffState, "dynamic state is not there",
		                 stored.valid ? 1u : 0u, (uint64_t {recorded.viewport_count} << 32u) | recorded.scissor_count);
		return;
	}
	const auto state = [&counts](bool same, const char* what, uint64_t a, uint64_t b) {
		if (!same) {
			NoteTemplateDiff(counts, TemplateCounts::DiffState, what, a, b);
		}
	};
	const auto& va = stored.viewport;
	const auto& vb = recorded.viewports[0];
	const std::array viewport_a {va.x, va.y, va.width, va.height, va.minDepth, va.maxDepth};
	const std::array viewport_b {vb.x, vb.y, vb.width, vb.height, vb.minDepth, vb.maxDepth};
	state(SameFloats(viewport_a.data(), viewport_b.data(), viewport_a.size()), "viewport", FloatPair(va.width, va.height),
	      FloatPair(vb.width, vb.height));
	state(stored.scissor == recorded.scissors[0], "scissor",
	      (uint64_t {stored.scissor.extent.width} << 32u) | stored.scissor.extent.height,
	      (uint64_t {recorded.scissors[0].extent.width} << 32u) | recorded.scissors[0].extent.height);
	state(SameFloats(&stored.line_width, &recorded.line_width, 1), "line width", FloatPair(0.0f, stored.line_width),
	      FloatPair(0.0f, recorded.line_width));
	state(SameFloats(stored.blend_constants.data(), recorded.blend_constants.data(), 4), "blend constants",
	      FloatPair(stored.blend_constants[0], stored.blend_constants[3]),
	      FloatPair(recorded.blend_constants[0], recorded.blend_constants[3]));
	state(stored.depth_test == recorded.depth_test && stored.depth_write == recorded.depth_write &&
	          stored.depth_compare == recorded.depth_compare,
	      "depth test", (uint64_t {stored.depth_test} << 32u) | (uint64_t {stored.depth_write} << 16u) |
	                        static_cast<uint32_t>(stored.depth_compare),
	      (uint64_t {recorded.depth_test} << 32u) | (uint64_t {recorded.depth_write} << 16u) |
	          static_cast<uint32_t>(recorded.depth_compare));
	state(stored.depth_bias == recorded.depth_bias, "depth bias on", stored.depth_bias, recorded.depth_bias);
	state(stored.stencil_test == recorded.stencil_test, "stencil test on", stored.stencil_test, recorded.stencil_test);

	if (stored.depth_bias == VK_TRUE && recorded.depth_bias == VK_TRUE &&
	    (!recorded.bias_valid || !SameFloats(stored.bias.data(), recorded.bias.data(), stored.bias.size()))) {
		NoteTemplateDiff(counts, TemplateCounts::DiffBias, "depth bias", FloatPair(stored.bias[0], stored.bias[2]),
		                 FloatPair(recorded.bias[0], recorded.bias[2]));
	}
	if (stored.stencil_test == VK_TRUE && recorded.stencil_test == VK_TRUE) {
		for (size_t face = 0; face < stored.stencil.size(); face++) {
			const auto& a = stored.stencil[face];
			const auto& b = recorded.stencil[face];
			if (!recorded.stencil_valid || a != b) {
				const auto words = [](const vk::StencilOpState& s) {
					return (uint64_t {static_cast<uint32_t>(s.failOp) & 0xfu} << 44u) |
					       (uint64_t {static_cast<uint32_t>(s.passOp) & 0xfu} << 40u) |
					       (uint64_t {static_cast<uint32_t>(s.depthFailOp) & 0xfu} << 36u) |
					       (uint64_t {static_cast<uint32_t>(s.compareOp) & 0xfu} << 32u) |
					       (uint64_t {s.compareMask & 0xffu} << 16u) | (uint64_t {s.writeMask & 0xffu} << 8u) |
					       (s.reference & 0xffu);
				};
				NoteTemplateDiff(counts, TemplateCounts::DiffStencil, face == 0 ? "stencil front" : "stencil back",
				                 words(a), words(b));
			}
		}
	}
#if !defined(__APPLE__)
	const auto targets = std::min<uint32_t>(stored.color_write_count, RENDER_COLOR_ATTACHMENTS_MAX);
	if (stored.color_write_count != recorded.color_write_count ||
	    !std::equal(stored.color_write.begin(), stored.color_write.begin() + targets, recorded.color_write.begin())) {
		const auto words = [](uint32_t count, const auto& write) {
			uint64_t bits = uint64_t {count} << 32u;
			for (size_t i = 0; i < write.size(); i++) {
				bits |= write[i] != VK_FALSE ? uint64_t {1} << i : 0u;
			}
			return bits;
		};
		NoteTemplateDiff(counts, TemplateCounts::DiffMask, "color write",
		                 words(stored.color_write_count, stored.color_write),
		                 words(recorded.color_write_count, recorded.color_write));
	}
#endif
}

// What a hit would have left for the next draws. `before`: the command buffer's marks when the look-up hit. A hit's own code
// changes a copy of them, without the commands. Then every mark has to say what the hit sets (what it sets is compared above),
// and the dynamic state chain has to be broken or to stand for this draw: else a later normal draw leaves out what it needs.
static void CompareWhatIsLeft(TemplateCounts::Thread& counts, const RenderExecutor::DrawTemplatePayload& payload,
                              const DrawRenderState& state, const CommandBuffer::GraphicsState& before,
                              const CommandBuffer::GraphicsState& recorded) {
	const auto& set  = payload.dynamic_state;
	auto        left = before;
	if (set.valid) {
		ApplyTemplateDynamicState<false>(left, {}, set);
		if (g_draw_template_leaves_wrong) { // (A test: a hit that writes down nothing.)
			g_draw_template_leaves_wrong(left, before);
		}
		const auto chain = [](const CommandBuffer::GraphicsState& s) {
			return std::tie(s.dynamic_cx_hash, s.dynamic_vs_program, s.dynamic_width, s.dynamic_height, s.dynamic_color_count,
			                s.dynamic_color_mask, s.dynamic_depth_format);
		};
		if (left.dynamic_vs_program != nullptr && chain(left) != chain(recorded)) {
			NoteTemplateDiff(counts, TemplateCounts::DiffAfter, "dynamic state chain", left.dynamic_cx_hash,
			                 recorded.dynamic_cx_hash);
		}
		const bool same =
		    left.viewport_count == 1u && SameFloats(&left.viewports[0].x, &set.viewport.x, 6) && left.scissor_count == 1u &&
		    left.scissors[0] == set.scissor && left.fixed_valid && SameFloats(&left.line_width, &set.line_width, 1) &&
		    SameFloats(left.blend_constants.data(), set.blend_constants.data(), 4) &&
		    std::tie(left.depth_test, left.depth_write, left.depth_compare, left.depth_bias, left.stencil_test) ==
		        std::tie(set.depth_test, set.depth_write, set.depth_compare, set.depth_bias, set.stencil_test) &&
		    (set.depth_bias != VK_TRUE || (left.bias_valid && SameFloats(left.bias.data(), set.bias.data(), 3))) &&
		    (set.stencil_test != VK_TRUE || (left.stencil_valid && left.stencil == set.stencil)) &&
		    left.color_write_count == set.color_write_count &&
		    std::equal(set.color_write.begin(),
		               set.color_write.begin() + std::min<size_t>(set.color_write_count, set.color_write.size()),
		               left.color_write.begin());
		if (!same) {
			NoteTemplateDiff(counts, TemplateCounts::DiffAfter, "marks of the dynamic state",
			                 (uint64_t {left.viewport_count} << 32u) | left.scissor_count, left.color_write_count);
		}
	}
	const float clear_a = payload.depth_info.depth_clear_value;
	const float clear_b = state.depth_info.depth_clear_value;
	if (payload.has_depth != 0 && state.depth_info.image_id && !SameFloats(&clear_a, &clear_b, 1)) {
		NoteTemplateDiff(counts, TemplateCounts::DiffAfter, "depth clear value", FloatPair(0.0f, clear_a),
		                 FloatPair(0.0f, clear_b));
	}
}

// The targets: what a hit gives to Image::Transit and BeginRendering, against what AcquireRenderTargets made for this draw.
static void CompareTemplateTargets(TemplateCounts::Thread& counts, const RenderExecutor::DrawTemplatePayload& payload,
                                   const DrawRenderState& state, const RenderState& rendering,
                                   vk::ImageAspectFlags feedback_aspects, vk::AccessFlags2 depth_access) {
	const auto differ = [&counts](bool different, const char* what, uint64_t a, uint64_t b) {
		if (different) {
			NoteTemplateDiff(counts, TemplateCounts::DiffTarget, what, a, b);
		}
	};
	const auto range_of = [](const ImageViewInfo& view) {
		return ImageSubresourceRange {view.base_level, view.level_count, view.base_layer, view.layer_count};
	};
	const auto& a = payload.render_state;
	const auto& b = rendering;
	differ(static_cast<bool>(feedback_aspects), "feedback loop", 0,
	       static_cast<uint32_t>(static_cast<vk::ImageAspectFlags::MaskType>(feedback_aspects)));
	differ(a.width != b.width || a.height != b.height, "rt-size", (uint64_t {a.width} << 32u) | a.height,
	       (uint64_t {b.width} << 32u) | b.height);
	differ(a.num_layers != b.num_layers || a.num_color_attachments != b.num_color_attachments, "rt-count",
	       (uint64_t {a.num_layers} << 32u) | a.num_color_attachments,
	       (uint64_t {b.num_layers} << 32u) | b.num_color_attachments);
	for (uint32_t i = 0; i < RENDER_COLOR_ATTACHMENTS_MAX; i++) {
		const auto& ca = a.color_attachments[i];
		const auto& cb = b.color_attachments[i];
		differ(ca.image_view != cb.image_view || ca.image_layout != cb.image_layout || ca.is_clear != cb.is_clear,
		       "rt-color-attachment", static_cast<uint64_t>(ca.image_layout), static_cast<uint64_t>(cb.image_layout));
	}
	const auto& da = a.depth_stencil_attachment;
	const auto& db = b.depth_stencil_attachment;
	// (No template clears: a clear of the normal way shows in the flags, so its value does not have to be compared.)
	differ(da.image_view != db.image_view || da.image_layout != db.image_layout || da.has_depth != db.has_depth ||
	           da.depth_clear != db.depth_clear || da.has_stencil != db.has_stencil ||
	           da.stencil_clear != db.stencil_clear,
	       "rt-depth-attachment", static_cast<uint64_t>(da.image_layout), static_cast<uint64_t>(db.image_layout));

	// The layout changes in front of the pass.
	differ(payload.color_count != state.color_count, "color targets", payload.color_count, state.color_count);
	for (uint32_t i = 0; i < std::min<uint32_t>(payload.color_count, state.color_count); i++) {
		const auto& ta = payload.colors[i];
		const auto& tb = state.color_info[i];
		differ(ta.image_id != tb.image_id || ta.target_slot != tb.target_slot, "color target", ta.image_id.index,
		       tb.image_id.index);
		differ(ta.range != range_of(tb.desc.view_info), "color target range",
		       (uint64_t {ta.range.base_level} << 32u) | ta.range.base_layer,
		       (uint64_t {tb.desc.view_info.base_level} << 32u) | tb.desc.view_info.base_layer);
		if (tb.target_slot < RENDER_COLOR_ATTACHMENTS_MAX) {
			differ(ta.layout != b.color_attachments[tb.target_slot].image_layout, "color target layout",
			       static_cast<uint64_t>(ta.layout),
			       static_cast<uint64_t>(b.color_attachments[tb.target_slot].image_layout));
		}
	}
	const bool has_depth = static_cast<bool>(state.depth_info.image_id);
	differ((payload.has_depth != 0) != has_depth, "depth target there", payload.has_depth, has_depth ? 1u : 0u);
	if (payload.has_depth != 0 && has_depth) {
		differ(payload.depth_info.image_id != state.depth_info.image_id, "depth target",
		       payload.depth_info.image_id.index, state.depth_info.image_id.index);
		differ(range_of(payload.depth_info.desc.view_info) != range_of(state.depth_info.desc.view_info),
		       "depth target range", payload.depth_info.desc.view_info.base_layer,
		       state.depth_info.desc.view_info.base_layer);
		differ(payload.depth_layout != db.image_layout || payload.depth_access != depth_access, "depth target layout",
		       (static_cast<uint64_t>(static_cast<vk::AccessFlags2::MaskType>(payload.depth_access)) << 32u) |
		           static_cast<uint32_t>(payload.depth_layout),
		       (static_cast<uint64_t>(static_cast<vk::AccessFlags2::MaskType>(depth_access)) << 32u) |
		           static_cast<uint32_t>(db.image_layout));
	}
}

// Whether all of `range` (nothing: the whole image) is in `layout`.
static bool ImageHasLayout(const Image& image, const std::optional<ImageSubresourceRange>& range, vk::ImageLayout layout) {
	const auto& states = image.backing.subresource_states;
	if (states.empty()) {
		return image.backing.state.layout == layout;
	}
	const auto& all    = image.info.resources;
	auto        inside = range.value_or(ImageSubresourceRange {0, all.levels, 0, all.layers});
	if (image.info.IsVolume()) { // As Image::GetBarriers.
		inside.base_layer  = 0;
		inside.layer_count = 1;
	}
	for (uint32_t level = inside.base_level; level < inside.base_level + inside.level_count; level++) {
		for (uint32_t layer = inside.base_layer; layer < inside.base_layer + inside.layer_count; layer++) {
			const size_t index = size_t {level} * all.layers + layer;
			if (index >= states.size() || states[index].layout != layout) {
				return false;
			}
		}
	}
	return true;
}

// The pictures the shaders read: which, which part, and the layout that a hit would ask for (the normal way has made its
// layout changes, so the picture is in the layout that the draw really used).
static void CompareTemplateImages(TemplateCounts::Thread& counts, const RenderExecutor::DrawTemplatePayload& payload,
                                  const RenderExecutor::DrawTemplateCommitResult& result,
                                  std::span<PreparedBindings* const> stages, TextureCache& cache) {
	const auto differ = [&counts](bool different, const char* what, uint64_t a, uint64_t b) {
		if (different) {
			NoteTemplateDiff(counts, TemplateCounts::DiffImage, what, a, b);
		}
	};
	for (size_t s = 0; s < stages.size() && s < payload.stage_count; s++) {
		const auto&  stored = payload.stages[s];
		const auto&  images = stages[s]->images;
		differ(stored.image_count != images.size(), "image count", stored.image_count, images.size());
		const size_t count = std::min<size_t>(stored.image_count, images.size());
		for (size_t i = 0; i < count; i++) {
			const auto&                 a    = stored.images[i];
			const auto&                 b    = images[i];
			const auto&                 view = b.desc.view_info;
			const ImageSubresourceRange range {view.base_level, view.level_count, view.base_layer, view.layer_count};
			differ(a.bound_id != b.image_id || a.view != b.image_view, "image", a.bound_id.index, b.image_id.index);
			differ(a.range != range, "image range", (uint64_t {a.range.base_level} << 32u) | a.range.base_layer,
			       (uint64_t {range.base_level} << 32u) | range.base_layer);
			differ(result.image_layouts[s][i] != b.layout, "image-layout",
			       static_cast<uint64_t>(result.image_layouts[s][i]), static_cast<uint64_t>(b.layout));
			differ(!ImageHasLayout(cache.GetImage(a.bound_id), result.image_ranges[s][i], result.image_asked[s][i]),
			       "image layout asked for", static_cast<uint64_t>(result.image_asked[s][i]),
			       static_cast<uint64_t>(b.layout));
		}
	}
}

// The push words of a hit against the ones CommitBindings has pushed: each stage's shader data at its place.
static void CompareTemplatePushWords(TemplateCounts::Thread&                         counts,
                                     const RenderExecutor::DrawTemplateCommitResult& result,
                                     std::span<PreparedBindings* const>              stages) {
	ShaderRecompiler::IR::PushData pushed {};
	std::array<uint32_t, ShaderRecompiler::IR::PushData::DwordCount> ignored {};
	for (size_t s = 0; s < stages.size() && s < RenderExecutor::DrawTemplateMaxStages; s++) {
		const auto& layout = stages[s]->runtime->program->bindings;
		if (!layout.UsesPushData()) {
			continue;
		}
		std::ranges::copy(stages[s]->shader_data, pushed.dwords.begin() + layout.push_data_start_dword);
		for (size_t k = 0; k < stages[s]->shader_data.size(); k++) {
			ignored[layout.push_data_start_dword + k] = result.ResolvedOffsetBits(s, layout.memory_offset_dword, k);
		}
	}
	for (size_t k = 0; k < pushed.dwords.size(); k++) {
		if (((pushed.dwords[k] ^ result.push_data.dwords[k]) & ~ignored[k]) != 0) {
			NoteTemplateDiff(counts, TemplateCounts::DiffPush, "push word",
			                 (uint64_t {k} << 32u) | result.push_data.dwords[k], (uint64_t {k} << 32u) | pushed.dwords[k]);
			return; // The first one names it.
		}
	}
}

static bool DrawTemplateStageEligible(const ShaderStageRuntime& runtime,
                                      TemplateCounts::Reason& out_reason) {
	const auto& program  = *runtime.program;
	const auto& snapshot = *runtime.resources;
	if (program.info.uses_dma || program.has_address_writes || program.bindings.table ||
	    !snapshot.bindless_heaps.empty() || !snapshot.bindless_sampler_heaps.empty() ||
	    snapshot.uniform_fill.kind != ShaderRecompiler::IR::UniformFillKind::None ||
	    !snapshot.specialization_reads.empty() ||
	    ShaderRecompiler::IR::FindBinding(program.bindings,
	                                      ShaderRecompiler::IR::DescriptorBindingKind::Gds) != nullptr) {
		out_reason = TemplateCounts::Unsupported;
		return false;
	}
	if (program.info.images.size() > RenderExecutor::DrawTemplateMaxImages ||
	    program.info.buffers.size() > RenderExecutor::DrawTemplateMaxBuffers) {
		out_reason = TemplateCounts::TooLarge;
		return false;
	}
	for (const auto& res: program.info.buffers) {
		if (res.indirect_root != ShaderRecompiler::IR::BufferResource::NoIndirectBuffer ||
		    !res.indirect_resources.empty() ||
		    res.image_alias != ShaderRecompiler::IR::BufferResource::NoImageAlias) {
			out_reason = TemplateCounts::Unsupported;
			return false;
		}
	}
	for (const auto& res: program.info.images) {
		if (res.written || res.bindless || res.mip_mode == ShaderRecompiler::IR::ImageMipMode::Dynamic) {
			out_reason = TemplateCounts::Unsupported;
			return false;
		}
	}
	return true;
}

bool RenderExecutor::DrawTemplateLookup(CommandBuffer& buffer, const DrawCallInfo& draw,
                                        uint32_t slice_offset, uint32_t mrt_mask,
                                        vk::PrimitiveTopology topology, bool primitive_restart,
                                        DrawRenderState& state) {
	m_draw_template_active = {};
	if (!DrawTemplateSwitchEnabled()) {
		return false;
	}
	if (!m_context.GetGraphics().descriptor_buffer_enabled) {
		static std::atomic_bool warned {false};
		if (!warned.exchange(true, std::memory_order_relaxed)) {
			std::printf("draw-template: KYTY_DRAW_TEMPLATE=1 requires KYTY_DESCRIPTOR_BUFFER=1; staying off\n");
			std::fflush(stdout);
		}
		return false;
	}

	m_draw_template_active.start_tsc = DrawPhaseTimer::Now();
	const auto now = [this] {
		return TemplateCounts::Moment {.tick  = m_context.GetCommandScheduler().CurrentTick(),
		                               .frame = g_draw_memo_frame,
		                               .tsc   = m_draw_template_active.start_tsc};
	};
	if (m_draw_template_tags.empty()) [[unlikely]] {
		m_draw_template_tags.resize(DrawTemplatePoolSize);
		m_draw_template_payloads.resize(DrawTemplatePoolSize);
		m_draw_template_sightings.resize(DrawTemplateSightingSize);
		m_draw_template_counts.reset(TemplateCounts::TheBook().Open(
		    m_draw_template_tags.capacity() * sizeof(DrawTemplateTag) +
		        m_draw_template_payloads.capacity() * sizeof(DrawTemplatePayload) +
		        m_draw_template_sightings.capacity() * sizeof(DrawTemplateSighting),
		    now()));
	}
	if (ForkWorker()) [[unlikely]] {
		TemplateCounts::TheBook().NoteWorkerDraw(t_fork->index);
	}
	auto& counts = *m_draw_template_counts;
	if (counts.LookAtClock()) [[unlikely]] {
		TemplateCounts::TheBook().PrintIfDue(now());
	}

	const auto fail = [&](TemplateCounts::Reason r) -> bool {
		counts.AddAt(TemplateCounts::Reasons, r);
		return false;
	};

	if (!draw.IsIndexed() || draw.indirect_args != 0 || m_color_slot_filter != ~0u ||
	    buffer.GetRegisters().GetRenderControl().copy_depth_to_color ||
	    FlightRecorderEnabled() || !TargetReuseEnabled() ||
	    DebugDepthOverride(state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0) != 0) {
		return fail(TemplateCounts::NotIndexed);
	}
	const auto& vertex = state.VertexInfo(0);
	if (state.programs.VertexStageCount() != 1 || vertex.stage.program->stage == ShaderType::Mesh) {
		return fail(TemplateCounts::Stages);
	}
	// No per-program eligibility cache: the snapshot it reads is refreshed per draw, and
	// permutation vectors reallocate, so a freed program address can come back as another program.
	TemplateCounts::Reason stage_reason = TemplateCounts::Unsupported;
	if (!DrawTemplateStageEligible(vertex.stage, stage_reason)) {
		return fail(stage_reason);
	}
	if (state.ps_active && !DrawTemplateStageEligible(state.PsInputInfo().stage, stage_reason)) {
		return fail(stage_reason);
	}

	// Build 6-part 128-bit structural key on the stack (zero heap copies, excludes all
	// buffer V#s, user-data, and flattened SRT so changing dynamic buffer sizes/addresses
	// never break template lookup).
	const auto mix64 = [](uint64_t h, uint64_t v) noexcept -> uint64_t {
		h ^= v + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
		return h;
	};
	std::array<uint64_t, DrawTemplateKeyParts> parts {};
	const uint64_t cx_hash = buffer.GetRegisters().ContentHash();
	parts[0] = mix64(cx_hash, uint64_t {slice_offset} | (uint64_t {mrt_mask} << 32u));
	// (The programs' numbers: an address can come back as another program, see above.)
	parts[1] = mix64(state.programs.vertex[0].id, state.ps_active ? state.programs.pixel.id : 0ull);
	parts[2] = uint64_t {state.ps_active} | (static_cast<uint64_t>(topology) << 8u) |
	           (uint64_t {primitive_restart} << 16u) |
	           (static_cast<uint64_t>(buffer.GetUserConfig().GetPrimType()) << 24u);
	uint64_t h_vtx = uint64_t {static_cast<uint32_t>(vertex.buffers_num)} |
	                 (uint64_t {static_cast<uint32_t>(vertex.resources_num)} << 32u);
	for (int b = 0; b < vertex.buffers_num; b++) {
		h_vtx = mix64(h_vtx, uint64_t {vertex.buffers[b].stride} |
		                         (uint64_t {vertex.buffers[b].fetch_index != 0} << 32u));
	}
	for (int a = 0; a < vertex.resources_num; a++) {
		const int binding = vertex.resources_dst[a].buffer_index;
		if (binding < 0 || binding >= vertex.buffers_num) {
			return fail(TemplateCounts::Unsupported);
		}
		const uint32_t off =
		    static_cast<uint32_t>(vertex.resources[a].Base48() - vertex.buffers[binding].addr);
		h_vtx = mix64(h_vtx, uint64_t {off} | (uint64_t {static_cast<uint32_t>(binding)} << 32u));
	}
	parts[3] = h_vtx;
	uint64_t h_img = 0x517cc1b727220a95ull;
	uint64_t h_smp = 0x94d049bb133111ebull;
	const auto hash_stage_tex_smp = [&](const ShaderStageRuntime& runtime) {
		const auto& snap = *runtime.resources;
		h_img            = mix64(h_img, snap.images.size());
		if (!snap.images.empty()) {
			h_img = mix64(h_img, XXH3_64bits(snap.images.data(),
			                                 snap.images.size() * sizeof(snap.images[0])));
		}
		h_smp = mix64(h_smp, snap.samplers.size());
		if (!snap.samplers.empty()) {
			h_smp = mix64(h_smp, XXH3_64bits(snap.samplers.data(),
			                                 snap.samplers.size() * sizeof(snap.samplers[0])));
		}
	};
	hash_stage_tex_smp(vertex.stage);
	if (state.ps_active) {
		hash_stage_tex_smp(state.PsInputInfo().stage);
	}
	parts[4] = h_img;
	parts[5] = h_smp;

	// A tag hit is decided by this key alone (no compare of the parts), so it must be a strong hash.
	const auto h128 = XXH3_128bits(parts.data(), sizeof(parts));
	const std::array<uint64_t, 2> key {h128.low64, h128.high64};
	const uint32_t cur_frame            = static_cast<uint32_t>(g_draw_memo_frame);
	m_draw_template_active.keyed        = true;
	m_draw_template_active.eligible     = true;
	m_draw_template_active.should_record = false;
	m_draw_template_active.key          = key;
	m_draw_template_active.slice_offset = slice_offset;
	m_draw_template_active.mrt_mask     = mrt_mask;
	m_draw_template_active.topology     = topology;
	m_draw_template_active.prim_restart = primitive_restart;

	// Probe flat L2-resident tag table (8-slot open addressing over 8192 entries).
	const uint32_t mask     = static_cast<uint32_t>(DrawTemplatePoolSize - 1u);
	const uint32_t start    = static_cast<uint32_t>(key[0]) & mask;
	uint32_t       hit_slot = UINT32_MAX;
	uint32_t       evict    = start;
	uint32_t       min_age  = UINT32_MAX;
	for (uint32_t p = 0; p < DrawTemplateProbeLen; p++) {
		const uint32_t s   = (start + p) & mask;
		const auto&    tag = m_draw_template_tags[s];
		if (tag.valid && tag.key_lo == key[0] && tag.key_hi == key[1]) {
			hit_slot = s;
			break;
		}
		if (!tag.valid) {
			evict   = s;
			min_age = 0;
		} else if (tag.last_frame < min_age) {
			min_age = tag.last_frame;
			evict   = s;
		}
	}
	if (hit_slot == UINT32_MAX) {
		m_draw_template_active.slot = evict;
		counts.NoteNoEntryParts(parts, cur_frame);
		// Two-frame sighting gate: only build a full template payload once a key has
		// been seen in two different frames, keeping one-shot miss overhead < 0.05 us/draw.
		auto& sight = m_draw_template_sightings[key[0] & (DrawTemplateSightingSize - 1u)];
		if (sight.key_lo == key[0] && sight.frame != 0 && sight.frame != cur_frame) {
			m_draw_template_active.should_record = true;
			sight.frame                          = cur_frame;
		} else {
			sight.key_lo = key[0];
			sight.frame  = cur_frame;
		}
		return fail(TemplateCounts::NoEntry);
	}

	m_draw_template_active.slot = hit_slot;
	auto& tag                   = m_draw_template_tags[hit_slot];
	auto& payload               = m_draw_template_payloads[hit_slot];
	const auto fail_existing    = [&](TemplateCounts::Reason r, bool allow_rerecord) -> bool {
		// Only re-record on structural invalidations (pipeline/image/target view replaced),
		// at most once per frame. Transient meta/clear misses leave the template intact so
		// tail pays 0 ns and the very next draw in the pass hits immediately.
		if (allow_rerecord && tag.last_record_frame != cur_frame) {
			m_draw_template_active.should_record = true;
		}
		return fail(r);
	};

	// 1. Validate pipeline & shader-replace state (cheapest check first).
	if (payload.pipeline == nullptr || payload.pipeline->optimize_pending ||
	    payload.pipeline->pipeline != payload.pipeline_handle || (state.ps_active && payload.stage_count < 2)) {
		return fail_existing(TemplateCounts::PipelineInvalid, true);
	}

	// A draw into no target at all goes the normal way. (No template is made of one, see DrawTemplateRecord.)
	if (payload.color_count == 0 && payload.has_depth == 0) [[unlikely]] {
		return fail_existing(TemplateCounts::Unsupported, false);
	}

	if (payload.has_shader_write && ForkReadOnly()) [[unlikely]] {
		m_draw_template_active = {};
		ForkGuard("written buffer"); // (As ObtainBufferForked would: the draw is Thread_Gpu's.)
	}

	// 2. Per-target depth/HTile, render-target, and color-clear (DCC/CMASK) validation.
	// Check depth first (cheap slot lookup + HTile/stencil check) before color clear maps/mutexes
	// so any depth miss bails out immediately.
	auto&      cache     = m_context.GetTextureCache();
	const auto cur_ts    = cache.CurrentTargetState();
	const bool same_iset = (cur_ts.image_set == payload.target_state.image_set);
	const bool same_gc   = same_iset && (cur_ts.gc_tick == payload.target_state.gc_tick);

	if (payload.has_depth) {
		const auto& d = payload.depth_info;
		if (d.depth_clear_enable || d.stencil_clear_enable) {
			return fail_existing(TemplateCounts::TargetsDirty, true);
		}
		const auto* owner = cache.m_slot_images.try_get(d.image_id);
		if (owner == nullptr || !owner->registered || owner->binding.needs_rebind ||
		    owner->backing.samples != d.desc.info.samples ||
		    (!same_iset && cache.ImageGeneration(d.image_id) != payload.depth_range_gen)) {
			return fail_existing(TemplateCounts::TargetsDirty, true);
		}
		const auto mr = cache.IsDepthTargetTemplateCurrent(
		    d.image_id, payload.depth_view_gen, payload.depth_htile_download_gen, d.desc);
		if (mr != TextureCache::TemplateMetaReason::Ok) {
			counts.AddAt(TemplateCounts::MetaReasons, static_cast<uint32_t>(mr));
			const bool re_rec = (mr == TextureCache::TemplateMetaReason::DepthDlGen);
			return fail_existing(TemplateCounts::TargetsMeta, re_rec);
		}
	}

	for (uint32_t i = 0; i < payload.color_count; i++) {
		const auto& c     = payload.colors[i];
		const auto* owner = cache.m_slot_images.try_get(c.image_id);
		if (owner == nullptr || !owner->registered || owner->binding.needs_rebind ||
		    owner->depth_id || owner->backing.samples != c.samples ||
		    (!same_iset && cache.ImageGeneration(c.image_id) != c.range_gen) ||
		    !cache.IsRenderTargetCurrent(c.image_id, c.view_gen)) {
			return fail_existing(TemplateCounts::TargetsDirty, true);
		}
		if (c.has_color_meta) {
			const auto mr =
			    cache.IsColorClearTemplateCurrent(c.image_id, c.desc, c.metadata_base_layer);
			if (mr != TextureCache::TemplateMetaReason::Ok) {
				counts.AddAt(TemplateCounts::MetaReasons, static_cast<uint32_t>(mr));
				return fail_existing(TemplateCounts::TargetsMeta, false);
			}
		}
	}

	// 4. Validate all stage image bindings via range generations & IsTextureClean / IsTextureCurrent.
	for (uint32_t s = 0; s < payload.stage_count; s++) {
		const auto& tstage = payload.stages[s];
		for (uint32_t i = 0; i < tstage.image_count; i++) {
			const auto& timg = tstage.images[i];
			if ((timg.flags & 0x01u) != 0) {
				continue; // Null texture always valid.
			}
			const auto* found_owner = cache.m_slot_images.try_get(timg.found_id);
			if (found_owner == nullptr || !found_owner->registered) {
				return fail_existing(TemplateCounts::ImagesDirty, true);
			}
			const auto depth_id = found_owner->depth_id;
			if ((depth_id ? depth_id : timg.found_id) != timg.bound_id) {
				return fail_existing(TemplateCounts::ImagesDirty, true);
			}
			if (same_iset) [[likely]] {
				if (!cache.IsTextureClean(timg.bound_id)) {
					return fail_existing(TemplateCounts::ImagesDirty, true);
				}
			} else {
				if (cache.ImageGeneration(timg.found_id) != timg.range_gen ||
				    !cache.IsTextureCurrent(timg.bound_id, timg.view_gen)) {
					return fail_existing(TemplateCounts::ImagesDirty, true);
				}
			}
		}
	}

	// Stamp LRU / tick bookkeeping for all accessed targets and textures under a single lock
	// only when image_set, gc_tick, or tick moved; then advance payload.target_state = cur_ts
	// (every target and sampled image was just revalidated at cur_ts.image_set).
	if (!same_gc || cur_ts.tick != payload.target_state.tick) [[unlikely]] {
		std::array<ImageId, RENDER_COLOR_ATTACHMENTS_MAX + 1 + DrawTemplateMaxStages * DrawTemplateMaxImages>
		         accessed_ids;
		uint32_t accessed_count = 0;
		if (payload.has_depth) {
			accessed_ids[accessed_count++] = payload.depth_info.image_id;
		}
		for (uint32_t i = 0; i < payload.color_count; i++) {
			accessed_ids[accessed_count++] = payload.colors[i].image_id;
		}
		for (uint32_t s = 0; s < payload.stage_count; s++) {
			const auto& tstage = payload.stages[s];
			for (uint32_t i = 0; i < tstage.image_count; i++) {
				const auto& timg = tstage.images[i];
				if ((timg.flags & 0x01u) == 0) {
					accessed_ids[accessed_count++] = timg.found_id;
				}
			}
		}
		if (accessed_count != 0) {
			cache.MarkImagesAccessed(std::span<const ImageId> {accessed_ids.data(), accessed_count});
		}
		payload.target_state = cur_ts;
	}

	// Replay BindRenderTarget and BindImage side effects and verify no target is also sampled
	// (no attachment feedback loop).
	for (uint32_t i = 0; i < payload.color_count; i++) {
		BindRenderTarget(payload.colors[i].image_id);
	}
	if (payload.has_depth) {
		BindRenderTarget(payload.depth_info.image_id);
	}
	for (uint32_t s = 0; s < payload.stage_count; s++) {
		const auto& tstage = payload.stages[s];
		for (uint32_t i = 0; i < tstage.image_count; i++) {
			BindImage(tstage.images[i].bound_id, false);
		}
	}
	bool target_sampled = false;
	for (uint32_t i = 0; i < payload.color_count; i++) {
		if (cache.GetImage(payload.colors[i].image_id).Lane().is_bound) {
			target_sampled = true;
			break;
		}
	}
	if (!target_sampled && payload.has_depth &&
	    cache.GetImage(payload.depth_info.image_id).Lane().is_bound) {
		target_sampled = true;
	}
	if (target_sampled) {
		ResetBindings();
		return fail_existing(TemplateCounts::FeedbackOrClear, false);
	}

	// Replay mip-stats counter side effects.
	for (uint32_t s = 0; s < payload.stage_count; s++) {
		const auto& tstage = payload.stages[s];
		for (uint32_t m = 0; m < tstage.mip_counter_count; m++) {
			const uint32_t c = tstage.mip_counters[m];
			m_context.MarkMipStatsCounter(c & 0xffu, (c & 0x100u) != 0);
		}
	}

	// Populate DrawRenderState color/depth descriptors only when verify or diagnostics need them;
	// live template hits read payload.colors and payload.depth_info directly.
	state.color_count = payload.color_count;
	if (VerifyDrawTemplateEnabled() || StampTraceEnabled() ||
	    (g_draw_phases.Active() && ChainStatsEnabled()) || HW::g_context_write_log.enabled ||
	    graphics_debug_dump_enabled()) [[unlikely]] {
		for (uint32_t i = 0; i < payload.color_count; i++) {
			if (i == state.color_constructed) {
				std::construct_at(&state.color_info[state.color_constructed++]);
			}
			const auto& src = payload.colors[i];
			auto&       dst = state.color_info[i];
			dst.image_id    = src.image_id;
			dst.target_slot = src.target_slot;
			dst.desc        = src.desc;
		}
		state.depth_info = payload.has_depth ? payload.depth_info : RenderDepthInfo {};
		if (VerifyDrawTemplateEnabled()) {
			if (m_draw_template_marks == nullptr) {
				m_draw_template_marks = std::make_unique<CommandBuffer::GraphicsState>();
			}
			*m_draw_template_marks = buffer.GetGraphicsState();
		}
	}

	ForkCheckpoint();
	if (ForkWorker()) [[unlikely]] {
		TemplateCounts::TheBook().NoteWorkerHit(t_fork->index);
	}
	tag.last_frame = cur_frame;
	m_draw_template_active.hit                = true;
	m_draw_template_active.undrawn            = true; // (Until EndTemplateHit.)
	counts.AddAt(TemplateCounts::Reasons, TemplateCounts::Hit);
	return true;
}

void RenderExecutor::EndTemplateHit(bool drawn) noexcept {
	if (m_draw_template_active.undrawn) {
		m_draw_template_active.undrawn = false;
		m_draw_template_counts->Add(drawn ? TemplateCounts::Drawn : TemplateCounts::GivenUp);
	}
}

void RenderExecutor::VerifyTemplateBuffersPreSync(const DrawRenderState& state) {
	// Runs BEFORE PrepareBindings / FindBuffers / RebindBuffers in verify mode so that any
	// skipped CPU upload (SynchronizeBuffer) or image->buffer sync (SynchronizeBufferFromImage)
	// is caught before the full path can perform the sync and hide it. And it notes which buffers a hit would look up
	// anew now: the full path may bring their bytes to the card, and then they look kept when the check runs behind it.
	const auto& payload   = m_draw_template_payloads[m_draw_template_active.slot];
	auto&       buf_cache = m_context.GetBufferCache();
	auto&       tex_cache = m_context.GetTextureCache();
	const auto& graphics  = m_context.GetGraphics();
	const auto  map_gen   = Libs::LibKernel::Memory::RangeMapGeneration() + 1u;
	const auto  buf_set   = buf_cache.BufferSetGeneration();
	const auto  image_set = tex_cache.m_image_set_generation.load(std::memory_order_acquire);
	const auto  buf_max_range =
	    graphics.GetPhysicalDeviceProperties().limits.maxStorageBufferRange;

	std::array<const ShaderStageRuntime*, DrawTemplateMaxStages> runtimes {};
	runtimes[0] = &state.VertexInfo(0).stage;
	if (payload.stage_count > 1) {
		runtimes[1] = &state.PsInputInfo().stage;
	}

	// Whether a hit keeps a buffer that the game had written to. The game goes on writing while this draw is looked at, on
	// threads of its own, and a page that it writes to behind the hit's question makes no hit wrong: the normal way asks the
	// same question (BufferCache::ObtainBuffer's cpu_clean) and binds the same bytes. So the pages have to be written to
	// before the hit asks. (And after it: a page may also have gone to the card in between.)
	const auto kept_dirty = [&](uint64_t address, uint64_t size, auto&& hit_keeps) {
		const bool before = buf_cache.IsRegionCpuModified(address, size);
		if (!hit_keeps()) {
			return std::pair {false, false};
		}
		if (g_draw_template_game_writes) [[unlikely]] {
			g_draw_template_game_writes(address, size);
		}
		return std::pair {true, before && buf_cache.IsRegionCpuModified(address, size)};
	};
	m_draw_template_looked_up = {};
	for (uint32_t s = 0; s < payload.stage_count; s++) {
		const auto& snapshot = *runtimes[s]->resources;
		const auto& tstage   = payload.stages[s];
		for (uint32_t i = 0; i < tstage.buffer_count; i++) {
			const auto looked_up = static_cast<uint16_t>(1u << i);
			m_draw_template_looked_up[s] |= looked_up;
			const auto& tbuf      = tstage.buffers[i];
			const auto& value     = snapshot.buffers[i];
			const bool  written   = (tbuf.flags & 0x01u) != 0;
			const bool  formatted = (tbuf.flags & 0x02u) != 0;
			if (written) {
				continue;
			}
			const bool vsharp_eq =
			    value.dword_count >= 4 &&
			    std::memcmp(value.dwords.data(), tbuf.vsharp.data(), 4 * sizeof(uint32_t)) == 0;
			bool kept = false, dirty = false;
			if (vsharp_eq && (tbuf.flags & 0x08u) != 0 && tbuf.clamped_size != 0 &&
			    tbuf.map_gen == map_gen && tbuf.id &&
			    (tbuf.buffer_set == buf_set ||
			     buf_cache.IsBufferAlive(tbuf.id, tbuf.address, tbuf.clamped_size)) &&
			    (!formatted || tbuf.image_set == image_set)) {
				std::tie(kept, dirty) = kept_dirty(tbuf.address, tbuf.clamped_size, [&] {
					return buf_cache.KeepReadBinding(tbuf.id, tbuf.address, tbuf.clamped_size) || g_draw_template_keeps_dirty;
				});
			}
			if (kept) {
				if (dirty) {
					NoteTemplateDiff(*m_draw_template_counts, TemplateCounts::DiffBuf, "pre-sync-kept-cpu-dirty", tbuf.address,
					                                     tbuf.clamped_size);
				}
				if (formatted && tex_cache.HasImageStartingAt(tbuf.address, tbuf.clamped_size)) {
					NoteTemplateDiff(*m_draw_template_counts, TemplateCounts::DiffBuf, "pre-sync-kept-texel-img", tbuf.address,
					                                     tbuf.clamped_size);
				}
				m_draw_template_looked_up[s] &= static_cast<uint16_t>(~looked_up);
				continue;
			}
			if (!formatted && !vsharp_eq) {
				const auto descriptor     = DecodeNativeDescriptor<ShaderBufferResource>(value);
				const auto address        = descriptor.Base48();
				const auto requested_size = descriptor.GetSize();
				if (address != 0 && requested_size != 0 && requested_size <= buf_max_range) {
					const bool inside_recorded =
					    tbuf.map_gen == map_gen && tbuf.clamped_size != 0 &&
					    address >= tbuf.address && requested_size <= tbuf.clamped_size &&
					    (address - tbuf.address) <= (tbuf.clamped_size - requested_size);
					BufferId          fast_id     = tbuf.id;
					vk::Buffer        fast_vk_buf = nullptr;
					uint64_t          fast_offset = 0;
					vk::DeviceAddress fast_bda    = 0;
					const bool        mapped_ok =
					    inside_recorded ||
					    Libs::LibKernel::Memory::MappedRangeSize(address, requested_size) ==
					        requested_size;
					const auto fast = [&] {
						return (tbuf.id && buf_cache.TryKeepReadInBuffer(tbuf.id, address, requested_size,
						                                                 false, fast_vk_buf, fast_offset,
						                                                 fast_bda)) ||
						       buf_cache.TryKeepReadAnyBuffer(address, requested_size, false, fast_id,
						                                      fast_vk_buf, fast_offset, fast_bda) ||
						       g_draw_template_keeps_dirty;
					};
					const auto [fast_hit, fast_dirty] =
					    mapped_ok ? kept_dirty(address, requested_size, fast) : std::pair {false, false};
					if (fast_hit) {
						m_draw_template_looked_up[s] &= static_cast<uint16_t>(~looked_up);
					}
					if (fast_dirty) {
						NoteTemplateDiff(*m_draw_template_counts, TemplateCounts::DiffBuf, "pre-sync-fast-cpu-dirty", address,
						                                     requested_size);
					}
				}
			}
		}
	}
	if (g_draw_template_game_writes) [[unlikely]] {
		g_draw_template_game_writes(0, 0);
	}
}

void RenderExecutor::DrawTemplateRecord(CommandBuffer& buffer, const DrawRenderState& state,
                                        const RenderState& rendering,
                                        vk::ImageAspectFlags feedback_aspects,
                                        std::span<PreparedBindings* const> stages,
                                        PipelineCache::Pipeline* pipeline,
                                        const DrawTemplateDynamicState& dyn_state) {
	// (No target at all: such a draw always goes the normal way, see DrawTemplateLookup.)
	if (!m_draw_template_active.eligible || m_draw_template_active.hit ||
	    (state.color_count == 0 && !state.depth_info.image_id) || pipeline == nullptr ||
	    pipeline->optimize_pending || pipeline->uses_bindless || feedback_aspects ||
	    stages.size() > DrawTemplateMaxStages || !dyn_state.valid) {
		return;
	}
	if (state.depth_info.image_id &&
	    (state.depth_info.depth_load_clear_enable || state.depth_info.stencil_load_clear_enable)) {
		return;
	}
	auto& cache = m_context.GetTextureCache();
	// Only record when every target and image has valid reuse generations and clean metadata.
	for (uint32_t i = 0; i < state.color_count; i++) {
		const auto& c        = state.color_info[i];
		const auto& acquired = m_color_target_sources.at(c.target_slot);
		if (!c.image_id || acquired.generation == 0 || acquired.view_image != c.image_id ||
		    acquired.view_generation == 0) {
			return;
		}
		if ((c.desc.info.metadata.kind == ImageMetadataKind::Dcc ||
		     c.desc.info.metadata.kind == ImageMetadataKind::Cmask) &&
		    cache.IsColorClearTemplateCurrent(c.image_id, c.desc, acquired.metadata_base_layer) !=
		        TextureCache::TemplateMetaReason::Ok) {
			return;
		}
	}
	if (state.depth_info.image_id) {
		const auto& acquired = m_depth_target_source;
		if (acquired.generation == 0 || acquired.view_image != state.depth_info.image_id ||
		    acquired.view_generation == 0) {
			return;
		}
	}
	for (const auto* stage: stages) {
		if (stage->images.size() > DrawTemplateMaxImages ||
		    stage->buffers.size() > DrawTemplateMaxBuffers) {
			return;
		}
		for (size_t i = 0; i < stage->images.size(); i++) {
			const auto& src  = stage->image_sources[i];
			const auto& bind = stage->images[i];
			if (bind.desc.type != TextureCache::BindingType::Texture ||
			    (src.generation == 0 && !(src.null_image && TemplateNullReuseEnabled())) ||
			    src.view_generation == 0 || src.view_image != bind.image_id ||
			    bind.desc.info.metadata.kind == ImageMetadataKind::Dcc ||
			    bind.desc.info.metadata.kind == ImageMetadataKind::Cmask) {
				return;
			}
		}
	}

	const uint32_t slot    = m_draw_template_active.slot;
	auto&          tag     = m_draw_template_tags[slot];
	auto&          payload = m_draw_template_payloads[slot];
	ForkCheckpoint();
	NoteDrawTemplateChange();
	payload                = {};

	payload.stage_count      = static_cast<uint8_t>(stages.size());
	payload.ps_active        = state.ps_active ? 1u : 0u;
	payload.color_count      = static_cast<uint8_t>(state.color_count);
	payload.has_depth        = state.depth_info.image_id ? 1u : 0u;
	payload.clear_free       = 1u;
	payload.slice_offset     = m_draw_template_active.slice_offset;
	payload.mrt_mask         = m_draw_template_active.mrt_mask;
	payload.cx_hash          = buffer.GetRegisters().ContentHash();
	payload.target_state     = cache.CurrentTargetState();
	payload.pipeline         = pipeline;
	payload.pipeline_handle  = pipeline->pipeline;
	payload.render_state     = rendering;
	payload.dynamic_state    = dyn_state;

	for (uint32_t i = 0; i < state.color_count; i++) {
		const auto& c        = state.color_info[i];
		const auto& acquired = m_color_target_sources.at(c.target_slot);
		const auto& view     = c.desc.view_info;
		auto&       dst      = payload.colors[i];
		dst.image_id            = c.image_id;
		dst.range_gen           = acquired.generation;
		dst.view_gen            = acquired.view_generation;
		dst.target_slot         = c.target_slot;
		dst.metadata_base_layer = acquired.metadata_base_layer;
		dst.view                = rendering.color_attachments[c.target_slot].image_view;
		dst.layout              = rendering.color_attachments[c.target_slot].image_layout;
		dst.range               = {view.base_level, view.level_count, view.base_layer, view.layer_count};
		dst.desc                = c.desc;
		dst.extent              = c.Extent();
		dst.format              = view.format;
		dst.samples             = static_cast<uint8_t>(c.desc.info.samples);
		dst.has_color_meta      = (c.desc.info.metadata.kind == ImageMetadataKind::Dcc ||
		                           c.desc.info.metadata.kind == ImageMetadataKind::Cmask)
		                              ? 1u
		                              : 0u;
	}
	if (payload.has_depth) {
		const auto& acquired             = m_depth_target_source;
		const auto& dimg                 = cache.GetImage(state.depth_info.image_id);
		payload.depth_info               = state.depth_info;
		payload.depth_range_gen          = acquired.generation;
		payload.depth_view_gen           = acquired.view_generation;
		payload.depth_htile_download_gen = dimg.htile_download_gen;
		payload.depth_layout             = dimg.Lane().attachment_layout;
		payload.depth_access             = dimg.Lane().attachment_access;
	}

	auto&      buf_cache     = m_context.GetBufferCache();
	const auto map_gen       = Libs::LibKernel::Memory::RangeMapGeneration() + 1u;
	const auto buf_set       = buf_cache.BufferSetGeneration();
	const auto image_set     = cache.m_image_set_generation.load(std::memory_order_acquire);
	const auto gc_tick       = buf_cache.GcTick() + 1u;

	vk::PipelineStageFlags write_stages {};
	for (size_t s = 0; s < stages.size(); s++) {
		const auto* prepared = stages[s];
		const auto& program  = *prepared->runtime->program;
		const auto& snapshot = *prepared->runtime->resources;
		auto&       tstage   = payload.stages[s];
		tstage.image_count   = static_cast<uint8_t>(prepared->images.size());
		tstage.buffer_count  = static_cast<uint8_t>(prepared->buffers.size());

		if (HasShaderBufferWrites(*prepared->runtime)) {
			write_stages |= ShaderPipelineStages(NativeShaderStage(program.stage));
		}

		for (uint32_t i = 0; i < tstage.image_count; i++) {
			const auto& bind = prepared->images[i];
			const auto& src  = prepared->image_sources[i];
			const auto& view = bind.desc.view_info;
			auto&       timg = tstage.images[i];
			timg.found_id            = src.found;
			timg.bound_id            = bind.image_id;
			timg.range_gen           = src.generation;
			timg.view_gen            = src.view_generation;
			timg.metadata_base_layer = src.metadata_base_layer;
			timg.view                = bind.image_view;
			timg.layout              = bind.layout;
			timg.range               = {view.base_level, view.level_count, view.base_layer, view.layer_count};
			timg.flags               = (src.null_image ? 0x01u : 0u) |
			             (cache.GetImage(bind.image_id).info.IsDepth() ? 0x02u : 0u);
			if (i < snapshot.images.size() && snapshot.images[i].dword_count >= 8 &&
			    tstage.mip_counter_count < DrawTemplateMaxMipCounters) {
				const auto desc = DecodeNativeDescriptor<ShaderTextureResource>(snapshot.images[i]);
				if (desc.MipStatsCntEn()) {
					tstage.mip_counters[tstage.mip_counter_count++] =
					    static_cast<uint16_t>(desc.MipStatsCntId() | (desc.MinLod() != 0 ? 0x100u : 0u));
				}
			}
		}

		for (uint32_t i = 0; i < tstage.buffer_count; i++) {
			const auto& res  = program.info.buffers[i];
			const auto& src  = prepared->buffer_sources[i];
			const auto& info = prepared->buffers[i];
			auto&       tbuf = tstage.buffers[i];
			if (i < snapshot.buffers.size() && snapshot.buffers[i].dword_count >= 4) {
				std::memcpy(tbuf.vsharp.data(), snapshot.buffers[i].dwords.data(),
				            4 * sizeof(uint32_t));
			}
			tbuf.id            = src.id;
			tbuf.address       = src.address;
			tbuf.clamped_size  = src.size;
			tbuf.map_gen       = map_gen;
			tbuf.buffer_set    = buf_set;
			tbuf.image_set     = image_set;
			// Never stamp cpu_dirty_gen at record time (matches CrossBufferCacheV2): KeepReadBinding
			// must actually verify the 64 KiB region is CPU-clean before the fast-clean skip can fire.
			tbuf.cpu_dirty_gen = 0;
			tbuf.lru_gc_tick   = gc_tick;
			tbuf.info          = info;
			// Extract packed memory offset from prepared->shader_data.
			const auto dword = program.bindings.memory_offset_dword + i / 4u;
			const auto shift = (i % 4u) * 8u;
			tbuf.buffer_offset =
			    dword < prepared->shader_data.size() ? ((prepared->shader_data[dword] >> shift) & 0xffu) : 0u;
			// Formatted/texel buffers require LastNoImageStable() right after ObtainBuffer, so leave
			// cached_host false for formatted buffers and let CrossBufferCacheV2 handle them.
			const bool cached_host =
			    !res.written && !res.formatted &&
			    (src.size == 0 || (info.buffer && buf_cache.IsBufferHandle(src.id, info.buffer) &&
			                       (tbuf.buffer_offset % sizeof(uint32_t) == 0)));
			tbuf.flags = (res.written ? 0x01u : 0u) | (res.formatted ? 0x02u : 0u) |
			             (cached_host ? 0x08u : 0u);
		}
	}
	payload.write_stages     = write_stages;
	payload.has_shader_write = write_stages ? 1u : 0u;

	const bool had_entry = tag.valid != 0;
	if (!BuildTemplateDescriptorBlocks(*pipeline, stages, payload)) {
		tag.valid = 0;
		m_draw_template_counts->Add(TemplateCounts::Entries, had_entry ? ~uint64_t {0} : 0u); // One less.
		m_draw_template_changing = false;
		return;
	}
	ForkCheckpoint();
	m_draw_template_counts->Add(TemplateCounts::Entries, had_entry ? 0u : 1u);
	tag.key_lo            = m_draw_template_active.key[0];
	tag.key_hi            = m_draw_template_active.key[1];
	tag.last_frame        = static_cast<uint32_t>(g_draw_memo_frame);
	tag.last_record_frame = tag.last_frame;
	tag.valid             = 1u;
	m_draw_template_changing = false;
}

void RenderExecutor::NoteDrawTemplateChange() {
	m_draw_template_changing = true;
	if (ForkWorker()) [[unlikely]] {
		m_draw_template_fork_slots.push_back(m_draw_template_active.slot);
	}
}

void RenderExecutor::DropDrawTemplate(uint32_t slot) {
	auto& tag = m_draw_template_tags[slot];
	if (tag.valid != 0) {
		tag.valid = 0;
		m_draw_template_counts->Add(TemplateCounts::Entries, ~uint64_t {0}); // One less.
	}
}

void RenderExecutor::ForgetForkTemplates() {
	for (const auto slot: m_draw_template_fork_slots) {
		DropDrawTemplate(slot);
	}
	m_draw_template_fork_slots.clear();
}

static void StructRepeatOnFlip() noexcept {
	if (StructRepeatEnabled()) [[unlikely]] {
		g_struct_repeat.OnFlip();
	}
}

static void NoteCrowd(const DrawCallInfo& draw, const DrawRenderState& state) {
	const auto&                        stage = state.VertexInfo(0).stage;
	std::vector<Crowd::People::Buffer> buffers;
	for (const auto& descriptor: stage.resources->buffers) {
		const auto& words = descriptor.dwords; // a V#: base (48 bits), stride (14 bits), records
		buffers.push_back({.address = words[0] | (uint64_t {words[1] & 0xffffu} << 32u),
		                   .stride  = (words[1] >> 16u) & 0x3fffu,
		                   .records = words[2]});
	}
	Crowd::Note({.vertex_hash    = stage.program->shader_hash,
	             .pixel_hash     = state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0,
	             .index_count    = draw.index_count,
	             .instances      = draw.instance_count,
	             .first_instance = ResolveDrawOffsets(0, state.VertexInfo(0)).second,
	             .buffers        = buffers},
	            g_game_frames.load(std::memory_order_relaxed), [](uint64_t address, void* data, uint64_t size) {
		            // (What the card wrote is known on its own thread only.)
		            return GuestGpu::IsGpuThread() ? LibKernel::Memory::TryReadGpuCleanBacking(address, data, size)
		                                           : LibKernel::Memory::TryReadBacking(address, data, size);
	            });
}

bool RenderExecutor::PrepareDrawRenderState(CommandBuffer& buffer, const DrawCallInfo& draw,
                                            uint32_t            render_target_slice_offset,
                                            DrawRenderState&    state,
                                            vk::PrimitiveTopology topology,
                                            bool                primitive_restart) {
	m_draw_memo_draw          = {};
	m_draw_memo_pending_valid = false;
	m_draw_template_active    = {};
	const auto& shader_regs       = buffer.GetRegisters().GetShaderRegisters();
	const auto  color_output_mask = DrawColorOutputMask(buffer.GetRegisters());
	state.ps_active = buffer.GetShaders().GetPs().ps_regs.data_addr != 0 &&
	                  (color_output_mask != 0 ||
	                   PixelShaderHasDepthOrCoverageSideEffects(shader_regs));
	RefreshShaders(buffer, draw, color_output_mask, state);
	if (state.programs.pending) {
		// Asynchronous pipelines: a shader is still translating; skip the draw until it is ready.
		static std::atomic<uint32_t> pending_logs {0};
		if (pending_logs.fetch_add(1, std::memory_order_relaxed) < 200) {
			std::printf("async-skip: translating ps_addr=0x%llx vs_addr=0x%llx\n",
			            static_cast<unsigned long long>(buffer.GetShaders().GetPs().ps_regs.data_addr),
			            static_cast<unsigned long long>(buffer.GetShaders().GetVs().gs_regs.data_addr));
		}
		return false;
	}
	// A stage the recompiler skipped (unsupported instruction or resources) has no program: skip
	// the draw.
	for (uint32_t stage = 0; stage < state.programs.VertexStageCount(); stage++) {
		if (!state.programs.vertex[stage]) {
			return false;
		}
	}
	if (state.ps_active && !state.programs.pixel) {
		return false;
	}
	// KYTY_SKIP_EMPTY_SCISSOR=1: an empty screen scissor rasterizes nothing in any viewport; only
	// what the vertex stages write to buffers would remain (KytyPS5 b727a1fa).
	static const bool skip_empty_scissor = [] {
		const char* text = KYTY_GETENV("KYTY_SKIP_EMPTY_SCISSOR");
		return text != nullptr && text[0] == '1';
	}();
	if (skip_empty_scissor) {
		const auto& vp = buffer.GetRegisters().GetScreenViewport();
		if (vp.screen_scissor_right <= vp.screen_scissor_left ||
		    vp.screen_scissor_bottom <= vp.screen_scissor_top) [[unlikely]] {
			bool writes = false;
			for (uint32_t stage = 0; stage < state.programs.VertexStageCount(); stage++) {
				writes |= HasShaderBufferWrites(state.VertexInfo(stage).stage) ||
				          state.VertexInfo(stage).stage.program->has_address_writes;
			}
			static std::atomic<uint64_t> skipped {0};
			if (!writes) {
				if (const auto n = skipped.fetch_add(1, std::memory_order_relaxed) + 1;
				    n == 1 || n % 10000 == 0) {
					std::printf("skip-empty-scissor: %llu draws\n", static_cast<unsigned long long>(n));
				}
				return false;
			}
		}
	}
	if (DebugSkipShader(state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0,
	                    DebugShaderKind::Pixel, draw.index_count > 6 || draw.indirect_args != 0) ||
	    DebugSkipShader(state.VertexInfo(0).stage.program->shader_hash, DebugShaderKind::Vertex))
	    [[unlikely]] {
		return false;
	}
	if (Crowd::WantsNote(state.VertexInfo(0).stage.program->shader_hash)) [[unlikely]] {
		NoteCrowd(draw, state);
	}
	const auto& depth_control = buffer.GetRegisters().GetDepthControl();
	if (Crowd::Skip(state.VertexInfo(0).stage.program->shader_hash,
	                state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0,
	                depth_control.z_enable && depth_control.z_write_enable)) [[unlikely]] {
		return false;
	}
	uint32_t mrt_mask = 0;
	if (state.ps_active) {
		for (const auto& output: state.PsInputInfo().stage.program->info.outputs) {
			if (output.kind == ShaderRecompiler::IR::StageOutputKind::Mrt) {
				mrt_mask |= 1u << output.index;
			}
		}
	}
	// Attachments follow the write masks, not the export format: in Astro Bot's Sky Garden the tall
	// grass beside the path (an alpha-tested shader, so it runs anyway) writes a slot whose format
	// register reads 0 at the draw, and binding only formatted slots dropped that grass.
	// The hardware ID buffer slot has no shader export but is written (see id_buffer_slot).
	const uint32_t id_slot_mask = state.ps_active && state.PsInputInfo().id_buffer_slot != UINT32_MAX
	                                  ? 1u << state.PsInputInfo().id_buffer_slot
	                                  : 0u;
	mrt_mask &= (DrawColorWriteMask(buffer.GetRegisters()) | id_slot_mask) & m_color_slot_filter;
	// KYTY_DEBUG_MRT_SHADER=<pixel shader hash>: print that shader's colour slots (target address,
	// target and shader write masks, export format, blend) for its first 16 draws, to see how a draw
	// that binds one surface to several slots splits the channels.
	static const uint64_t mrt_shader = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_MRT_SHADER");
		return text != nullptr ? std::strtoull(text, nullptr, 16) : uint64_t {0};
	}();
	if (mrt_shader != 0 && state.ps_active &&
	    state.PsInputInfo().stage.program->shader_hash == mrt_shader) [[unlikely]] {
		static std::atomic<uint32_t> printed {0};
		if (printed.fetch_add(1) < 16) {
			const auto& ctx     = buffer.GetRegisters();
			const auto& sh_regs = ctx.GetShaderRegisters();
			std::string outputs;
			for (const auto& output: state.PsInputInfo().stage.program->info.outputs) {
				if (output.kind == ShaderRecompiler::IR::StageOutputKind::Mrt) {
					outputs += fmt::format(" mrt{}", output.index);
				}
			}
			std::printf("mrt-shader: ps=%016" PRIx64 " rt_mask=0x%08" PRIx32 " cb_shader_mask=0x%08" PRIx32
			            " bound=0x%02" PRIx32 " exports:%s\n",
			            mrt_shader, ctx.GetRenderTargetMask(), sh_regs.m_cbShaderMask, mrt_mask,
			            outputs.c_str());
			for (uint32_t slot = 0; slot < 8; slot++) {
				const auto& rt = ctx.GetRenderTarget(slot);
				const auto& bc = ctx.GetBlendControl(slot);
				if (rt.base.addr == 0 && sh_regs.target_output_mode[slot] == 0) {
					continue;
				}
				std::printf("mrt-shader:   slot=%u addr=0x%010" PRIx64 " target_mask=0x%x shader_mask=0x%x"
				            " out_mode=%u fmt=%u nfmt=%u order=%u %ux%u blend=%d src=%u dst=%u op=%u"
				            " fast_clear=%d dcc=%d cmask=0x%010" PRIx64 " dcc_addr=0x%010" PRIx64
				            " clear=%08x/%08x color_mode=%u\n",
				            slot, rt.base.addr, render_target_mask_slot(ctx.GetRenderTargetMask(), slot),
				            render_target_mask_slot(sh_regs.m_cbShaderMask, slot),
				            sh_regs.target_output_mode[slot], static_cast<uint32_t>(rt.info.format),
				            static_cast<uint32_t>(rt.info.channel_type),
				            static_cast<uint32_t>(rt.info.channel_order), rt.attrib2.width + 1,
				            rt.attrib2.height + 1, bc.enable ? 1 : 0, bc.color_srcblend,
				            bc.color_destblend, bc.color_comb_fcn, rt.info.cmask_fast_clear_enable ? 1 : 0,
				            rt.info.dcc_compression_enable ? 1 : 0, rt.cmask.addr, rt.dcc_addr.addr,
				            rt.clear_word0.word0, rt.clear_word1.word1,
				            static_cast<uint32_t>(ctx.GetColorControl().mode));
			}
			std::fflush(stdout);
			if (printed.load() <= 3) {
				DebugDumpRecentPm4();
			}
		}
	}
	const auto resolve_targets = [&](DrawRenderState& out) {
		if (draw.IsIndexed()) {
			LogDrawPhase(draw.Name(), "ResolveRenderColorTarget");
		}
		for (uint32_t slot = 0; slot < RENDER_COLOR_ATTACHMENTS_MAX; slot++) {
			if ((mrt_mask & (1u << slot)) != 0) {
				if (out.color_count == out.color_constructed) {
					std::construct_at(&out.color_info[out.color_constructed++]);
				}
				ResolveRenderColorTarget(buffer, out.color_info[out.color_count],
				                         render_target_slice_offset, slot);
				if (out.color_info[out.color_count].image_id) {
					out.color_count++;
				}
			}
		}
		if (draw.IsIndexed()) {
			LogDrawPhase(draw.Name(), "ResolveRenderDepthTarget");
		}
		ResolveRenderDepthTarget(buffer, out.depth_info);
	};
	m_draw_chain_taken = false;
	m_draw_chain_own   = false;
	const bool template_hit = DrawTemplateLookup(buffer, draw, render_target_slice_offset,
	                                             mrt_mask, topology, primitive_restart, state);
	if (template_hit && !VerifyDrawTemplateEnabled()) {
		(void)g_draw_phases.Mark(DrawPhaseTimer::Targets, GtWhere::Buffers); // (Next: ExecuteDrawTemplateHit.)
		return true; // (An entry has a target, so there is something to draw. A live hit does not fill state.depth_info.)
	}
	if (template_hit && VerifyDrawTemplateEnabled()) [[unlikely]] {
		// Verifier mode: undo template bindings and let normal target resolution run.
		ResetBindings();
		state.color_count = 0;
		state.depth_info  = {};
	}
	if (!m_draw_template_active.eligible && DrawMemoEnabled()) {
		DrawMemoLookup(buffer, draw, render_target_slice_offset, mrt_mask, state);
	}
	if (m_draw_memo_draw.hit != nullptr) {
		if (VerifyDrawMemo()) [[unlikely]] {
			// Resolve as the normal path would, compare, and draw with what it resolved.
			auto check = std::make_unique<DrawRenderState>();
			resolve_targets(*check);
			ReportDrawMemoCheck(DrawMemoTargetsDiffer(state, *check));
			for (uint32_t i = 0; i < check->color_count; i++) {
				if (i == state.color_constructed) {
					std::construct_at(&state.color_info[state.color_constructed++]);
				}
				state.color_info[i] = check->color_info[i];
			}
			state.color_count = check->color_count;
			state.depth_info  = check->depth_info;
		}
	} else if (draw.IsIndexed() && TakeDrawChain(render_target_slice_offset, mrt_mask,
	                                               buffer.GetRegisters().ContentHash(), state)) {
		m_draw_chain_taken = true;
		m_draw_chain_own   = true;
		if (VerifyDrawChain()) [[unlikely]] {
			auto check = std::make_unique<DrawRenderState>();
			resolve_targets(*check);
			ReportDrawChainCheck(state, *check);
		}
		DrawMemoNoteTargets(render_target_slice_offset, state);
	} else {
		resolve_targets(state);
		if (draw.IsIndexed()) {
			RecordDrawChain(render_target_slice_offset, mrt_mask, buffer.GetRegisters().ContentHash(),
			                state);
			m_draw_chain_own = m_draw_chain.valid;
		}
		DrawMemoNoteTargets(render_target_slice_offset, state);
	}
	if (const auto tests = DebugDepthOverride(
	        state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0);
	    tests != 0) [[unlikely]] {
		auto& depth = state.depth_info;
		if ((tests & DepthOverrideDepth) != 0) {
			depth.depth_test_enable  = false;
			depth.depth_write_enable = false;
		}
		if ((tests & DepthOverrideStencil) != 0) {
			depth.stencil_test_enable = false;
		}
		if ((tests & DepthOverrideBounds) != 0) {
			depth.depth_bounds_test_enable = false;
		}
	}
	g_draw_phases.Mark(DrawPhaseTimer::Targets);

	if (state.color_count == 0 && !state.depth_info.image_id && !state.ps_active) {
		LogFramebufferSkip(draw.Name(), state.color_info[0], state.depth_info, buffer,
		                   draw.index_count, 0);
		return false;
	}

	return true;
}

template <typename RangeCache>
static PreparedIndexBuffer PrepareIndexBuffer(CommandBuffer&               buffer,
                                              const DrawIndexBufferSource& source,
                                              RangeCache&                  range_cache) {
	KYTY_PROFILER_FUNCTION();
	PreparedIndexBuffer prepared;
	if (source.size == 0) {
		return prepared;
	}
	prepared.type = source.type;
	if (source.host_data != nullptr) {
		auto& stream = buffer.GetContext().GetBufferCache().GetUtilityBuffer(MemoryUsage::Stream);
		prepared.offset = stream.Copy(source.host_data, source.size, 16);
		prepared.buffer = stream.Handle();
	} else if (VbIbCacheV2Enabled() || VbIbCacheEnabled()) {
		const bool v2      = VbIbCacheV2Enabled();
		auto&      cache   = buffer.GetContext().GetBufferCache();
		const auto map_gen = Libs::LibKernel::Memory::RangeMapGeneration() + 1u;
		const auto buf_set = cache.BufferSetGeneration();
		uint64_t   dirty_g = v2 ? cache.CpuDirtyGeneration() : 0u;
		const auto gc_tick = v2 ? cache.GcTick() + 1u : 0u;
		auto&      entry   = range_cache[VbIbCacheSlot(source.address, source.size,
		                                               range_cache.size() - 1u)];
		bool hit = false;
		if (entry.map_generation == map_gen &&
		    entry.address == source.address && entry.requested_size == source.size &&
		    entry.clamped_size == source.size && entry.handle != nullptr &&
		    (entry.buffer_set == buf_set ||
		     (v2 && cache.IsBufferAlive(entry.id, entry.address, entry.clamped_size) &&
		      ((entry.buffer_set = buf_set), true)))) {
			if (v2 && entry.cpu_dirty_gen == dirty_g && dirty_g != 0) {
				if (entry.lru_gc_tick != gc_tick) [[unlikely]] {
					cache.TouchBufferById(entry.id);
					entry.lru_gc_tick = gc_tick;
				}
				hit = true;
			} else {
				if (v2) {
					dirty_g = cache.CpuDirtyGeneration();
				}
				if (cache.KeepReadBinding(entry.id, entry.address, entry.clamped_size)) {
					if (v2) {
						entry.cpu_dirty_gen = dirty_g;
						entry.lru_gc_tick   = gc_tick;
					}
					hit = true;
				}
			}
		}
		if (hit) {
			prepared.buffer = entry.handle;
			prepared.offset = entry.offset;
		} else {
			const GtWhere::BufferPart place(GtWhere::BufferVertex); // KYTY_GT_WHERE
			if (place.On()) [[unlikely]] {
				GtWhere::Add(GtWhere::VertexMisses, 1u);
			}
			const auto id                   = cache.FindBuffer(source.address, source.size);
			const auto [buffer_ptr, offset] = cache.ObtainBuffer(source.address, source.size, false, false, id);
			prepared.buffer                 = buffer_ptr->Handle();
			prepared.offset                 = offset;
			if (cache.IsBufferHandle(id, prepared.buffer)) {
				entry.address        = source.address;
				entry.requested_size = source.size;
				entry.clamped_size   = source.size;
				entry.id             = id;
				entry.handle         = prepared.buffer;
				entry.offset         = offset;
				entry.map_generation = map_gen;
				entry.buffer_set     = cache.BufferSetGeneration();
				entry.cpu_dirty_gen  = 0;
				entry.lru_gc_tick    = gc_tick;
			}
		}
	} else {
		auto [buffer_ptr, offset] =
		    buffer.GetContext().GetBufferCache().ObtainBuffer(source.address, source.size, false);
		prepared.buffer = buffer_ptr->Handle();
		prepared.offset = offset;
	}
	prepared.size = source.size;
	return prepared;
}

static void CommitVertexBuffers(CommandBuffer& buffer, vk::CommandBuffer vk_buffer,
                                const PreparedVertexBuffers& prepared) {
	for (uint32_t i = 0; i < prepared.count; i++) {
		EXIT_IF(prepared.buffers[i] == nullptr);
	}
	if (prepared.count == 0) {
		return;
	}
	if ((VbIbCacheEnabled() || VbIbCacheV2Enabled()) && GraphicsStateFilterEnabled() &&
	    prepared.count <= CommandBuffer::GraphicsState {}.vb_buffers.size()) {
		auto& known = buffer.GetGraphicsState();
		if (known.vb_count == prepared.count &&
		    std::equal(prepared.buffers.begin(), prepared.buffers.begin() + prepared.count,
		               known.vb_buffers.begin()) &&
		    std::equal(prepared.offsets.begin(), prepared.offsets.begin() + prepared.count,
		               known.vb_offsets.begin()) &&
		    std::equal(prepared.sizes.begin(), prepared.sizes.begin() + prepared.count,
		               known.vb_sizes.begin())) {
			return;
		}
		known.vb_count = prepared.count;
		std::copy_n(prepared.buffers.begin(), prepared.count, known.vb_buffers.begin());
		std::copy_n(prepared.offsets.begin(), prepared.count, known.vb_offsets.begin());
		std::copy_n(prepared.sizes.begin(), prepared.count, known.vb_sizes.begin());
	}
	// Guest descriptor bounds must survive allocation merging in the cache.
	vk_buffer.bindVertexBuffers2(0, prepared.count, prepared.buffers.data(),
	                             prepared.offsets.data(), prepared.sizes.data(), nullptr);
}

static void CommitIndexBuffer(CommandBuffer& buffer, vk::CommandBuffer vk_buffer,
                              const PreparedIndexBuffer& prepared) {
	if (prepared.buffer == nullptr) {
		return;
	}
	// Before the early return: another draw may read more indices from the same start.
	buffer.GetContext().GetCommandScheduler().AsyncCheck(prepared.buffer, prepared.offset, prepared.size,
	                                                     false, "index");
	if ((VbIbCacheEnabled() || VbIbCacheV2Enabled()) && GraphicsStateFilterEnabled()) {
		auto& known = buffer.GetGraphicsState();
		if (known.ib_buffer == prepared.buffer && known.ib_offset == prepared.offset &&
		    known.ib_type == prepared.type) {
			return;
		}
		known.ib_buffer = prepared.buffer;
		known.ib_offset = prepared.offset;
		known.ib_type   = prepared.type;
	}
	vk_buffer.bindIndexBuffer(prepared.buffer, prepared.offset, prepared.type);
}

// Whether a stage stores to buffers or writes storage images: data later work may read. Buffer
// atomics alone do not count. They are counters and feedback, such as the per-object maximum
// Astro Bot's geometry shaders record, which a skipped draw only leaves out for a few frames.
static bool StoresData(const ShaderStageRuntime& runtime) {
	const auto& info = runtime.program->info;
	return std::ranges::any_of(info.buffers, [](const auto& buffer) { return buffer.stored; }) ||
	       std::ranges::any_of(info.images, [](const auto& image) { return image.written; });
}

static void LogDrawStateIfNeeded(const CommandBuffer& buffer, const DrawCallInfo& draw,
	                             const DrawRenderState& state, uint32_t index_type_and_size,
                                 const void* index_addr) {
	if (!graphics_debug_dump_enabled()) {
		return;
	}

	if (!draw.IsIndexed() && !Prospero::IsRectList(buffer.GetUserConfig().GetPrimType())) {
		return;
	}

	if (state.ps_active) {
		LogDrawTargetState(draw.Name(), state.color_info[0], state.depth_info, buffer,
		                   state.PsInputInfo(), draw.index_count, 0);
	}
	LogDrawInputState(buffer, state.color_info[0], state.VertexInfo(0), index_type_and_size,
	                  draw.index_count, index_addr);
}

// Returns how many draw commands it has recorded.
static uint32_t EmitDrawPrimitives(const HW::UserConfig& ucfg, vk::CommandBuffer vk_buffer,
                                   const DrawCallInfo& draw, const DrawEmitInfo& emit, uint64_t vertex_hash) {
	const uint32_t instances = Crowd::Instances(vertex_hash, draw.instance_count);
	switch (ucfg.GetPrimType()) {
		case Prospero::PrimitiveType::kPointList:
		case Prospero::PrimitiveType::kLineList:
		case Prospero::PrimitiveType::kLineStrip:
		case Prospero::PrimitiveType::kTriList:
		case Prospero::PrimitiveType::kTriFan:
		case Prospero::PrimitiveType::kTriStrip:
		case Prospero::PrimitiveType::kRectList:
		case Prospero::PrimitiveType::kPolygon:
		case Prospero::PrimitiveType::kRectListLegacy:
		case Prospero::PrimitiveType::kPatch:
			if (draw.IsIndexed()) {
				vk_buffer.drawIndexed(draw.index_count, instances, 0, emit.vertex_offset,
				                      emit.first_instance);
			} else {
				vk_buffer.draw(draw.index_count, instances, emit.first_vertex,
				               emit.first_instance);
			}
			return 1;
		case Prospero::PrimitiveType::kQuadListLegacy:
			EXIT_NOT_IMPLEMENTED((draw.index_count & 0x3u) != 0);
			for (uint32_t i = 0; i < draw.index_count; i += 4) {
				if (draw.IsIndexed()) {
					vk_buffer.drawIndexed(4, instances, i, emit.vertex_offset,
					                      emit.first_instance);
				} else {
					vk_buffer.draw(4, instances, i + emit.first_vertex,
					               emit.first_instance);
				}
			}
			return draw.index_count / 4u;
		default: EXIT("unknown primitive type: %u\n", static_cast<uint32_t>(ucfg.GetPrimType()));
	}
	return 0;
}

// KYTY_GT_WHERE: a draw that was just recorded, for the frame that is taken apart. Everything is at hand: nothing is looked up.
[[gnu::noinline]] static void TakeFrameDraw(CommandBuffer& buffer, const DrawCallInfo& draw, const DrawRenderState& state,
                                             const RenderState& rendering, const RenderDepthInfo& depth,
                                             vk::Pipeline pipeline, uint64_t index_address) {
	using PassCensus::Detail::HandleBits;
	const auto& vertex = state.VertexInfo(0);
	const auto& known  = buffer.GetGraphicsState();
	FrameCensus::Draw noted {.vertex    = vertex.stage.program->shader_hash,
	                         .pixel     = state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0,
	                         .pipeline  = HandleBits(pipeline),
	                         .depth     = HandleBits(rendering.depth_stencil_attachment.image_view),
	                         .index     = draw.IsIndexed() ? index_address : 0,
	                         .indices   = draw.index_count,
	                         .instances = draw.instance_count,
	                         .width     = rendering.width,
	                         .height    = rendering.height};
	if (known.viewport_count != 0) {
		// (Vulkan's height is below 0 where the picture is upside down: its y is the lower edge then.)
		const auto& view = known.viewports[0];
		const auto  whole = [](float value) { return static_cast<uint32_t>(std::clamp(std::lround(value), 0l, 65535l)); };
		noted.view_x      = whole(std::min(view.x, view.x + view.width));
		noted.view_y      = whole(std::min(view.y, view.y + view.height));
		noted.view_width  = whole(std::fabs(view.width));
		noted.view_height = whole(std::fabs(view.height));
	}
	noted.tested   = noted.depth != 0 && (depth.depth_test_enable || depth.depth_write_enable || depth.stencil_test_enable);
	noted.indirect = draw.indirect_args != 0;
	noted.clear    = noted.depth != 0 && rendering.depth_stencil_attachment.depth_clear;
	std::array<uint64_t, RENDER_COLOR_ATTACHMENTS_MAX>   colors;
	std::array<uint64_t, ShaderVertexInputInfo::RES_MAX> buffers;
	uint32_t                                             color_count = 0, buffer_count = 0;
	for (uint32_t i = 0; i < rendering.num_color_attachments && i < colors.size(); i++) {
		if (const auto view = HandleBits(rendering.color_attachments[i].image_view); view != 0) {
			colors[color_count++] = view;
		}
	}
	for (int i = 0; i < vertex.buffers_num && i < ShaderVertexInputInfo::RES_MAX; i++) {
		if (vertex.buffers[i].addr != 0) {
			buffers[buffer_count++] = vertex.buffers[i].addr;
		}
	}
	NoteFrameDraw(noted, {colors.data(), color_count}, {buffers.data(), buffer_count});
}

// KYTY_DEBUG_IMAGE_USERS=<guest address, hex> prints, every 5 s, each kind of draw that binds an
// image over that address: the pixel and vertex shaders, how the image is bound (texture,
// storage, color or depth target, with the stage and slot), and its format, size and view. It
// finds the shaders reading a given surface and whether a draw also renders to it.
static uint64_t ImageUsersAddress() {
	static const uint64_t address = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_IMAGE_USERS");
		return text != nullptr ? std::strtoull(text, nullptr, 16) : uint64_t {0};
	}();
	return address;
}

// KYTY_DEBUG_IMAGE_USERS_SHADER=<hash>[,<hash>...]: every image and buffer binding of the draws
// and dispatches with one of these pixel, vertex or compute shaders is listed too, whatever its
// address.
static const std::vector<uint64_t>& ImageUsersShaders() {
	static const std::vector<uint64_t> shaders = [] {
		std::vector<uint64_t> list;
		const char*           text = KYTY_GETENV("KYTY_DEBUG_IMAGE_USERS_SHADER");
		while (text != nullptr && *text != '\0') {
			char* end = nullptr;
			list.push_back(std::strtoull(text, &end, 16));
			text = (end != nullptr && *end == ',') ? end + 1 : nullptr;
		}
		return list;
	}();
	return shaders;
}

bool ImageUsersEnabled() {
	static const bool flight_passes = KYTY_GETENV("KYTY_DEBUG_FLIGHT_RECORDER_SHADERS") != nullptr &&
	                                  FlightRecorderEnabled();
	return ImageUsersAddress() != 0 || !ImageUsersShaders().empty() || FramePassesRecording() || flight_passes;
}

// KYTY_DEBUG_FRAME_PASSES (see debug.h): frames still to record, 0 while idle.
static uint32_t g_frame_passes_left = 0;
static uint64_t g_frame_pass_index  = 0;
static uint64_t g_frame_pass_repeats = 0;
static std::string g_frame_pass_previous;

bool FramePassesRecording() noexcept {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_FRAME_PASSES") != nullptr;
	return enabled && g_frame_passes_left != 0;
}

static void FlushFramePassRepeats() {
	if (g_frame_pass_repeats != 0) {
		std::printf("frame-pass   x%" PRIu64 " more\n", g_frame_pass_repeats);
		g_frame_pass_repeats = 0;
	}
	g_frame_pass_previous.clear();
}

void FramePassesFlip() noexcept {
	static const char* trigger = KYTY_GETENV("KYTY_DEBUG_FRAME_PASSES");
	if (trigger == nullptr) {
		return;
	}
	static const uint32_t count = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_FRAME_PASSES_COUNT");
		return text != nullptr ? std::max(1u, static_cast<uint32_t>(std::strtoul(text, nullptr, 10))) : 2u;
	}();
	static uint64_t flips = 0;
	flips++;
	if (g_frame_passes_left != 0) {
		FlushFramePassRepeats();
		g_frame_passes_left--;
		std::printf("frame-pass flip %" PRIu64 "%s\n", flips, g_frame_passes_left == 0 ? " end" : "");
		std::fflush(stdout);
		// KYTY_DEBUG_FRAME_PASSES_EXIT=1: the emulator ends once the recording is complete.
		static const bool exit_after = KYTY_GETENV("KYTY_DEBUG_FRAME_PASSES_EXIT") != nullptr;
		if (exit_after && g_frame_passes_left == 0) {
			std::printf("frame-pass: recording complete, exiting\n");
			std::fflush(stdout);
			std::fflush(stderr);
			std::_Exit(0);
		}
		return;
	}
	std::error_code error;
	if (flips % 15 != 0 || !std::filesystem::exists(trigger, error)) {
		return;
	}
	std::filesystem::remove(trigger, error);
	g_frame_passes_left = count;
	g_frame_pass_index  = 0;
	std::printf("frame-pass flip %" PRIu64 " begin\n", flips);
	std::fflush(stdout);
}

// One line per draw or dispatch while KYTY_DEBUG_FRAME_PASSES records: t = sampled texture,
// s = storage image (<stage>.<slot>), c = color target, d = depth target, smp = the guest sampler
// descriptor's four dwords, wb = a storage buffer the shader writes. An image is its guest request
// (address, host format, size, mips and layers of the view) and, if the cache image holding it
// differs, "in" that image; g1 = the cache image holds GPU-written contents.
static std::string FramePassLine(TextureCache& cache, std::span<PreparedBindings* const> stages,
                                 std::span<const RenderColorInfo> colors, const RenderDepthInfo* depth,
                                 uint64_t pixel_hash, uint64_t vertex_hash) {
	std::string line = depth == nullptr ? fmt::format("cs={:016x}", vertex_hash)
	                                    : fmt::format("ps={:016x} vs={:016x}", pixel_hash, vertex_hash);
	const auto image_text = [&](ImageId id, const TextureCache::ImageDesc& desc) {
		const auto& request = desc.info;
		const auto& view    = desc.view_info;
		std::string text = fmt::format("0x{:x} {} {}x{} m{}+{} l{}+{}", request.data.address,
		                               vk::to_string(request.pixel_format), request.extent.width,
		                               request.extent.height, view.base_level, view.level_count,
		                               view.base_layer, view.layer_count);
		if (view.min_lod != 0) {
			// The descriptor's minimum LOD clamp (texture streamers raise it for missing mips).
			text += fmt::format(" lod>={:.2f}", static_cast<float>(view.min_lod) / 256.0f);
		}
		if (!id) {
			return text + " none";
		}
		const auto& image = cache.GetImage(id);
		if (image.info.data.address != request.data.address ||
		    image.info.extent.width != request.extent.width ||
		    image.info.extent.height != request.extent.height ||
		    image.info.pixel_format != request.pixel_format) {
			text += fmt::format(" in 0x{:x} {} {}x{}", image.info.data.address,
			                    vk::to_string(image.info.pixel_format), image.info.extent.width,
			                    image.info.extent.height);
		}
		return text + fmt::format(" g{}", image.IsGpuModified() ? 1 : 0);
	};
	for (const auto* stage: stages) {
		const auto& program    = *stage->runtime->program;
		const auto  stage_type = static_cast<uint32_t>(program.stage);
		for (uint32_t i = 0; i < stage->images.size(); i++) {
			const auto& binding = stage->images[i];
			line += fmt::format(" | {}{}.{} {}",
			                    binding.desc.type == TextureCache::BindingType::Storage ? "s" : "t",
			                    stage_type, i, image_text(binding.image_id, binding.desc));
			// The descriptor's mip statistics counter (MIP_STATS_CNT_EN, dword 5 bit 25; id in dword 6).
			const auto& values = stage->runtime->resources->images;
			if (i < values.size() && values[i].dword_count >= 8 &&
			    ((values[i].dwords[5] >> 25u) & 1u) != 0) {
				line += fmt::format(" cnt={}", values[i].dwords[6] & 0xffu);
			}
			// KYTY_DEBUG_FRAME_PASSES_TSHARP=1: the descriptor's eight dwords too.
			static const bool tsharp = KYTY_GETENV("KYTY_DEBUG_FRAME_PASSES_TSHARP") != nullptr;
			if (tsharp && i < values.size()) {
				line += " [";
				for (uint32_t w = 0; w < values[i].dword_count; w++) {
					line += fmt::format("{}{:08x}", w == 0 ? "" : " ", values[i].dwords[w]);
				}
				line += "]";
			}
		}
		const auto& samplers = stage->runtime->resources->samplers;
		for (uint32_t i = 0; i < samplers.size(); i++) {
			const auto sampler = DecodeNativeDescriptor<ShaderSamplerResource>(samplers[i]);
			line += fmt::format(" | smp{}.{} {:08x} {:08x} {:08x} {:08x}", stage_type, i,
			                    sampler.fields[0], sampler.fields[1], sampler.fields[2],
			                    sampler.fields[3]);
		}
		const auto buffer_count = std::min(program.info.buffers.size(), stage->buffer_sources.size());
		for (uint32_t i = 0; i < buffer_count; i++) {
			const auto& source = stage->buffer_sources[i];
			if (program.info.buffers[i].written && source.size != 0) {
				line += fmt::format(" | wb{}.{} 0x{:x}+0x{:x}", stage_type, i, source.address,
				                    source.size);
			}
		}
	}
	for (const auto& color: colors) {
		line += fmt::format(" | c{} {}", color.target_slot, image_text(color.image_id, color.desc));
	}
	if (depth != nullptr && depth->image_id) {
		line += fmt::format(" | d test={} write={} {}", depth->depth_test_enable ? 1 : 0,
		                    depth->depth_write_enable ? 1 : 0, image_text(depth->image_id, depth->desc));
		// HTile base and size, stencil plane, and the clear the draw applies (clr = the draw's
		// DEPTH_CLEAR_ENABLE, load = a clear from it or from a consumed HTile fill).
		const auto& info = depth->desc.info;
		if (info.metadata.kind == ImageMetadataKind::Htile) {
			line += fmt::format(" htile=0x{:x}+0x{:x}", info.metadata.range.address,
			                    info.metadata.range.size);
		}
		if (info.HasStencil()) {
			line += fmt::format(" st=0x{:x}", info.stencil.address);
		}
		line += fmt::format(" clr={} load={} sclr={} sload={} sc={}", depth->depth_clear_enable ? 1 : 0,
		                    depth->depth_load_clear_enable ? 1 : 0,
		                    depth->stencil_clear_enable ? 1 : 0,
		                    depth->stencil_load_clear_enable ? 1 : 0,
		                    info.metadata.stencil_compressed ? 1 : 0);
	}
	return line;
}

static void NoteFramePass(TextureCache& cache, std::span<PreparedBindings* const> stages,
                          std::span<const RenderColorInfo> colors, const RenderDepthInfo* depth,
                          uint64_t pixel_hash, uint64_t vertex_hash) {
	auto line = FramePassLine(cache, stages, colors, depth, pixel_hash, vertex_hash);
	g_frame_pass_index++;
	if (line == g_frame_pass_previous) {
		g_frame_pass_repeats++;
		return;
	}
	FlushFramePassRepeats();
	std::printf("frame-pass %" PRIu64 " %s\n", g_frame_pass_index, line.c_str());
	g_frame_pass_previous = std::move(line);
}

namespace {

struct DrawResourceEntry {
	struct Target {
		uint64_t address = 0;
		uint32_t width   = 0;
		uint32_t height  = 0;
		uint64_t image   = 0; // VkImage
		uint64_t view    = 0; // VkImageView the rendering instance uses
		uint32_t format  = 0; // VkFormat
	};
	struct Written {
		char     kind    = '?'; // B buffer, I storage image
		uint64_t address = 0;
		uint64_t size    = 0;
		uint64_t handle  = 0; // VkBuffer or VkImage
		uint64_t view    = 0; // offset (buffer) or VkImageView (image)
		uint64_t range   = 0;
	};
	const char*             op     = nullptr; // NoteGpuOp's operation (null: a draw or dispatch)
	uint64_t                serial = 0;
	uint64_t                tick   = 0;
	uint64_t                mark   = 0; // GpuZones::g_checkpoint_next when noted: the draw's own mark follows
	uint64_t                pixel  = 0;
	uint64_t                vertex = 0;
	uint32_t                flags  = 0; // bit 0: some stage writes by address (BDA), bit 1: uses DMA
	uint32_t                colors = 0;
	std::array<Target, 8>   color {};
	bool                    has_depth = false;
	Target                  depth;
	uint32_t                written = 0;
	std::array<Written, 12> writes {};
};

constexpr uint32_t                        DrawResourceRingSize = 1024;
std::array<DrawResourceEntry, DrawResourceRingSize> g_draw_resources {};
std::atomic<uint64_t>                     g_draw_resources_count {0};

} // namespace

namespace {

// KYTY_DEBUG_ADDR_WRITERS=<item>[,<item>...]: prints every draw/dispatch whose written buffer or
// storage-image binding overlaps a watched range (shader hashes, range, tick), and once per shader
// the ones that write through raw addresses (they may write anywhere). An item is a hex address
// (a 1-byte range) or <cs hash>:<buffer index>: the first dispatch of that shader adds the guest
// range of that buffer binding (index as in KYTY_DEBUG_DISPATCH_BUFFERS) to the watch, so a game
// structure whose address changes per run is watched from its first use. Finds who fills a game
// structure the capture only shows already broken (the title cloth records).
struct AddrWatch {
	struct Arm {
		uint64_t hash   = 0;
		uint32_t buffer = 0;
	};
	std::vector<Arm>                           arms;
	std::vector<std::pair<uint64_t, uint64_t>> ranges; // [lo, hi)
	std::mutex                                 lock;
	bool                                       any = false;
};

AddrWatch& AddrWriters() {
	static AddrWatch       watch;
	static std::once_flag parsed;
	std::call_once(parsed, [] {
		auto& w = watch;
		for (const char* text = KYTY_GETENV("KYTY_DEBUG_ADDR_WRITERS"); text != nullptr && *text != '\0';) {
			char*      end   = nullptr;
			const auto value = std::strtoull(text, &end, 16);
			if (end == text) break;
			if (*end == ':') {
				const char* index = end + 1;
				w.arms.push_back({value, static_cast<uint32_t>(std::strtoul(index, &end, 10))});
			} else {
				w.ranges.emplace_back(value, value + 1);
			}
			text = *end == ',' ? end + 1 : end;
		}
		w.any = !w.arms.empty() || !w.ranges.empty();
	});
	return watch;
}

} // namespace

bool DrawResourcesEnabled() {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_DEVICE_FAULT") != nullptr || AddrWriters().any;
	return enabled;
}

void AddAddrWatchRange(uint64_t lo, uint64_t hi) {
	auto&            watch = AddrWriters();
	std::scoped_lock guard {watch.lock};
	for (const auto& range: watch.ranges) {
		if (range.first == lo && range.second == hi) {
			return;
		}
	}
	if (watch.ranges.size() < 64) {
		watch.ranges.emplace_back(lo, hi);
		watch.any = true;
		std::printf("addr-writer: watching [0x%016" PRIx64 ",0x%016" PRIx64 ")\n", lo, hi);
		std::fflush(stdout);
	}
}

void NoteAddrWatchUpload(uint64_t address, uint64_t size, const char* what) {
	auto& watch = AddrWriters();
	if (!watch.any) [[likely]] {
		return;
	}
	std::scoped_lock guard {watch.lock};
	static uint32_t  lines = 0;
	for (const auto& [lo, hi]: watch.ranges) {
		if (address < hi && lo < address + size && lines++ < 4000) {
			std::printf("addr-writer: [0x%016" PRIx64 ",0x%016" PRIx64 ") %s [0x%016" PRIx64
			            "+0x%llx] %s\n",
			            lo, hi, what, address, static_cast<unsigned long long>(size),
			            DrainStats::CurrentContext().c_str());
			std::fflush(stdout);
			return;
		}
	}
}

void NoteDrawResources(TextureCache& cache, std::span<PreparedBindings* const> stages,
                       std::span<const RenderColorInfo> colors, const RenderDepthInfo* depth,
                       const RenderState* rendering, uint64_t pixel_hash, uint64_t vertex_hash,
                       uint64_t tick) {
	const auto serial = g_draw_resources_count.load(std::memory_order_relaxed);
	auto&      entry  = g_draw_resources[serial % DrawResourceRingSize];
	entry             = {};
	entry.serial      = serial;
	entry.tick        = tick;
	entry.mark        = GpuZones::g_checkpoint_next.load(std::memory_order_relaxed);
	entry.pixel       = pixel_hash;
	entry.vertex      = vertex_hash;
	const auto target = [&](ImageId id, uint64_t address, vk::Extent2D extent, vk::ImageView view) {
		DrawResourceEntry::Target t;
		t.address = address;
		t.width   = extent.width;
		t.height  = extent.height;
		t.view    = reinterpret_cast<uint64_t>(static_cast<VkImageView>(view));
		if (const auto* image = cache.PeekImage(id); image != nullptr) {
			t.image  = reinterpret_cast<uint64_t>(static_cast<VkImage>(image->backing.image));
			t.format = static_cast<uint32_t>(image->info.pixel_format);
		}
		return t;
	};
	for (const auto& color: colors) {
		if (entry.colors < entry.color.size()) {
			const auto view = rendering != nullptr && color.target_slot < rendering->color_attachments.size()
			                      ? rendering->color_attachments[color.target_slot].image_view
			                      : vk::ImageView {};
			entry.color[entry.colors++] =
			    target(color.image_id, color.desc.info.data.address, color.Extent(), view);
		}
	}
	if (depth != nullptr && depth->image_id) {
		entry.has_depth = true;
		entry.depth     = target(depth->image_id, depth->desc.info.data.address,
		                         {depth->desc.info.extent.width, depth->desc.info.extent.height},
		                         rendering != nullptr ? rendering->depth_stencil_attachment.image_view
		                                              : vk::ImageView {});
	}
	for (const auto* stage: stages) {
		if (stage == nullptr || stage->runtime == nullptr || stage->runtime->program == nullptr) {
			continue;
		}
		const auto& program = *stage->runtime->program;
		entry.flags |= (program.has_address_writes ? 1u : 0u) | (program.info.uses_dma ? 2u : 0u);
		const auto buffers = std::min(program.info.buffers.size(),
		                              std::min(stage->buffers.size(), stage->buffer_sources.size()));
		for (size_t i = 0; i < buffers && entry.written < entry.writes.size(); i++) {
			if (!program.info.buffers[i].written) {
				continue;
			}
			const auto& info = stage->buffers[i];
			entry.writes[entry.written++] = {'B',
			                                 stage->buffer_sources[i].address,
			                                 stage->buffer_sources[i].size,
			                                 reinterpret_cast<uint64_t>(static_cast<VkBuffer>(info.buffer)),
			                                 info.offset,
			                                 info.range};
		}
		for (const auto& binding: stage->images) {
			if (binding.desc.type != TextureCache::BindingType::Storage ||
			    entry.written >= entry.writes.size()) {
				continue;
			}
			const auto* image = cache.PeekImage(binding.image_id);
			entry.writes[entry.written++] = {
			    'I', binding.desc.info.data.address, binding.desc.info.data.size,
			    image != nullptr ? reinterpret_cast<uint64_t>(static_cast<VkImage>(image->backing.image)) : 0,
			    reinterpret_cast<uint64_t>(static_cast<VkImageView>(binding.image_view)), 0};
		}
	}
	g_draw_resources_count.store(serial + 1, std::memory_order_release);
	if (auto& watch = AddrWriters(); watch.any) [[unlikely]] {
		std::scoped_lock watch_guard {watch.lock};
		// Arm: the first dispatch of an armed shader adds its buffer binding's guest range.
		for (auto& arm: watch.arms) {
			if (arm.hash == 0 || pixel_hash != 0 || vertex_hash != arm.hash) {
				continue;
			}
			for (const auto* stage: stages) {
				if (stage != nullptr && arm.buffer < stage->buffer_sources.size() &&
				    stage->buffer_sources[arm.buffer].size != 0) {
					// Every distinct range of the shader (one per cloth object), up to 64 ranges.
					const auto& source = stage->buffer_sources[arm.buffer];
					const std::pair<uint64_t, uint64_t> range {source.address, source.address + source.size};
					// KYTY_DEBUG_ADDR_WRITERS_NAN=1: per dispatch of the armed shader (first 40 per
					// range), the NaN/Inf dwords in the guest copy of the range (what the game's
					// CPU wrote plus downloaded GPU results), to tell a bad upload from bad data.
					static const bool nan_scan = KYTY_GETENV("KYTY_DEBUG_ADDR_WRITERS_NAN") != nullptr;
					if (nan_scan && source.size <= (1u << 20u)) {
						static std::vector<std::pair<uint64_t, uint32_t>> scans;
						auto it = std::find_if(scans.begin(), scans.end(),
						                       [&](const auto& s) { return s.first == source.address; });
						if (it == scans.end()) {
							scans.emplace_back(source.address, 0u);
							it = scans.end() - 1;
						}
						if (it->second++ < 40) {
							std::vector<uint32_t> words(source.size / 4);
							if (Libs::LibKernel::Memory::TryReadBacking(source.address, words.data(),
							                                            words.size() * 4)) {
								uint32_t nan = 0, fill = 0, first = UINT32_MAX;
								for (uint32_t i = 0; i < words.size(); i++) {
									if ((words[i] & 0x7f800000u) == 0x7f800000u) {
										nan++;
										fill += words[i] == 0x7fffffffu ? 1u : 0u;
										first = std::min(first, i);
									}
								}
								std::printf("addr-writer: guest-scan cs=%016llx buffer %u [0x%016" PRIx64
								            "+0x%llx] dispatch #%u tick=%llu nan=%u (0x7fffffff %u) first=%d\n",
								            static_cast<unsigned long long>(arm.hash), arm.buffer, source.address,
								            static_cast<unsigned long long>(source.size), it->second,
								            static_cast<unsigned long long>(tick), nan, fill,
								            first == UINT32_MAX ? -1 : static_cast<int>(first));
								std::fflush(stdout);
							}
						}
					}
					if (watch.ranges.size() < 64 &&
					    std::find(watch.ranges.begin(), watch.ranges.end(), range) == watch.ranges.end()) {
						watch.ranges.push_back(range);
						std::printf("addr-writer: armed cs=%016llx buffer %u -> [0x%016" PRIx64
						            "+0x%llx] tick=%llu\n",
						            static_cast<unsigned long long>(arm.hash), arm.buffer, source.address,
						            static_cast<unsigned long long>(source.size),
						            static_cast<unsigned long long>(tick));
						std::fflush(stdout);
						// KYTY_DEBUG_ADDR_WRITERS_RD=<n> (with --rd): a range armed in a later scene
						// (more than 1000 ticks after the first arming) requests a RenderDoc capture
						// at the n-th such scene, so the capture shows the frame after the structure
						// was (re)created.
						static uint64_t first_tick = tick; (void)first_tick;
						static int      want       = [] {
							const char* text = KYTY_GETENV("KYTY_DEBUG_ADDR_WRITERS_RD");
							return text != nullptr ? std::atoi(text) : 0;
						}();
						static uint64_t scene_tick = 0;
						if (want > 0 && (scene_tick == 0 || tick > scene_tick + 1000)) { // n = n-th scene with new ranges (1 = first)
							scene_tick = tick;
							if (--want == 0) {
								std::printf("addr-writer: requesting a RenderDoc capture at tick %llu\n",
								            static_cast<unsigned long long>(tick));
								std::fflush(stdout);
								RenderDocRequestCapture();
							}
						}
					}
					break;
				}
			}
		}
		// The same (shader, range) pair is printed 3 times, then only counted.
		static std::vector<std::pair<uint64_t, uint32_t>> printed;
		static uint32_t                                   lines = 0;
		for (uint32_t i = 0; i < entry.written; i++) {
			const auto& w = entry.writes[i];
			for (const auto& [lo, hi]: watch.ranges) {
				if (w.address >= hi || lo >= w.address + w.size) {
					continue;
				}
				const auto key = vertex_hash ^ (pixel_hash << 1u) ^ (w.address << 7u) ^ w.size;
				auto found = std::find_if(printed.begin(), printed.end(),
				                          [&](const auto& p) { return p.first == key; });
				if (found == printed.end()) {
					printed.emplace_back(key, 0u);
					found = printed.end() - 1;
				}
				if (++found->second <= 3 && lines++ < 6000) {
					std::printf("addr-writer: [0x%016" PRIx64 ",0x%016" PRIx64 ") tick=%llu ps=%016llx "
					            "vs/cs=%016llx write-%c [0x%016" PRIx64 "+0x%llx] n=%u\n",
					            lo, hi, static_cast<unsigned long long>(tick),
					            static_cast<unsigned long long>(pixel_hash),
					            static_cast<unsigned long long>(vertex_hash), w.kind, w.address,
					            static_cast<unsigned long long>(w.size), found->second);
					std::fflush(stdout);
				}
				break;
			}
		}
		if ((entry.flags & 1u) != 0) {
			static std::mutex            seen_lock;
			static std::vector<uint64_t> seen;
			std::scoped_lock             guard {seen_lock};
			const auto                   key = vertex_hash ^ (pixel_hash << 1u);
			if (seen.size() < 256 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
				seen.push_back(key);
				std::printf("addr-writer: raw-address writes by ps=%016llx vs/cs=%016llx tick=%llu\n",
				            static_cast<unsigned long long>(pixel_hash),
				            static_cast<unsigned long long>(vertex_hash),
				            static_cast<unsigned long long>(tick));
				std::fflush(stdout);
			}
		}
	}

	// Every view the draw uses must be one its image created (Image::views): a view of an image
	// deleted earlier makes the GPU write into freed memory (the title, 2026-10-19: WriteInvalid in
	// memory unbound ~1600 checkpoints before the draw). Reported at once, up to 64 lines.
	static uint32_t reported = 0;
	const auto      check    = [&](const char* kind, uint32_t slot, ImageId id, uint64_t address,
                             vk::ImageView view) {
		if (!view || reported >= 64) {
			return;
		}
		const auto* image = cache.PeekImage(id);
		const bool  owned = image != nullptr &&
		                   std::ranges::find(image->views, view, &CachedImageView::view) != image->views.end();
		if (!owned) {
			reported++;
			std::printf("view-owner mismatch: %s slot %u guest=0x%016llx image=0x%llx view=0x%llx ps=%016llx "
			            "vs/cs=%016llx tick=%llu mark=%llu\n",
			            kind, slot, static_cast<unsigned long long>(address),
			            image != nullptr ? reinterpret_cast<unsigned long long>(static_cast<VkImage>(image->backing.image)) : 0ull,
			            reinterpret_cast<unsigned long long>(static_cast<VkImageView>(view)),
			            static_cast<unsigned long long>(pixel_hash), static_cast<unsigned long long>(vertex_hash),
			            static_cast<unsigned long long>(tick), static_cast<unsigned long long>(entry.mark));
			std::fflush(stdout);
		}
	};
	if (rendering != nullptr) {
		for (const auto& color: colors) {
			if (color.target_slot < rendering->color_attachments.size()) {
				check("color", color.target_slot, color.image_id, color.desc.info.data.address,
				      rendering->color_attachments[color.target_slot].image_view);
			}
		}
		if (depth != nullptr && depth->image_id) {
			check("depth", 0, depth->image_id, depth->desc.info.data.address,
			      rendering->depth_stencil_attachment.image_view);
		}
	}
	for (const auto* stage: stages) {
		if (stage == nullptr) {
			continue;
		}
		for (uint32_t i = 0; i < stage->images.size(); i++) {
			const auto& binding = stage->images[i];
			check(binding.desc.type == TextureCache::BindingType::Storage ? "storage" : "texture", i,
			      binding.image_id, binding.desc.info.data.address, binding.image_view);
			for (const auto mip: binding.mip_views) {
				check("mip", i, binding.image_id, binding.desc.info.data.address, mip);
			}
		}
	}
}

void NoteGpuOp(const char* what, uint64_t key, uint64_t handle0, uint64_t offset0, uint64_t size0,
               uint64_t handle1, uint64_t offset1, uint64_t size1) {
	const auto serial = g_draw_resources_count.load(std::memory_order_relaxed);
	auto&      entry  = g_draw_resources[serial % DrawResourceRingSize];
	entry             = {};
	entry.op          = what;
	entry.serial      = serial;
	entry.mark        = GpuZones::g_checkpoint_next.load(std::memory_order_relaxed);
	entry.written     = 2;
	entry.writes[0]   = {'0', key, size0, handle0, offset0, size0};
	entry.writes[1]   = {'1', key, size1, handle1, offset1, size1};
	g_draw_resources_count.store(serial + 1, std::memory_order_release);
	static uint32_t reported = 0;
	for (const auto handle: {handle0, handle1}) {
		if (handle != 0 && HandleRegistry::IsDead(handle) && reported < 64) {
			reported++;
			std::printf("gpu-op on destroyed handle: %s key=0x%016llx mark=%llu\n", what,
			            static_cast<unsigned long long>(key), static_cast<unsigned long long>(entry.mark));
			HandleRegistry::Describe(handle, "gpu-op on destroyed handle:  ");
		}
	}
}

void ReportRecentDrawResources() {
	const auto count = g_draw_resources_count.load(std::memory_order_acquire);
	const auto first = count > DrawResourceRingSize ? count - DrawResourceRingSize : 0;
	// With the checkpoint the GPU stopped at (KYTY_DEBUG_GPU_CHECKPOINTS): the entries around it.
	const auto top = GpuZones::g_fault_top_checkpoint.load(std::memory_order_relaxed);
	std::printf("device-fault-draws: %llu draws/dispatches in the ring, top-of-pipe checkpoint %llu\n",
	            static_cast<unsigned long long>(count - first), static_cast<unsigned long long>(top));
	for (auto n = first; n < count; n++) {
		const auto& e = g_draw_resources[n % DrawResourceRingSize];
		if (top != 0 ? (e.mark + 16 < top || e.mark > top + 4) : n + 32 < count) {
			continue;
		}
		if (e.op != nullptr) {
			// A copy-engine or emulator operation (NoteGpuOp): its objects, alive or destroyed now.
			std::printf("device-fault-draw: #%llu mark=%llu op=%s key=0x%016llx\n",
			            static_cast<unsigned long long>(e.serial), static_cast<unsigned long long>(e.mark), e.op,
			            static_cast<unsigned long long>(e.writes[0].address));
			for (uint32_t i = 0; i < e.written; i++) {
				const auto& w = e.writes[i];
				if (w.handle == 0) {
					continue;
				}
				char prefix[96] = {};
				std::snprintf(prefix, sizeof(prefix), "device-fault-draw:   object%u offset=0x%llx size=0x%llx", i,
				              static_cast<unsigned long long>(w.view), static_cast<unsigned long long>(w.range));
				HandleRegistry::Describe(w.handle, prefix);
			}
			continue;
		}
		std::printf("device-fault-draw: #%llu mark=%llu tick=%llu ps=%016llx vs/cs=%016llx bda_writes=%u dma=%u\n",
		            static_cast<unsigned long long>(e.serial), static_cast<unsigned long long>(e.mark),
		            static_cast<unsigned long long>(e.tick),
		            static_cast<unsigned long long>(e.pixel), static_cast<unsigned long long>(e.vertex),
		            e.flags & 1u, (e.flags >> 1u) & 1u);
		const auto print_target = [](const char* name, uint32_t index, const DrawResourceEntry::Target& t) {
			std::printf("device-fault-draw:   %s%u guest=0x%016llx %ux%u vkformat=%u image=0x%llx view=0x%llx\n",
			            name, index, static_cast<unsigned long long>(t.address), t.width, t.height,
			            t.format, static_cast<unsigned long long>(t.image),
			            static_cast<unsigned long long>(t.view));
		};
		for (uint32_t i = 0; i < e.colors; i++) {
			print_target("color", i, e.color[i]);
		}
		if (e.has_depth) {
			print_target("depth", 0, e.depth);
		}
		for (uint32_t i = 0; i < e.written; i++) {
			const auto& w = e.writes[i];
			std::printf("device-fault-draw:   write-%c guest=0x%016llx size=0x%llx handle=0x%llx "
			            "offset/view=0x%llx range=0x%llx\n",
			            w.kind, static_cast<unsigned long long>(w.address),
			            static_cast<unsigned long long>(w.size), static_cast<unsigned long long>(w.handle),
			            static_cast<unsigned long long>(w.view), static_cast<unsigned long long>(w.range));
		}
	}
	std::fflush(stdout);
}

void NoteImageUsers(TextureCache& cache, std::span<PreparedBindings* const> stages,
                    std::span<const RenderColorInfo> colors, const RenderDepthInfo* depth,
                    uint64_t pixel_hash, uint64_t vertex_hash) {
	if (FlightRecorderWatches(pixel_hash, vertex_hash)) {
		FlightRecord("pass %s", FramePassLine(cache, stages, colors, depth, pixel_hash, vertex_hash).c_str());
	}
	if (FramePassesRecording()) {
		NoteFramePass(cache, stages, colors, depth, pixel_hash, vertex_hash);
	}
	if (ImageUsersAddress() == 0 && ImageUsersShaders().empty()) {
		return;
	}
	static std::map<std::string, uint64_t> counts;
	static auto window_start = std::chrono::steady_clock::now();
	const auto  address      = ImageUsersAddress();
	const auto& shaders      = ImageUsersShaders();
	// KYTY_DEBUG_IMAGE_USERS_VERTEX=1 lists every draw whose vertex-side stages sample images too:
	// rare, and how foliage and water read interaction or displacement maps.
	static const bool vertex_images = KYTY_GETENV("KYTY_DEBUG_IMAGE_USERS_VERTEX") != nullptr;
	const bool        reads_in_vertex =
	    vertex_images && pixel_hash != 0 && std::ranges::any_of(stages, [](const PreparedBindings* stage) {
		    return stage->runtime->program->stage != ShaderType::Pixel && !stage->images.empty();
	    });
	const bool every = reads_in_vertex || std::ranges::find(shaders, pixel_hash) != shaders.end() ||
	                   std::ranges::find(shaders, vertex_hash) != shaders.end();
	// KYTY_DEBUG_IMAGE_USERS_TRACE=1 also prints each draw's or dispatch's uses in order, one line
	// per call, with a run of identical calls collapsed into a count: the order of the passes
	// sharing the surface (image-churn lines from the texture cache interleave).
	static const bool trace = KYTY_GETENV("KYTY_DEBUG_IMAGE_USERS_TRACE") != nullptr;
	static std::string previous_call;
	static uint64_t    repeats = 0;
	std::string        call;
	// The binding's guest request (desc.info) and the cache image it resolved to (id), which can
	// be a larger image holding the request.
	const auto note = [&](const char* role, uint32_t stage, uint32_t slot, ImageId id,
	                      const TextureCache::ImageDesc& desc, const char* extra) {
		if (!id) {
			return;
		}
		const auto& image     = cache.GetImage(id);
		const auto& request   = desc.info.data;
		const bool  requested = address >= request.address && address < request.End();
		if (!every && !requested &&
		    (address < image.info.data.address || address >= image.info.data.End())) {
			return;
		}
		const auto& view = desc.view_info;
		call += fmt::format(" | {} {}/{} {} {}x{}", role, stage, slot,
		                    vk::to_string(image.info.pixel_format), desc.info.extent.width,
		                    desc.info.extent.height);
		counts[fmt::format("ps={:016x} vs={:016x} {} stage={} slot={}{} req=0x{:x}+0x{:x} {} "
		                   "guest_fmt={} tile={} {}x{} view={}+{} layers {}+{} -> image=0x{:x}+0x{:x} {} "
		                   "tile={} {}x{} cpu_dirty={} buf_mod={} gpu_mod={}",
		                   pixel_hash, vertex_hash, role, stage, slot, extra, request.address,
		                   request.size, vk::to_string(desc.info.pixel_format),
		                   static_cast<uint32_t>(desc.info.guest_format),
		                   static_cast<uint32_t>(desc.info.tile_mode), desc.info.extent.width,
		                   desc.info.extent.height, view.base_level, view.level_count,
		                   view.base_layer, view.layer_count, image.info.data.address,
		                   image.info.data.size, vk::to_string(image.info.pixel_format),
		                   static_cast<uint32_t>(image.info.tile_mode), image.info.extent.width,
		                   image.info.extent.height, image.IsCpuDirty() ? 1 : 0, image.IsBufferModified() ? 1 : 0,
		                   image.IsGpuModified() ? 1 : 0)]++;
	};
	for (const auto* stage: stages) {
		const auto& program    = *stage->runtime->program;
		const auto  stage_type = static_cast<uint32_t>(program.stage);
		// Storage buffers over the address: a written one makes the texture cache drop the GPU
		// contents of every image there (InvalidateMemoryFromGPU). The chosen shaders' other
		// buffers (mostly constant ranges, one line each) only with KYTY_DEBUG_IMAGE_USERS_BUFFERS=1.
		static const bool every_buffer = [] {
			const char* text = KYTY_GETENV("KYTY_DEBUG_IMAGE_USERS_BUFFERS");
			return text != nullptr && std::strcmp(text, "0") != 0;
		}();
		const auto buffer_count = std::min(program.info.buffers.size(), stage->buffer_sources.size());
		for (uint32_t i = 0; i < buffer_count; i++) {
			const auto& source = stage->buffer_sources[i];
			if (source.size != 0 &&
			    ((every && every_buffer) ||
			     (address >= source.address && address < source.address + source.size))) {
				const auto& resource = program.info.buffers[i];
				// The guest descriptor's own range fields, next to the range bound for it.
				const auto descriptor =
				    i < stage->runtime->resources->buffers.size()
				        ? DecodeNativeDescriptor<ShaderBufferResource>(
				              stage->runtime->resources->buffers[i])
				        : ShaderBufferResource {};
				counts[fmt::format("ps={:016x} vs={:016x} buffer stage={} slot={} range=0x{:x}+0x{:x}"
				                   " written={} stored={} atomic={} stride={} records=0x{:x} oob={}"
				                   " swizzle={} fmt={}",
				                   pixel_hash, vertex_hash, stage_type, i, source.address, source.size,
				                   resource.written ? 1 : 0, resource.stored ? 1 : 0,
				                   resource.atomic ? 1 : 0, descriptor.Stride(), descriptor.NumRecords(),
				                   descriptor.OutOfBounds(), descriptor.SwizzleEnabled() ? 1 : 0,
				                   descriptor.RawFormat())]++;
			}
		}
		for (uint32_t i = 0; i < stage->images.size(); i++) {
			const auto& binding = stage->images[i];
			note(binding.desc.type == TextureCache::BindingType::Storage ? "storage" : "texture",
			     stage_type, i, binding.image_id, binding.desc, "");
		}
	}
	for (const auto& color: colors) {
		note("color", 0, color.target_slot, color.image_id, color.desc, "");
	}
	if (depth != nullptr) {
		const auto extra = fmt::format(
		    " test={} write={} clear={} load_clear={} htile={}", depth->depth_test_enable ? 1 : 0,
		    depth->depth_write_enable ? 1 : 0, depth->depth_clear_enable ? 1 : 0,
		    depth->depth_load_clear_enable ? 1 : 0,
		    depth->desc.info.metadata.kind == ImageMetadataKind::Htile ? 1 : 0);
		note("depth", 0, 0, depth->image_id, depth->desc, extra.c_str());
	}
	if (trace && !call.empty()) {
		call = fmt::format("ps={:016x} vs={:016x}{}", pixel_hash, vertex_hash, call);
		if (call == previous_call) {
			repeats++;
		} else {
			if (repeats != 0) {
				std::printf("image-trace   x%" PRIu64 " more\n", repeats);
			}
			std::printf("image-trace %s\n", call.c_str());
			previous_call = std::move(call);
			repeats       = 0;
		}
	}
	const auto now = std::chrono::steady_clock::now();
	if (now - window_start < std::chrono::seconds(5)) {
		return;
	}
	window_start = now;
	std::printf("image-users 0x%" PRIx64 ": %zu kinds\n", address, counts.size());
	for (const auto& [key, count]: counts) {
		std::printf("image-users   %6" PRIu64 " %s\n", count, key.c_str());
	}
	std::fflush(stdout);
	counts.clear();
}

// KYTY_DEBUG_MESH_RESTART=0 draws a mesh-emulated strip or fan with primitive restart as one
// draw, reading its restart markers as vertices, as before restart was handled there.
static bool MeshRestartSplitEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_MESH_RESTART");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

// Calls segment(first, count) for each run of the `count` guest indices at `address` between
// restart markers (all bits set, the only marker ResolvePrimitiveRestart leaves enabled), in order.
template <typename Segment>
static void ForEachRestartSegment(uint64_t address, uint32_t element_size, uint32_t count,
                                  Segment&& segment) {
	const auto scan = [&](const auto* indices) {
		using Index         = std::remove_cvref_t<decltype(*indices)>;
		constexpr auto mark = static_cast<Index>(~Index {0});
		uint32_t       first = 0;
		for (uint32_t i = 0; i < count; i++) {
			if (indices[i] == mark) {
				if (i > first) {
					segment(first, i - first);
				}
				first = i + 1;
			}
		}
		if (count > first) {
			segment(first, count - first);
		}
	};
	switch (element_size) {
		case 1: scan(reinterpret_cast<const uint8_t*>(address)); break;
		case 2: scan(reinterpret_cast<const uint16_t*>(address)); break;
		case 4: scan(reinterpret_cast<const uint32_t*>(address)); break;
		default: EXIT("unsupported index size for primitive restart: %u\n", element_size);
	}
}

// Whether a draw may read buffer bytes that pending writes changed: any buffer binding, vertex,
// index or argument range overlapping them, or a shader reading memory through addresses. Only
// atomics on both sides need no barrier: atomics on the same memory are coherent without one.
bool RenderExecutor::ReadsPendingWrites(std::span<PreparedBindings* const> stages,
                                        const ShaderVertexInputInfo&       vertex_input,
                                        const DrawIndexBufferSource&       index_source,
                                        const DrawCallInfo&                draw) const {
	const auto overlaps = [&](uint64_t begin, uint64_t size, bool atomic_only) {
		const auto end = begin + size;
		return std::ranges::any_of(m_pending_writes, [&](const PendingWrite& write) {
			return begin < write.end && write.begin < end && !(atomic_only && write.atomic_only);
		});
	};
	for (const auto* stage: stages) {
		const auto& program = *stage->runtime->program;
		if (program.info.uses_dma) {
			return true;
		}
		const auto count = std::min(program.info.buffers.size(), stage->buffer_sources.size());
		for (size_t i = 0; i < count; i++) {
			const auto& source   = stage->buffer_sources[i];
			const auto& resource = program.info.buffers[i];
			if (source.address != 0 && source.size != 0 &&
			    overlaps(source.address, source.size,
			             resource.atomic && !resource.stored && !resource.loaded)) {
				return true;
			}
		}
	}
	for (int i = 0; i < vertex_input.buffers_num; i++) {
		const auto& vertex = vertex_input.buffers[i];
		const auto  size   = VertexBufferDescriptorSize(i, vertex_input);
		if (vertex.addr != 0 && size != 0 && overlaps(vertex.addr, size, false)) {
			return true;
		}
	}
	return (index_source.address != 0 && index_source.size != 0 &&
	        overlaps(index_source.address, index_source.size, false)) ||
	       (draw.indirect_args != 0 &&
	        overlaps(draw.indirect_args, MeshIndirectArgs::ArgumentsSize, false));
}

// Adds the buffer ranges a draw's shaders write to the pending writes. Draws usually repeat the
// same few ranges, so an existing entry is reused.
void RenderExecutor::RecordPendingWrites(std::span<PreparedBindings* const> stages) {
	for (const auto* stage: stages) {
		const auto& program = *stage->runtime->program;
		const auto  count   = std::min(program.info.buffers.size(), stage->buffer_sources.size());
		for (size_t i = 0; i < count; i++) {
			const auto& source   = stage->buffer_sources[i];
			const auto& resource = program.info.buffers[i];
			if (!resource.written || source.address == 0 || source.size == 0) {
				continue;
			}
			const PendingWrite write {source.address, source.address + source.size,
			                          resource.atomic && !resource.stored};
			const auto same = std::ranges::find_if(m_pending_writes, [&](const PendingWrite& other) {
				return other.begin == write.begin && other.end == write.end;
			});
			if (same == m_pending_writes.end()) {
				ForkNote("shader write");
				m_pending_writes.push_back(write);
			} else {
				same->atomic_only = same->atomic_only && write.atomic_only;
			}
		}
	}
}

// KYTY_DEBUG_BIND_STATS: counts draws that write depth and no color, and their runs with the same
// pipeline, vertex program and depth target (see BindStats). Dispatches between draws do not end
// a run.
static void NoteDepthOnly(DrawRenderState& state, const void* pipeline) {
	auto&      stats = g_bind_stats;
	const auto end_run = [&] {
		const auto length = stats.run_length;
		const auto bucket = length < 2 ? 0 : length < 4 ? 1 : length < 8 ? 2 : length < 16 ? 3
		                                  : length < 64 ? 4 : 5;
		stats.run_draws[bucket] += length;
		stats.run_length = 0;
	};
	stats.draws++;
	if (state.color_count != 0 || !state.depth_info.image_id) {
		if (stats.run_length != 0) {
			stats.run_breaks[3]++;
			end_run();
		}
		return;
	}
	g_draw_phases.SetDepthOnly();
	stats.depth_draws++;
	stats.depth_no_ps += state.ps_active ? 0 : 1;
	stats.depth_ps_images +=
	    state.ps_active && !state.PsInputInfo().stage.program->info.images.empty() ? 1 : 0;
	bool vs_images = false;
	for (uint32_t i = 0; i < state.programs.VertexStageCount(); i++) {
		vs_images = vs_images || !state.VertexInfo(i).stage.program->info.images.empty();
	}
	stats.depth_vs_images += vs_images ? 1 : 0;
	const void*    program = state.VertexInfo(0).stage.program;
	const uint64_t target  = state.depth_info.desc.info.data.address;
	if (stats.run_length != 0 && stats.run_pipeline == pipeline && stats.run_program == program &&
	    stats.run_target == target) {
		stats.run_length++;
		return;
	}
	if (stats.run_length != 0) {
		stats.run_breaks[stats.run_pipeline != pipeline  ? 0
		                 : stats.run_program != program ? 1
		                                                : 2]++;
		end_run();
	}
	stats.run_length   = 1;
	stats.run_pipeline = pipeline;
	stats.run_program  = program;
	stats.run_target   = target;
}

// KYTY_DEBUG_CHAIN_STATS=1 (with KYTY_DEBUG_DRAW_PHASES): how many indexed draws follow the
// previous one without a context register write between them, and how many of those also keep
// its target images and programs: what a draw-state chain could reuse.
static bool ChainStatsEnabled() {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_CHAIN_STATS") != nullptr;
	return enabled;
}

// KYTY_DEBUG_CX_WRITES=1: the context registers written before indexed draws (see
// HW::ContextWriteLog), every 5 s for all draws and for depth-only ones: how many draws had a write
// since the previous draw, how many a write that changed a value, and the registers written most.
static std::vector<uint32_t> g_cx_writes_pending;

// A draw that ends early (not drawn) leaves its writes to the next one.
static void TakeContextWrites() {
	auto& log = HW::g_context_write_log;
	g_cx_writes_pending.insert(g_cx_writes_pending.end(), log.since_draw.begin(), log.since_draw.end());
	log.since_draw.clear();
}

static void NoteContextWrites(const DrawRenderState& state) {
	struct Totals {
		uint64_t                    draws = 0, written = 0, changed = 0;
		std::array<uint64_t, 0x400> writes {}, changes {};
	};
	static std::array<Totals, 2> totals;
	static auto                  start = std::chrono::steady_clock::now();
	const bool depth = state.color_count == 0 && static_cast<bool>(state.depth_info.image_id);
	for (auto* t: {&totals[0], depth ? &totals[1] : nullptr}) {
		if (t == nullptr) {
			continue;
		}
		t->draws++;
		bool                         any_changed = false;
		std::array<uint8_t, 0x400>   seen {};
		for (const auto entry: g_cx_writes_pending) {
			const auto offset  = entry & ~HW::ContextWriteLog::ChangedBit;
			const bool changed = (entry & HW::ContextWriteLog::ChangedBit) != 0;
			any_changed        = any_changed || changed;
			if ((seen[offset] & 1u) == 0) {
				t->writes[offset]++;
			}
			if (changed && (seen[offset] & 2u) == 0) {
				t->changes[offset]++;
			}
			seen[offset] |= static_cast<uint8_t>(1u | (changed ? 2u : 0u));
		}
		t->written += g_cx_writes_pending.empty() ? 0 : 1;
		t->changed += any_changed ? 1 : 0;
	}
	g_cx_writes_pending.clear();
	if (std::chrono::steady_clock::now() - start < std::chrono::seconds(5)) {
		return;
	}
	start = std::chrono::steady_clock::now();
	for (uint32_t kind = 0; kind < 2; kind++) {
		auto& t = totals[kind];
		if (t.draws == 0) {
			continue;
		}
		const auto share = [&](uint64_t n) {
			return 100.0 * static_cast<double>(n) / static_cast<double>(t.draws);
		};
		std::vector<uint32_t> order(0x400);
		for (uint32_t i = 0; i < 0x400; i++) {
			order[i] = i;
		}
		std::ranges::sort(order, [&](uint32_t a, uint32_t b) { return t.writes[a] > t.writes[b]; });
		std::string line = fmt::format("cx-writes {}: draws={} written%={:.1f} changed%={:.1f} | reg:written%/changed%",
		                               kind == 0 ? "all" : "depth", t.draws, share(t.written), share(t.changed));
		for (uint32_t i = 0; i < 14 && t.writes[order[i]] != 0; i++) {
			line += fmt::format(" {:03x}:{:.1f}/{:.1f}", order[i], share(t.writes[order[i]]),
			                    share(t.changes[order[i]]));
		}
		std::printf("%s\n", line.c_str());
		t = {};
	}
	std::fflush(stdout);
}

static void NoteChain(const DrawRenderState& state) {
	struct Chain {
		uint64_t writes = UINT64_MAX;
		std::array<ImageId, RENDER_COLOR_ATTACHMENTS_MAX> colors {};
		uint32_t color_count = 0;
		ImageId  depth;
		const void* vertex = nullptr;
		const void* pixel  = nullptr;
		uint64_t draws = 0, chained = 0, same_targets = 0, same_programs = 0, chained_same_targets = 0;
		std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
	};
	static Chain c;
	const bool chained = c.writes == ActiveCxWrites();
	bool       same_targets = c.color_count == state.color_count && c.depth == state.depth_info.image_id;
	for (uint32_t i = 0; same_targets && i < state.color_count; i++) {
		same_targets = c.colors[i] == state.color_info[i].image_id;
	}
	const void* vertex = state.VertexInfo(0).stage.program;
	const void* pixel  = state.ps_active ? state.PsInputInfo().stage.program : nullptr;
	c.draws++;
	c.chained += chained ? 1 : 0;
	c.same_targets += same_targets ? 1 : 0;
	c.chained_same_targets += chained && same_targets ? 1 : 0;
	c.same_programs += chained && vertex == c.vertex && pixel == c.pixel ? 1 : 0;
	c.writes      = ActiveCxWrites();
	c.color_count = state.color_count;
	for (uint32_t i = 0; i < state.color_count; i++) {
		c.colors[i] = state.color_info[i].image_id;
	}
	c.depth  = state.depth_info.image_id;
	c.vertex = vertex;
	c.pixel  = pixel;
	if (std::chrono::steady_clock::now() - c.start >= std::chrono::seconds(5)) {
		const auto share = [&](uint64_t n) { return 100.0 * static_cast<double>(n) / static_cast<double>(c.draws); };
		std::printf("chain-stats: draws=%" PRIu64 " no-cx-write%%=%.1f same-targets%%=%.1f "
		            "no-cx-write+same-targets%%=%.1f no-cx-write+same-programs%%=%.1f\n",
		            c.draws, share(c.chained), share(c.same_targets), share(c.chained_same_targets),
		            share(c.same_programs));
		std::fflush(stdout);
		c.draws = c.chained = c.same_targets = c.same_programs = c.chained_same_targets = 0;
		c.start = std::chrono::steady_clock::now();
	}
}

// KYTY_PIPELINE_CHAIN=0 looks every draw's pipeline up; KYTY_DEBUG_AB=pipechain alternates.
static bool PipelineChainEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_PIPELINE_CHAIN");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	static const bool ab = AbSelected("pipechain");
	return enabled && !(ab && AbFeatureOff());
}

// KYTY_VERIFY_PIPELINE_CHAIN=1: a draw that takes the chain's pipeline looks it up as well, which
// must find the same one.
static bool VerifyPipelineChain() {
	static const bool enabled = KYTY_GETENV("KYTY_VERIFY_PIPELINE_CHAIN") != nullptr;
	return enabled;
}

#if defined(_MSC_VER)
#define KYTY_DRAW_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define KYTY_DRAW_NOINLINE __attribute__((noinline))
#else
#define KYTY_DRAW_NOINLINE
#endif

// KYTY_DRAW_LEAN=1: test cheap pipeline-chain conditions first and compare while building.
static bool DrawLeanEnabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DRAW_LEAN");
		return text != nullptr && (std::strcmp(text, "1") == 0 || std::strcmp(text, "2") == 0);
	}();
	return enabled;
}
// KYTY_DRAW_LEAN=2: also keeps the pipelines of earlier draws (PipelineTableSize, by context and
// programs) instead of the last one's only.
static bool PipelineTableEnabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DRAW_LEAN");
		return text != nullptr && std::strcmp(text, "2") == 0;
	}();
	return enabled;
}

// Emits every word of PipelineChainKey in order; returns false on early stop or invalid binding.
template <typename EmitWord>
static bool EmitPipelineChainKey(const DrawRenderState& state, vk::PrimitiveTopology topology,
                                 bool primitive_restart_enable,
                                 vk::ImageAspectFlags feedback_aspects,
                                 Prospero::PrimitiveType prim_type, bool mesh_active,
                                 EmitWord&& emit_word) noexcept {
	const auto& programs = state.programs;
	for (const auto& program: programs.vertex) {
		if (!emit_word(program.id)) {
			return false;
		}
	}
	if (!emit_word(state.ps_active ? programs.pixel.id : 0)) {
		return false;
	}
	if (!emit_word(static_cast<uint64_t>(topology) | (uint64_t {primitive_restart_enable} << 8u) |
	               (uint64_t {static_cast<uint32_t>(feedback_aspects)} << 16u) |
	               (uint64_t {static_cast<uint32_t>(prim_type)} << 32u))) {
		return false;
	}
	if (state.ps_active) {
		const auto& ps = state.PsInputInfo();
		if (!emit_word(uint64_t {static_cast<uint32_t>(ps.alpha_blend_source)} |
		               (uint64_t {ps.ps_sample_shading} << 8u) |
		               (uint64_t {ps.ps_execute_on_noop} << 9u) | (uint64_t {1} << 10u))) {
			return false;
		}
	}
	if (!emit_word(state.color_count)) {
		return false;
	}
	for (uint32_t i = 0; i < state.color_count; i++) {
		const auto& color = state.color_info[i];
		if (!emit_word(uint64_t {color.target_slot} |
		               (uint64_t {static_cast<uint32_t>(color.desc.view_info.format)} << 8u) |
		               (uint64_t {color.export_mapping.packed} << 40u) |
		               (uint64_t {static_cast<bool>(color.image_id)} << 48u))) {
			return false;
		}
		if (!emit_word(color.desc.info.samples)) {
			return false;
		}
	}
	const auto& depth = state.depth_info;
	if (!emit_word(uint64_t {static_cast<bool>(depth.image_id)} |
	               (uint64_t {static_cast<uint32_t>(depth.desc.view_info.format)} << 8u) |
	               (uint64_t {depth.desc.info.samples} << 40u) |
	               (uint64_t {depth.depth_bounds_test_enable} << 48u))) {
		return false;
	}
	if (!emit_word(uint64_t {std::bit_cast<uint32_t>(depth.depth_min_bounds)} |
	               (uint64_t {std::bit_cast<uint32_t>(depth.depth_max_bounds)} << 32u))) {
		return false;
	}
	const auto& vertex = state.VertexInfo(0);
	if (!emit_word(uint64_t {mesh_active} |
	               (uint64_t {static_cast<uint32_t>(vertex.buffers_num)} << 8u) |
	               (uint64_t {static_cast<uint32_t>(vertex.resources_num)} << 32u))) {
		return false;
	}
	if (!mesh_active) {
		for (int b = 0; b < vertex.buffers_num; b++) {
			if (!emit_word(uint64_t {vertex.buffers[b].stride} |
			               (uint64_t {vertex.buffers[b].fetch_index != 0} << 32u))) {
				return false;
			}
		}
		for (int a = 0; a < vertex.resources_num; a++) {
			const auto binding = vertex.resources_dst[a].buffer_index;
			if (binding < 0 || binding >= vertex.buffers_num) {
				return false;
			}
			const auto offset = static_cast<uint32_t>(vertex.resources[a].Base48() -
			                                          vertex.buffers[binding].addr);
			if (!emit_word(uint64_t {offset} | (uint64_t {static_cast<uint32_t>(binding)} << 32u))) {
				return false;
			}
		}
	}
	return true;
}

// Out of line: only draws that look their pipeline up build a key.
template <typename Key>
KYTY_DRAW_NOINLINE static bool BuildPipelineChainKey(Key& key, const DrawRenderState& state,
                                                     vk::PrimitiveTopology   topology,
                                                     bool                    primitive_restart_enable,
                                                     vk::ImageAspectFlags    feedback_aspects,
                                                     Prospero::PrimitiveType prim_type,
                                                     bool                    mesh_active) noexcept {
	key.size   = 0;
	key.usable = true;
	key.usable = EmitPipelineChainKey(state, topology, primitive_restart_enable, feedback_aspects,
	                                  prim_type, mesh_active, [&](uint64_t word) noexcept -> bool {
		                                  key.Push(word);
		                                  return key.usable;
	                                  });
	return key.usable;
}

bool RenderExecutor::CopyDepthToColor(CommandBuffer& buffer, const DrawCallInfo& draw,
                                       const DrawEmitInfo& emit, DrawRenderState& state) {
	if (!buffer.GetRegisters().GetRenderControl().copy_depth_to_color) {
		return false;
	}
	const GtWhere::Part place(GtWhere::Targets); // KYTY_GT_WHERE
	auto& ucfg = buffer.GetUserConfig();
	const auto& hw = buffer.GetRegisters();
	auto& depth = state.depth_info;
	auto& color = state.color_info[0];
	EXIT_NOT_IMPLEMENTED(!m_context.GetGraphics().depth_color_copy_enabled ||
	                     !Prospero::IsRectList(ucfg.GetPrimType()) ||
	                     draw.IsIndexed() || draw.index_count != 3 || draw.instance_count != 1 ||
	                     emit.first_vertex != 0 || emit.first_instance != 0 ||
	                     state.color_count != 1 || color.target_slot != 0 || !depth.image_id ||
	                     color.desc.info.samples != 1 ||
	                     depth.desc.info.extent.width != color.Extent().width ||
	                     depth.desc.info.extent.height != color.Extent().height ||
	                     depth.desc.view_info.layer_count != 1 ||
	                     color.desc.view_info.layer_count != 1 ||
	                     hw.GetBlendControl(0).enable || state.PsInputInfo().ps_pixel_kill_enable ||
	                     state.PsInputInfo().ps_depth_export_enable ||
	                     state.PsInputInfo().ps_sample_mask_export_enable);
	vk::ImageAspectFlags feedback;
	const auto rendering = AcquireRenderTargets(buffer, &color, 1, depth, feedback);
	if (depth.depth_load_clear_enable) {
		buffer.BeginRendering(rendering);
	}
	auto& cache = m_context.GetTextureCache();
	auto& source = cache.GetImage(depth.image_id);
	auto& destination = cache.GetImage(color.image_id);
	EXIT_NOT_IMPLEMENTED((source.backing.format != vk::Format::eD32Sfloat &&
	                      source.backing.format != vk::Format::eD32SfloatS8Uint) ||
	                     destination.backing.format != vk::Format::eR32Sfloat);
	const auto rect = calc_final_scissor(hw.GetScreenViewport(), hw.GetScanModeControl(),
	                                    {rendering.width, rendering.height}, 0);
	if (rect.right > rect.left && rect.bottom > rect.top) {
		const vk::ImageCopy region {
		    {vk::ImageAspectFlagBits::eDepth, depth.desc.view_info.base_level,
		     depth.desc.view_info.base_layer, 1}, {rect.left, rect.top, 0},
		    {vk::ImageAspectFlagBits::eColor, color.desc.view_info.base_level,
		     color.desc.view_info.base_layer, 1}, {rect.left, rect.top, 0},
		    {static_cast<uint32_t>(rect.right - rect.left),
		     static_cast<uint32_t>(rect.bottom - rect.top), 1}};
		buffer.EndRendering();
		const auto command = buffer.Handle();
		source.Transit(vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferRead,
		               {}, command);
		destination.Transit(vk::ImageLayout::eTransferDstOptimal,
		                    vk::AccessFlagBits2::eTransferWrite, {}, command);
		command.copyImage(source.backing.image, vk::ImageLayout::eTransferSrcOptimal,
		                  destination.backing.image, vk::ImageLayout::eTransferDstOptimal,
		                  1, &region);
	}
	return true;
}

void RenderExecutor::PrepareTemplateTargets(CommandBuffer& buffer, const DrawTemplatePayload& payload) {
	auto& cache = m_context.GetTextureCache();
	// Keep render-target AcquireRenderTargets side effects: attachment_layout, attachment_access,
	// and Image::Transit barriers. Only end an active rendering instance when NeedsTransit()
	// is true so consecutive draws stay merged while no barrier is ever emitted inside a pass.
	constexpr auto kColorAccess =
	    vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite;
	for (uint32_t i = 0; i < payload.color_count; i++) {
		const auto& c   = payload.colors[i];
		auto&       img = cache.GetImage(c.image_id);
		img.Lane().attachment_layout = c.layout;
		img.Lane().attachment_access = kColorAccess;
		if (img.NeedsTransit(c.layout, kColorAccess, c.range)) {
			m_context.GetCommandScheduler().EndRendering();
			img.Transit(c.layout, kColorAccess, c.range, buffer.Handle());
		}
	}
	if (payload.has_depth) {
		auto&                       dimg = cache.GetImage(payload.depth_info.image_id);
		const auto&                 dv   = payload.depth_info.desc.view_info;
		const ImageSubresourceRange drange {dv.base_level, dv.level_count, dv.base_layer,
		                                    dv.layer_count};
		dimg.Lane().attachment_layout = payload.depth_layout;
		dimg.Lane().attachment_access = payload.depth_access;
		// As AcquireRenderTargets: another draw may have left its own value on the picture.
		auto clear_value = std::atomic_ref(dimg.htile_clear_value);
		if (clear_value.load(std::memory_order_relaxed) != payload.depth_info.depth_clear_value) {
			clear_value.store(payload.depth_info.depth_clear_value, std::memory_order_relaxed);
		}
		if (dimg.NeedsTransit(payload.depth_layout, payload.depth_access, drange)) {
			m_context.GetCommandScheduler().EndRendering();
			dimg.Transit(payload.depth_layout, payload.depth_access, drange, buffer.Handle());
		}
	}
	// Pending shader write barriers (conservative end-rendering if any earlier write is pending).
	if (!buffer.HasPendingShaderWrites()) {
		m_pending_writes.clear();
	} else if (!m_pending_writes.empty()) {
		m_context.GetCommandScheduler().EndRendering();
		m_pending_writes.clear();
	}
	if (DebugFullBarriers()) [[unlikely]] {
		m_context.GetCommandScheduler().EndRendering();
		RecordFullBarrier(buffer.Handle());
	}
}

void RenderExecutor::ExecutePreparedDraw(uint64_t submit_id, CommandBuffer& buffer,
                                         const DrawCallInfo& draw, DrawRenderState& state,
                                         vk::PrimitiveTopology topology, const DrawEmitInfo& emit,
                                         const DrawIndexBufferSource& index_source,
	                                     bool primitive_restart_enable) {
	struct Cold {
		KYTY_DRAW_NOINLINE static void ExecuteDrawTemplateHit(
		    RenderExecutor& self, uint64_t submit_id, CommandBuffer& buffer,
		    const DrawCallInfo& draw, DrawRenderState& state, const DrawEmitInfo& emit,
		    const DrawIndexBufferSource& index_source, const HW::UserConfig& ucfg) {
			auto& payload  = self.m_draw_template_payloads[self.m_draw_template_active.slot];
			auto& pipeline = *payload.pipeline;
			uint32_t recorded = 0; // draw commands

			PreparedVertexBuffers vertex_bindings;
			PreparedIndexBuffer   index_binding;
			if (VbIbCacheV2Enabled()) {
				if (self.m_vb_ib_cache_v2.empty()) [[unlikely]] {
					self.m_vb_ib_cache_v2.resize(2048);
				}
				AcquireVertexBuffers(buffer, state.VertexInfo(0), vertex_bindings, self.m_vb_ib_cache_v2);
				index_binding = PrepareIndexBuffer(buffer, index_source, self.m_vb_ib_cache_v2);
			} else {
				AcquireVertexBuffers(buffer, state.VertexInfo(0), vertex_bindings, self.m_vb_ib_cache);
				index_binding = PrepareIndexBuffer(buffer, index_source, self.m_vb_ib_cache);
			}
			g_draw_phases.Mark(DrawPhaseTimer::GraphicsBindings);

			const auto& rendering = payload.render_state;
			g_draw_phases.MarkThrough(DrawPhaseTimer::RenderTargets, DrawPhaseTimer::Records);

			SetDrawDebugPhase(buffer, submit_id, draw, 0x100u);
			{
				KYTY_PROFILER_BLOCK("Draw::EmitAndRecord");
				std::array<const ShaderStageRuntime*, DrawTemplateMaxStages> runtimes {};
				runtimes[0] = &state.VertexInfo(0).stage;
				if (payload.stage_count > 1) {
					runtimes[1] = &state.PsInputInfo().stage;
				}
				DrawTemplateBufStats buf_stats {};
				self.CommitTemplateDescriptorBuffer(
				    buffer, pipeline, payload,
				    std::span<const ShaderStageRuntime* const> {runtimes.data(), payload.stage_count},
				    true, nullptr, &buf_stats);
				auto& counts = *self.m_draw_template_counts;
				counts.Add(TemplateCounts::PatchedBuffers, buf_stats.patched_buffers);
				counts.Add(TemplateCounts::PatchedImages, buf_stats.patched_images);
				AddTemplateBufStats(counts, buf_stats);
				// Not before: the shaders' buffers and uploads can fill the ring they go through, and then the engine submits
				// and goes on with a new command buffer, that knows no state (as ExecutePreparedDraw says).
				auto vk_buffer = buffer.Handle();
				CommitVertexBuffers(buffer, vk_buffer, vertex_bindings);
				CommitIndexBuffer(buffer, vk_buffer, index_binding);
				if (state.ps_active && state.PsInputInfo().id_buffer_slot != UINT32_MAX) {
					const uint32_t object_id = buffer.GetUserConfig().GetObjectId();
					vk_buffer.pushConstants(pipeline.pipeline_layout, pipeline.push_constant_stages,
					                        ShaderRecompiler::IR::PushData::ObjectIdDword * sizeof(uint32_t),
					                        sizeof(object_id), &object_id);
				}
				g_draw_phases.Mark(DrawPhaseTimer::Commit);

				if (payload.dynamic_state.valid) {
					const auto& viewport = payload.dynamic_state.viewport;
					DebugResolution(viewport.width, viewport.height, rendering.width, rendering.height);
					if (!GraphicsStateFilterEnabled()) {
						buffer.InvalidateGraphicsState();
					}
					ApplyTemplateDynamicState<true>(buffer.GetGraphicsState(), vk_buffer, payload.dynamic_state);
				} else {
					SetGraphicsDynamicParams(buffer, vk_buffer, state.VertexInfo(0), payload.depth_info,
					                         rendering);
				}
				auto& recorded_state = buffer.GetGraphicsState();
				if (self.m_context.GetGraphics().attachment_feedback_loop_dynamic_enabled &&
				    (!recorded_state.feedback_valid || recorded_state.feedback != vk::ImageAspectFlags {})) {
					vk_buffer.setAttachmentFeedbackLoopEnableEXT(vk::ImageAspectFlags {});
					recorded_state.feedback_valid = true;
					recorded_state.feedback       = vk::ImageAspectFlags {};
				}
				self.m_context.GetCommandScheduler().BeginRendering(rendering);
				DrainStats::NoteBufferShader(state.ps_active && state.PsInputInfo().stage.program != nullptr ? state.PsInputInfo().stage.program->shader_hash : (state.VertexInfo(0).stage.program != nullptr ? state.VertexInfo(0).stage.program->shader_hash : 0), false);
				const auto* const program = state.ps_active ? state.PsInputInfo().stage.program
				                                            : state.VertexInfo(0).stage.program;
				const auto* const vertex  = state.VertexInfo(0).stage.program;
				const uint64_t    noted_key = program != nullptr ? program->shader_hash : 0;
				const uint64_t    noted_vs  = vertex != nullptr ? vertex->shader_hash : 0;
				LastWork::Add(LastWork::Draw, noted_key, noted_vs, draw.index_count);
				LastWork::FirstUse(pipeline.used, LastWork::Draw, noted_key, noted_vs);
				if (GpuZones::Enabled()) [[unlikely]] {
					GpuZones::t_detail  = {(uint64_t {draw.index_count} << 32u) | draw.instance_count,
					                       vertex != nullptr ? vertex->shader_hash : 0, draw.indirect_args};
					GpuZones::Mark(vk_buffer,
					               DrainStats::t_predicated ? DrainStats::Zone::GameDrawPredicated
					                                        : DrainStats::Zone::GameDraw,
					               program != nullptr ? program->shader_hash : 0,
					               uint64_t {rendering.width} * rendering.height * rendering.num_layers);
				}
				if (recorded_state.pipeline != pipeline.pipeline) {
					vk_buffer.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline.pipeline);
					recorded_state.pipeline = pipeline.pipeline;
				}
				recorded = EmitDrawPrimitives(ucfg, vk_buffer, draw, emit, state.VertexInfo(0).stage.program->shader_hash);
				if (recorded != 0) [[likely]] { // (What the call says, not that this line was reached.)
					self.EndTemplateHit(true);
				}
				CountCardDraw(draw.instance_count);
				if (FrameCensus::Taking()) [[unlikely]] {
					TakeFrameDraw(buffer, draw, state, rendering, payload.depth_info, pipeline.pipeline, index_source.address);
				}
				if (payload.has_shader_write) {
					buffer.DeferShaderWriteBarrier(payload.write_stages);
					self.m_context.GetCommandScheduler().EndRendering();
					self.m_pending_writes.clear();
				}
				self.m_context.GetBufferCache().OnCommandRecorded();
			}
			g_draw_phases.Mark(DrawPhaseTimer::Record);
			auto& counts = *self.m_draw_template_counts;
			counts.Add(TemplateCounts::HitTsc, DrawPhaseTimer::Now() - self.m_draw_template_active.start_tsc);
			counts.Add(TemplateCounts::HitTimed);
			self.m_draw_template_active = {};
			return;
		}
		KYTY_DRAW_NOINLINE static bool ApplyDrawMemo(
		    RenderExecutor& self, DrawMemoEntry* memo, DrawRenderState& state,
		    std::array<PreparedBindings*, 4>& descriptor_stages, uint32_t& stage_count) {
			auto&      memo_stats = g_draw_memo_stats;
			const bool memo_taken =
			    self.ReuseMemoImages(memo->stages[0], state.VertexInfo(0).stage) &&
			    (!state.ps_active || self.ReuseMemoImages(memo->stages[1], state.PsInputInfo().stage));
			memo_stats.misses[memo_taken ? DrawMemoStats::Taken : DrawMemoStats::Images]++;
			if (memo_taken) {
				const auto apply = [&](DrawMemoStage& stage, const ShaderStageRuntime& runtime) {
					const auto counts = self.ApplyMemoStage(stage, runtime);
					memo_stats.buffers_obtained += counts.obtained;
					memo_stats.buffers_texel += counts.texel;
					memo_stats.buffers_moved += counts.moved;
					memo_stats.buffers_fresh += counts.fresh;
					memo_stats.buffers_images += counts.images;
					memo_stats.buffers_dirty += counts.dirty;
					descriptor_stages[stage_count++] = &stage.bindings;
				};
				apply(memo->stages[0], state.VertexInfo(0).stage);
				if (state.ps_active) {
					apply(memo->stages[1], state.PsInputInfo().stage);
				}
			} else {
				if (self.m_draw_memo_pending == nullptr) {
					self.m_draw_memo_pending = std::make_unique<DrawMemoEntry>();
				}
				auto& pending             = *self.m_draw_memo_pending;
				pending.colors            = memo->colors;
				pending.color_generations = memo->color_generations;
				pending.color_base_layers = memo->color_base_layers;
				pending.depth             = memo->depth;
				pending.depth_generation  = memo->depth_generation;
				pending.depth_base_layer  = memo->depth_base_layer;
				self.m_draw_memo_pending_valid = true;
			}
			return memo_taken;
		}
		KYTY_DRAW_NOINLINE static void VerifyDrawMemoStages(
		    RenderExecutor& self, const std::array<PreparedBindings*, 4>& descriptor_stages,
		    const std::array<PreparedBindings*, 4>& normal_stages, uint32_t stage_count,
		    uint32_t normal_count) {
			const char* differ = normal_count != stage_count ? "stage count" : nullptr;
			for (uint32_t s = 0; differ == nullptr && s < stage_count; s++) {
				differ = DrawMemoStageDiffers(*descriptor_stages[s], *normal_stages[s],
				                              self.m_context.GetBufferCache());
			}
			ReportDrawMemoCheck(differ);
		}
		KYTY_DRAW_NOINLINE static void LogFrontFace(const DrawRenderState& state) {
			static std::unordered_set<uint64_t> seen;
			const auto hash = state.PsInputInfo().stage.program->shader_hash;
			if (seen.insert(hash).second) {
				std::printf("front-face: ps=%016llx all_bits=%d\n",
				            static_cast<unsigned long long>(hash),
				            state.PsInputInfo().ps_front_face_all_bits ? 1 : 0);
				std::fflush(stdout);
			}
		}
		KYTY_DRAW_NOINLINE static void VerifyPipelineChainHit(PipelineCache::Pipeline* found_pipeline,
		                                                      PipelineCache::Pipeline* looked_up) {
			static uint64_t checked = 0;
			static uint64_t differ  = 0;
			checked++;
			if (looked_up != found_pipeline && differ++ < 16) {
				std::printf("pipeline-chain verify: the chain's pipeline differs from the lookup's\n");
			}
			if (checked % 500000 == 0) {
				std::printf("pipeline-chain verify: checked=%" PRIu64 " differ=%" PRIu64 "\n",
				            checked, differ);
				std::fflush(stdout);
			}
		}
		KYTY_DRAW_NOINLINE static void UpdateDrawMemoPipeline(DrawMemoEntry* memo,
		                                                      PipelineCache::Pipeline* found_pipeline,
		                                                      bool memo_pipeline,
		                                                      const PipelineChainKey& chain_key) {
			if (VerifyDrawMemo() && memo_pipeline) [[unlikely]] {
				ReportDrawMemoCheck("pipeline");
			} else if (chain_key.usable && !VerifyDrawMemo()) {
				memo->pipeline  = found_pipeline;
				memo->chain_key = chain_key;
			}
		}
		KYTY_DRAW_NOINLINE static void LogAsyncPipelineSkip(const DrawRenderState& state) {
			static std::mutex                   skip_mutex;
			static std::unordered_set<uint64_t> skip_seen;
			const uint64_t ps_hash = state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0;
			const uint64_t vs_hash = state.VertexInfo(0).stage.program->shader_hash;
			const auto&    rt      = state.color_info[0];
			const uint64_t rt_addr = state.color_count != 0 ? rt.desc.info.data.address : 0;
			std::scoped_lock skip_lock(skip_mutex);
			if (skip_seen.insert(ps_hash ^ vs_hash * 31u ^ rt_addr).second && skip_seen.size() < 400) {
				std::printf("async-skip: ps=%016llx vs=%016llx colors=%u rt0=0x%llx %ux%u fmt=%u depth=%d\n",
				            static_cast<unsigned long long>(ps_hash), static_cast<unsigned long long>(vs_hash),
				            state.color_count, static_cast<unsigned long long>(rt_addr),
				            state.color_count != 0 ? rt.Extent().width : 0u,
				            state.color_count != 0 ? rt.Extent().height : 0u,
				            state.color_count != 0 ? static_cast<uint32_t>(rt.desc.info.guest_format) : 0u,
				            state.depth_info.image_id ? 1 : 0);
				std::fflush(stdout);
			}
		}
		KYTY_DRAW_NOINLINE static void LogDrawStart(const DrawRenderState& state,
		                                            const DrawCallInfo& draw,
		                                            const DrawIndexBufferSource& index_source,
		                                            const HW::UserConfig& ucfg, bool mesh_active,
		                                            bool gpu_args, uint32_t mesh_groups,
		                                            const uint8_t* gpu_output_mapped) {
			static uint64_t draws = 0;
			draws++;
			DrawLog::Flush();
			const auto* vertex      = state.VertexInfo(0).stage.program;
			const auto  index_limit = index_source.guest_element_size != 0
			                              ? index_source.size / index_source.guest_element_size
			                              : 0;
			std::printf("draw-log: t=%.3f draw=%" PRIu64 " vs=%016" PRIx64
			            " mesh=%u gpu_args=%u indexed=%u prim=%u index_count=%u instances=%u"
			            " index_limit=%" PRIu64 " index_bytes=%u per_group=%u groups=%u extent=%ux%u"
			            " args=0x%" PRIx64 "\n",
			            DrawLog::Seconds(), draws, vertex != nullptr ? vertex->shader_hash : 0,
			            mesh_active, gpu_args, draw.IsIndexed(),
			            static_cast<uint32_t>(ucfg.GetPrimType()), draw.index_count, draw.instance_count,
			            index_limit, index_source.guest_element_size,
			            mesh_active ? state.VertexInfo(0).mesh.primitives_per_group : 0u, mesh_groups,
			            state.color_count > 0 ? state.color_info[0].Extent().width : 0u,
			            state.color_count > 0 ? state.color_info[0].Extent().height : 0u,
			            draw.indirect_args);
			if (gpu_args) {
				DrawLog::PendingOutputs().push_back(
				    {gpu_output_mapped, draws, std::chrono::steady_clock::now()});
			}
		}
		KYTY_DRAW_NOINLINE static void MaybeNameGraphicsPipeline(RenderExecutor& self,
		                                                         const DrawRenderState& state,
		                                                         vk::Pipeline vk_pipeline) {
			if (VULKAN_HPP_DEFAULT_DISPATCHER.vkSetDebugUtilsObjectNameEXT == nullptr) {
				return;
			}
			static std::unordered_set<uint64_t> named;
			const auto handle = reinterpret_cast<uint64_t>(static_cast<VkPipeline>(vk_pipeline));
			if (named.insert(handle).second) {
				const auto* ps = state.ps_active ? state.PsInputInfo().stage.program : nullptr;
				const auto* vs = state.VertexInfo(0).stage.program;
				char        name[64] = {};
				std::snprintf(name, sizeof(name), "ps %016llx vs %016llx",
				              static_cast<unsigned long long>(ps != nullptr ? ps->shader_hash : 0),
				              static_cast<unsigned long long>(vs != nullptr ? vs->shader_hash : 0));
				vk::DebugUtilsObjectNameInfoEXT info {};
				info.objectType   = vk::ObjectType::ePipeline;
				info.objectHandle = handle;
				info.pObjectName  = name;
				(void)self.m_context.GetGraphics().device.setDebugUtilsObjectNameEXT(&info);
			}
		}
		KYTY_DRAW_NOINLINE static void CountWritingDraw(bool has_writes) {
			static uint64_t writers = 0, all = 0;
			static auto     start   = std::chrono::steady_clock::now();
			all++;
			writers += has_writes ? 1u : 0u;
			if (std::chrono::steady_clock::now() - start >= std::chrono::seconds(5)) {
				std::printf("writing-draws 5 s: %" PRIu64 " of %" PRIu64 " draws\n", writers, all);
				std::fflush(stdout);
				writers = all = 0;
				start         = std::chrono::steady_clock::now();
			}
		}
		KYTY_DRAW_NOINLINE static void FinishDrawTemplate(
		    RenderExecutor& self, CommandBuffer& buffer, DrawRenderState& state,
		    std::span<const ShaderVertexInputInfo> vertex_stages, const RenderState& rendering,
		    vk::ImageAspectFlags feedback_aspects, std::span<PreparedBindings* const> stages,
		    PipelineCache::Pipeline* found_pipeline, vk::PipelineStageFlags shader_write_stages) {
			auto& pipeline = *found_pipeline;
			if (self.m_draw_template_active.hit && VerifyDrawTemplateEnabled()) [[unlikely]] {
				auto& payload = self.m_draw_template_payloads[self.m_draw_template_active.slot];
				auto& counts  = *self.m_draw_template_counts;
				counts.Add(TemplateCounts::Checked);
				if (payload.pipeline == nullptr || payload.pipeline->pipeline != pipeline.pipeline ||
				    payload.pipeline->pipeline_layout != pipeline.pipeline_layout) {
					NoteTemplateDiff(
					    counts, TemplateCounts::DiffPipe, "pipeline",
					    payload.pipeline ? reinterpret_cast<uint64_t>(static_cast<VkPipeline>(payload.pipeline->pipeline))
					                     : 0ull,
					    reinterpret_cast<uint64_t>(static_cast<VkPipeline>(pipeline.pipeline)));
				}
				CompareTemplateTargets(counts, payload, state, rendering, feedback_aspects,
				                       state.depth_info.image_id ? self.m_context.GetTextureCache()
				                                                       .GetImage(state.depth_info.image_id)
				                                                       .Lane()
				                                                       .attachment_access
				                                                 : vk::AccessFlags2 {});
				CompareTemplateDynamicState(counts, payload.dynamic_state, buffer.GetGraphicsState());
				CompareWhatIsLeft(counts, payload, state, *self.m_draw_template_marks, buffer.GetGraphicsState());
				// What the draw's memory writes make later work wait for (DeferShaderWriteBarrier).
				if (const auto stored = payload.has_shader_write ? payload.write_stages : vk::PipelineStageFlags {};
				    stored != shader_write_stages) {
					NoteTemplateDiff(counts, TemplateCounts::DiffWrite, "write stages",
					                 static_cast<vk::PipelineStageFlags::MaskType>(stored),
					                 static_cast<vk::PipelineStageFlags::MaskType>(shader_write_stages));
				}
				// Compare descriptor bytes and image layouts against full path.
				std::array<const ShaderStageRuntime*, DrawTemplateMaxStages> runtimes {};
				runtimes[0] = &state.VertexInfo(0).stage;
				if (payload.stage_count > 1) {
					runtimes[1] = &state.PsInputInfo().stage;
				}
				DrawTemplateCommitResult tmpl_res {};
				tmpl_res.looked_up = self.m_draw_template_looked_up;
				// The game wrote to a buffer between the hit's question (VerifyTemplateBuffersPreSync) and the normal way's: that
				// one bound a copy of the new bytes, elsewhere, and what it then brought to the card for another buffer of this
				// draw makes the first one look kept again below. (That a hit keeps no written buffer was asked before.)
				for (uint32_t s = 0; s < payload.stage_count && s < stages.size(); s++) {
					for (uint32_t i = 0; i < payload.stages[s].buffer_count && i < stages[s]->buffers.size(); i++) {
						const auto& bound = stages[s]->buffers[i];
						if ((payload.stages[s].buffers[i].flags & 0x01u) == 0 && bound.buffer && bound.range != 0 &&
						    !self.m_context.GetBufferCache().IsBufferHandle(stages[s]->buffer_sources[i].id, bound.buffer)) {
							tmpl_res.looked_up[s] |= static_cast<uint16_t>(1u << i);
						}
					}
				}
				DrawTemplateBufStats     verify_buf_stats {};
				self.CommitTemplateDescriptorBuffer(
				    buffer, pipeline, payload,
				    std::span<const ShaderStageRuntime* const> {runtimes.data(), payload.stage_count},
				    false, &tmpl_res, &verify_buf_stats, stages);
				AddTemplateBufStats(counts, verify_buf_stats);
				if (tmpl_res.upload_content_diff) {
					NoteTemplateDiff(counts, TemplateCounts::DiffPush, "upload-content", tmpl_res.upload_diff_tmpl,
					                 tmpl_res.upload_diff_full);
				}
				CompareTemplatePushWords(counts, tmpl_res, stages);
				CompareTemplateImages(counts, payload, tmpl_res, stages, self.m_context.GetTextureCache());
				// A set that nothing was patched in goes out under the stored hash: a block with that hash that is still
				// in the ring is taken without a look at the bytes (DescriptorHeap::CommitDescriptorBlock).
				if ((payload.set0_aligned != 0 &&
				     payload.set0_hash != DescriptorHeap::HashDescriptorBlock(
				                              pipeline.descriptor_set_layout,
				                              std::span<const uint8_t> {payload.set0_bytes.data(), payload.set0_size})) ||
				    (payload.set1_aligned != 0 &&
				     payload.set1_hash != DescriptorHeap::HashDescriptorBlock(
				                              pipeline.pixel_set_layout,
				                              std::span<const uint8_t> {payload.set1_bytes.data(), payload.set1_size}))) {
					NoteTemplateDiff(counts, TemplateCounts::DiffDesc, "descriptor hash", payload.set0_hash.first,
					                 payload.set1_hash.first);
				}
				DrawTemplatePayload full_blocks {};
				for (size_t s = 0; s < stages.size() && s < DrawTemplateMaxStages; s++) {
					full_blocks.stages[s].image_count  = static_cast<uint8_t>(stages[s]->images.size());
					full_blocks.stages[s].buffer_count = static_cast<uint8_t>(stages[s]->buffers.size());
				}
				if (self.BuildTemplateDescriptorBlocks(pipeline, stages, full_blocks)) {
					// For path==4 (full-resolved) buffer slots, and those that were path==4 before the full path ran, re-running ObtainBuffer after the full
					// path can return a different host VA for the exact same guest range (StreamCopy
					// ring slot or BufferCache::JoinBuffers merging a buffer during a later slot).
					// Verify path==4 slots on exact (address, clamped_size, info_range, buffer_offset),
					// and mask only verified path==4 descriptor bytes so kept slots (path 1..3),
					// same-backing-buffer fast-path slots (path 5), and all non-buffer slots stay
					// strictly byte-for-byte compared.
					auto&      heap     = self.m_context.GetDescriptorHeap();
					auto       cmp_t0   = tmpl_res.set0_bytes;
					auto       cmp_f0   = full_blocks.set0_bytes;
					auto       cmp_t1   = tmpl_res.set1_bytes;
					auto       cmp_f1   = full_blocks.set1_bytes;
					const auto mask_slot = [&](uint8_t set_idx, uint16_t off, vk::DescriptorType dtype) {
						const size_t sz    = heap.DescriptorSize(dtype);
						const size_t limit = set_idx == 0 ? tmpl_res.set0_size : tmpl_res.set1_size;
						if (off + sz <= limit) {
							if (set_idx == 0) {
								std::memset(cmp_t0.data() + off, 0, sz);
								std::memset(cmp_f0.data() + off, 0, sz);
							} else {
								std::memset(cmp_t1.data() + off, 0, sz);
								std::memset(cmp_f1.data() + off, 0, sz);
							}
						}
					};
					if (tmpl_res.set0_size == full_blocks.set0_size &&
					    tmpl_res.set1_size == full_blocks.set1_size) {
						for (size_t s = 0; s < payload.stage_count && s < stages.size(); s++) {
							const auto& ts       = payload.stages[s];
							const auto* prepared = stages[s];
							const auto& program  = *prepared->runtime->program;
							for (uint32_t i = 0; i < ts.buffer_count && i < prepared->buffers.size(); i++) {
								const auto& vb = tmpl_res.verify_buf[s][i];
								if (!tmpl_res.LookedUp(s, i)) {
									continue;
								}
								const auto&    full_src  = prepared->buffer_sources[i];
								const auto&    full_info = prepared->buffers[i];
								const uint32_t dword     = program.bindings.memory_offset_dword + i / 4u;
								const uint32_t shift     = (i % 4u) * 8u;
								const uint32_t full_boff =
								    dword < prepared->shader_data.size()
								        ? ((prepared->shader_data[dword] >> shift) & 0xffu)
								        : 0u;
								// On path==4, full may bind a StreamCopy (256B-aligned: buf_off=0,
								// info_range=floor_dword(clamped)) while template verify (after full
								// synchronized the page) binds the cached Buffer (buf_off=adj,
								// info_range=floor_dword(clamped+adj)). Both expose the exact same
								// guest range and effective byte span (info_range - buffer_offset).
								const bool tmpl_null = (vb.info_range == 0);
								const bool full_null = (full_info.buffer == nullptr || full_info.range == 0);
								const bool eff_eq =
								    (tmpl_null && full_null) ||
								    (!tmpl_null && !full_null && vb.info_range >= vb.buffer_offset &&
								     uint64_t {full_info.range} >= full_boff &&
								     (vb.info_range - vb.buffer_offset) ==
								         (uint64_t {full_info.range} - full_boff));
								const bool range_eq =
								    vb.address == full_src.address && vb.clamped_size == full_src.size && eff_eq;
								if (!range_eq) {
									if (NoteTemplateDiff(counts, TemplateCounts::DiffBuf, "resolved-buf-range",
									                     vb.info_range, uint64_t {full_info.range})) {
										std::printf("draw-template verify-range: stage=%zu buf=%u "
										            "tmpl(addr=0x%" PRIx64 " clamped=%" PRIu64
										            " range=%" PRIu64 " boff=%u) vs "
										            "full(addr=0x%" PRIx64 " clamped=%" PRIu64
										            " range=%" PRIu64 " boff=%u)\n",
										            s, i, vb.address, vb.clamped_size, vb.info_range,
										            vb.buffer_offset, full_src.address, full_src.size,
										            uint64_t {full_info.range}, full_boff);
										std::fflush(stdout);
									}
									continue;
								}
								const auto& tb = ts.buffers[i];
								if ((vb.flags & 0x10u) != 0) {
									mask_slot(vb.db_set, vb.db_offset, tb.db_type);
									if ((vb.flags & 0x20u) != 0) {
										for (uint32_t ep = 0; ep < ts.extra_patch_count; ep++) {
											const auto& p = ts.extra_patches[ep];
											if (p.resource == i) {
												mask_slot(p.db_set, p.db_offset, p.db_type);
											}
										}
									}
								}
							}
						}
					}
					if (tmpl_res.set0_size != full_blocks.set0_size ||
					    (tmpl_res.set0_size != 0 &&
					     std::memcmp(cmp_t0.data(), cmp_f0.data(), tmpl_res.set0_size) != 0)) {
						// First differing 8-byte word: offset in the high half of a, bytes in b (tmpl) / log.
						uint32_t off = 0;
						while (off + 8u <= tmpl_res.set0_size &&
						       std::memcmp(cmp_t0.data() + off, cmp_f0.data() + off, 8) == 0) {
							off += 8u;
						}
						uint64_t wt = 0, wf = 0;
						if (off + 8u <= tmpl_res.set0_size && tmpl_res.set0_size == full_blocks.set0_size) {
							std::memcpy(&wt, cmp_t0.data() + off, 8);
							std::memcpy(&wf, cmp_f0.data() + off, 8);
						}
						uint32_t nwords = 0; // differing 8-byte words, in bits 40..47 of a
						for (uint32_t o = 0; o + 8u <= tmpl_res.set0_size && tmpl_res.set0_size == full_blocks.set0_size; o += 8u) {
							nwords += std::memcmp(cmp_t0.data() + o, cmp_f0.data() + o, 8) != 0;
						}
						// Debug: which template buffer slot covers the first differing word, and its kept path.
						if (NoteTemplateDiff(counts, TemplateCounts::DiffDesc, "descriptor-bytes-set0",
						                     (uint64_t {off} << 48u) ^ (uint64_t {nwords & 0xffu} << 40u) ^ wt, wf)) {
							bool found = false;
							for (uint32_t s = 0; s < payload.stage_count; s++) {
								const auto& ts = payload.stages[s];
								for (uint32_t i = 0; i < ts.buffer_count; i++) {
									const uint32_t e   = tmpl_res.dbg_buf[s][i];
									const uint32_t dbo = e & 0xffffu;
									if (((e >> 16u) & 0xfu) != 0 || ((e >> 20u) & 0x10u) == 0 || off < dbo || off >= dbo + 16u) {
										continue;
									}
									const auto& tb = ts.buffers[i];
									std::printf("draw-template verify-slot: stage=%u buf=%u path=%u flags=0x%02x db_off=%u "
									            "guest=0x%" PRIx64 " clamped=%" PRIu64 " info_off=%" PRIu64 " info_range=%" PRIu64
									            " buf_off=%u extra=%u\n",
									            s, i, e >> 28u, (e >> 20u) & 0xffu, dbo, tb.address, tb.clamped_size,
									            uint64_t {tb.info.offset}, uint64_t {tb.info.range}, tb.buffer_offset,
									            uint32_t {ts.extra_patch_count});
									found = true;
								}
							}
							if (!found) {
								std::printf("draw-template verify-slot: off=%u not a set0 buffer slot (image or other)\n", off);
							}
						}
					}
					if (tmpl_res.set1_size != full_blocks.set1_size ||
					    (tmpl_res.set1_size != 0 &&
					     std::memcmp(cmp_t1.data(), cmp_f1.data(), tmpl_res.set1_size) != 0)) {
						NoteTemplateDiff(counts, TemplateCounts::DiffDesc, "descriptor-bytes-set1", tmpl_res.set1_size,
						                 full_blocks.set1_size);
					}
					if (payload.set0_aligned != full_blocks.set0_aligned ||
					    payload.set1_aligned != full_blocks.set1_aligned) {
						NoteTemplateDiff(counts, TemplateCounts::DiffDesc, "descriptor size",
						                 (uint64_t {payload.set0_aligned} << 32u) | payload.set1_aligned,
						                 (uint64_t {full_blocks.set0_aligned} << 32u) | full_blocks.set1_aligned);
					}
				} else {
					// The template has blocks for this very pipeline, the normal way's bindings do not fit any more.
					NoteTemplateDiff(counts, TemplateCounts::DiffDesc, "descriptors cannot be compared", payload.set0_size,
					                 payload.set1_size);
				}
			} else if (self.m_draw_template_active.eligible && !self.m_draw_template_active.hit) {
				if (self.m_draw_template_active.should_record) {
					const auto dyn_snap = ComputeDynamicStateSnapshot(buffer, vertex_stages.back(),
					                                                  state.depth_info, rendering);
					self.DrawTemplateRecord(buffer, state, rendering, feedback_aspects, stages, found_pipeline,
					                   dyn_snap);
				}
				auto& counts = *self.m_draw_template_counts;
				counts.Add(TemplateCounts::MissTsc, DrawPhaseTimer::Now() - self.m_draw_template_active.start_tsc);
				counts.Add(TemplateCounts::MissTimed);
			}
			self.m_draw_template_active = {};
		}
		KYTY_DRAW_NOINLINE static void LogDrawEnd(const DrawRenderState& state,
		                                          const PipelineCache::Pipeline& pipeline,
		                                          const DrawEmitInfo& emit,
		                                          const std::array<uint64_t, 3>& counters_before,
		                                          bool draw_logged, bool has_shader_writes) {
			if (draw_logged) [[unlikely]] {
				std::printf(
				    "draw-log end: render_begins=%" PRIu64 " render_ends=%" PRIu64
				    " image_barriers=%" PRIu64 " shader_writes=%u\n",
				    g_render_debug_counters.render_begins.load(std::memory_order_relaxed) - counters_before[0],
				    g_render_debug_counters.render_ends.load(std::memory_order_relaxed) - counters_before[1],
				    g_render_debug_counters.image_barriers.load(std::memory_order_relaxed) -
				        counters_before[2],
				    static_cast<uint32_t>(has_shader_writes));
				std::printf("draw-log keys: pipeline=%p vertex_offset=%d first_vertex=%u first_instance=%u",
				            static_cast<const void*>(&pipeline), emit.vertex_offset, emit.first_vertex,
				            emit.first_instance);
				DrawLog::PrintStageKeys("vs", state.VertexInfo(0).stage);
				if (state.ps_active) {
					DrawLog::PrintStageKeys("ps", state.PsInputInfo().stage);
				}
				std::printf("\n");
			}
			if (DrawLog::StatsEnabled()) [[unlikely]] {
				const auto* pixel  = state.ps_active ? state.PsInputInfo().stage.program : nullptr;
				const auto* vertex = state.VertexInfo(0).stage.program;
				DrawLog::Account(
				    pixel != nullptr ? pixel->shader_hash : 0, vertex != nullptr ? vertex->shader_hash : 0,
				    g_render_debug_counters.render_begins.load(std::memory_order_relaxed) - counters_before[0],
				    g_render_debug_counters.image_barriers.load(std::memory_order_relaxed) -
				        counters_before[2]);
			}
		}
	};
	auto& ucfg = buffer.GetUserConfig();
	m_context.GetTextureCache().BeginBindings();
	if (CopyDepthToColor(buffer, draw, emit, state)) {
		return;
	}
	// KYTY_DRAW_TEMPLATE=1 fast path (cloud-31): when PrepareDrawRenderState validated a template
	// hit and verifier is off, skip PrepareBindings / RebindImages / AcquireRenderTargets /
	// GetGraphicsPipeline / static descriptor assembly / dynamic-state recomputation, while
	// preserving every side effect (Image::Transit, CrossBufferCacheV2 for changed buffers,
	// pending shader writes, deferred barriers, GPU zones, and debug counters).
	if (m_draw_template_active.hit && !VerifyDrawTemplateEnabled()) [[unlikely]] {
		Cold::ExecuteDrawTemplateHit(*this, submit_id, buffer, draw, state, emit, index_source, ucfg);
		return;
	}
	if (m_draw_template_active.hit && VerifyDrawTemplateEnabled()) [[unlikely]] {
		VerifyTemplateBuffersPreSync(state);
	}
	const auto vertex_stages =
	    std::span {state.vertex_info_ptr, state.programs.VertexStageCount()};
	const bool draw_logged = DrawLog::Hash() != 0 && state.ps_active &&
	                         state.PsInputInfo().stage.program != nullptr &&
	                         state.PsInputInfo().stage.program->shader_hash == DrawLog::Hash();
	const bool draw_counted = draw_logged || DrawLog::StatsEnabled();
	std::array<uint64_t, 3> counters_before {};
	struct BarrierLogScope {
		bool logged  = false;
		bool counted = false;
		~BarrierLogScope() {
			if (logged) {
				g_render_debug_counters.log_barriers.store(false, std::memory_order_relaxed);
			}
			if (counted) {
				g_render_debug_counters.counting.store(false, std::memory_order_relaxed);
			}
		}
	} barrier_log_scope {draw_logged, draw_counted};
	if (draw_counted) [[unlikely]] {
		g_render_debug_counters.counting.store(true, std::memory_order_relaxed);
		g_render_debug_counters.log_barriers.store(draw_logged, std::memory_order_relaxed);
		counters_before = {g_render_debug_counters.render_begins.load(std::memory_order_relaxed),
		                   g_render_debug_counters.render_ends.load(std::memory_order_relaxed),
		                   g_render_debug_counters.image_barriers.load(std::memory_order_relaxed)};
	}
	const bool mesh_active = state.VertexInfo(0).stage.program->stage == ShaderType::Mesh;
	uint32_t   recorded_draws = 0; // by EmitDrawPrimitives, for EndTemplateHit
	const bool gpu_args    = draw.indirect_args != 0;
	uint32_t   mesh_groups = 0;
	if (mesh_active) {
		const auto& mesh = state.VertexInfo(0).mesh;
		EXIT_NOT_IMPLEMENTED(mesh.fast_launch && (draw.IsIndexed() || primitive_restart_enable));
		static std::atomic_bool restart_warned = false;
		if (primitive_restart_enable && (!draw.IsIndexed() || !MeshRestartSplitEnabled()) &&
		    !restart_warned.exchange(true, std::memory_order_relaxed)) {
			std::printf("Warning: primitive restart is not implemented for mesh shaders; "
			            "continuing draw (primitive=%u indexed=%u)\n",
			            static_cast<uint32_t>(ucfg.GetPrimType()), draw.IsIndexed());
		}
		if (mesh.primitives_per_group == 0) {
			EXIT("unsupported mesh draw: primitive=%u indexed=%u restart=%u\n",
			     static_cast<uint32_t>(ucfg.GetPrimType()), draw.IsIndexed(), primitive_restart_enable);
		}
		if (!gpu_args) {
			const auto primitives = mesh.InputPrimitiveCount(draw.index_count);
			if (primitives == 0 || draw.instance_count == 0) {
				return;
			}
			mesh_groups = (primitives - 1u) / mesh.primitives_per_group + 1u;
		}
	}
	// The command processor sends GPU-args draws here when the stages select mesh emulation (the
	// same merged-stage bit PrepareProgram checks), or for indexed list draws and non-indexed draws
	// of native primitive types, which draw from the arguments directly.
	EXIT_IF(gpu_args && !draw.IsIndexed() && mesh_active);

	if (mesh_active && draw.IsIndexed()) {
		// Register the original guest indices for shader reads; PrepareGraphicsBindings
		// synchronizes registered BDA ranges before any draw commands are committed. A GPU-args
		// draw registers the whole index buffer.
		(void)m_context.GetBufferCache().FindBuffer(
		    index_source.address,
		    gpu_args ? index_source.size
		             : static_cast<uint64_t>(draw.index_count) * index_source.guest_element_size);
	}
	LogDrawPhase(draw.Name(), "PrepareBindings");
	auto&                            bindings = m_graphics_bindings;
	std::array<PreparedBindings*, 4> descriptor_stages {};
	uint32_t                         stage_count = 0;
	// KYTY_DRAW_MEMO: the entry whose targets PrepareDrawRenderState took provides the stage
	// bindings too when the stages' images still stand.
	auto* const memo       = m_draw_memo_draw.hit;
	bool        memo_taken = false;
	if (memo != nullptr) [[unlikely]] {
		memo_taken = Cold::ApplyDrawMemo(*this, memo, state, descriptor_stages, stage_count);
	}
	if (!memo_taken || VerifyDrawMemo()) {
		std::array<PreparedBindings*, 4> normal_stages {};
		uint32_t                         normal_count = 0;
		for (uint32_t i = 0; i < vertex_stages.size(); i++) {
			auto& prepared = vertex_stages.size() == 1
			                     ? StageRecord(0, state.VertexInfo(i).stage, bindings.vertex[i])
			                     : bindings.vertex[i];
			PrepareBindings(state.VertexInfo(i).stage, prepared);
			normal_stages[normal_count++] = &prepared;
		}
		if (state.ps_active) {
			if (!bindings.pixel) bindings.pixel.emplace();
			auto& prepared = StageRecord(1, state.PsInputInfo().stage, *bindings.pixel);
			PrepareBindings(state.PsInputInfo().stage, prepared);
			normal_stages[normal_count++] = &prepared;
		}
		g_draw_phases.Mark(DrawPhaseTimer::StageBindings);
		PrepareGraphicsBindings(std::span {normal_stages.data(), normal_count},
		                        std::span {state.color_info, state.color_count});
		if (memo_taken) [[unlikely]] {
			// KYTY_VERIFY_DRAW_MEMO: compare, then draw with the normal bindings.
			Cold::VerifyDrawMemoStages(*this, descriptor_stages, normal_stages, stage_count, normal_count);
		}
		descriptor_stages = normal_stages;
		stage_count       = normal_count;
	}
	const auto stages = std::span {descriptor_stages.data(), stage_count};
	PreparedVertexBuffers vertex_bindings;
	PreparedIndexBuffer   index_binding;
	if (!mesh_active) {
		LogDrawPhase(draw.Name(), "PrepareVertexBuffers");
		if (VbIbCacheV2Enabled()) {
			if (m_vb_ib_cache_v2.empty()) [[unlikely]] {
				m_vb_ib_cache_v2.resize(2048);
			}
			AcquireVertexBuffers(buffer, state.VertexInfo(0), vertex_bindings, m_vb_ib_cache_v2);
			index_binding = PrepareIndexBuffer(buffer, index_source, m_vb_ib_cache_v2);
		} else {
			AcquireVertexBuffers(buffer, state.VertexInfo(0), vertex_bindings, m_vb_ib_cache);
			index_binding = PrepareIndexBuffer(buffer, index_source, m_vb_ib_cache);
		}
	}
	if (g_draw_phases.Mark(DrawPhaseTimer::GraphicsBindings, GtWhere::Targets)) [[unlikely]] {
		GtWhere::Add(GtWhere::VertexBinds, vertex_bindings.count + (index_binding.buffer != nullptr ? 1u : 0u));
	}
	vk::ImageAspectFlags feedback_aspects;
	RenderState          rendering;
	if (!TakeChainRenderState(state, rendering)) {
		rendering = AcquireRenderTargets(buffer, state.color_info, state.color_count, state.depth_info,
		                                 feedback_aspects, stages);
		RecordChainRenderState(state, rendering, feedback_aspects);
	} else if (VerifyRtStateChain()) [[unlikely]] {
		CheckChainRenderState(buffer, state, rendering, stages);
	}
	if (g_draw_phases.Mark(DrawPhaseTimer::RenderTargets, GtWhere::Pipelines)) [[unlikely]] {
		const uint64_t targets = state.color_count + (state.depth_info.image_id ? 1u : 0u);
		GtWhere::Add(GtWhere::TargetBinds, targets);
		GtWhere::Add(GtWhere::TargetHits, m_draw_chain_taken ? targets : 0u);
	}
	if (DrawResourcesEnabled()) [[unlikely]] {
		NoteDrawResources(m_context.GetTextureCache(), stages,
		                  std::span<const RenderColorInfo> {state.color_info, state.color_count},
		                  &state.depth_info, &rendering,
		                  state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0,
		                  state.VertexInfo(0).stage.program->shader_hash,
		                  m_context.GetCommandScheduler().CurrentTick());
	}
	if (ImageUsersEnabled()) [[unlikely]] {
		NoteImageUsers(m_context.GetTextureCache(), stages,
		               std::span<const RenderColorInfo> {state.color_info, state.color_count},
		               &state.depth_info,
		               state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0,
		               state.VertexInfo(0).stage.program->shader_hash);
	}
	if (draw.IsIndexed()) {
		LogDrawPhase(draw.Name(), "CreatePipeline");
	}
	// Target acquisition resolves the actual overlapping read/write aspects for this draw.
	const auto lookup_pipeline = [&]() -> PipelineCache::Pipeline* {
		// With asynchronous pipelines, a draw whose pipeline is still compiling is skipped, unless
		// its shaders store data that later work may read.
		bool may_defer = Config::AsyncPipelinesEnabled();
		for (const auto& stage: vertex_stages) {
			may_defer = may_defer && !StoresData(stage.stage);
		}
		may_defer = may_defer && !(state.ps_active && StoresData(state.PsInputInfo().stage));
		for (uint32_t i = 0; i < state.color_count && may_defer; i++) {
			may_defer = !IsSmallTarget(state.color_info[i].Extent().width,
			                           state.color_info[i].Extent().height);
		}
		DrainStats::SlowLookupTimer create_timer(DrainStats::Kind::PipelineCreate);
		// KYTY_DEBUG_FRONT_FACE=1: once per pixel shader that reads v_front_face, whether
		// SPI_BARYC_CNTL.FRONT_FACE_ALL_BITS selects 0/~0 masks (1) or float +-1.0 (0).
		static const bool front_face_log = KYTY_GETENV("KYTY_DEBUG_FRONT_FACE") != nullptr;
		if (front_face_log && state.ps_active && state.PsInputInfo().ps_front_face) [[unlikely]] {
			Cold::LogFrontFace(state);
		}
		return m_context.GetPipelineCache().GetGraphicsPipeline(
		    std::span {state.color_info, state.color_count}, state.depth_info, vertex_stages, buffer,
		    state.ps_active ? state.ps_input_info_ptr : nullptr, topology, primitive_restart_enable,
		    state.programs, feedback_aspects, may_defer);
	};
	// GetGraphicsPipeline's inputs besides context registers (see PipelineChain): with no context
	// register written since the chain's lookup, equal inputs build an equal key.
	const bool               chain_on       = PipelineChainEnabled();
	auto&                    chain          = m_pipeline_chain;
	PipelineCache::Pipeline* found_pipeline = nullptr;
	PipelineChainKey         chain_key;
	bool                     memo_pipeline = false;
	bool                     short_key     = false; // The pipeline was found without lookup_pipeline.
	if (DrawLeanEnabled() && !m_draw_memo_draw.keyed) {
		const uint64_t cx_hash = buffer.GetRegisters().ContentHash();
		if (PipelineTableEnabled() && m_pipeline_table.empty()) [[unlikely]] {
			m_pipeline_table.resize(PipelineTableSize);
		}
		const uint64_t table_hash =
		    (cx_hash ^ (state.programs.vertex[0].id * 0x9e3779b97f4a7c15ull) ^
		     ((state.ps_active ? state.programs.pixel.id : 0u) * 0xbf58476d1ce4e5b9ull)) *
		    0x94d049bb133111ebull;
		auto& chain = PipelineTableEnabled() ? m_pipeline_table[table_hash >> 56u] : m_pipeline_chain;
		const bool     can_try_chain = chain_on && chain.pipeline != nullptr &&
		                           !chain.pipeline->optimize_pending &&
		                           ContextUnchanged(chain.cx_writes, chain.cx_hash, cx_hash);
		const auto&    vertex = state.VertexInfo(0);
		const uint32_t expected_size =
		    static_cast<uint32_t>(state.programs.vertex.size()) + 6u +
		    (state.ps_active ? 1u : 0u) + 2u * state.color_count +
		    (mesh_active ? 0u
		                 : static_cast<uint32_t>(std::max(vertex.buffers_num, 0)) +
		                       static_cast<uint32_t>(std::max(vertex.resources_num, 0)));
		bool chain_hit = false;
		if (can_try_chain && expected_size == chain.key.size &&
		    expected_size <= chain.key.words.size()) {
			uint32_t idx = 0;
			chain_hit    = EmitPipelineChainKey(
			    state, topology, primitive_restart_enable, feedback_aspects, ucfg.GetPrimType(),
			    mesh_active,
			    [&](uint64_t word) noexcept -> bool { return chain.key.words[idx++] == word; });
		}
		HitStats::Add(HitStats::PipelineCalls);
		short_key = chain_hit;
		if (chain_hit) {
			HitStats::Add(HitStats::PipelineHits);
			found_pipeline = chain.pipeline;
			if (VerifyPipelineChain()) [[unlikely]] {
				Cold::VerifyPipelineChainHit(found_pipeline, lookup_pipeline());
			}
		} else {
			found_pipeline  = lookup_pipeline();
			chain.cx_writes = ActiveCxWrites();
			chain.cx_hash   = cx_hash;
			if (chain_on && found_pipeline != nullptr &&
			    expected_size <= chain.key.words.size()) {
				const bool ok = BuildPipelineChainKey(chain.key, state, topology,
				                                      primitive_restart_enable, feedback_aspects,
				                                      ucfg.GetPrimType(), mesh_active);
				chain.pipeline = ok ? found_pipeline : nullptr;
			} else {
				chain.pipeline = nullptr;
			}
		}
	} else {
		if (chain_on || m_draw_memo_draw.keyed) {
			(void)BuildPipelineChainKey(chain_key, state, topology, primitive_restart_enable,
			                            feedback_aspects, ucfg.GetPrimType(), mesh_active);
		}
		// KYTY_DRAW_MEMO: the entry's pipeline, when the context registers (in the key) and the chain
		// key's other lookup inputs are the ones it was looked up with.
		memo_pipeline = memo_taken && memo->pipeline != nullptr &&
		                !memo->pipeline->optimize_pending && chain_key.usable &&
		                memo->chain_key == chain_key;
		if (memo_pipeline && !VerifyDrawMemo()) {
			found_pipeline = memo->pipeline;
			short_key      = true;
			g_draw_memo_stats.pipelines_taken++;
		} else if (chain_on && chain_key.usable && chain.pipeline != nullptr &&
		           ContextUnchanged(chain.cx_writes, chain.cx_hash,
		                            buffer.GetRegisters().ContentHash()) &&
		           !chain.pipeline->optimize_pending && chain.key == chain_key) {
			found_pipeline = chain.pipeline;
			short_key      = true;
			if (VerifyPipelineChain()) [[unlikely]] {
				Cold::VerifyPipelineChainHit(found_pipeline, lookup_pipeline());
			}
		} else {
			found_pipeline  = lookup_pipeline();
			chain.pipeline  = chain_on && chain_key.usable ? found_pipeline : nullptr;
			chain.cx_writes = ActiveCxWrites();
			chain.cx_hash   = buffer.GetRegisters().ContentHash();
			if (chain.pipeline != nullptr) {
				chain.key.size = chain_key.size;
				std::copy_n(chain_key.words.begin(), chain_key.size, chain.key.words.begin());
			}
		}
		if (memo_taken && found_pipeline != nullptr && found_pipeline != memo->pipeline) [[unlikely]] {
			Cold::UpdateDrawMemoPipeline(memo, found_pipeline, memo_pipeline, chain_key);
		}
	}
	// KYTY_HTILE_LATE_CLEAR=1: a draw dropped here (pipeline not ready) has already used up its
	// depth target's HTile clear; begin its rendering anyway so the load clear still happens
	// (as CopyDepthToColor does), else the next draw would load stale depth.
	static const bool late_clear_drop = KYTY_GETENV("KYTY_HTILE_LATE_CLEAR") != nullptr;
	if (found_pipeline == nullptr && late_clear_drop && state.depth_info.image_id &&
	    (state.depth_info.depth_load_clear_enable || state.depth_info.stencil_load_clear_enable)) {
		buffer.BeginRendering(rendering);
	}
	if (found_pipeline == nullptr) [[unlikely]] {
		Cold::LogAsyncPipelineSkip(state);
		EndTemplateHit(false); // (The check mode: the pipeline is not ready.)
		return;
	}
	auto& pipeline = *found_pipeline;
	// (What follows up to Records is only for mesh draws and draws with arguments of the card: records and arguments in buffers.)
	if (g_draw_phases.Mark(DrawPhaseTimer::Pipeline, gpu_args || mesh_active ? GtWhere::Buffers : GtWhere::Kinds)) [[unlikely]] {
		GtWhere::Add(GtWhere::PipelineLooks, 1u);
		GtWhere::Add(GtWhere::PipelineHits, short_key ? 1u : 0u);
	}
	if (g_draw_phases.Active() && BindStatsEnabled()) [[unlikely]] {
		NoteDepthOnly(state, &pipeline);
	}

	// Mesh shaders load their draw parameters from a record by address (see
	// EmitMeshDrawParameter). Write each slice's record now: the ring can wait and restart the
	// scheduler, which must not happen once recording starts below.
	thread_local std::vector<std::pair<MeshDispatchSlice, vk::DeviceAddress>> mesh_slices;
	if (mesh_active) [[unlikely]] {
		mesh_slices.clear();
	}
	if (gpu_args || mesh_active) [[unlikely]] {
		ForkGuard("mesh draw");
	}
	auto&                        records       = m_context.GetBufferCache().GetDrawRecordBuffer();
	uint64_t                     gpu_output    = 0;
	const uint8_t*               gpu_output_mapped = nullptr;
	std::pair<Buffer*, uint64_t> gpu_arguments = {nullptr, 0};
	if (gpu_args) {
		// The GPU writes this slot; the CPU only reserves it.
		const auto [mapped, offset] = records.Map(MeshIndirectArgs::OutputSize, 64);
		EXIT_IF(mapped == nullptr);
		records.Commit();
		gpu_output        = offset;
		gpu_output_mapped = mapped;
		gpu_arguments = m_context.GetBufferCache().ObtainBuffer(
		    draw.indirect_args,
		    draw.IsIndexed() ? MeshIndirectArgs::ArgumentsSize : sizeof(vk::DrawIndirectCommand),
		    false);
	} else if (mesh_active) {
		const auto& limits = m_context.GetGraphics().mesh_shader_properties;
		const auto& mesh   = state.VertexInfo(0).mesh;
		// Dispatches drawing `index_count` indices from `index_address` as one draw.
		const auto record_dispatches = [&](uint32_t index_count, uint64_t index_address) {
			const auto primitives = mesh.InputPrimitiveCount(index_count);
			if (primitives == 0) {
				return;
			}
			ForEachMeshDispatch(
			    (primitives - 1u) / mesh.primitives_per_group + 1u, draw.instance_count,
			    limits.maxMeshWorkGroupCount[0], limits.maxMeshWorkGroupCount[1],
			    limits.maxMeshWorkGroupTotalCount, [&](const MeshDispatchSlice& slice) {
				    const uint32_t draw_data[] {
				        index_count,
				        draw.IsIndexed() ? static_cast<uint32_t>(emit.vertex_offset) : emit.first_vertex,
				        emit.first_instance + slice.instance_offset,
				        index_source.guest_element_size,
				        static_cast<uint32_t>(index_address),
				        static_cast<uint32_t>(index_address >> 32u),
				        slice.group_offset};
				    static_assert(std::size(draw_data) ==
				                  ShaderRecompiler::IR::PushData::MeshDrawDwordCount);
				    const auto offset = records.Copy(draw_data, sizeof(draw_data), 16);
				    mesh_slices.emplace_back(slice, records.BufferDeviceAddress() + offset);
			    });
		};
		// Indices the GPU wrote may not have reached guest memory, where the split reads them.
		const bool gpu_indices =
		    primitive_restart_enable && draw.IsIndexed() &&
		    m_context.GetBufferCache().IsRegionGpuModified(
		        index_source.address, uint64_t {draw.index_count} * index_source.guest_element_size);
		if (gpu_indices) {
			static std::atomic_bool gpu_indices_warned = false;
			if (!gpu_indices_warned.exchange(true, std::memory_order_relaxed)) {
				std::printf("Warning: mesh draw with primitive restart reads GPU-written indices; "
				            "drawn without restart (primitive=%u)\n",
				            static_cast<uint32_t>(ucfg.GetPrimType()));
			}
		}
		if (primitive_restart_enable && draw.IsIndexed() && !gpu_indices &&
		    MeshRestartSplitEnabled()) {
			// The mesh shader assembles strips and fans from the draw's first index on (a fan's
			// center is its vertex 0, a strip's winding follows its primitive number) and knows
			// nothing of restart. So each run of indices between restart markers is drawn as a
			// draw of its own, which restarts both, and the markers are never read as vertices.
			uint32_t segments = 0;
			ForEachRestartSegment(index_source.address, index_source.guest_element_size,
			                      draw.index_count, [&](uint32_t first, uint32_t count) {
				                      record_dispatches(count, index_source.address +
				                                                   uint64_t {first} *
				                                                       index_source.guest_element_size);
				                      segments++;
			                      });
			static std::atomic_uint split_logs = 0;
			if (split_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
				std::printf("mesh restart: prim=%u indices=%u index_bytes=%u split into %u draws\n",
				            static_cast<uint32_t>(ucfg.GetPrimType()), draw.index_count,
				            index_source.guest_element_size, segments);
			}
		} else {
			record_dispatches(draw.index_count, index_source.address);
		}
	}
	g_draw_phases.Mark(DrawPhaseTimer::Records);
	if (draw_logged) [[unlikely]] {
		Cold::LogDrawStart(state, draw, index_source, ucfg, mesh_active, gpu_args, mesh_groups,
		                   gpu_output_mapped);
	}

	// Earlier draws' buffer writes may still wait for their barrier (see
	// CommandBuffer::DeferShaderWriteBarrier). When this draw may read them, it ends rendering
	// first, which records the barrier.
	if (!buffer.HasPendingShaderWrites()) {
		m_pending_writes.clear();
	} else if (ReadsPendingWrites(stages, state.VertexInfo(0), index_source, draw)) {
		PassCensus::NoteEnd(PassCensus::EndReason::UploadOrBarrier);
		buffer.EndRendering();
		m_pending_writes.clear();
	}

	// Resource preparation above may synchronously finish and restart the scheduler. From this
	// point onward, every operation targets the current command buffer and cannot touch guest
	// memory.
	if (DebugFullBarriers()) [[unlikely]] {
		buffer.EndRendering();
		RecordFullBarrier(buffer.Handle());
	}
	auto vk_buffer = buffer.Handle();
	SetDrawDebugPhase(buffer, submit_id, draw, draw.IsIndexed() ? 0x100u : 0x200u);
	if (gpu_args) {
		// Build the draw's command (and for mesh emulation its record) from the GPU-written
		// arguments. This compute pass and its barriers must precede rendering and the
		// graphics bindings below.
		buffer.EndRendering();
		if (!draw.IsIndexed()) {
			// The guest layout is VkDrawIndirectCommand's; copy it into an indirect-capable slot.
			vk::MemoryBarrier2 before {};
			before.srcStageMask  = vk::PipelineStageFlagBits2::eAllCommands;
			before.srcAccessMask = vk::AccessFlagBits2::eMemoryWrite;
			before.dstStageMask  = vk::PipelineStageFlagBits2::eCopy;
			before.dstAccessMask =
			    vk::AccessFlagBits2::eTransferRead | vk::AccessFlagBits2::eTransferWrite;
			vk::DependencyInfo dependency {};
			dependency.memoryBarrierCount = 1;
			dependency.pMemoryBarriers    = &before;
			DrainStats::NoteBarrier2("draw-indirect args copy", dependency);
			vk_buffer.pipelineBarrier2(dependency);
			const vk::BufferCopy region {gpu_arguments.second, gpu_output,
			                             sizeof(vk::DrawIndirectCommand)};
			vk_buffer.copyBuffer(gpu_arguments.first->Handle(), records.Handle(), 1, &region);
			vk::MemoryBarrier2 after {};
			after.srcStageMask         = vk::PipelineStageFlagBits2::eCopy;
			after.srcAccessMask        = vk::AccessFlagBits2::eTransferWrite;
			after.dstStageMask         = vk::PipelineStageFlagBits2::eDrawIndirect;
			after.dstAccessMask        = vk::AccessFlagBits2::eIndirectCommandRead;
			dependency.pMemoryBarriers = &after;
			DrainStats::NoteBarrier2("draw-indirect args copy", dependency);
			vk_buffer.pipelineBarrier2(dependency);
		} else if (m_mesh_indirect == nullptr) {
			m_mesh_indirect = std::make_unique<MeshIndirectArgs>(m_context.GetGraphics());
		}
		const auto index_limit =
		    draw.IsIndexed()
		        ? static_cast<uint32_t>(index_source.size / index_source.guest_element_size)
		        : 0u;
		if (!draw.IsIndexed()) {
			// Copied above.
		} else if (mesh_active) {
			const auto& mesh      = state.VertexInfo(0).mesh;
			const auto& limits    = m_context.GetGraphics().mesh_shader_properties;
			const auto  max_total = std::max(1u, limits.maxMeshWorkGroupTotalCount);
			m_mesh_indirect->Record(
			    vk_buffer, *gpu_arguments.first, gpu_arguments.second, records, gpu_output,
			    {.index_bytes          = index_source.guest_element_size,
			     .index_address        = index_source.address,
			     .index_limit          = index_limit,
			     .primitive_size       = mesh.InputPrimitiveSize(),
			     .primitive_step       = mesh.InputPrimitiveStep(),
			     .primitives_per_group = mesh.primitives_per_group,
			     .max_groups = std::min(std::max(1u, limits.maxMeshWorkGroupCount[0]), max_total),
			     .max_instances = std::max(1u, limits.maxMeshWorkGroupCount[1]),
			     .max_total     = max_total});
		} else {
			m_mesh_indirect->Record(vk_buffer, *gpu_arguments.first, gpu_arguments.second, records,
			                        gpu_output, {.index_limit = index_limit, .plain = true});
		}
	}
	// Declared before the zone's scope: used after it (tracy-01 07a).
	vk::PipelineStageFlags shader_write_stages = {};
	{
	KYTY_PROFILER_BLOCK("Draw::EmitAndRecord");
	if (!mesh_active) {
		CommitVertexBuffers(buffer, vk_buffer, vertex_bindings);
	}
	if (state.ps_active && !draw.IsIndexed()) {
		SetDrawDebugPhase(buffer, submit_id, draw, 0x300u);
	}
	for (const auto* stage: stages) {
		if (stage->runtime->program->has_address_writes) {
			m_context.GetBufferCache().NoteAddressWrites(stage->runtime->program->shader_hash);
		}
	}
	CommitBindings(buffer, vk::PipelineBindPoint::eGraphics, pipeline, stages);
	if (!mesh_active) {
		CommitIndexBuffer(buffer, vk_buffer, index_binding);
	}
	if (state.ps_active && state.PsInputInfo().id_buffer_slot != UINT32_MAX && !mesh_active) {
		// Layouts reserve this dword for graphics stages (BindingLayout::reserve_object_id); a stage
		// whose shader data covers it would read the object id instead.
		for (const auto* stage: stages) {
			const auto& layout = stage->runtime->program->bindings;
			if (layout.UsesPushData() &&
			    layout.push_data_start_dword + layout.ShaderDataDwords() >
			        ShaderRecompiler::IR::PushData::ObjectIdDword) {
				static std::atomic<uint32_t> warned {0};
				if (warned.fetch_add(1, std::memory_order_relaxed) < 8u) {
					std::printf("Warning: push-data: object id overwrites shader data (hash %016" PRIx64
					            " start %u dwords %u)\n",
					            stage->runtime->program->shader_hash, layout.push_data_start_dword,
					            layout.ShaderDataDwords());
				}
			}
		}
		// The draw's VGT_OBJECT_ID for the ID buffer (the last push dword).
		const uint32_t object_id = buffer.GetUserConfig().GetObjectId();
		vk_buffer.pushConstants(pipeline.pipeline_layout, pipeline.push_constant_stages,
		                        ShaderRecompiler::IR::PushData::ObjectIdDword * sizeof(uint32_t),
		                        sizeof(object_id), &object_id);
	}
	g_draw_phases.Mark(DrawPhaseTimer::Commit);

	SetGraphicsDynamicParams(buffer, vk_buffer, vertex_stages.back(), state.depth_info, rendering);
	auto& recorded_state = buffer.GetGraphicsState();
	if (m_context.GetGraphics().attachment_feedback_loop_dynamic_enabled &&
	    (!recorded_state.feedback_valid || recorded_state.feedback != feedback_aspects)) {
		vk_buffer.setAttachmentFeedbackLoopEnableEXT(feedback_aspects);
		recorded_state.feedback_valid = true;
		recorded_state.feedback       = feedback_aspects;
	}

	LogDrawPhase(draw.Name(), "BeginRendering");
	if (!draw.IsIndexed()) {
		SetDrawDebugPhase(buffer, submit_id, draw, 0x400u);
	}
	buffer.BeginRendering(rendering);
	DrainStats::NoteBufferShader(state.ps_active && state.PsInputInfo().stage.program != nullptr ? state.PsInputInfo().stage.program->shader_hash : (state.VertexInfo(0).stage.program != nullptr ? state.VertexInfo(0).stage.program->shader_hash : 0), false);
	{
		const auto* const program =
		    state.ps_active ? state.PsInputInfo().stage.program : state.VertexInfo(0).stage.program;
		const auto* const vertex = state.VertexInfo(0).stage.program;
		const uint64_t    noted_key = program != nullptr ? program->shader_hash : 0;
		const uint64_t    noted_vs  = vertex != nullptr ? vertex->shader_hash : 0;
		LastWork::Add(LastWork::Draw, noted_key, noted_vs, draw.index_count);
		LastWork::FirstUse(pipeline.used, LastWork::Draw, noted_key, noted_vs);
	}
	if (GpuZones::Enabled()) [[unlikely]] {
		const auto* program =
		    state.ps_active ? state.PsInputInfo().stage.program : state.VertexInfo(0).stage.program;
		const auto* vertex = state.VertexInfo(0).stage.program;
		GpuZones::t_detail = {(uint64_t {draw.index_count} << 32u) | draw.instance_count,
		                      vertex != nullptr ? vertex->shader_hash : 0, draw.indirect_args};
		GpuZones::Mark(vk_buffer,
		               DrainStats::t_predicated ? DrainStats::Zone::GameDrawPredicated
		                                        : DrainStats::Zone::GameDraw,
		               program != nullptr ? program->shader_hash : 0,
		               uint64_t {rendering.width} * rendering.height * rendering.num_layers);
	}
	if (recorded_state.pipeline != pipeline.pipeline) {
		vk_buffer.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline.pipeline);
		recorded_state.pipeline = pipeline.pipeline;
		// KYTY_DEBUG_NAME_PIPELINES=1 or --rd: RenderDoc shows each graphics pipeline as
		// "ps <guest hash> vs <guest hash>" (compute: "cs <hash>"); named where it is bound, so
		// linked, optimized and memo-reused pipelines get it too . GPU thread.
		static const bool name_pipelines =
		    KYTY_GETENV("KYTY_DEBUG_NAME_PIPELINES") != nullptr || Config::RenderDocEnabled();
		if (name_pipelines) [[unlikely]] {
			Cold::MaybeNameGraphicsPipeline(*this, state, pipeline.pipeline);
		}
	}
	if (!draw.IsIndexed()) {
		SetDrawDebugPhase(buffer, submit_id, draw, 0x500u);
	}
	if (mesh_active) {
		// Replay the draw as sliced dispatches; each slice carries its own group and
		// instance offsets (in its parameter record) so the mesh shader sees the same
		// inputs as one oversized dispatch would have provided.
		if (gpu_args) {
			const auto     record = records.BufferDeviceAddress() + gpu_output +
			                    MeshIndirectArgs::RecordOffset;
			const uint32_t address[] {static_cast<uint32_t>(record),
			                          static_cast<uint32_t>(record >> 32u)};
			vk_buffer.pushConstants(pipeline.pipeline_layout,
			                        vk::ShaderStageFlagBits::eMeshEXT |
			                            vk::ShaderStageFlagBits::eFragment,
			                        0, sizeof(address), address);
			vk_buffer.drawMeshTasksIndirectEXT(records.Handle(),
			                                   gpu_output + MeshIndirectArgs::CommandOffset, 1,
			                                   sizeof(vk::DrawMeshTasksIndirectCommandEXT));
		}
		for (const auto& [slice, record]: mesh_slices) {
			const uint32_t address[] {static_cast<uint32_t>(record),
			                          static_cast<uint32_t>(record >> 32u)};
			vk_buffer.pushConstants(pipeline.pipeline_layout,
			                        vk::ShaderStageFlagBits::eMeshEXT |
			                            vk::ShaderStageFlagBits::eFragment,
			                        0, sizeof(address), address);
			vk_buffer.drawMeshTasksEXT(slice.group_count, slice.instance_count, 1);
		}
	} else {
		if (gpu_args && !draw.IsIndexed()) {
			vk_buffer.drawIndirect(records.Handle(), gpu_output, 1, sizeof(vk::DrawIndirectCommand));
		} else if (gpu_args) {
			vk_buffer.drawIndexedIndirect(records.Handle(), gpu_output + MeshIndirectArgs::RecordOffset, 1,
			                              sizeof(vk::DrawIndexedIndirectCommand));
		} else {
			recorded_draws = EmitDrawPrimitives(ucfg, vk_buffer, draw, emit, state.VertexInfo(0).stage.program->shader_hash);
		}
	}
	CountCardDraw(draw.instance_count);
	if (FrameCensus::Taking()) [[unlikely]] {
		TakeFrameDraw(buffer, draw, state, rendering, state.depth_info, pipeline.pipeline, index_source.address);
	}

	PassCensus::NoteDraw(rendering, m_context.GetBufferCache().BufferSetGeneration(),
	                     m_context.GetPipelineCache().GraphicsPipelinesCreated());

	if (!draw.IsIndexed()) {
		SetDrawDebugPhase(buffer, submit_id, draw, 0x600u);
	}
	for (const auto& stage: vertex_stages) {
		if (HasShaderBufferWrites(stage.stage)) {
			shader_write_stages |= ShaderPipelineStages(NativeShaderStage(stage.logical_stage));
		}
	}
	if (state.ps_active && HasShaderBufferWrites(state.PsInputInfo().stage)) {
		shader_write_stages |= vk::PipelineStageFlagBits::eFragmentShader;
	}
	// KYTY_DEBUG_GLOBAL_BARRIER_COUNT=1: also the draws that write memory, every 5 s (what a hazard
	// barrier before each of them, upstream 70668fbd9, would cost).
	static const bool count_writers = KYTY_GETENV("KYTY_DEBUG_GLOBAL_BARRIER_COUNT") != nullptr;
	if (count_writers) [[unlikely]] {
		Cold::CountWritingDraw(static_cast<bool>(shader_write_stages));
	}
	if (shader_write_stages) {
		// Games write per-draw feedback (atomic maxima, counters) from thousands of draws a frame.
		// PS5 orders such writes only through the game's own sync packets, so the barrier waits
		// until something may read them instead of restarting rendering after every draw.
		buffer.DeferShaderWriteBarrier(shader_write_stages);
		RecordPendingWrites(stages);
		// Bound the per-draw overlap checks.
		if (m_pending_writes.size() > 64) {
			buffer.EndRendering();
			m_pending_writes.clear();
		}
	}
	m_context.GetBufferCache().OnCommandRecorded();
	}
	g_draw_phases.Mark(DrawPhaseTimer::Record);
	// Step 1: KYTY_DEBUG_STRUCT_REPEAT=1 (zero behaviour change, after CommitBindings & pipeline).
	if (StructRepeatEnabled()) [[unlikely]] {
		g_struct_repeat.Record(state, rendering, pipeline, topology, index_source.type,
		                       draw.IsIndexed(), primitive_restart_enable,
		                       static_cast<uint32_t>(ucfg.GetPrimType()), stages);
	}
	// Step 2: KYTY_VERIFY_DRAW_TEMPLATE=1 comparison on hits, or record new template on miss.
	if (m_draw_template_active.hit || m_draw_template_active.eligible) [[unlikely]] {
		if (recorded_draws != 0) { // (The check mode's hits: this way has drawn them.)
			EndTemplateHit(true);
		}
		Cold::FinishDrawTemplate(*this, buffer, state, vertex_stages, rendering, feedback_aspects,
		                         stages, found_pipeline, shader_write_stages);
	}
	if (m_draw_memo_pending_valid && !memo_taken) {
		DrawMemoRecord(stages, found_pipeline, chain_key);
	}
	m_draw_memo_draw          = {};
	m_draw_memo_pending_valid = false;
	LogDrawPhase(draw.Name(), "DrawComplete");
	if (!draw.IsIndexed()) {
		SetDrawDebugPhase(buffer, submit_id, draw, 0x700u);
	}
	if (draw_counted) [[unlikely]] {
		Cold::LogDrawEnd(state, pipeline, emit, counters_before, draw_logged,
		                 static_cast<bool>(shader_write_stages));
	}
}

RenderExecutor::RenderExecutor(RenderContext& context): m_context(context) {}

RenderExecutor::~RenderExecutor() = default;

// KYTY_SHADOW_INTERVAL=N renders the shadow atlas (a depth-only target of 4096x4096 or more, with
// every color target masked off and depth writes on) on one frame in N; 0 never renders it. Off by
// default (N=1). Skipped draws return before their shaders and resources are looked up.
// Ported from Gabo-111/Kyty-UFC5-Optimized 7005e8ee7: in UFC 5 about half of each frame's draws go
// to an 8192x8192 shadow atlas (UFC 6: 50-58 %). Not tested in game.
static bool SkipShadowAtlasDraw(const CommandBuffer& buffer) {
	static const int64_t interval = [] {
		const char* value = KYTY_GETENV("KYTY_SHADOW_INTERVAL");
		if (value == nullptr || value[0] == 0) {
			return int64_t {1};
		}
		const auto result = std::clamp<int64_t>(std::strtoll(value, nullptr, 10), 0, 16);
		std::printf("Shadows: rendering the shadow atlas %s%lld (KYTY_SHADOW_INTERVAL)\n",
		            result == 0 ? "never, interval " : "on one frame in ", static_cast<long long>(result));
		return result;
	}();
	if (interval == 1) {
		return false;
	}
	const auto frame = static_cast<uint64_t>(buffer.GetContext().GetGpu().GetFrameNum());
	if (interval > 1 && frame % static_cast<uint64_t>(interval) == 0) {
		return false;
	}
	const auto& hw = buffer.GetRegisters();
	if (hw.GetRenderTargetMask() != 0 || !hw.GetDepthControl().z_write_enable) {
		return false;
	}
	const auto& z = hw.GetDepthRenderTarget();
	if (z.z_info.format == Prospero::DepthFormat::kInvalid || !z.size.valid) {
		return false;
	}
	return static_cast<uint32_t>(z.size.x_max) + 1u >= 4096u && static_cast<uint32_t>(z.size.y_max) + 1u >= 4096u;
}

void RenderExecutor::DrawIndex(uint64_t submit_id, CommandBuffer& buffer,
                               const DrawIndexArgs& args) {
	KYTY_PROFILER_FUNCTION();
	// KYTY_FORK_DRAWS: on the fork worker the draw may only read shared state (see forkJoin.h).
	const bool fork_worker = ForkReadOnly();
	if (!fork_worker) [[likely]] {
		g_draw_phases.Begin();
		m_context.GetBufferCache().StampGpuWrites();
	}
	if (HW::g_context_write_log.enabled) [[unlikely]] {
		TakeContextWrites();
	}

	EXIT_IF(buffer.IsInvalid());
	EXIT_IF(args.offset_source == DrawOffsetSource::DrawState && args.first_instance != 0);
	// Deferred operations are the GPU thread's (it runs them at its next draw).
	if (!g_fork_on || (!ForkWorker() && t_fork_quiesce == nullptr)) [[likely]] {
		DrawPhaseTimer::ProbeScope probe(g_draw_phases, DrawPhaseTimer::PendingOps);
		m_context.GetCommandScheduler().PopPendingOperations(false);
	}
	auto& ucfg   = buffer.GetUserConfig();
	auto& sh_ctx = buffer.GetShaders();

	buffer.SetDebugInfo(static_cast<uint32_t>(CommandBufferDebugOp::DrawIndex), submit_id,
	                    args.index_count, 0, 1, args.instance_count,
	                    reinterpret_cast<uint64_t>(args.index_addr));

	// The GPU thread holds the lock for the fork worker (it waits for it).
	struct RenderLock {
		Common::Mutex* mutex;
		explicit RenderLock(Common::Mutex* m): mutex(m) {
			if (mutex != nullptr) [[likely]] {
				mutex->Lock();
			}
		}
		~RenderLock() {
			if (mutex != nullptr) [[likely]] {
				mutex->Unlock();
			}
		}
	} lock {fork_worker || (g_fork_on && t_fork_quiesce != nullptr) ? nullptr : &m_context.GetMutex()};
	if (args.index_count == 0 || args.instance_count == 0) {
		g_pm4_ops.outcome = Pm4OpTimer::Empty;
		return;
	}
	if (fork_worker) [[unlikely]] {
		// Metadata operations, depth copies and resolves, GPU arguments, widened 8-bit indices.
		const auto& hw       = buffer.GetRegisters();
		const auto& override = hw.GetDepthRenderOverride();
		const auto  mode     = hw.GetColorControl().mode;
		if (mode == static_cast<uint8_t>(CbColorMode::EliminateFastClear) ||
		    mode == static_cast<uint8_t>(CbColorMode::FmaskDecompress) ||
		    mode == static_cast<uint8_t>(CbColorMode::DccDecompress) || mode == 3 ||
		    (mode == 0 && (override.force_z_dirty || override.force_stencil_dirty)) ||
		    args.indirect_args != 0) {
			(void)ForkBail("special draw");
			return;
		}
	}
	// The 8-bit index copy below reads guest memory at its address.
	if (static_cast<Prospero::IndexType>(args.index_type_and_size) == Prospero::IndexType::kIndex8 &&
	    ForkBailHard("8-bit indices")) [[unlikely]] {
		return;
	}
	if (SkipShadowAtlasDraw(buffer)) {
		g_pm4_ops.outcome = Pm4OpTimer::Empty;
		return;
	}

	// A color metadata operation, depth copy or resolve instead of a draw.
	const auto operation =
	    ConsumeMetadataColorOperation(buffer, args.render_target_slice_offset)
	        ? Pm4OpTimer::MetadataOp
	    : DepthStencilCopy(buffer)            ? Pm4OpTimer::DepthCopy
	    : ResolveColorTargets(buffer, args.render_target_slice_offset) ? Pm4OpTimer::Resolve
	                                                                   : Pm4OpTimer::Drawn;
	if (operation != Pm4OpTimer::Drawn) {
		g_pm4_ops.outcome = operation;
		ResetBindings();
		return;
	}

	if (!DrawHasValidVertexShader(sh_ctx)) {
		g_pm4_ops.outcome = Pm4OpTimer::NoShader;
		return;
	}
	if (DrawTestsWatched()) [[unlikely]] {
		NoteDrawTests(sh_ctx);
	}

	if (graphics_debug_dump_enabled()) {
		LOGF("GraphicsRenderDrawIndex():Shader:\n");
		uc_print("GraphicsRenderDrawIndex():UserConfig:", ucfg);
		hw_print(buffer);

		LOGF("GraphicsRenderDrawIndex():Parameters:\n"
		     "\t index_type_and_size = 0x%08" PRIx32 "\n"
		     "\t index_count         = 0x%08" PRIx32 "\n"
		     "\t index_addr          = 0x%016" PRIx64 "\n"
		     "\t instance_count      = 0x%08" PRIx32 "\n"
		     "\t base_vertex         = 0x%08" PRIx32 "\n"
		     "\t first_instance      = 0x%08" PRIx32 "\n",
		     args.index_type_and_size, args.index_count,
		     reinterpret_cast<uint64_t>(args.index_addr), args.instance_count,
		     static_cast<uint32_t>(args.base_vertex), args.first_instance);
	}

	uc_check(ucfg);

	// The register checks passed for the chain's draw, and no context register changed since.
	if (!(m_draw_chain.valid &&
	      ContextUnchanged(m_draw_chain.cx_writes, m_draw_chain.cx_hash,
	                       buffer.GetRegisters().ContentHash()) &&
	      DrawChainEnabled())) {
		hw_check(buffer);
	}

	vk::PrimitiveTopology topology = vk::PrimitiveTopology::ePointList;
	if (!GetDrawTopology(ucfg, topology)) {
		g_pm4_ops.outcome = Pm4OpTimer::NoShader;
		return;
	}

	DrawIndexBufferSource index_source {};
	index_source.address = reinterpret_cast<uint64_t>(args.index_addr);
	switch (static_cast<Prospero::IndexType>(args.index_type_and_size)) {
		case Prospero::IndexType::kIndex16:
			index_source.type               = vk::IndexType::eUint16;
			index_source.guest_element_size = 2;
			break;
		case Prospero::IndexType::kIndex32:
			index_source.type               = vk::IndexType::eUint32;
			index_source.guest_element_size = 4;
			break;
		case Prospero::IndexType::kIndex8:
			index_source.guest_element_size = 1;
			break;
		default: EXIT("unknown index_type_and_size: %u\n", args.index_type_and_size);
	}
	// A GPU-args draw reads its indices on the GPU; register the whole index buffer.
	index_source.size = static_cast<uint64_t>(args.indirect_args != 0 ? args.index_limit : args.index_count) *
	                    index_source.guest_element_size;
	// GPU-args draws are mesh-emulated, which does not implement restart; skip the CPU scan.
	const bool primitive_restart =
	    args.indirect_args == 0 && ResolvePrimitiveRestart(buffer, index_source);

	std::vector<uint16_t> expanded_indices;
	if (index_source.guest_element_size == 1 && args.indirect_args == 0) {
		EXIT_NOT_IMPLEMENTED(args.index_addr == nullptr);
		const auto* src = static_cast<const uint8_t*>(args.index_addr);
		expanded_indices.resize(args.index_count);
		for (uint32_t i = 0; i < args.index_count; i++) {
			expanded_indices[i] = primitive_restart && src[i] == 0xffu ? 0xffffu : src[i];
		}
		index_source.host_data = expanded_indices.data();
		index_source.size      = expanded_indices.size() * sizeof(uint16_t);
	}

	const DrawCallInfo draw {CommandBufferDebugOp::DrawIndex, args.index_count,
	                        args.instance_count, args.first_instance, args.indirect_args};
	// One pass, or one per group of slots when the draw binds one surface to several slots.
	const auto aliased    = AliasedColorSlots(buffer.GetRegisters());
	uint64_t   pixel_hash = 0;
	for (const uint32_t filter: {~aliased, aliased}) {
		if (filter == 0) {
			continue;
		}
		m_color_slot_filter = filter;
		DrawRenderState state;
		const bool      prepared =
		    PrepareDrawRenderState(buffer, draw, args.render_target_slice_offset, state,
		                           topology, primitive_restart);
		m_color_slot_filter = ~0u;
		if (!prepared || ForkBailed()) {
			if (ForkBailed()) { // (Not when it is only not prepared: a hit that ends so is a draw that is missing.)
				EndTemplateHit(false);
			}
			g_pm4_ops.outcome = Pm4OpTimer::NotPrepared;
			ResetBindings();
			return;
		}
		if (StampTraceEnabled()) [[unlikely]] {
			for (uint32_t i = 0; i < state.color_count; i++) {
				StampTraceDraw(state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0,
				               state.color_info[i].desc.info.data.address);
			}
		}

		if (g_draw_phases.Active() && ChainStatsEnabled()) [[unlikely]] {
			NoteChain(state);
		}
		if (HW::g_context_write_log.enabled) [[unlikely]] {
			NoteContextWrites(state);
		}
		LogDrawStateIfNeeded(buffer, draw, state, args.index_type_and_size,
		                     args.index_addr);

		const bool indirect = args.offset_source == DrawOffsetSource::IndirectArgs;
		const auto [vertex_offset, instance_offset] =
		    indirect ? std::pair<int32_t, uint32_t> {0, args.first_instance}
		             : ResolveDrawOffsets(ucfg.GetIndexOffset(), state.VertexInfo(0));

		DrawEmitInfo emit {};
		emit.vertex_offset  = vertex_offset + args.base_vertex;
		emit.first_instance = instance_offset;

		ExecutePreparedDraw(submit_id, buffer, draw, state, topology, emit, index_source,
		                    primitive_restart);
		ResetBindings();
		pixel_hash = state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0;
	}
	if (!fork_worker) [[likely]] {
		g_draw_phases.End(pixel_hash);
	}
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void RenderExecutor::DrawAuto(uint64_t submit_id, CommandBuffer& buffer, const DrawAutoArgs& args) {
	KYTY_PROFILER_FUNCTION();
	g_draw_phases.Begin(true);
	m_context.GetBufferCache().StampGpuWrites();

	EXIT_IF(buffer.IsInvalid());
	EXIT_IF(args.offset_source == DrawOffsetSource::DrawState && args.first_instance != 0);
	{
		DrawPhaseTimer::ProbeScope probe(g_draw_phases, DrawPhaseTimer::PendingOps);
		m_context.GetCommandScheduler().PopPendingOperations(false);
	}
	auto& ucfg   = buffer.GetUserConfig();
	auto& sh_ctx = buffer.GetShaders();

	buffer.SetDebugInfo(static_cast<uint32_t>(CommandBufferDebugOp::DrawIndexAuto), submit_id,
	                    args.vertex_count, 0, args.first_vertex, args.instance_count,
	                    args.first_instance);

	Common::LockGuard lock(m_context.GetMutex());
	if (args.vertex_count == 0 || args.instance_count == 0) {
		g_pm4_ops.outcome = Pm4OpTimer::Empty;
		return;
	}
	if (SkipShadowAtlasDraw(buffer)) {
		g_pm4_ops.outcome = Pm4OpTimer::Empty;
		return;
	}

	// A color metadata operation, depth copy or resolve instead of a draw.
	const auto operation =
	    ConsumeMetadataColorOperation(buffer, args.render_target_slice_offset)
	        ? Pm4OpTimer::MetadataOp
	    : DepthStencilCopy(buffer)            ? Pm4OpTimer::DepthCopy
	    : ResolveColorTargets(buffer, args.render_target_slice_offset) ? Pm4OpTimer::Resolve
	                                                                   : Pm4OpTimer::Drawn;
	if (operation != Pm4OpTimer::Drawn) {
		g_pm4_ops.outcome = operation;
		ResetBindings();
		return;
	}

	if (!DrawHasValidVertexShader(sh_ctx)) {
		g_pm4_ops.outcome = Pm4OpTimer::NoShader;
		return;
	}
	if (DrawTestsWatched()) [[unlikely]] {
		NoteDrawTests(sh_ctx);
	}

	if (graphics_debug_dump_enabled()) {
		LOGF("GraphicsRenderDrawIndexAuto():Shader:\n");
		uc_print("GraphicsRenderDrawIndexAuto():UserConfig:", ucfg);
		hw_print(buffer);

		LOGF("GraphicsRenderDrawIndexAuto():Parameters:\n"
		     "\t vertex_count        = 0x%08" PRIx32 "\n"
		     "\t instance_count      = 0x%08" PRIx32 "\n"
		     "\t first_vertex        = 0x%08" PRIx32 "\n"
		     "\t first_instance      = 0x%08" PRIx32 "\n",
		     args.vertex_count, args.instance_count, args.first_vertex, args.first_instance);
	}

	uc_check(ucfg);

	hw_check(buffer);

	const DrawCallInfo draw {CommandBufferDebugOp::DrawIndexAuto, args.vertex_count,
	                         args.instance_count, args.first_instance, args.indirect_args};

	vk::PrimitiveTopology topology = vk::PrimitiveTopology::ePointList;
	if (!GetDrawTopology(ucfg, topology)) {
		g_pm4_ops.outcome = Pm4OpTimer::NoShader;
		ResetBindings();
		return;
	}
	// One pass, or one per group of slots when the draw binds one surface to several slots.
	const auto aliased    = AliasedColorSlots(buffer.GetRegisters());
	uint64_t   pixel_hash = 0;
	for (const uint32_t filter: {~aliased, aliased}) {
		if (filter == 0) {
			continue;
		}
		m_color_slot_filter = filter;
		DrawRenderState state;
		const bool      prepared =
		    PrepareDrawRenderState(buffer, draw, args.render_target_slice_offset, state,
		                           topology, false);
		m_color_slot_filter = ~0u;
		if (!prepared) {
			g_pm4_ops.outcome = Pm4OpTimer::NotPrepared;
			ResetBindings();
			return;
		}
		if (StampTraceEnabled()) [[unlikely]] {
			for (uint32_t i = 0; i < state.color_count; i++) {
				StampTraceDraw(state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0,
				               state.color_info[i].desc.info.data.address);
			}
		}

		const bool rect_list = Prospero::IsRectList(ucfg.GetPrimType());
		if (rect_list && state.VertexInfo(0).buffers_num == 0 &&
		    state.VertexInfo(0).stage.program->param_export_mask == 0 &&
		    state.PsInputInfo().input_num != 0) {
			if (graphics_debug_dump_enabled()) {
				LOGF("DrawIndexAuto: skipping rect-list draw with no VS param exports and PS inputs: "
				     "ps_inputs=%u ps=0x%016" PRIx64 " es=0x%016" PRIx64 " gs=0x%016" PRIx64 "\n",
				     state.PsInputInfo().input_num, sh_ctx.GetPs().ps_regs.data_addr,
				     sh_ctx.GetVs().es_regs.data_addr, sh_ctx.GetVs().gs_regs.data_addr);
			}
			g_pm4_ops.outcome = Pm4OpTimer::RectListSkip;
			ResetBindings();
			return;
		}

		LogDrawStateIfNeeded(buffer, draw, state, 0, nullptr);

		const bool indirect = args.offset_source == DrawOffsetSource::IndirectArgs;
		const auto [vertex_offset, instance_offset] =
		    indirect ? std::pair<int32_t, uint32_t> {0, args.first_instance}
		             : ResolveDrawOffsets(ucfg.GetIndexOffset(), state.VertexInfo(0));
		DrawEmitInfo emit {};
		emit.first_vertex =
		    static_cast<uint32_t>(vertex_offset + static_cast<int32_t>(args.first_vertex));
		emit.first_instance = instance_offset;

		DrawIndexBufferSource index_source {};
		ExecutePreparedDraw(submit_id, buffer, draw, state, topology, emit, index_source, false);
		ResetBindings();
		pixel_hash = state.ps_active ? state.PsInputInfo().stage.program->shader_hash : 0;
	}
	g_draw_phases.End(pixel_hash);
}

bool RenderExecutor::ResolveColorTargets(CommandBuffer& buffer, uint32_t render_target_slice_offset) {
	const auto& hw = buffer.GetRegisters();
	if (hw.GetColorControl().mode != 3) {
		return false;
	}

	const auto& src_rt = hw.GetRenderTarget(0);
	const auto& dst_rt = hw.GetRenderTarget(1);
	if (src_rt.base.addr == 0 || dst_rt.base.addr == 0) {
		return false;
	}

	RenderColorInfo src {};
	RenderColorInfo dst {};
	ResolveRenderColorTarget(buffer, src, render_target_slice_offset, 0, true, true);
	ResolveRenderColorTarget(buffer, dst, render_target_slice_offset, 1, true, true);
	if (!src.image_id || !dst.image_id) {
		return false;
	}
	if (src.desc.info.data.address == dst.desc.info.data.address &&
	    src.guest_mip_level == dst.guest_mip_level &&
	    src.guest_array_layer == dst.guest_array_layer) {
		return true;
	}

	auto& cache = m_context.GetTextureCache();
	cache.MarkGpuWritten(dst.image_id);
	auto& source      = cache.GetImage(src.image_id);
	auto& destination = cache.GetImage(dst.image_id);
	destination.Resolve(source,
	                    {src.desc.view_info.base_level, 1, src.desc.view_info.base_layer, 1},
	                    {dst.desc.view_info.base_level, 1, dst.desc.view_info.base_layer, 1});
	return true;
}

} // namespace Libs::Graphics
