// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// A look-ahead in place of DrawSpeculator, for fork_vertex_tests: it prepares all draws up to the end of the run at once, in
// Restart, on the thread that calls it (as a thread of its own would, t_look_ahead). So what it read is always older than
// the draw, and the same in every run of the test. Whether its reads still stand is the engine's ReadsCurrent.
class DrawSpeculator {
public:
	struct Cursor {
		std::span<const uint32_t> commands;
		uint32_t                  offset_dw = 0;
	};
	explicit DrawSpeculator(RenderContext& renderer): m_renderer(renderer) {}
	DrawSpeculator(RenderContext& renderer, int, uint32_t, uint32_t, const char*): m_renderer(renderer) {}
	void            Restart(CommandProcessor& registers, std::span<const Cursor> stack);
	SpeculatedDraw* Take(const uint32_t* packet);
	void            Release(SpeculatedDraw* draw);
	void            Halt() { m_draws.clear(); }
	void            Skip(uint64_t draws) {
        m_gpu_seq += draws;
        m_gpu_next = m_gpu_seq;
	}

private:
	[[nodiscard]] bool ReadsCurrent(const SpeculatedDraw& draw, bool& global_current);

	RenderContext&                                             m_renderer;
	std::map<const uint32_t*, std::unique_ptr<SpeculatedDraw>> m_draws;
	std::unique_ptr<SpeculatedDraw>                            m_taken;
	std::atomic<uint64_t>                                      m_gpu_next {0};
	uint64_t m_gpu_seq = 0, m_seen_buffer_writes = 0, m_seen_image_writes = 0, m_last_buffer_write_seq = 0,
	         m_last_image_write_seq = 0, m_carry_epoch = 0;
};
