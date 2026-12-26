// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FRAMEGEN_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FRAMEGEN_H_

#include "graphics/host_gpu/renderer/uiKeep.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <cstdint>
#include <vector>

namespace Libs::Graphics {
struct GraphicContext;
} // namespace Libs::Graphics

// AMD FSR 3.1 Frame Generation (Vulkan) through AMD's signed FSR SDK 2.4.0 runtime
// (amd_fidelityfx_loader_vk.dll + amd_fidelityfx_framegeneration_vk.dll), opt-in behind KYTY_FRAMEGEN_DIR=<folder>. Default off: when the switch
// is unset, nothing is loaded, no extra Vulkan queues/features are requested, and the normal
// swapchain path runs untouched.
//
// Works on any GPU (AMD, NVIDIA, Intel) and with any PS5 Pro upscaler route (DLSS, FSR 3.1/4, or
// linear fallback). Uses AMD's proxy FrameInterpolationSwapChainVK. Our VideoOut overlay layer and
// SystemOverlay go into the game's picture (SeparateOverlay), where UiKeep keeps them from smearing.
//
// Switches:
//   KYTY_FRAMEGEN_DIR=<folder>   Folder holding AMD's loader + framegeneration DLLs (enables FG;
//                                ignored when KYTY_DLSSG=1).
//   KYTY_FRAMEGEN_LOG=1          Per-second stats (real, generated, presented, resets) + FFX debug
//                                messages.
//   KYTY_FRAMEGEN_FOV=<radians>  Override vertical FOV in radians (default: KYTY_FSR_FOV or 1.0).
//   KYTY_FRAMEGEN_UI=0|1         The overlays in the game's picture, or drawn by AMD's code (SeparateOverlay).
//   KYTY_FRAMEGEN_DEBUG=<flags>  Optional FFX debug overlay: "tear", "reset", "pacing", "view".
namespace Libs::Graphics::FrameGen {

struct Image {
	VkImage  image   = VK_NULL_HANDLE;
	VkFormat format  = VK_FORMAT_UNDEFINED;
	uint32_t width   = 0;
	uint32_t height  = 0;
	bool     depth   = false;
	bool     stencil = false;
};

struct PrepareInputs {
	Image depth;
	Image motion;
};

struct PrepareFrame {
	uint32_t width           = 0;
	uint32_t height          = 0;
	uint32_t output_width    = 0;
	uint32_t output_height   = 0;
	float    jitter[2]       = {};
	float    motion_scale[2] = {};
	float    pre_exposure    = 1.0f;
	float    near_plane      = 0.1f;
	float    far_plane       = 1000.0f;
	bool     reverse_depth   = false;
};

// Dedicated queues allocated for FrameInterpolationSwapChainVK at device creation.
// AMD's FrameInterpolationSwapChainVK::init requires gameQueue, presentQueue, and imageAcquireQueue
// to be three distinct VkQueue handles (FrameInterpolationSwapchainVK.cpp:1503-1510).
struct QueueHandles {
	vk::Queue present_queue  = nullptr;
	uint32_t  present_family = static_cast<uint32_t>(-1);
	vk::Queue acquire_queue  = nullptr;
	uint32_t  acquire_family = static_cast<uint32_t>(-1);
};

// KYTY_FRAMEGEN_DIR is set.
[[nodiscard]] bool Requested();
// Verifies AMD's Authenticode signature and loads amd_fidelityfx_loader_vk.dll. Call before vkCreateInstance.
void Load();
// True from Load() until Shutdown(): VulkanCreateDevice adds FG queues and shader features.
[[nodiscard]] bool Loaded();
// Initializes FG on the Vulkan device with its dedicated queues.
void Init(GraphicContext& graphics, PFN_vkGetDeviceProcAddr get_device_proc_addr,
          const QueueHandles& queues);
// Unloads AMD's loader after the swapchain is destroyed and device is idle.
void Shutdown();
// True when FG is loaded, initialized, and ready to wrap the swapchain.
[[nodiscard]] bool Active();

// Whether the overlays (the F2 panel, trophies) go to AMD's code as a picture of their own, which it draws over
// every shown frame, or into the game's picture. Off unless KYTY_FRAMEGEN_UI=1. On an RX 6700 XT the driver crashed
// in that very draw at the first frame (#17: vkCmdDraw in amd_fidelityfx_framegeneration_vk.dll 0xfe378, the overlay's
// composition; without a picture it copies instead), and an RTX 5060 was lost at the first frames (#41). In the game's
// picture the overlays stay sharp through UiKeep.
[[nodiscard]] bool SeparateOverlay();

// Swapchain lifecycle wrappers (called by Swapchain only when Active()).
[[nodiscard]] bool CreateSwapchain(const vk::SwapchainCreateInfoKHR& create_info, bool hdr_active,
                                   float display_refresh_hz, vk::SwapchainKHR& out_swapchain,
                                   std::vector<vk::Image>& out_images);
void               DestroySwapchain();

[[nodiscard]] vk::Result AcquireNextImage(vk::SwapchainKHR swapchain, uint64_t timeout,
                                          vk::Semaphore semaphore, uint32_t& out_image_index);

// Called from Swapchain::Present() WITHOUT holding graphics.queue_mutex (our gameQueue submitFunc
// locks graphics.queue_mutex internally for every vkQueueSubmit).
[[nodiscard]] vk::Result Present(vk::SwapchainKHR swapchain, uint32_t image_index,
                                 vk::Semaphore wait_semaphore, const Image* ui_image,
                                 bool new_frame);

// The game is usually a frame or two ahead of the screen, and AMD's code holds the depth and motion vectors of one
// frame only. Handed over when the game made them, they belonged to a later frame than the one on its way to the
// screen: generated frames up to a whole step out of place, and none at all for the second of two frames made close
// together (#17: the picture shook). So each frame's are copied when the game makes them (Capture, right after the
// PSSR2 upscale: DLSS, FSR or the linear fallback), and handed over when that very frame is shown (PrepareShown).

// Init() starts it; for NVIDIA's DLSS-G, which gets both in its own way, CaptureFor() does, and only the motion
// vectors are kept (no depth image), for UiKeep.
void CaptureFor(GraphicContext& graphics);
void ReleaseCaptures(); // Shutdown() does it too
// Records the copies on the render command buffer. Depth and motion vectors must be in
// VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL.
[[nodiscard]] bool Capture(vk::CommandBuffer command, const PrepareFrame& frame,
                           const PrepareInputs& inputs, bool reset);
// The game finished a frame (in the order of its own commands): the number of the capture that goes with it, 0
// before the first; the number of the frame before when it made no new one.
[[nodiscard]] uint64_t EndFrame();
// Before Present(), on the command buffer of the shown frame: the hand-over (ffxDispatchDescFrameGenerationPrepare).
// capture_id: this frame's EndFrame(). Present() generates a frame only after it.
void PrepareShown(vk::CommandBuffer command, uint64_t capture_id, vk::Rect2D target_rect, bool new_frame);
// The motion vectors of the frame that is shown now, once per frame; none (no view) when there are none.
[[nodiscard]] UiKeep::Motion ShownMotion(uint64_t capture_id);

} // namespace Libs::Graphics::FrameGen

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FRAMEGEN_H_
