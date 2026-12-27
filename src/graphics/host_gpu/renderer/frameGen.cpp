// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/host_gpu/renderer/frameGen.h"

#include "common/switches.h"
#include "common/threads.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/ffxGuard.h"
#include "graphics/host_gpu/renderer/fsr.h"
#include "graphics/host_gpu/renderer/uiKeep.h"
#include "graphics/presentation/systemOverlay.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// AMD FSR SDK 2.4.0 headers (MIT, 3rdparty/FidelityFX). Only header-only InitHelper descriptor
// structs are used from the .hpp wrappers; all 5 FFX API entry points are called through
// GetProcAddress-bound function pointers (ffx-api.md:20-21). The 3.1-style descriptors (no version
// struct chained, deprecated Prepare) are kept: AMD's loader still takes them (cloud-40 port).
#include "api/include/ffx_api.hpp"
#include "api/include/ffx_api_types.h"
#include "api/include/vk/ffx_api_vk.hpp"
#include "framegeneration/include/ffx_framegeneration.hpp"
#include "framegeneration/include/vk/ffx_api_framegeneration_vk.hpp"
#include "graphics/host_gpu/renderer/dlssg.h"

namespace Libs::Graphics::FrameGen {

namespace {

struct Api {
	PfnFfxCreateContext  create    = nullptr;
	PfnFfxDestroyContext destroy   = nullptr;
	PfnFfxConfigure      configure = nullptr;
	PfnFfxQuery          query     = nullptr;
	PfnFfxDispatch       dispatch  = nullptr;
};

struct SwapchainFns {
	PFN_vkCreateSwapchainFFXAPI    create               = nullptr;
	PFN_vkDestroySwapchainFFXAPI   destroy              = nullptr;
	PFN_vkGetSwapchainImagesKHR    get_images           = nullptr;
	PFN_vkAcquireNextImageKHR      acquire_next_image   = nullptr;
	PFN_vkQueuePresentKHR          queue_present        = nullptr;
	PFN_vkSetHdrMetadataEXT        set_hdr_metadata     = nullptr;
	PFN_getLastPresentCountFFXAPI  get_last_present_cnt = nullptr;
};

#ifdef _WIN32
HMODULE g_module = nullptr;
#else
void* g_module = nullptr;
#endif
FfxGuard g_guard {"FG", [] { ShowOffNotice(SwitchedOff::FrameGeneration); }};

Api                     g_api {};
std::atomic_bool        g_active {false};
bool                    g_log         = false;
uint32_t                g_debug_flags = 0;

GraphicContext*         g_graphics             = nullptr;
VkDevice                g_vk_device            = VK_NULL_HANDLE;
VkPhysicalDevice        g_vk_physical_device   = VK_NULL_HANDLE;
PFN_vkGetDeviceProcAddr g_vk_get_device_proc   = nullptr;
VkQueue                 g_game_queue           = VK_NULL_HANDLE;
uint32_t                g_game_family          = 0;
VkQueue                 g_present_queue        = VK_NULL_HANDLE;
uint32_t                g_present_family       = 0;
VkQueue                 g_acquire_queue        = VK_NULL_HANDLE;
uint32_t                g_acquire_family       = 0;

// Serializes all access to g_swapchain_ctx and g_fg_ctx across render (ProcessPssr) and presenter
// threads (super-resolution-interpolation.md:527). Recursive so frameGenerationCallback invoked
// synchronously inside queuePresentKHR can safely run without deadlocking.
std::recursive_mutex g_mutex;

ffxContext      g_swapchain_ctx    = nullptr;
VkSwapchainKHR  g_swapchain_handle = VK_NULL_HANDLE;
SwapchainFns    g_swapchain_fns {};
uint32_t        g_swapchain_width  = 0;
uint32_t        g_swapchain_height = 0;
VkFormat        g_swapchain_format = VK_FORMAT_UNDEFINED;
bool            g_swapchain_hdr    = false;

ffxContext      g_fg_ctx           = nullptr;
// KYTY_FRAMEGEN_RETIRE (on unless =0): a context replaced during play is destroyed some prepared frames later, when no
// submitted or recorded command buffer can still use it (EnsureFgContextLocked).
constexpr uint32_t                                  FG_RETIRE_FRAMES = 16;
std::vector<std::pair<ffxContext, uint32_t>>        g_fg_retired;
uint32_t        g_fg_width         = 0;
uint32_t        g_fg_height        = 0;
uint32_t        g_fg_max_render_w  = 0;
uint32_t        g_fg_max_render_h  = 0;
VkFormat        g_fg_format        = VK_FORMAT_UNDEFINED;
bool            g_fg_reverse_depth = false;
bool            g_fg_hdr           = false;

bool            g_fg_enabled       = false;
bool            g_force_reset      = true;
bool            g_pending_reset    = true;
uint64_t        g_frame_id         = 0;
uint64_t        g_shown_id         = 0;     // the last capture handed to AMD's code
bool            g_shown_ready      = false; // PrepareShown() did it for the frame about to be presented
FfxApiRect2D    g_generation_rect {};

// One frame's depth and motion vectors, copied when the game made them (Capture).
struct Captured {
	uint64_t                     id       = 0;
	uint64_t                     follows  = 0; // the capture of the game's frame before (EndFrame)
	PrepareFrame                 frame;
	float                        frame_ms = 16.7f;
	bool                         reset    = false;
	Image                        depth;
	Image                        motion;
	std::unique_ptr<VulkanImage> depth_copy;
	std::unique_ptr<VulkanImage> motion_copy;
	vk::ImageView                motion_view = nullptr; // for UiKeep
};
struct OldCopy {
	std::unique_ptr<VulkanImage> image;
	vk::ImageView                view   = nullptr;
	uint32_t                     frames = 0;
};
// The game can be as many frames ahead as there are frames to show (FramePool: the swapchain's images, 3).
constexpr uint64_t CAPTURES = 4;
// Guards the captures and what follows, so that the game's graphics thread never waits for a present (g_mutex).
std::mutex                                                      g_capture_mutex;
std::array<Captured, CAPTURES>                                  g_captures;
std::vector<OldCopy>                                            g_old_copies; // until no command buffer uses them
uint64_t                                                        g_captured_id = 0;
uint64_t                                                        g_finished_id = 0;
uint64_t                                                        g_motion_shown_id  = 0; // ShownMotion()
GraphicContext*                                                 g_capture_graphics = nullptr;

// Previous PSSR2 frame state for camera-cut / discontinuity reset heuristics.
uint32_t                             g_last_render_w     = 0;
uint32_t                             g_last_render_h     = 0;
float                                g_last_near         = 0.0f;
float                                g_last_far          = 0.0f;
float                                g_last_pre_exposure = 0.0f;
std::chrono::steady_clock::time_point g_last_prepare_time {};

// Per-second stats (KYTY_FRAMEGEN_LOG=1).
uint64_t                             g_stat_real           = 0;
uint64_t                             g_stat_generated      = 0;
uint64_t                             g_stat_resets         = 0;
uint64_t                             g_stat_last_presents  = 0;
bool                                 g_stat_has_base       = false;
std::chrono::steady_clock::time_point g_stat_window_start {};

void Say(const char* text) {
	std::printf("%s\n", text);
	std::fflush(stdout);
}

void NotLoaded(const std::string& reason) {
	Say(("FG: not loaded: " + reason).c_str());
}

void Message(uint32_t type, const wchar_t* message) {
	std::printf("FG %s: %ls\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning",
	            message != nullptr ? message : L"");
	std::fflush(stdout);
}

#ifdef _WIN32
std::wstring EnvironmentW(const wchar_t* name) {
	const DWORD size = GetEnvironmentVariableW(name, nullptr, 0);
	if (size <= 1) {
		return {};
	}
	std::wstring value(size, L'\0');
	const DWORD  length = GetEnvironmentVariableW(name, value.data(), size);
	value.resize(length < size ? length : 0);
	return value;
}

std::string Narrow(const std::wstring& text) {
	const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
	if (size <= 1) {
		return {};
	}
	std::string out(static_cast<size_t>(size - 1), '\0');
	WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), size, nullptr, nullptr);
	return out;
}

bool FileExists(const std::wstring& path) {
	const DWORD attributes = GetFileAttributesW(path.c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}
#endif

template <typename Function>
bool Bind(Function& function, const char* name) {
#ifdef _WIN32
	function = reinterpret_cast<Function>(reinterpret_cast<void*>(GetProcAddress(g_module, name)));
#else
	(void)name;
	function = nullptr;
#endif
	return function != nullptr;
}

float FloatSwitch(const char* text, float fallback, float low, float high) {
	if (text == nullptr || text[0] == 0) {
		return fallback;
	}
	char*       end   = nullptr;
	const float value = std::strtof(text, &end);
	return end != text ? std::clamp(value, low, high) : fallback;
}

uint32_t ParseDebugFlags() {
	const char* text = KYTY_GETENV("KYTY_FRAMEGEN_DEBUG");
	if (text == nullptr || text[0] == 0) {
		return 0;
	}
	uint32_t flags = 0;
	if (std::strstr(text, "tear") != nullptr) {
		flags |= FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_TEAR_LINES;
	}
	if (std::strstr(text, "reset") != nullptr) {
		flags |= FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_RESET_INDICATORS;
	}
	if (std::strstr(text, "pacing") != nullptr) {
		flags |= FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_PACING_LINES;
	}
	if (std::strstr(text, "view") != nullptr) {
		flags |= FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_VIEW;
	}
	return flags;
}

const char* PresentModeName(vk::PresentModeKHR mode) {
	switch (mode) {
		case vk::PresentModeKHR::eImmediate: return "Immediate";
		case vk::PresentModeKHR::eMailbox: return "Mailbox";
		case vk::PresentModeKHR::eFifo: return "Fifo";
		case vk::PresentModeKHR::eFifoRelaxed: return "FifoRelaxed";
		default: return "Other";
	}
}

// Explicit Vulkan -> FfxApiSurfaceFormat mapping using ffx_api_types.h:29-70.
uint32_t VkFormatToFfxSurfaceFormat(VkFormat format) {
	switch (format) {
		case VK_FORMAT_R32G32B32A32_SFLOAT: return FFX_API_SURFACE_FORMAT_R32G32B32A32_FLOAT;
		case VK_FORMAT_R32G32B32A32_UINT: return FFX_API_SURFACE_FORMAT_R32G32B32A32_UINT;
		case VK_FORMAT_R16G16B16A16_SFLOAT: return FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
		case VK_FORMAT_R32G32B32_SFLOAT: return FFX_API_SURFACE_FORMAT_R32G32B32_FLOAT;
		case VK_FORMAT_R32G32_SFLOAT: return FFX_API_SURFACE_FORMAT_R32G32_FLOAT;
		case VK_FORMAT_R8_UINT: return FFX_API_SURFACE_FORMAT_R8_UINT;
		case VK_FORMAT_R32_UINT: return FFX_API_SURFACE_FORMAT_R32_UINT;
		case VK_FORMAT_R8G8B8A8_UNORM: return FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
		case VK_FORMAT_R8G8B8A8_SNORM: return FFX_API_SURFACE_FORMAT_R8G8B8A8_SNORM;
		case VK_FORMAT_R8G8B8A8_SRGB: return FFX_API_SURFACE_FORMAT_R8G8B8A8_SRGB;
		case VK_FORMAT_B8G8R8A8_UNORM: return FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM;
		case VK_FORMAT_B8G8R8A8_SRGB: return FFX_API_SURFACE_FORMAT_B8G8R8A8_SRGB;
		case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return FFX_API_SURFACE_FORMAT_R11G11B10_FLOAT;
		case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM;
		case VK_FORMAT_R16G16_SFLOAT: return FFX_API_SURFACE_FORMAT_R16G16_FLOAT;
		case VK_FORMAT_R16G16_UINT: return FFX_API_SURFACE_FORMAT_R16G16_UINT;
		case VK_FORMAT_R16G16_SINT: return FFX_API_SURFACE_FORMAT_R16G16_SINT;
		case VK_FORMAT_R16_SFLOAT: return FFX_API_SURFACE_FORMAT_R16_FLOAT;
		case VK_FORMAT_R16_UINT: return FFX_API_SURFACE_FORMAT_R16_UINT;
		case VK_FORMAT_R16_UNORM:
		case VK_FORMAT_D16_UNORM:
		case VK_FORMAT_D16_UNORM_S8_UINT: return FFX_API_SURFACE_FORMAT_R16_UNORM;
		case VK_FORMAT_R16_SNORM: return FFX_API_SURFACE_FORMAT_R16_SNORM;
		case VK_FORMAT_R8_UNORM: return FFX_API_SURFACE_FORMAT_R8_UNORM;
		case VK_FORMAT_R8G8_UNORM: return FFX_API_SURFACE_FORMAT_R8G8_UNORM;
		case VK_FORMAT_R8G8_UINT: return FFX_API_SURFACE_FORMAT_R8G8_UINT;
		case VK_FORMAT_R32_SFLOAT:
		case VK_FORMAT_D32_SFLOAT:
		case VK_FORMAT_D32_SFLOAT_S8_UINT: return FFX_API_SURFACE_FORMAT_R32_FLOAT;
		case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32: return FFX_API_SURFACE_FORMAT_R9G9B9E5_SHAREDEXP;
		default: return FFX_API_SURFACE_FORMAT_UNKNOWN;
	}
}

FfxApiResource MakeResource(const Image& image, uint32_t state, uint32_t usage) {
	FfxApiResource res {};
	res.resource             = reinterpret_cast<void*>(image.image);
	res.description.type     = FFX_API_RESOURCE_TYPE_TEXTURE2D;
	res.description.format   = VkFormatToFfxSurfaceFormat(image.format);
	res.description.width    = image.width;
	res.description.height   = image.height;
	res.description.depth    = 1;
	res.description.mipCount = 1;
	res.description.flags    = FFX_API_RESOURCE_FLAGS_NONE;
	res.description.usage    = usage;
	res.state                = state;
	return res;
}

// Synchronizes AMD FrameInterpolationSwapChainVK's internal gameQueue submits with Kyty's render
// thread submits via GraphicContext::queue_mutex.
// PFN_vkQueueSubmitFFXAPI (SDK 1.1.4 and 2.4.0) has no queue argument: this hook is only set for gameQueue.
VkResult VKAPI_PTR GameQueueSubmit(uint32_t submit_count, const VkSubmitInfo* submits, VkFence fence) {
	VkQueue queue = g_game_queue;
	if (g_graphics != nullptr) {
		Common::LockGuard lock(g_graphics->queue_mutex);
		return VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueSubmit(queue, submit_count, submits, fence);
	}
	return VULKAN_HPP_DEFAULT_DISPATCHER.vkQueueSubmit(queue, submit_count, submits, fence);
}

// Invoked synchronously inside AMD's queuePresentKHR on the presenter thread when FG is enabled.
ffxReturnCode_t FrameGenDispatchCallback(ffxDispatchDescFrameGeneration* params, void* /*user_ctx*/) {
	if (params == nullptr || g_fg_ctx == nullptr || g_api.dispatch == nullptr) {
		return FFX_API_RETURN_ERROR_PARAMETER;
	}
	if (g_pending_reset) {
		params->reset   = true;
		g_pending_reset = false;
	}
	if (params->reset) {
		g_stat_resets++;
	}
	const ffxReturnCode_t result = g_guard("dispatch", g_api.dispatch, &g_fg_ctx, &params->header);
	if (result == FFX_API_RETURN_OK) {
		g_stat_generated += params->numGeneratedFrames;
		// The game's menus and HUD, which AMD's code moved along with the scene behind them (uiKeep.h). It leaves
		// its image as it was handed in, for shaders to write to.
		if (!params->reset && params->numGeneratedFrames == 1 && UiKeep::Enabled() &&
		    params->outputs[0].state == FFX_API_RESOURCE_STATE_UNORDERED_ACCESS) {
			UiKeep::Restore(vk::CommandBuffer {static_cast<VkCommandBuffer>(params->commandList)},
			                vk::Image {reinterpret_cast<VkImage>(params->outputs[0].resource)},
			                static_cast<vk::Format>(g_swapchain_format));
		}
	} else {
		static uint32_t warned = 0;
		if (warned++ < 4) {
			std::printf("WARNING: FG: frame generation dispatch failed (%u)\n",
			            static_cast<uint32_t>(result));
			std::fflush(stdout);
		}
	}
	return result;
}

void WaitForSwapchainPresentsLocked() {
	if (g_swapchain_ctx == nullptr || g_api.dispatch == nullptr) {
		return;
	}
	ffx::DispatchDescFrameGenerationSwapChainWaitForPresentsVK wait {};
	(void)g_guard("dispatch", g_api.dispatch, &g_swapchain_ctx, &wait.header);
}

void ConfigureFgLocked(bool enable, uint64_t frame_id) {
	if (g_fg_ctx == nullptr || g_swapchain_handle == VK_NULL_HANDLE || g_api.configure == nullptr) {
		return;
	}
	ffx::ConfigureDescFrameGeneration cfg {};
	cfg.swapChain                          = reinterpret_cast<void*>(g_swapchain_handle);
	cfg.presentCallback                    = nullptr;
	cfg.presentCallbackUserContext         = nullptr;
	cfg.frameGenerationCallback            = enable ? &FrameGenDispatchCallback : nullptr;
	cfg.frameGenerationCallbackUserContext = nullptr;
	cfg.frameGenerationEnabled             = enable;
	// Synchronous interpolation on gameQueue avoids cross-frame HUD/backbuffer double-buffering
	// races and is more resilient when PSSR frames do not present (frame-interpolation-swap-chain.md:61).
	cfg.allowAsyncWorkloads                = false;
	cfg.HUDLessColor                       = {};
	cfg.flags                              = g_debug_flags;
	cfg.onlyPresentGenerated               = false;
	cfg.generationRect                     = g_generation_rect;
	cfg.frameID                            = frame_id;
	const auto result                      = g_guard("configure", g_api.configure, &g_fg_ctx, &cfg.header);
	if (result != FFX_API_RETURN_OK) {
		static uint32_t warned = 0;
		if (warned++ < 4) {
			std::printf("WARNING: FG: ffxConfigure(frameGeneration=%d) failed (%u)\n",
			            enable ? 1 : 0, static_cast<uint32_t>(result));
			std::fflush(stdout);
		}
		return;
	}
	g_fg_enabled = enable;
}

void DestroyRetiredLocked(bool all) {
	for (auto it = g_fg_retired.begin(); it != g_fg_retired.end();) {
		if (!all && --it->second > 0) {
			++it;
			continue;
		}
		if (g_api.destroy != nullptr) {
			(void)g_guard("destroy", g_api.destroy, &it->first, nullptr);
		}
		it = g_fg_retired.erase(it);
	}
}

void DestroyFgContextLocked(bool retire = false) {
	if (g_fg_ctx == nullptr) {
		return;
	}
	if (g_swapchain_handle != VK_NULL_HANDLE) {
		ConfigureFgLocked(false, ++g_frame_id);
	}
	WaitForSwapchainPresentsLocked();
	if (retire) {
		std::printf("FG: context %ux%u replaced, the old one is kept for %u frames\n", g_fg_width, g_fg_height,
		            FG_RETIRE_FRAMES);
		std::fflush(stdout);
		g_fg_retired.emplace_back(g_fg_ctx, FG_RETIRE_FRAMES);
	} else if (g_api.destroy != nullptr) {
		(void)g_guard("destroy", g_api.destroy, &g_fg_ctx, nullptr);
	}
	g_fg_ctx           = nullptr;
	g_fg_width         = 0;
	g_fg_height        = 0;
	g_fg_max_render_w  = 0;
	g_fg_max_render_h  = 0;
	g_fg_format        = VK_FORMAT_UNDEFINED;
	g_fg_reverse_depth = false;
	g_fg_hdr           = false;
	g_fg_enabled       = false;
	g_force_reset      = true;
	g_pending_reset    = true;
}

bool EnsureFgContextLocked(const PrepareFrame& frame) {
	DestroyRetiredLocked(false);
	const uint32_t need_render_w = std::max({g_swapchain_width, frame.width, frame.output_width});
	const uint32_t need_render_h = std::max({g_swapchain_height, frame.height, frame.output_height});
	if (g_fg_ctx != nullptr && g_fg_width == g_swapchain_width && g_fg_height == g_swapchain_height &&
	    g_fg_format == g_swapchain_format && g_fg_reverse_depth == frame.reverse_depth &&
	    g_fg_hdr == g_swapchain_hdr && need_render_w <= g_fg_max_render_w &&
	    need_render_h <= g_fg_max_render_h) {
		return true;
	}
	// On by default since 1.3.5 (AMD frame-generation crash, hole 1): KYTY_FRAMEGEN_RETIRE=0 destroys at once.
	static const bool retire = KYTY_GETENV("KYTY_FRAMEGEN_RETIRE") == nullptr ||
	                           KYTY_GETENV("KYTY_FRAMEGEN_RETIRE")[0] != '0';
	DestroyFgContextLocked(retire);

	const uint32_t ffx_format = VkFormatToFfxSurfaceFormat(g_swapchain_format);
	if (ffx_format == FFX_API_SURFACE_FORMAT_UNKNOWN || g_swapchain_width == 0 ||
	    g_swapchain_height == 0) {
		return false;
	}

	ffx::CreateContextDescFrameGeneration fg_desc {};
	fg_desc.flags = (frame.reverse_depth ? FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED : 0u) |
	                (g_swapchain_hdr ? FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE : 0u) |
	                (g_log ? FFX_FRAMEGENERATION_ENABLE_DEBUG_CHECKING : 0u);
	fg_desc.displaySize      = {g_swapchain_width, g_swapchain_height};
	fg_desc.maxRenderSize    = {need_render_w, need_render_h};
	fg_desc.backBufferFormat = ffx_format;

	ffx::CreateBackendVKDesc backend {};
	backend.deviceContext.vkDevice         = g_vk_device;
	backend.deviceContext.vkPhysicalDevice = g_vk_physical_device;
	backend.deviceContext.vkDeviceProcAddr = g_vk_get_device_proc;

	fg_desc.header.pNext = &backend.header;
	backend.header.pNext = nullptr;

	std::printf("FG: creating %ux%u (max render %ux%u)\n", g_swapchain_width, g_swapchain_height, need_render_w,
	            need_render_h);
	std::fflush(stdout);
	const auto result = g_guard("create", g_api.create, &g_fg_ctx, &fg_desc.header, nullptr);
	if (result != FFX_API_RETURN_OK || g_fg_ctx == nullptr) {
		std::printf("WARNING: FG: creating frame generation context (%ux%u, max render %ux%u, "
		            "format %u) failed (%u)\n",
		            g_swapchain_width, g_swapchain_height, need_render_w, need_render_h, ffx_format,
		            static_cast<uint32_t>(result));
		std::fflush(stdout);
		g_fg_ctx = nullptr;
		return false;
	}
	g_fg_width         = g_swapchain_width;
	g_fg_height        = g_swapchain_height;
	g_fg_max_render_w  = need_render_w;
	g_fg_max_render_h  = need_render_h;
	g_fg_format        = g_swapchain_format;
	g_fg_reverse_depth = frame.reverse_depth;
	g_fg_hdr           = g_swapchain_hdr;
	g_force_reset      = true;
	g_pending_reset    = true;

	ffxQueryGetProviderVersion provider {};
	provider.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
	const char*                  ver = "3.1";
	if (g_guard("query", g_api.query, &g_fg_ctx, &provider.header) == FFX_API_RETURN_OK &&
	    provider.versionName != nullptr) {
		ver = provider.versionName;
	}
	std::printf("FG: context %s %ux%u (max render %ux%u, flags 0x%x)\n", ver, g_fg_width, g_fg_height,
	            g_fg_max_render_w, g_fg_max_render_h, fg_desc.flags);
	std::fflush(stdout);
	return true;
}

void Unload() {
#ifdef _WIN32
	if (g_module != nullptr && !g_guard.Crashed()) {
		FreeLibrary(g_module);
	}
#endif
	g_module             = nullptr;
	g_api                = {};
	g_graphics           = nullptr;
	g_vk_device          = VK_NULL_HANDLE;
	g_vk_physical_device = VK_NULL_HANDLE;
	g_vk_get_device_proc = nullptr;
	g_game_queue         = VK_NULL_HANDLE;
	g_present_queue      = VK_NULL_HANDLE;
	g_acquire_queue      = VK_NULL_HANDLE;
	g_active.store(false, std::memory_order_release);
}

void MaybeLogStatsLocked() {
	const auto now = std::chrono::steady_clock::now();
	if (g_stat_window_start == std::chrono::steady_clock::time_point {}) {
		g_stat_window_start = now;
		if (g_swapchain_fns.get_last_present_cnt != nullptr && g_swapchain_handle != VK_NULL_HANDLE) {
			g_stat_last_presents = g_swapchain_fns.get_last_present_cnt(g_swapchain_handle);
			g_stat_has_base      = true;
		}
		return;
	}
	const auto elapsed_ms =
	    std::chrono::duration_cast<std::chrono::milliseconds>(now - g_stat_window_start).count();
	if (elapsed_ms < 1000) {
		return;
	}
	uint64_t presented = g_stat_real + g_stat_generated;
	if (g_swapchain_fns.get_last_present_cnt != nullptr && g_swapchain_handle != VK_NULL_HANDLE) {
		const uint64_t current = g_swapchain_fns.get_last_present_cnt(g_swapchain_handle);
		if (g_stat_has_base && current >= g_stat_last_presents) {
			presented = current - g_stat_last_presents;
		}
		g_stat_last_presents = current;
		g_stat_has_base      = true;
	}
	// The F3 overlay's frame generation line.
	g_hud.fg_shown_x10.store(g_fg_enabled ? static_cast<uint32_t>(presented * 10000u / static_cast<uint64_t>(elapsed_ms)) : 0u,
	                         std::memory_order_relaxed);
	// (`presented` also has real pictures shown again: never more than were made.)
	g_hud.fg_generated.fetch_add(static_cast<uint32_t>(std::min(presented - std::min(presented, g_stat_real), g_stat_generated)),
	                             std::memory_order_relaxed);
	if (g_log) {
		std::printf("FG: stats: real %" PRIu64 ", generated %" PRIu64 ", presented %" PRIu64
		            ", resets %" PRIu64 " (%s)\n",
		            g_stat_real, g_stat_generated, presented, g_stat_resets,
		            g_fg_enabled ? "active" : "passthrough");
		std::fflush(stdout);
	}
	g_stat_real         = 0;
	g_stat_generated    = 0;
	g_stat_resets       = 0;
	g_stat_window_start = now;
}

} // namespace

bool Requested() {
#ifdef _WIN32
	// NVIDIA DLSS-G (KYTY_DLSSG=1, dlssg.cpp) wins when both are asked for.
	return !EnvironmentW(L"KYTY_FRAMEGEN_DIR").empty() && !Dlssg::Requested();
#else
	return false;
#endif
}

void Load() {
#ifdef _WIN32
	const std::wstring folder = EnvironmentW(L"KYTY_FRAMEGEN_DIR");
	if (folder.empty()) {
		return;
	}
	if (Dlssg::Requested()) {
		NotLoaded("KYTY_DLSSG=1 is set (NVIDIA DLSS-G takes precedence)");
		return;
	}
	g_hud.fg_kind.store(1, std::memory_order_relaxed);
	const std::wstring base =
	    folder.back() == L'\\' || folder.back() == L'/' ? folder : folder + L"\\";
	// SDK 2.4.0: AMD's loader picks the frame-generation provider from the DLLs beside it.
	const std::wstring runtime = L"amd_fidelityfx_loader_vk.dll";
	if (!FileExists(base + runtime) || !FileExists(base + L"amd_fidelityfx_framegeneration_vk.dll")) {
		NotLoaded("no amd_fidelityfx_loader_vk.dll + amd_fidelityfx_framegeneration_vk.dll in "
		          "KYTY_FRAMEGEN_DIR");
		return;
	}
	std::string signer;
	std::string trust_reason;
	if (!Fsr::VerifyAmdDirectory(folder, runtime, signer, trust_reason)) {
		NotLoaded(trust_reason);
		return;
	}
	g_module = LoadLibraryExW((base + runtime).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (g_module == nullptr) {
		const DWORD error = GetLastError();
		if (error == ERROR_MOD_NOT_FOUND) {
			NotLoaded("Microsoft Visual C++ 2015-2022 runtime missing");
		} else {
			NotLoaded(Narrow(runtime) + " could not be loaded (Windows error " +
			          std::to_string(error) + ")");
		}
		return;
	}
	if (!Bind(g_api.create, "ffxCreateContext") || !Bind(g_api.destroy, "ffxDestroyContext") ||
	    !Bind(g_api.configure, "ffxConfigure") || !Bind(g_api.query, "ffxQuery") ||
	    !Bind(g_api.dispatch, "ffxDispatch")) {
		NotLoaded(Narrow(runtime) + " lacks an FFX entry point");
		Unload();
		return;
	}
	const char* log = KYTY_GETENV("KYTY_FRAMEGEN_LOG");
	g_log           = log != nullptr && log[0] == '1';
	g_debug_flags   = ParseDebugFlags();
	std::printf("FG: runtime %s (%s)\n", Narrow(runtime).c_str(), signer.c_str());
	std::fflush(stdout);
#endif
}

bool Loaded() {
	return g_module != nullptr;
}

void Init(GraphicContext& graphics, PFN_vkGetDeviceProcAddr get_device_proc_addr,
          const QueueHandles& queues) {
	if (g_module == nullptr) {
		return;
	}
	if (queues.present_queue == nullptr || queues.acquire_queue == nullptr ||
	    queues.present_family == static_cast<uint32_t>(-1) ||
	    queues.acquire_family == static_cast<uint32_t>(-1)) {
		NotLoaded("device does not have 3 distinct queues for AMD's frame-generation swapchain");
		Unload();
		return;
	}
	if (static_cast<VkQueue>(graphics.queue) == static_cast<VkQueue>(queues.present_queue) ||
	    static_cast<VkQueue>(graphics.queue) == static_cast<VkQueue>(queues.acquire_queue) ||
	    static_cast<VkQueue>(queues.present_queue) == static_cast<VkQueue>(queues.acquire_queue)) {
		NotLoaded("frame-generation swapchain queues are not distinct");
		Unload();
		return;
	}

	g_graphics           = &graphics;
	g_vk_device          = static_cast<VkDevice>(graphics.device);
	g_vk_physical_device = static_cast<VkPhysicalDevice>(graphics.physical_device);
	g_vk_get_device_proc = get_device_proc_addr;
	g_game_queue         = static_cast<VkQueue>(graphics.queue);
	g_game_family        = graphics.queue_family;
	g_present_queue      = static_cast<VkQueue>(queues.present_queue);
	g_present_family     = queues.present_family;
	g_acquire_queue      = static_cast<VkQueue>(queues.acquire_queue);
	g_acquire_family     = queues.acquire_family;
	CaptureFor(graphics);

	if (g_log) {
		ffx::ConfigureDescGlobalDebug1 debug {};
		debug.fpMessage  = &Message;
		debug.debugLevel = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_VERBOSE;
		if (const auto result = g_guard("configure", g_api.configure, nullptr, &debug.header);
		    result != FFX_API_RETURN_OK) {
			std::printf("FG: global debug callback not taken (%u)\n", static_cast<uint32_t>(result));
			std::fflush(stdout);
		}
	}

	std::printf("FG: starting AMD's frame generation\n");
	const Common::FaultGuard::Watch watch("FG start");
	// Verify the runtime provides frame generation on this device.
	uint64_t               count = 0;
	ffx::QueryDescGetVersions versions {};
	versions.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
	// SDK 2.4.0: for Vulkan, a pointer to the VkDeviceContext (ffx_api.h, ffxQueryDescGetVersions).
	VkDeviceContext device_context {g_vk_device, g_vk_physical_device, g_vk_get_device_proc};
	versions.device         = &device_context;
	versions.outputCount    = &count;
	const auto result       = g_guard("query", g_api.query, nullptr, &versions.header);
	if (result != FFX_API_RETURN_OK || count == 0) {
		NotLoaded("AMD's runtime offers no frame generation provider (" + std::to_string(result) + ")");
		Unload();
		return;
	}
	std::printf("FG: ready\n");
	std::fflush(stdout);
	g_active.store(true, std::memory_order_release);
}

void Shutdown() {
	{
		std::scoped_lock lock(g_mutex);
		DestroySwapchain();
	}
	ReleaseCaptures();
	Unload();
}

void CaptureFor(GraphicContext& graphics) {
	std::scoped_lock lock(g_capture_mutex);
	g_capture_graphics = &graphics;
}

void ReleaseCaptures() {
	std::scoped_lock lock(g_capture_mutex);
	if (g_capture_graphics == nullptr) {
		return;
	}
	for (auto& slot: g_captures) {
		g_capture_graphics->device.destroyImageView(slot.motion_view, nullptr);
		slot.motion_view = nullptr;
		for (auto* copy: {&slot.depth_copy, &slot.motion_copy}) {
			if (*copy != nullptr) {
				g_capture_graphics->DeleteImage(**copy);
				copy->reset();
			}
		}
		slot.id = 0;
	}
	for (auto& old: g_old_copies) {
		g_capture_graphics->device.destroyImageView(old.view, nullptr);
		g_capture_graphics->DeleteImage(*old.image);
	}
	g_old_copies.clear();
	g_capture_graphics = nullptr;
}

bool Active() {
	return g_active.load(std::memory_order_acquire) && !g_guard.Crashed();
}

bool SeparateOverlay() {
	static const bool separate = [] {
		const char* text = KYTY_GETENV("KYTY_FRAMEGEN_UI");
		return text != nullptr && text[0] == '1';
	}();
	return separate;
}

bool CreateSwapchain(const vk::SwapchainCreateInfoKHR& create_info, bool hdr_active,
                     float display_refresh_hz, vk::SwapchainKHR& out_swapchain,
                     std::vector<vk::Image>& out_images) {
	std::scoped_lock lock(g_mutex);
	if (!Active() || g_api.create == nullptr || g_api.query == nullptr) {
		return false;
	}
	DestroySwapchain();
	std::printf("FG: making AMD's frame-generation swapchain\n");
	std::fflush(stdout);
	// Only the first one is made before the game runs (see FaultGuard::Watch).
	static std::atomic_flag                          first = ATOMIC_FLAG_INIT;
	std::optional<const Common::FaultGuard::Watch> watch;
	if (!first.test_and_set()) {
		watch.emplace("FG start");
	}

	// AMD's FrameInterpolationSwapChainVK caps gameBufferCount at 6
	// (FrameInterpolationSwapchainVK.h:47, FrameInterpolationSwapchainVK.cpp:1655).
	VkSwapchainCreateInfoKHR vk_info = static_cast<VkSwapchainCreateInfoKHR>(create_info);
	if (vk_info.minImageCount > 6u) {
		vk_info.minImageCount = 6u;
	}

	VkSwapchainKHR swapchain = VK_NULL_HANDLE;
	ffx::CreateContextDescFrameGenerationSwapChainVK desc {};
	desc.physicalDevice                = g_vk_physical_device;
	desc.device                        = g_vk_device;
	desc.swapchain                     = &swapchain;
	desc.createInfo                    = vk_info;
	desc.allocator                     = nullptr;
	desc.gameQueue.queue               = g_game_queue;
	desc.gameQueue.familyIndex         = g_game_family;
	desc.gameQueue.submitFunc          = &GameQueueSubmit;
	desc.asyncComputeQueue.queue       = VK_NULL_HANDLE; // synchronous interpolation on gameQueue
	desc.asyncComputeQueue.familyIndex = 0;
	desc.asyncComputeQueue.submitFunc  = nullptr;
	desc.presentQueue.queue            = g_present_queue;
	desc.presentQueue.familyIndex      = g_present_family;
	desc.presentQueue.submitFunc       = nullptr;
	desc.imageAcquireQueue.queue       = g_acquire_queue;
	desc.imageAcquireQueue.familyIndex = g_acquire_family;
	desc.imageAcquireQueue.submitFunc  = nullptr;

	auto result = g_guard("create", g_api.create, &g_swapchain_ctx, &desc.header, nullptr);
	if (result != FFX_API_RETURN_OK || g_swapchain_ctx == nullptr || swapchain == VK_NULL_HANDLE) {
		std::printf("FG: not loaded: creating AMD frame-generation swapchain failed (%u)\n",
		            static_cast<uint32_t>(result));
		std::fflush(stdout);
		g_swapchain_ctx = nullptr;
		return false;
	}

	ffx::QueryDescSwapchainReplacementFunctionsVK fns {};
	result = g_guard("query", g_api.query, &g_swapchain_ctx, &fns.header);
	if (result != FFX_API_RETURN_OK || fns.pOutGetSwapchainImagesKHR == nullptr ||
	    fns.pOutAcquireNextImageKHR == nullptr || fns.pOutQueuePresentKHR == nullptr) {
		std::printf("FG: not loaded: querying AMD swapchain replacement functions failed (%u)\n",
		            static_cast<uint32_t>(result));
		std::fflush(stdout);
		(void)g_guard("destroy", g_api.destroy, &g_swapchain_ctx, nullptr);
		g_swapchain_ctx = nullptr;
		return false;
	}

	g_swapchain_fns.create               = fns.pOutCreateSwapchainFFXAPI;
	g_swapchain_fns.destroy              = fns.pOutDestroySwapchainFFXAPI;
	g_swapchain_fns.get_images           = fns.pOutGetSwapchainImagesKHR;
	g_swapchain_fns.acquire_next_image   = fns.pOutAcquireNextImageKHR;
	g_swapchain_fns.queue_present        = fns.pOutQueuePresentKHR;
	g_swapchain_fns.set_hdr_metadata     = fns.pOutSetHdrMetadataEXT;
	g_swapchain_fns.get_last_present_cnt = fns.pOutGetLastPresentCountFFXAPI;

	uint32_t image_count = 0;
	VkResult vk_res =
	    g_guard("get_images", g_swapchain_fns.get_images, g_vk_device, swapchain, &image_count, nullptr);
	if (vk_res != VK_SUCCESS || image_count == 0) {
		std::printf("FG: not loaded: vkGetSwapchainImagesFFX count failed (%d)\n",
		            static_cast<int>(vk_res));
		std::fflush(stdout);
		(void)g_guard("destroy", g_api.destroy, &g_swapchain_ctx, nullptr);
		if (g_swapchain_fns.destroy != nullptr) {
			g_guard("destroy", g_swapchain_fns.destroy, g_vk_device, swapchain, nullptr, nullptr);
		}
		g_swapchain_ctx = nullptr;
		g_swapchain_fns = {};
		return false;
	}
	std::vector<VkImage> raw_images(image_count, VK_NULL_HANDLE);
	vk_res = g_guard("get_images", g_swapchain_fns.get_images, g_vk_device, swapchain, &image_count, raw_images.data());
	if (vk_res != VK_SUCCESS) {
		std::printf("FG: not loaded: vkGetSwapchainImagesFFX failed (%d)\n",
		            static_cast<int>(vk_res));
		std::fflush(stdout);
		(void)g_guard("destroy", g_api.destroy, &g_swapchain_ctx, nullptr);
		if (g_swapchain_fns.destroy != nullptr) {
			g_guard("destroy", g_swapchain_fns.destroy, g_vk_device, swapchain, nullptr, nullptr);
		}
		g_swapchain_ctx = nullptr;
		g_swapchain_fns = {};
		return false;
	}

	out_images.resize(image_count);
	for (uint32_t i = 0; i < image_count; i++) {
		out_images[i] = vk::Image {raw_images[i]};
	}
	out_swapchain      = vk::SwapchainKHR {swapchain};
	g_swapchain_handle = swapchain;
	g_swapchain_width  = vk_info.imageExtent.width;
	g_swapchain_height = vk_info.imageExtent.height;
	g_swapchain_format = vk_info.imageFormat;
	g_swapchain_hdr    = hdr_active;
	g_generation_rect  = {0, 0, static_cast<int32_t>(g_swapchain_width),
	                      static_cast<int32_t>(g_swapchain_height)};
	g_fg_enabled       = false;
	g_force_reset      = true;
	g_pending_reset    = true;
	g_stat_has_base    = false;

	std::printf("FG: on, %ux%u, present mode %s\n", g_swapchain_width, g_swapchain_height,
	            PresentModeName(create_info.presentMode));
	if (create_info.presentMode == vk::PresentModeKHR::eFifo && display_refresh_hz > 0.0f &&
	    display_refresh_hz <= 65.0f) {
		std::printf("WARNING: FG: present mode Fifo on a %.0f Hz display limits real frames to "
		            "half refresh rate (~30 fps) when frame generation is active; use Mailbox or "
		            "Immediate on 60 Hz monitors\n",
		            static_cast<double>(display_refresh_hz));
	}
	std::fflush(stdout);
	return true;
}

void DestroySwapchain() {
	std::scoped_lock lock(g_mutex);
	if (g_swapchain_ctx == nullptr && g_fg_ctx == nullptr) {
		return;
	}
	DestroyRetiredLocked(true); // the caller waited for the game queue (swapchain.cpp)
	WaitForSwapchainPresentsLocked();
	UiKeep::Release(); // it has views of the images AMD's code generates into
	// Follow AMD's shutdown sequence (super-resolution-interpolation.md:504-523):
	// disable FG, clear UI resource, destroy FG context, then destroy FG swapchain context.
	DestroyFgContextLocked();
	if (g_swapchain_ctx != nullptr && g_api.configure != nullptr) {
		ffx::ConfigureDescFrameGenerationSwapChainRegisterUiResourceVK ui_clear {};
		ui_clear.uiResource = {};
		ui_clear.flags      = 0;
		(void)g_guard("configure", g_api.configure, &g_swapchain_ctx, &ui_clear.header);
	}
	WaitForSwapchainPresentsLocked();
	if (g_swapchain_ctx != nullptr && g_api.destroy != nullptr) {
		(void)g_guard("destroy", g_api.destroy, &g_swapchain_ctx, nullptr);
	}
	// SDK 2.4.0: the swapchain outlives its context and is destroyed through AMD's replacement
	// function afterwards (frame-interpolation-swap-chain.md:393-420).
	if (g_swapchain_handle != VK_NULL_HANDLE && g_swapchain_fns.destroy != nullptr) {
		g_guard("destroy", g_swapchain_fns.destroy, g_vk_device, g_swapchain_handle, nullptr, nullptr);
	}
	g_swapchain_ctx    = nullptr;
	g_swapchain_handle = VK_NULL_HANDLE;
	g_swapchain_fns    = {};
	g_swapchain_width  = 0;
	g_swapchain_height = 0;
	g_swapchain_format = VK_FORMAT_UNDEFINED;
	g_swapchain_hdr    = false;
	g_stat_has_base    = false;
}

vk::Result AcquireNextImage(vk::SwapchainKHR swapchain, uint64_t timeout, vk::Semaphore semaphore,
                            uint32_t& out_image_index) {
	std::scoped_lock lock(g_mutex);
	if (g_swapchain_fns.acquire_next_image == nullptr) {
		return vk::Result::eErrorSurfaceLostKHR;
	}
	const VkResult res = g_swapchain_fns.acquire_next_image(
	    g_vk_device, static_cast<VkSwapchainKHR>(swapchain), timeout,
	    static_cast<VkSemaphore>(semaphore), VK_NULL_HANDLE, &out_image_index);
	return static_cast<vk::Result>(res);
}

vk::Result Present(vk::SwapchainKHR swapchain, uint32_t image_index, vk::Semaphore wait_semaphore,
                   const Image* ui_image, bool new_frame) {
	std::scoped_lock lock(g_mutex);
	if (g_swapchain_fns.queue_present == nullptr || g_swapchain_ctx == nullptr) {
		return vk::Result::eErrorSurfaceLostKHR;
	}

	// Register (or clear) our dedicated UI texture (VideoOut overlay + SystemOverlay).
	// ENABLE_INTERNAL_UI_DOUBLE_BUFFERING copies it on gameQueue during queuePresentKHR so we can
	// safely reuse our single UI image on the next frame (super-resolution-interpolation.md:533-536).
	if (g_api.configure != nullptr) {
		ffx::ConfigureDescFrameGenerationSwapChainRegisterUiResourceVK ui_cfg {};
		if (ui_image != nullptr && ui_image->image != VK_NULL_HANDLE &&
		    VkFormatToFfxSurfaceFormat(ui_image->format) != FFX_API_SURFACE_FORMAT_UNKNOWN) {
			ui_cfg.uiResource = MakeResource(*ui_image, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ,
			                                 FFX_API_RESOURCE_USAGE_READ_ONLY);
			ui_cfg.flags = FFX_FRAMEGENERATION_UI_COMPOSITION_FLAG_USE_PREMUL_ALPHA |
			               FFX_FRAMEGENERATION_UI_COMPOSITION_FLAG_ENABLE_INTERNAL_UI_DOUBLE_BUFFERING;
		} else {
			ui_cfg.uiResource = {};
			ui_cfg.flags      = 0;
		}
		(void)g_guard("configure", g_api.configure, &g_swapchain_ctx, &ui_cfg.header);
	}

	// Menus, loading screens, or PresentLastFrame() while paused: no motion data goes with this present. Switch
	// to passthrough (no generated frames) on the same swapchain.
	if (!std::exchange(g_shown_ready, false) && g_fg_enabled) {
		ConfigureFgLocked(false, ++g_frame_id);
		g_force_reset = true;
	}

	VkSwapchainKHR   vk_swapchain = static_cast<VkSwapchainKHR>(swapchain);
	VkSemaphore      vk_wait      = static_cast<VkSemaphore>(wait_semaphore);
	VkPresentInfoKHR present {};
	present.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	present.waitSemaphoreCount = vk_wait != VK_NULL_HANDLE ? 1u : 0u;
	present.pWaitSemaphores    = vk_wait != VK_NULL_HANDLE ? &vk_wait : nullptr;
	present.swapchainCount     = 1;
	present.pSwapchains        = &vk_swapchain;
	present.pImageIndices      = &image_index;

	const VkResult res = g_swapchain_fns.queue_present(g_game_queue, &present);
	if (new_frame && (res == VK_SUCCESS || res == VK_SUBOPTIMAL_KHR)) {
		g_stat_real++;
	}
	MaybeLogStatsLocked();
	return static_cast<vk::Result>(res);
}

static vk::ImageAspectFlags CopyAspects(const Image& image) {
	return image.depth ? (image.stencil ? vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil
	                                    : vk::ImageAspectFlags {vk::ImageAspectFlagBits::eDepth})
	                   : vk::ImageAspectFlags {vk::ImageAspectFlagBits::eColor};
}

// An image like the game's to copy it into; one that no longer fits is kept until no command buffer uses it.
static bool EnsureCopyLocked(const Image& source, std::unique_ptr<VulkanImage>& copy, vk::ImageView* view = nullptr) {
	const auto format = static_cast<vk::Format>(source.format);
	if (copy != nullptr && copy->format == format && copy->extent.width == source.width &&
	    copy->extent.height == source.height) {
		return true;
	}
	if (copy != nullptr) {
		g_old_copies.push_back({std::move(copy), view != nullptr ? std::exchange(*view, nullptr) : nullptr, FG_RETIRE_FRAMES});
	}
	vk::ImageCreateInfo create {};
	create.imageType     = vk::ImageType::e2D;
	create.extent        = vk::Extent3D {source.width, source.height, 1};
	create.mipLevels     = 1;
	create.arrayLayers   = 1;
	create.format        = format;
	create.tiling        = vk::ImageTiling::eOptimal;
	create.initialLayout = vk::ImageLayout::eUndefined;
	create.usage         = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst;
	if (source.depth) {
		create.usage |= vk::ImageUsageFlagBits::eDepthStencilAttachment; // AMD's code is told it is one
	}
	create.sharingMode = vk::SharingMode::eExclusive;
	create.samples     = vk::SampleCountFlagBits::e1;
	copy               = std::make_unique<VulkanImage>();
	if (!g_capture_graphics->CreateImage(create, *copy, CardMemory::Group::FrameGen)) {
		copy.reset();
		static bool warned = false;
		if (!std::exchange(warned, true)) {
			Say("WARNING: FG: no memory for a frame's motion data, no frames are generated");
		}
		return false;
	}
	if (view != nullptr) {
		vk::ImageViewCreateInfo look {};
		look.image            = copy->image;
		look.viewType         = vk::ImageViewType::e2D;
		look.format           = format;
		look.subresourceRange = vk::ImageSubresourceRange {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		if (g_capture_graphics->device.createImageView(&look, nullptr, view) != vk::Result::eSuccess) {
			*view = nullptr; // UiKeep then has nothing to go by
		}
	}
	return true;
}

bool Capture(vk::CommandBuffer command, const PrepareFrame& frame, const PrepareInputs& inputs, bool reset) {
	// NVIDIA's code takes both by itself (Dlssg::Prepare); there only the motion vectors are kept, for UiKeep.
	const bool with_depth = inputs.depth.image != VK_NULL_HANDLE;
	if (Active() && !with_depth) {
		return false;
	}
	if (inputs.motion.image == VK_NULL_HANDLE ||
	    VkFormatToFfxSurfaceFormat(inputs.motion.format) == FFX_API_SURFACE_FORMAT_UNKNOWN || frame.width == 0 ||
	    frame.height == 0 || frame.width > inputs.motion.width || frame.height > inputs.motion.height ||
	    (with_depth && (VkFormatToFfxSurfaceFormat(inputs.depth.format) == FFX_API_SURFACE_FORMAT_UNKNOWN ||
	                    frame.width > inputs.depth.width || frame.height > inputs.depth.height))) {
		return false;
	}
	std::scoped_lock lock(g_capture_mutex);
	if (g_capture_graphics == nullptr) {
		return false;
	}
	for (auto it = g_old_copies.begin(); it != g_old_copies.end();) {
		if (--it->frames != 0) {
			++it;
			continue;
		}
		g_capture_graphics->device.destroyImageView(it->view, nullptr);
		g_capture_graphics->DeleteImage(*it->image);
		it = g_old_copies.erase(it);
	}
	const uint64_t id   = g_captured_id + 1;
	auto&          slot = g_captures[id % CAPTURES];
	slot.id             = 0; // a frame that was never shown gives way
	if ((with_depth && !EnsureCopyLocked(inputs.depth, slot.depth_copy)) ||
	    !EnsureCopyLocked(inputs.motion, slot.motion_copy, &slot.motion_view)) {
		return false;
	}
	slot.depth = inputs.depth;
	if (with_depth) {
		slot.depth.image = static_cast<VkImage>(slot.depth_copy->image);
	}
	slot.motion       = inputs.motion;
	slot.motion.image = static_cast<VkImage>(slot.motion_copy->image);

	const uint32_t                         count = with_depth ? 2 : 1;
	const std::array<const Image*, 2>      from {&inputs.motion, &inputs.depth};
	const std::array<const Image*, 2>      to {&slot.motion, &slot.depth};
	std::array<vk::ImageMemoryBarrier, 2> barriers {};
	for (uint32_t i = 0; i < count; i++) {
		auto& barrier               = barriers[i];
		barrier.dstAccessMask       = vk::AccessFlagBits::eTransferWrite;
		barrier.oldLayout           = vk::ImageLayout::eUndefined;
		barrier.newLayout           = vk::ImageLayout::eTransferDstOptimal;
		barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		barrier.image               = vk::Image {to[i]->image};
		barrier.subresourceRange    = vk::ImageSubresourceRange {CopyAspects(*to[i]), 0, 1, 0, 1};
	}
	// After the last present that read this copy (AMD's code and UiKeep read it in compute).
	command.pipelineBarrier(vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTransfer,
	                        vk::PipelineStageFlagBits::eTransfer, {}, 0, nullptr, 0, nullptr, count, barriers.data());
	for (uint32_t i = 0; i < count; i++) {
		vk::ImageCopy region {};
		region.srcSubresource.aspectMask =
		    to[i]->depth ? vk::ImageAspectFlagBits::eDepth : vk::ImageAspectFlagBits::eColor;
		region.srcSubresource.layerCount = 1;
		region.dstSubresource            = region.srcSubresource;
		region.extent                    = vk::Extent3D {frame.width, frame.height, 1};
		command.copyImage(vk::Image {from[i]->image}, vk::ImageLayout::eTransferSrcOptimal,
		                  vk::Image {to[i]->image}, vk::ImageLayout::eTransferDstOptimal, 1, &region);
		barriers[i].srcAccessMask = vk::AccessFlagBits::eTransferWrite;
		barriers[i].dstAccessMask = vk::AccessFlagBits::eShaderRead;
		barriers[i].oldLayout     = vk::ImageLayout::eTransferDstOptimal;
		barriers[i].newLayout     = vk::ImageLayout::eShaderReadOnlyOptimal;
	}
	command.pipelineBarrier(vk::PipelineStageFlagBits::eTransfer, vk::PipelineStageFlagBits::eComputeShader, {}, 0,
	                        nullptr, 0, nullptr, count, barriers.data());

	const auto now = std::chrono::steady_clock::now();
	const float raw_ms =
	    g_last_prepare_time == std::chrono::steady_clock::time_point {}
	        ? 16.7f
	        : std::chrono::duration<float, std::milli>(now - g_last_prepare_time).count();
	g_last_prepare_time = now;

	// Reset on PSSR2's own reset flag, first frame, render-size switch (e.g. 640x360 <-> 2560x1440),
	// long hitch (> 150 ms), or abrupt clip-plane / exposure jumps typical of replay camera cuts.
	bool do_reset = reset;
	if (frame.width != g_last_render_w || frame.height != g_last_render_h) {
		do_reset = true;
	}
	if (raw_ms > 150.0f) {
		do_reset = true;
	}
	if (g_last_near > 0.0f && frame.near_plane > 0.0f) {
		const float near_ratio = frame.near_plane / g_last_near;
		if (near_ratio > 2.0f || near_ratio < 0.5f) {
			do_reset = true;
		}
	}
	if (g_last_pre_exposure > 0.0f && frame.pre_exposure > 0.0f) {
		const float exp_ratio = frame.pre_exposure / g_last_pre_exposure;
		if (exp_ratio > 4.0f || exp_ratio < 0.25f) {
			do_reset = true;
		}
	}
	g_last_render_w     = frame.width;
	g_last_render_h     = frame.height;
	g_last_near         = frame.near_plane;
	g_last_far          = frame.far_plane;
	g_last_pre_exposure = frame.pre_exposure;

	slot.frame    = frame;
	slot.frame_ms = std::clamp(raw_ms, 1.0f, 100.0f);
	slot.reset    = do_reset;
	slot.id       = id;
	slot.follows  = g_finished_id;
	g_captured_id = id;
	return true;
}

uint64_t EndFrame() {
	std::scoped_lock lock(g_capture_mutex);
	g_finished_id = g_captured_id;
	return g_finished_id;
}

UiKeep::Motion ShownMotion(uint64_t capture_id) {
	std::scoped_lock lock(g_capture_mutex);
	const auto&      slot = g_captures[capture_id % CAPTURES];
	if (capture_id == 0 || slot.id != capture_id || capture_id <= g_motion_shown_id) {
		return {};
	}
	UiKeep::Motion motion;
	motion.view       = slot.motion_view;
	motion.width      = slot.frame.width;
	motion.height     = slot.frame.height;
	motion.scale[0]   = slot.frame.motion_scale[0];
	motion.scale[1]   = slot.frame.motion_scale[1];
	motion.step       = !slot.reset && slot.follows == g_motion_shown_id;
	g_motion_shown_id = capture_id;
	return motion;
}

void PrepareShown(vk::CommandBuffer command, uint64_t capture_id, vk::Rect2D target_rect, bool new_frame) {
	std::scoped_lock lock(g_mutex);
	g_shown_ready = false;
	if (target_rect.extent.width > 0 && target_rect.extent.height > 0) {
		g_generation_rect = {target_rect.offset.x, target_rect.offset.y, static_cast<int32_t>(target_rect.extent.width),
		                     static_cast<int32_t>(target_rect.extent.height)};
	}
	if (!Active() || !new_frame || capture_id <= g_shown_id || g_swapchain_ctx == nullptr ||
	    g_swapchain_handle == VK_NULL_HANDLE || g_api.dispatch == nullptr) {
		return;
	}
	std::scoped_lock capture_lock(g_capture_mutex);
	const auto&      slot = g_captures[capture_id % CAPTURES];
	if (slot.id != capture_id) {
		return; // the game made more frames than there are copies before this one came to the screen
	}
	const auto& frame = slot.frame;
	if (!EnsureFgContextLocked(frame)) {
		return;
	}
	// A frame that was not shown in between: its step is missing from the motion vectors.
	const bool do_reset = slot.reset || g_force_reset || slot.follows != g_shown_id;
	g_shown_id          = capture_id;

	const uint64_t fid = ++g_frame_id;
	// Configure before Prepare with the matching frameID (super-resolution-interpolation.md:494-498).
	ConfigureFgLocked(true, fid);

	static const float fov = [] {
		const char* fg_fov = KYTY_GETENV("KYTY_FRAMEGEN_FOV");
		if (fg_fov != nullptr && fg_fov[0] != 0) {
			return FloatSwitch(fg_fov, 1.0f, 0.1f, 3.0f);
		}
		return FloatSwitch(KYTY_GETENV("KYTY_FSR_FOV"), 1.0f, 0.1f, 3.0f);
	}();
	static const bool keep_near = KYTY_GETENV("KYTY_FSR_NEARFAR") != nullptr &&
	                              std::strcmp(KYTY_GETENV("KYTY_FSR_NEARFAR"), "keep") == 0;
	const bool swap = frame.reverse_depth && !keep_near;

	ffx::DispatchDescFrameGenerationPrepare prepare {};
	prepare.frameID                 = fid;
	prepare.flags                   = g_debug_flags;
	prepare.commandList             = static_cast<VkCommandBuffer>(command);
	prepare.renderSize              = {frame.width, frame.height};
	prepare.jitterOffset            = {frame.jitter[0], frame.jitter[1]};
	prepare.motionVectorScale       = {frame.motion_scale[0], frame.motion_scale[1]};
	prepare.frameTimeDelta          = slot.frame_ms;
	prepare.unused_reset            = do_reset;
	prepare.cameraNear              = swap ? frame.far_plane : frame.near_plane;
	prepare.cameraFar               = swap ? frame.near_plane : frame.far_plane;
	prepare.cameraFovAngleVertical  = fov;
	prepare.viewSpaceToMetersFactor = 1.0f;
	// Only a depth image is a depth target: AMD's runtime makes a D32 view of one that says so, which a
	// colour image that holds depth (R32_SFLOAT) does not allow.
	prepare.depth = MakeResource(slot.depth, FFX_API_RESOURCE_STATE_COMPUTE_READ,
	                             slot.depth.depth
	                                 ? FFX_API_RESOURCE_USAGE_DEPTHTARGET |
	                                       (slot.depth.stencil ? FFX_API_RESOURCE_USAGE_STENCILTARGET : 0u)
	                                 : FFX_API_RESOURCE_USAGE_READ_ONLY);
	prepare.motionVectors = MakeResource(slot.motion, FFX_API_RESOURCE_STATE_COMPUTE_READ,
	                                     FFX_API_RESOURCE_USAGE_READ_ONLY);

	const auto result = g_guard("dispatch", g_api.dispatch, &g_fg_ctx, &prepare.header);
	if (result != FFX_API_RETURN_OK) {
		static uint32_t warned = 0;
		if (warned++ < 4) {
			std::printf("WARNING: FG: frame generation prepare failed (%u)\n",
			            static_cast<uint32_t>(result));
			std::fflush(stdout);
		}
		return;
	}
	g_force_reset = false;
	if (do_reset) {
		g_pending_reset = true;
	}
	g_shown_ready = true;
}

} // namespace Libs::Graphics::FrameGen
