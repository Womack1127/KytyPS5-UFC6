// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#pragma once

#include <cstdint>
#include <vector>
#include "graphics/host_gpu/vulkanCommon.h"

namespace Libs::Graphics {

struct GraphicContext;

// NVIDIA DLSS Frame Generation & Reflex via NVIDIA Streamline 2.14.16 (Vulkan, Manual Hooking).
// Loaded at run time ONLY when KYTY_DLSSG=1 or KYTY_LOW_LATENCY=1 is set. Zero effect when unset.
//
// Switches:
//   KYTY_DLSSG=1             Enable NVIDIA DLSS-G + Reflex (default off; takes precedence over
//                            KYTY_FRAMEGEN_DIR).
//   KYTY_LOW_LATENCY=1       When KYTY_DLSSG is off: enable Low Latency mode (frames-ahead cap,
//                            default 2, plus Reflex-only Streamline if present on NVIDIA GPUs).
//   KYTY_REFLEX=0            With KYTY_LOW_LATENCY: no Reflex (Streamline is not loaded), only the
//                            frames-ahead cap. The launcher sets it since v1.3.7-test5 (#50).
//   KYTY_DLSSG_DIR=<folder>  Folder holding sl.interposer.dll and Streamline plugins (falls back to
//                            KYTY_DLSS_DIR if unset).
//   KYTY_DLSSG_UNLOCKER=<p>  Optional full path to MFGUnlocker.dll for RTX 20/30; loaded via
//                            LoadLibraryW before slInit and before any Vulkan call (DLSS-G only).
//   KYTY_DLSSG_LOG=1         Per-second real/generated/presented frame counts + slDLSSGGetState
//                            (status, frames presented, VRAM) + Streamline log callback.
namespace Dlssg {

// Streamline's own queues, created with the device after the host's (ProgrammingGuideManualHooking.md:
// 434-492): graphics ones in the game's family from graphics_index, compute ones from compute_index.
struct QueuePlan {
	bool     valid               = false; // every queue Streamline asked for was created
	uint32_t graphics_index      = 0;
	uint32_t compute_family      = static_cast<uint32_t>(-1);
	uint32_t compute_index       = 0;
	uint32_t optical_flow_family = static_cast<uint32_t>(-1);
	uint32_t optical_flow_index  = 0;
	bool     native_optical_flow = false;
};

struct Resource {
	VkImage           image        = VK_NULL_HANDLE;
	VkImageView       view         = VK_NULL_HANDLE;
	VkDeviceMemory    memory       = VK_NULL_HANDLE;
	VkImageLayout     layout       = VK_IMAGE_LAYOUT_UNDEFINED;
	VkFormat          format       = VK_FORMAT_UNDEFINED;
	VkImageUsageFlags usage        = 0;
	uint32_t          width        = 0;
	uint32_t          height       = 0;
	uint32_t          mip_levels   = 1;
	uint32_t          array_layers = 1;
};

struct PrepareFrame {
	uint32_t width           = 0;
	uint32_t height          = 0;
	uint32_t output_width    = 0;
	uint32_t output_height   = 0;
	float    jitter[2]       = {0.0f, 0.0f};
	float    motion_scale[2] = {1.0f, 1.0f};
	bool     reverse_depth   = false;
	bool     reset           = false;
};

struct ReflexLatencyStats {
	double   sim_to_present_p50_ms = 0.0;
	double   sim_to_present_p95_ms = 0.0;
	double   sim_to_present_max_ms = 0.0;
	double   sim_to_gpu_end_p50_ms = 0.0;
	bool     has_gpu_end           = false;
	uint32_t sample_count          = 0;
};

// True when KYTY_DLSSG=1 is set (NVIDIA DLSS Frame Generation).
bool Requested();

// True when KYTY_LOW_LATENCY=1 is set.
bool LowLatencyRequested();

// Must be called BEFORE any Vulkan instance/device call.
// Loads KYTY_DLSSG_UNLOCKER (if KYTY_DLSSG=1 and set), verifies NVIDIA signature on
// sl.interposer.dll and required plugins, calls slInit(eUseManualHooking | ...), and queries
// Streamline feature requirements for DLSS-G+Reflex+PCL (or Reflex+PCL in Low Latency mode).
bool Load();

// True after Load() succeeded and before Shutdown().
bool Loaded();

// True after Init() succeeded and before Shutdown() (either DLSS-G+Reflex or Reflex-only).
bool Active();

// True when DLSS-G frame generation is active (KYTY_DLSSG=1 and Init() succeeded).
bool FrameGenActive();

// True when Reflex sleep + PCL markers are active (either DLSS-G or Reflex-only Low Latency).
bool ReflexActive();

// Extra queues Streamline asked for (slGetFeatureRequirements; 0 when !Loaded()).
uint32_t GraphicsQueuesRequired();
uint32_t ComputeQueuesRequired();
uint32_t OpticalFlowQueuesRequired();

// Required Vulkan instance extensions reported by Streamline (empty when !Loaded()).
const std::vector<const char*>& InstanceExtensions();

// Required Vulkan device extensions reported by Streamline (excluding VK_EXT_buffer_device_address
// because Kyty enables Vulkan 1.2 core bufferDeviceAddress; empty when !Loaded()).
const std::vector<const char*>& DeviceExtensions();

// Enables any Vulkan 1.2 / 1.3 features requested by Streamline that the physical device supports.
void EnableDeviceFeatures(const vk::PhysicalDeviceVulkan12Features& supported12,
                          const vk::PhysicalDeviceVulkan13Features& supported13,
                          vk::PhysicalDeviceVulkan12Features&       features12,
                          vk::PhysicalDeviceVulkan13Features&       features13);

// Checks slIsFeatureSupported(kFeatureDLSS_G or kFeatureReflex, adapterInfo) on the chosen
// physical device. Shuts down Streamline if unsupported (silent in Reflex-only mode).
bool CheckAdapter(vk::PhysicalDevice physical_device);

// Calls slSetVulkanInfo, resolves sl.interposer.dll's Vulkan swapchain proxy functions, resolves
// DLSS-G / Reflex / PCL feature functions, and enables Reflex Low Latency + Boost.
bool Init(GraphicContext& graphics, const QueuePlan& queues);

// Creates the swapchain via sl.interposer.dll's vkCreateSwapchainKHR proxy and fetches images.
bool CreateSwapchain(const vk::SwapchainCreateInfoKHR& create_info, bool hdr_active,
                     vk::SwapchainKHR& out_swapchain, std::vector<vk::Image>& out_images);

// Destroys the swapchain via sl.interposer.dll's vkDestroySwapchainKHR proxy.
void DestroySwapchain(vk::SwapchainKHR swapchain);

// The window surface through sl.interposer.dll's vkCreateWin32SurfaceKHR / vkDestroySurfaceKHR proxies
// (both are Streamline hooks): Streamline finds the swapchain's window from it, and without it
// vkCreateSwapchainKHR fails with "Could not find a window corresponding to this application".
// Both return false when Streamline is not loaded (the caller then uses SDL / the driver).
bool CreateSurface(VkInstance instance, void* hwnd, VkSurfaceKHR* out_surface);
bool DestroySurface(VkInstance instance, VkSurfaceKHR surface);

// Guest-side frame boundary (called from agc.cpp on GPU flips and videoOut.cpp on CPU flips):
// EndGuestSimulation emits eSimulationEnd and returns the opaque sl::FrameToken* for the frame
// being submitted; BeginNextGuestFrame allocates the next frame's token, runs slReflexSleep,
// and emits eSimulationStart right before the guest reads the pad for the next frame.
void* EndGuestSimulation();
void  BeginNextGuestFrame();

// Thread_Gpu render-submit markers: OnGpuRenderStart emits eRenderSubmitStart on the first
// graphics submission of a frame; OnGpuRenderEnd emits eRenderSubmitEnd after the frame's flip
// flush. CurrentGpuFrameToken returns the active Thread_Gpu token as a fallback.
void  OnGpuRenderStart();
void  OnGpuRenderEnd(void* flip_token = nullptr);
void* CurrentGpuFrameToken();

// Thread_Present scope: binds the FlipQueue request's opaque sl::FrameToken* for Present().
void SetCurrentPresentToken(void* token);

// Queries slReflexGetState latency report (simStart -> presentEnd / gpuRenderEnd) for
// KYTY_DEBUG_LATENCY=1. Returns false if Reflex is inactive or no report is available yet.
bool GetReflexLatencyStats(ReflexLatencyStats& out);

// Acquires the next swapchain image via sl.interposer.dll's vkAcquireNextImageKHR proxy.
vk::Result AcquireNextImage(vk::SwapchainKHR swapchain, uint64_t timeout, vk::Semaphore semaphore,
                            uint32_t& out_image_index);

// Called from renderPssr.cpp right after PSSR2 while depth and motion vectors are valid in
// eShaderReadOnlyOptimal. Tags kBufferTypeDepth and kBufferTypeMvec with eOnlyValidNow on the
// render command buffer and records the frame's PSSR2 constants for Present().
void Prepare(vk::CommandBuffer command, const PrepareFrame& frame, const Resource& depth,
             const Resource& motion);

// Called from Swapchain::RecordPresentCommands when overlays are drawn so DLSS-G can receive
// kBufferTypeHUDLessColor and kBufferTypeUIColorAndAlpha (valid until Present).
void SetPresentOverlayResources(const Resource* hudless, const Resource* ui_color_alpha,
                                vk::Rect2D target_rect);

// Configures DLSS-G options (when FrameGenActive()), submits slSetConstants + overlay tags +
// ePresentStart/ePresentEnd markers on the FlipQueue frame's token, presents via
// sl.interposer.dll's vkQueuePresentKHR proxy, and updates KYTY_DLSSG_LOG.
// Repeated / overlay-only presents (new_frame == false) do not sleep or start a new token.
vk::Result Present(vk::SwapchainKHR swapchain, uint32_t image_index, vk::Semaphore wait_semaphore,
                   bool new_frame);

// Shuts down Streamline (slShutdown) before Vulkan device/instance destruction and unloads DLL.
void Shutdown();

} // namespace Dlssg

} // namespace Libs::Graphics
