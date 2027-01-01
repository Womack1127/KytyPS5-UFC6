// Mostly from PORTHEON by XAndromedaXR, November 2026 (GPL-2.0).
// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FSR_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FSR_H_

#include "graphics/host_gpu/vulkanCommon.h"

#include <cstdint>
#include <string>

namespace Libs::Graphics {
struct GraphicContext;
} // namespace Libs::Graphics

// AMD FSR through the FidelityFX API runtime of AMD's FSR SDK, loaded at run time from
// KYTY_FSR_DIR (amd_fidelityfx_loader_vk.dll of SDK 2.x, which finds amd_fidelityfx_upscaler_vk.dll
// beside it; or the SDK 1.1 amd_fidelityfx_vk.dll) and only when every amd_fidelityfx_*.dll there
// carries a valid signature of Advanced Micro Devices. AMD's runtime picks FSR 4 where the card and
// driver run it and FSR 3.1 elsewhere. It takes the same PS5 Pro upscaling requests as DLSS
// (renderPssr.cpp); DLSS wins when KYTY_DLSS_DIR is set too. Without the DLLs it stays off and says
// why ("FSR: not loaded: ..."). PORTHEON 2026-11-14.
//
// Switches: KYTY_FSR_DIR (on + folder), KYTY_FSR_SHARPNESS (0..1, default 0.3), KYTY_FSR_VERSION
// (auto, 3 or 4: a test), KYTY_FSR_LOG=1 (AMD's messages in the log: a test); for tests also
// KYTY_FSR_JITTER_X/Y and KYTY_FSR_MOTION_X/Y (factors, renderPssr.cpp), KYTY_FSR_FOV (radians,
// default 1.0), KYTY_FSR_NEARFAR=keep (near and far as the game sends them; default: swapped for a
// reversed depth, as AMD's samples do).
namespace Libs::Graphics::Fsr {

// An image the upscaler reads or writes, whole (mip 0, layer 0).
struct Image {
	VkImage  image   = VK_NULL_HANDLE;
	VkFormat format  = VK_FORMAT_UNDEFINED; // the backing format for depth, the view's otherwise
	uint32_t width   = 0;
	uint32_t height  = 0;
	bool     depth   = false;
	bool     stencil = false; // a depth image with a stencil plane (D32S8)
};

struct Inputs {
	Image        color;
	Image        depth;
	Image        motion;
	const Image* exposure = nullptr; // null when absent
	Image        output;
};

// One upscaling request's numbers (the PSSR2 dispatch parameters).
struct Frame {
	uint32_t width           = 0; // render size, from the colour image's top left corner
	uint32_t height          = 0;
	float    jitter[2]       = {};
	float    motion_scale[2] = {};
	float    pre_exposure    = 1.0f; // > 0
	float    near_plane      = 0.1f;
	float    far_plane       = 1000.0f;
	bool     reverse_depth   = false;
	bool     auto_exposure   = false;
};

struct Context;

#ifdef _WIN32
// Verifies that every amd_fidelityfx_*.dll in `folder` carries a valid Authenticode signature from
// Advanced Micro Devices. On success, returns true and writes the UTF-8 signer name of
// `runtime_filename` into `out_signer`. On failure, returns false and writes the reason into
// `out_reason`. Shared with FrameGen (frameGen.cpp).
[[nodiscard]] bool VerifyAmdDirectory(const std::wstring& folder,
                                      const std::wstring& runtime_filename,
                                      std::string& out_signer, std::string& out_reason);
#endif

// KYTY_FSR_DIR is set and KYTY_DLSS_DIR is not (DLSS wins).
[[nodiscard]] bool Requested();
// Checks the signatures and loads AMD's runtime when Requested(). Call before the instance.
void Load();
// The runtime is loaded (from Load until Shutdown): the device gets the features it may use.
[[nodiscard]] bool Loaded();
// Starts FSR on the device: lists the upscaler versions AMD's runtime offers for it.
void Init(const GraphicContext& graphics, PFN_vkGetDeviceProcAddr get_device_proc_addr);
// After vkDeviceWaitIdle and before the device is destroyed: destroys every context and unloads.
void Shutdown();
[[nodiscard]] bool Active(); // FSR can take requests

// A context for one output size and depth/exposure mode; it takes every render size up to the
// output size. Null when AMD's runtime refuses it. render_* only name the first request's size in
// the log. Records nothing: no command buffer needed.
[[nodiscard]] Context* Create(uint32_t render_width, uint32_t render_height, uint32_t output_width,
                              uint32_t output_height, bool reverse_depth, bool auto_exposure);
[[nodiscard]] bool     Takes(const Context* context, uint32_t output_width, uint32_t output_height,
                             bool reverse_depth, bool auto_exposure);
// Records the upscale into command (AMD's runtime records with its own Vulkan functions: everything
// recorded before must already be in command). False: the request was not upscaled.
[[nodiscard]] bool Dispatch(vk::CommandBuffer command, Context* context, const Frame& frame,
                            const Inputs& inputs, bool reset);
// Once the GPU is done with it (CommandScheduler::DeferOperation).
void Release(Context* context);
// The provider in use as AMD's runtime names it, e.g. "4.1.2" or "3.1.6" (valid while the context
// lives).
[[nodiscard]] const char* Name(const Context* context);
[[nodiscard]] bool        IsFsr4(const Context* context);
// An upscaler version name of AMD's runtime has this major number ('3', '4'). AMD's runtime names
// its versions with the bare number ("4.1.2", "3.1.6", "2.3.4"; a driver's may end in " *"); an
// "FSR" or "FSR " in front is taken too. Used for KYTY_FSR_VERSION.
[[nodiscard]] bool VersionHasMajor(const char* version_name, char major);

} // namespace Libs::Graphics::Fsr

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FSR_H_
