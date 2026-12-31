// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_ENGINESETS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_ENGINESETS_H_

#include "graphics/host_gpu/vulkanCommon.h"

#include <cstdint>

// The engine's own draws and compute steps (detiler, copies, clears, thread counts ...) push their descriptor sets into the
// command buffer that the game's draws and steps are in. With KYTY_DESCRIPTOR_BUFFER=1 that ends what the offsets of the
// game's sets said, and a game step like the one before must send them again (CommitBindings, GraphicsState::db_engine_sets).
// So every such set goes through here: tests/engineSets.cmake finds a call that does not.
namespace Libs::Graphics {

// How many the thread that records has pushed.
inline thread_local uint64_t t_engine_sets = 0;

inline void PushEngineSet(vk::CommandBuffer command, vk::PipelineBindPoint point, vk::PipelineLayout layout,
                          const vk::ArrayProxy<const vk::WriteDescriptorSet>& writes) {
	t_engine_sets++;
	command.pushDescriptorSetKHR(point, layout, 0, writes.size(), writes.data());
}

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_ENGINESETS_H_
