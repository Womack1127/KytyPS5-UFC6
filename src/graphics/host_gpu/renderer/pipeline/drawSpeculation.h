// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_DRAWSPECULATION_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_DRAWSPECULATION_H_

#include "graphics/guest_gpu/hardwareContext.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/shader.h"
#include "graphics/shader/shaderCompiler.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>
#include <xmmintrin.h>

namespace Libs::Graphics {

// One stage's resources, materialized ahead of its draw on the draw speculation thread (see
// DrawSpeculator), with every read that produced them. The GPU thread adopts them instead of
// materializing when the draw has the same program source, user data and shader base and every
// read still gives the same result (see ShaderRecompiler::IR::ReadsUnchanged).
// Fast 64-bit hash over dword-aligned guest memory reads recorded by the speculator thread.
[[nodiscard]] inline uint64_t HashSpeculatedReadDwords(std::span<const uint32_t> values) noexcept {
	uint64_t h = 0x9e3779b97f4a7c15ull ^ (static_cast<uint64_t>(values.size()) * 0xbf58476d1ce4e5b9ull);
	for (const uint32_t v: values) {
		h ^= static_cast<uint64_t>(v) + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
		h *= 0xbf58476d1ce4e5b9ull;
		h ^= h >> 31u;
	}
	return h;
}

// One guest memory range read by ReadShaderGuestMemoryAhead during stage speculation, with a hash
// of the bytes read so DrawSpeculator::ReadsCurrent can verify both GPU-dirty overlap and
// completed readback publications without re-running full resource materialization.
struct SpeculatedReadRange {
	uint64_t address = 0;
	uint32_t size    = 0;
	uint64_t hash    = 0;
};

struct SpeculatedReadSet {
	static constexpr uint32_t MaxRanges = 32;
	std::array<SpeculatedReadRange, MaxRanges> ranges {};
	uint32_t                                   count    = 0;
	bool                                       complete = true;

	void Reset() noexcept {
		count    = 0;
		complete = true;
	}

	void Record(uint64_t address, uint32_t size, uint64_t hash) noexcept {
		if (!complete || size == 0) {
			return;
		}
		for (uint32_t i = 0; i < count; i++) {
			if (ranges[i].address == address && ranges[i].size == size) {
				if (ranges[i].hash != hash) {
					complete = false;
				}
				return;
			}
		}
		if (count >= MaxRanges) {
			complete = false;
			return;
		}
		ranges[count++] = {.address = address, .size = size, .hash = hash};
	}
};

// Pure function of (program, snapshot). Holds no cache pointers and no Vulkan handles.
struct StagePlan {
	const void* source      = nullptr; // SourceEntry; null = no plan. Not runtime.program: that points into a vector that can move.
	uint64_t    image_key   = 0;
	uint64_t    sampler_key = 0;
};

// The plan's key of a stage's image or sampler descriptors; never 0.
inline constexpr uint64_t PlanImageSeed   = 0x2545f4914f6cdd1dull;
inline constexpr uint64_t PlanSamplerSeed = 0x517cc1b727220a95ull;
[[nodiscard]] uint64_t HashPlanDescriptors(
    std::span<const ShaderRecompiler::IR::DescriptorValue> values, uint64_t seed) noexcept;

// KYTY_BIND_PLAN=1 (samplers only) / =2 (samplers and images); 0/unset = off.
[[nodiscard]] int BindPlanMode() noexcept;

struct SpeculatedStage {
	const void*                                  source = nullptr; // The program cache's entry.
	std::vector<uint32_t>                        user_data;
	uint64_t                                     shader_base = 0;
	ShaderRecompiler::IR::ResourceSnapshot       snapshot;
	ShaderRecompiler::IR::ResourceSpecialization specialization;
	ShaderRecompiler::IR::ReadLog                reads;
	// Pre-resolved permutation index in source->permutations (UINT32_MAX: none), found on the
	// speculator thread under programs_mutex (shared), and the push-data cursor it was resolved at.
	uint32_t                                     permutation_index       = UINT32_MAX;
	uint32_t                                     permutation_push_cursor = 0;
	// A dispatch's group counts, which a compute refresh may read (KYTY_SPECULATE_DISPATCHES).
	std::array<uint32_t, 3>                      workgroup_counts {};
	// Precomputed descriptor-array keys filled after permutation resolution (KYTY_BIND_PLAN).
	StagePlan                                    plan;
};

// KYTY_SPECULATE_DISPATCHES=1: the speculation walk also refreshes a dispatch's compute stage
// ahead (DISPATCH_DIRECT, and DISPATCH_INDIRECT without thread dimensions), numbered with the
// draws, and the dispatch adopts it as a draw stage does.
[[nodiscard]] bool SpeculateDispatchesEnabled() noexcept;
// The same, but off in every other window with KYTY_DEBUG_AB=specdispatch. Toggling only costs a
// restart of the walk: each side numbers dispatches by its own reading, a numbering that no longer
// matches is a packet mismatch (no adoption), and Take restarts the walk.
[[nodiscard]] bool SpeculateDispatchesNow() noexcept;

// What preparing a non-tessellated draw's stage inputs reads from registers (see
// PrepareGraphicsStages), copied whole where that is cheap. Filled with memset and memcpy so that
// equal registers give equal bytes: the speculation's registers replay the GPU thread's, so a
// difference means the replay went astray, or a field the preparation reads changed.
struct GraphicsStageRegisters {
	HW::VertexShaderInfo                           vertex;
	HW::PixelShaderInfo                            pixel;
	HW::ShaderRegisters                            shader;
	HW::BlendControl                               blend0;
	HW::ClipControl                                clip;
	HW::ModeControl                                mode;
	HW::GeControl                                  ge;
	std::array<float, 4>                           viewport0; // xscale, yscale, xoffset, yoffset
	std::array<Prospero::ColorComponentMapping, 8> export_mapping;
	uint32_t                                       shader_stages    = 0;
	uint32_t                                       prim_type        = 0;
	bool                                           rt0_blend_bypass = false;
	bool                                           pixel_active     = false;
	uint8_t                                        rt_half_float_mask = 0;
};

// A draw's stage inputs, prepared ahead as GetGraphicsPrograms prepares them. The GPU thread
// takes them instead of preparing when its registers copy to the same bytes, no shader was
// registered since, and the vertex tables the preparation read are unchanged: preparation depends
// on nothing else.
struct PreparedGraphicsStages {
	bool                   valid = false;
	GraphicsStageRegisters registers;
	uint64_t               shader_map_version = 0;
	VertexTableReads       vertex_tables;
	ShaderVertexInputInfo  vertex_info;
	ShaderPixelInputInfo   pixel_info;
	ShaderParams           vertex_params;
	ShaderParams           pixel_params;
};

// What preparing a dispatch's compute stage inputs reads from registers (see
// SpeculateComputeProgram / GetComputeProgram), copied with memset and memcpy so that equal
// registers give equal bytes.
struct ComputeStageRegisters {
	HW::ComputeShaderInfo compute;
	HW::ShaderRegisters   shader;
};

// A dispatch's compute stage inputs, prepared ahead as GetComputeProgram prepares them. The GPU
// thread takes them instead of calling PrepareProgram and taking m_mutex when its registers,
// initiator, group counts and shader map version match and the reads are current.
struct PreparedComputeStage {
	bool                   valid = false;
	ComputeStageRegisters  registers;
	uint32_t               initiator          = 0;
	uint64_t               shader_map_version = 0;
	uint64_t               shader_hash        = 0;
	ShaderComputeInputInfo input_info;
};

struct SpeculatedDraw {
	static constexpr uint32_t Vertex = 0; // The vertex or mesh stage of a non-tessellated draw.
	static constexpr uint32_t Pixel  = 1;
	// A stage without a source was not speculated.
	std::array<SpeculatedStage, 2> stages;
	PreparedGraphicsStages         prepared;
	PreparedComputeStage           prepared_compute;
	// Guest memory ranges read while materializing `stages`, recorded on the speculator thread.
	SpeculatedReadSet              read_set;
	// Recorded by the speculation thread before its reads: the BDA epoch (0: epochs off), and how
	// many draws the GPU thread had finished.
	uint64_t read_epoch = 0;
	uint64_t read_after = 0;
	// LibKernel::Memory::BackingWriteGeneration() before the reads (KYTY_SPEC_BACKING_GEN).
	uint64_t backing_writes = 0;
	// Set by DrawSpeculator::Take: the epoch is unchanged and either no buffer/image became
	// GPU-written since the reads (`global_reads_current`) or none of `read_set`'s ranges were
	// affected by a GPU write or readback publication (KYTY_SPEC_READS_PRECISE).
	bool reads_current        = false;
	bool global_reads_current = false;
};

// The GPU thread's current draw, when it was speculated: set around the draw packet's handler.
inline thread_local SpeculatedDraw* t_speculated_draw = nullptr;

} // namespace Libs::Graphics

#endif /* EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PIPELINE_DRAWSPECULATION_H_ */
