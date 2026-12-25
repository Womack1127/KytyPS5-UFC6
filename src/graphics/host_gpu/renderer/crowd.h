// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CROWD_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CROWD_H_

#include <cstdint>

// The "Reduced" crowd of UFC 6 (launcher: Settings > Graphics > Crowd, or the menu in the game). The game's own switch
// knows all or nothing. The crowd is known here by its vertex shaders (ufc6/lab/HANDOFF.md, 6 December 2026): about
// 1350 draws of a fight's 3750. Reduced draws the first half of the people of every group, and leaves out the pass
// that only notes how the crowd moves (for the upscaler and motion blur).
// KYTY_CROWD_REDUCED=1 starts with it.
namespace Libs::Graphics::Crowd {

[[nodiscard]] bool Reduced() noexcept;
void               SetReduced(bool reduced) noexcept;
// A crowd draw was seen in this session: the crowd is on in the game.
[[nodiscard]] bool Seen() noexcept;

// For every draw, by its shaders' hashes: whether to leave it out (never one that writes depth, which later draws are
// tested against).
[[nodiscard]] bool Skip(uint64_t vertex_hash, uint64_t pixel_hash, bool writes_depth) noexcept;
// How many of the draw's copies to draw.
[[nodiscard]] uint32_t Instances(uint64_t vertex_hash, uint32_t instances) noexcept;

} // namespace Libs::Graphics::Crowd

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_CROWD_H_
