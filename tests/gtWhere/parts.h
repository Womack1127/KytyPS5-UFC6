// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The way of one draw and of one compute step through the marks, for gt_where_tests and gt_stops_tests: which kind of work the thread has
// to be in between two marks. The marks that count something or take a place of their own are the engine's lines, cut out of its files
// (gt_parts_cut.inc, made by cut.cmake; that the lines stand around the right work in the engine is checked there, too). A test includes
// this where its DrawPhaseTimer and g_draw_phases are. (No include guard for that reason.)
namespace Parts {

enum class ShaderType { Vertex, Pixel, Compute };
struct Info {
	std::vector<uint32_t> buffers, images;
};
struct Program {
	ShaderType stage = ShaderType::Vertex;
	Info       info;
};
struct Prepared {
	std::vector<uint32_t> images;
	bool                  image_group_kept = false;
};
struct VertexBindings {
	uint32_t count = 0;
};
struct IndexBinding {
	const void* buffer = nullptr;
};
struct State {
	uint32_t color_count = 0;
	struct {
		bool image_id = false;
	} depth_info;
};
struct BindStats {
	std::array<uint64_t, 2> rebind_ticks {}, rebind_count {};
};
[[maybe_unused]] static BindStats g_bind_stats;
[[maybe_unused]] static bool      BindStatsEnabled() { return false; }
[[maybe_unused]] static void      NoteBindingRepeat(const Prepared&, int) {}
#include "gt_parts_cut.inc"

struct Stage {
	Program  program;
	Prepared prepared;
	uint32_t from_small_cache = 0;
	Stage(ShaderType type, uint32_t buffers, uint32_t images, bool kept, uint32_t small) {
		program.stage             = type;
		program.info              = {std::vector<uint32_t>(buffers), std::vector<uint32_t>(images)};
		prepared.images           = program.info.images;
		prepared.image_group_kept = kept;
		from_small_cache          = small;
	}
};
struct DrawCase {
	std::vector<Stage> stages;
	VertexBindings     vertex;
	IndexBinding       index;
	State              state;
	bool               targets_kept = false, pipeline_found = false;
	bool               card_arguments = false; // An indirect draw.
	bool               new_view = false, new_epoch = false;
	// Where the small tables and memories do not serve (misses.h): behind the look-up of targets, in FindBuffers, in RebindBuffers, at the vertex buffers.
	std::function<void()> targets, find, bind, vertices;
	static void           Run(const std::function<void()>& missed) {
        if (missed) {
            missed();
        }
	}
};

// `work(kind)`: the engine works here, and it has to count as this kind. From behind the tests of a draw to its commands.
template <class Work>
void Draw(DrawCase& draw, Work&& work) {
	using GtWhere::Part;
	g_draw_phases.Mark(DrawPhaseTimer::Setup);
	work(GtWhere::LookUp);
	g_draw_phases.Mark(DrawPhaseTimer::VertexParams);
	g_draw_phases.Mark(DrawPhaseTimer::PixelParams);
	work(GtWhere::LookUp);
	g_draw_phases.Mark(DrawPhaseTimer::PixelProgram);
	g_draw_phases.Mark(DrawPhaseTimer::VertexProgram);
	work(GtWhere::Targets); // PrepareDrawRenderState
	DrawCase::Run(draw.targets);
	g_draw_phases.Mark(DrawPhaseTimer::Targets);
	work(GtWhere::Textures); // StageRecord
	for (auto& stage: draw.stages) { // PrepareBindings
		StageBegins(stage.program, stage.prepared);
		work(GtWhere::Textures);
		TexturesDone(stage.program, stage.prepared);
		work(GtWhere::Views); // The samplers.
		SamplersDone(stage.program);
		work(GtWhere::Textures); // Bindless tables, and the next stage's StageRecord.
	}
	g_draw_phases.Mark(DrawPhaseTimer::StageBindings);
	work(GtWhere::Buffers); // PrepareGraphicsBindings: FindBuffers
	DrawCase::Run(draw.find);
	if (draw.new_epoch) { // RenderContext::PrepareBda
		const Part place(GtWhere::Addresses);
		work(GtWhere::Addresses);
	}
	g_draw_phases.Mark(DrawPhaseTimer::FindBuffers);
	for (auto& stage: draw.stages) { // RebindImages
		if (stage.program.info.images.empty()) {
			continue;
		}
		Images(stage.program, stage.prepared.image_group_kept, [&] {
			work(GtWhere::Textures);
			if (draw.new_view) { // Image::FindView
				const Part place(GtWhere::Views);
				work(GtWhere::Views);
			}
			work(GtWhere::Textures);
		});
	}
	g_draw_phases.Mark(DrawPhaseTimer::RebindImages);
	for (auto& stage: draw.stages) { // RebindBuffers
		work(GtWhere::Buffers);
		BuffersDone(stage.program, stage.from_small_cache);
		work(GtWhere::Buffers); // The tables and constants of this draw.
	}
	DrawCase::Run(draw.bind);
	work(GtWhere::Buffers); // AcquireVertexBuffers, PrepareIndexBuffer
	DrawCase::Run(draw.vertices);
	VertexDone(draw.vertex, draw.index);
	work(GtWhere::Targets); // AcquireRenderTargets
	TargetsDone(draw.state, draw.targets_kept);
	work(GtWhere::Pipelines);
	PipelineDone(draw.card_arguments, false, draw.pipeline_found);
	if (draw.card_arguments) {
		work(GtWhere::Buffers);
	}
	g_draw_phases.Mark(DrawPhaseTimer::Records);
	work(GtWhere::Record);
	g_draw_phases.Mark(DrawPhaseTimer::Commit);
	work(GtWhere::Commands);
	g_draw_phases.Mark(DrawPhaseTimer::Record);
}

// RenderExecutor::DispatchDirect and DispatchIndirect, from behind the render lock. `pipeline()`: GetComputePipeline.
template <class Work, class Pipeline>
void Step(Stage& stage, bool indirect, bool new_epoch, Work&& work, Pipeline&& pipeline) {
	GtWhere::Mark(GtWhere::LookUp);
	work(GtWhere::LookUp);
	g_draw_phases.BeginStep();
	work(GtWhere::Caches); // What it clears, the end of a render pass.
	pipeline();
	work(GtWhere::Caches);
	StageBegins(stage.program, stage.prepared);
	work(GtWhere::Textures);
	TexturesDone(stage.program, stage.prepared);
	work(GtWhere::Views);
	SamplersDone(stage.program);
	work(GtWhere::Buffers); // FindBuffers
	if (new_epoch) {
		const GtWhere::Part place(GtWhere::Addresses);
		work(GtWhere::Addresses);
	}
	if (!stage.program.info.images.empty()) {
		Images(stage.program, stage.prepared.image_group_kept, [&] { work(GtWhere::Textures); });
	}
	work(GtWhere::Buffers);
	BuffersDone(stage.program, stage.from_small_cache);
	work(GtWhere::Buffers);
	if (indirect) {
		GtWhere::Mark(GtWhere::Caches);
		work(GtWhere::Caches); // The pass that divides thread counts.
	}
	g_draw_phases.EndStep();
	work(GtWhere::Record); // Its descriptors.
	GtWhere::Mark(GtWhere::Commands);
	work(GtWhere::Commands);
}

} // namespace Parts
