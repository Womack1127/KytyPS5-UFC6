// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_GRAPHICS_HOST_GPU_RENDERER_ANTILAG_H_
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_HOST_GPU_RENDERER_ANTILAG_H_

#include "graphics/host_gpu/vulkanCommon.h"

// AMD Anti-Lag through the card's own driver (VK_AMD_anti_lag): what Reflex is on NVIDIA cards. Only
// with the launcher's low latency option (KYTY_LOW_LATENCY=1), never together with frame generation.
// KYTY_ANTI_LAG=0 leaves it out.
//
// The driver is told a frame's number twice: when the game starts it, before it reads the controller
// (the driver may wait there, so that the frame does not queue behind a busy graphics card), and when
// its picture goes to the screen.
namespace Libs::Graphics::AntiLag {

[[nodiscard]] bool Wanted();
// Whether the card's driver can do it (its extension must be in the device's list as well).
[[nodiscard]] bool Supported(vk::PhysicalDevice physical_device);
void               Init(vk::Device device);
void               Shutdown();
[[nodiscard]] bool Active() noexcept;

// The game handed its frame over: the frame's number, carried with the flip.
[[nodiscard]] void* EndGuestFrame() noexcept;
// The game goes on with the next frame; may wait.
void BeginNextGuestFrame() noexcept;
// The frame this thread is about to present (null: none, e.g. the last picture shown again).
void SetPresentFrame(void* frame) noexcept;
// Right before vkQueuePresentKHR.
void MarkPresent() noexcept;

} // namespace Libs::Graphics::AntiLag

#endif /* EMULATOR_INCLUDE_EMULATOR_GRAPHICS_HOST_GPU_RENDERER_ANTILAG_H_ */
