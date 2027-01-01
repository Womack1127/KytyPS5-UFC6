// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// How a draw gets its vertex buffers, for fork_vertex_tests (included by forkHooks/engine.h inside Libs::Graphics). The
// types and functions between the tables in guest memory and the prepared draw are the engine's (fork_vertex_cut.inc);
// shader programs, their resources and all register state but the table pointers are left out.
// (Included inside a namespace: the engine's headers it needs are included by the test in front of engine.h's own.)

struct ShaderStageRuntime {};
struct ShaderClipSpaceTransform {};
struct ShaderMeshInputInfo {};
struct ShaderTessellationInputInfo {};
struct ShaderPixelInputInfo {};
struct ShaderParams {
	std::span<const uint32_t> code, back_code;
	uint64_t                  hash            = 0;
	uint32_t                  user_data_count = 0;
	std::array<uint32_t, 4>   user_data {};
};
struct GraphicsStageRegisters {
	std::array<uint32_t, 4> vertex {};
};
struct SpeculatedStage {
	const void* source            = nullptr;
	uint32_t    permutation_index = UINT32_MAX;
	struct Plan {
	} plan;
};
struct PreparedComputeStage {
	bool valid = false;
};
#define FORK_VERTEX_TYPES
#include "fork_vertex_cut.inc"
#undef FORK_VERTEX_TYPES

struct GraphicContext {};
constexpr uint32_t RENDER_COLOR_ATTACHMENTS_MAX = 8;
class PipelineCache {
public:
	bool SpeculateGraphicsPrograms(const HW::Context& ctx, const HW::Shader& sh, const HW::UserConfig& user_config,
	                               const BufferCache& buffers, SpeculatedDraw& draw);
#define FORK_VERTEX_DECLARATIONS
#include "fork_vertex_cut.inc"
#undef FORK_VERTEX_DECLARATIONS
	// GetGraphicsPrograms' part up to the stage inputs, and its rule for a worker without a prepared draw whose reads
	// stand. Null: the worker gave the draw up.
	const ShaderVertexInputInfo* VertexInputs(const HW::Context& context, const HW::Shader& shaders,
	                                          const HW::UserConfig& user_config,
	                                          std::array<ShaderVertexInputInfo, 3>& vertex_info);

private:
	struct Programs {
		std::array<std::atomic<uint64_t>, 4> speculation_failures {};
		struct {
			std::atomic<uint64_t> inputs_changed {0}, inputs_taken {0};
		} speculation;
		static constexpr bool verify_speculation = false;
		template <class Info>
		bool Speculate(const ShaderParams&, const Info&, ShaderType, const BufferCache&, SpeculatedReadSet&, SpeculatedStage& out) {
			out.source = this; // (No resources: such reads refuse held pages, see ReadShaderGuestMemoryAhead.)
			return true;
		}
		void ResolveSpeculatedPermutations(SpeculatedDraw&, bool, bool) {}
	} m_programs;
	Programs* const m_program_cache = &m_programs;
	GraphicContext  m_graphics;
};
