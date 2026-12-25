// Mostly from PORTHEON by XAndromedaXR, November 2026 (GPL-2.0).
// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DLSS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DLSS_H_

#include "graphics/host_gpu/vulkanCommon.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace Libs::Graphics {
struct GraphicContext;
} // namespace Libs::Graphics

// NVIDIA DLSS super resolution through the driver's NGX library and the user's model
// (KYTY_DLSS_DIR = the folder with nvngx_dlss.dll). After upstream KytyPS5 bc934ef
// (graphics/host_gpu/renderer/dlss.cpp), adapted to this tree's PSSR request (PORTHEON 2026-11-12).
namespace Libs::Graphics::Dlss {

struct Feature;

// The NGX parameter object (NVSDK_NGX_Parameter, an MSVC-built interface). This tree builds with the
// Itanium C++ ABI (llvm-mingw), so its virtual functions are called by slot: MSVC lays overloads
// out next to each other in reverse declaration order (Set: void*, D3D12, D3D11, int, unsigned,
// double, float, unsigned long long; then Get the same way; then Reset).
class Parameter {
public:
	void Set(const char* name, void* value) { Call<void, void*>(0, name, value); }
	void Set(const char* name, int value) { Call<void, int>(3, name, value); }
	void Set(const char* name, unsigned int value) { Call<void, unsigned int>(4, name, value); }
	void Set(const char* name, float value) { Call<void, float>(6, name, value); }
	int  Get(const char* name, void** value) { return Call<int, void**>(8, name, value); }
	int  Get(const char* name, int* value) { return Call<int, int*>(11, name, value); }
	int  Get(const char* name, unsigned int* value) { return Call<int, unsigned int*>(12, name, value); }

private:
	template <typename R, typename A>
	R Call(int slot, const char* name, A value) {
		using Function = R (*)(Parameter*, const char*, A);
		return reinterpret_cast<Function>((*reinterpret_cast<void***>(this))[slot])(this, name, value);
	}
};

// An image view NGX reads, or writes when read_write is set.
struct Resource {
	VkImageView             view;
	VkImage                 image;
	VkImageSubresourceRange range;
	VkFormat                format;
	uint32_t                width;
	uint32_t                height;
	int32_t                 type; // 0 is an image view
	uint8_t                 read_write;
};

struct Inputs {
	Resource  color;
	Resource  depth;
	Resource  motion;
	Resource* exposure; // null when absent
	Resource  output;
};

// One upscaling request's numbers (the PSSR2 dispatch parameters).
struct Frame {
	uint32_t x             = 0;
	uint32_t y             = 0;
	uint32_t width         = 0; // render size inside the colour image
	uint32_t height        = 0;
	float    jitter[2]     = {};
	float    motion_scale[2] = {};
	float    pre_exposure  = 1.0f;
	bool     reverse_depth = false;
	bool     auto_exposure = false;
};

// What a feature fixes at creation: its quality mode and the render sizes that mode takes.
struct Creation {
	uint32_t output_width;
	uint32_t output_height;
	uint32_t flags; // bit 0 reverse depth, bit 1 auto exposure
	int32_t  mode;
	uint32_t min_width;
	uint32_t min_height;
	uint32_t max_width; // the render size the feature is created for
	uint32_t max_height;

	bool operator==(const Creation&) const = default;
};

// Whether a feature made for creation takes the frame's output, flags and render size.
[[nodiscard]] bool Takes(const Creation& creation, const Frame& frame, const Inputs& inputs);
// The quality mode whose render range holds the frame's render size, with the optimal size
// nearest to it; nullopt when no mode takes the size.
[[nodiscard]] std::optional<Creation> Choose(Parameter& capabilities, const Frame& frame,
                                             const Inputs& inputs);
[[nodiscard]] const char* ModeName(int32_t mode);

// KYTY_DLSS_PROBE=1: a test device with DLSS's extension, made and destroyed at the named point.
void Probe(const char* tag);

// The driver can end the program while it makes the graphics device with what DLSS needs (report #41: the log
// stopped there). Says in the log that this begins, with the memory that is left, and that it went well. The
// launcher reads both lines.
void NoteDeviceStart();
void NoteDeviceReady();

// After a crash in NVIDIA's code was caught: ends the program when Windows cannot go on after it (see
// FaultGuard::LoaderWorks), with a line that the launcher explains. Otherwise returns.
void EndIfStuck();

// The player chose DLSS, whether or not it can start.
[[nodiscard]] bool Wanted();
// Loads the driver's NGX library when KYTY_DLSS_DIR is set. Call before the instance.
void Load();
// Adds the instance or device extensions DLSS needs that `available` has.
void AppendExtensions(std::vector<const char*>&                   out,
                      const std::vector<vk::ExtensionProperties>& available, bool device);
// Starts DLSS on the device. It stays off when the model or the GPU can't run it.
void Init(const GraphicContext& graphics, PFN_vkGetInstanceProcAddr get_instance_proc_addr,
          PFN_vkGetDeviceProcAddr get_device_proc_addr);
// Call after every feature is released and before the device is destroyed.
void                     Shutdown();
[[nodiscard]] Parameter* Capabilities(); // null while DLSS is off

// The preset hint (0 = the model's own, 1 = A ... 26 = Z): KYTY_DLSS_PRESET until the in-game
// menu sets one. renderPssr.cpp makes the feature again when it changes.
[[nodiscard]] uint32_t CurrentPreset();
void                   SetPreset(uint32_t preset);

// Both record into command. A null feature or false means DLSS can't take the request.
[[nodiscard]] Feature* CreateFeature(vk::CommandBuffer command, const Creation& creation);
[[nodiscard]] bool     Evaluate(vk::CommandBuffer command, const Feature* feature, const Frame& frame,
                                Inputs& inputs, bool reset);
void                   ReleaseFeature(Feature* feature);

} // namespace Libs::Graphics::Dlss

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_DLSS_H_
