// Mostly from PORTHEON by XAndromedaXR, November 2026 (GPL-2.0).
// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#include "graphics/host_gpu/renderer/dlss.h"

#include "common/assert.h"
#include "common/faultGuard.h"
#include "common/switches.h"
#include "graphics/host_gpu/graphicContext.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// After upstream KytyPS5 bc934ef (dlss.cpp). Differences: the model folder and the preset come from
// switches (KYTY_DLSS_DIR, KYTY_DLSS_PRESET), DLSS does not need the PS5 Pro mode, and
// VK_EXT_buffer_device_address is never added to the device (the device already uses the core
// feature; with both, vkCreateDevice fails with ErrorInitializationFailed on NVIDIA 621.14).
namespace Libs::Graphics::Dlss {
namespace {

using Result = int;

constexpr int         SDK_VERSION    = 0x15;
constexpr int         ENGINE_CUSTOM  = 0;
constexpr int         SUPER_SAMPLING = 1;
constexpr const char* PROJECT_ID     = "a10e2777-9818-4681-b625-25d71ae45d72";

constexpr int DLAA = 5; // the last quality mode; it renders at the output size

// Feature creation flags.
constexpr int IS_HDR         = 1 << 0;
constexpr int MV_LOW_RES     = 1 << 1;
constexpr int DEPTH_INVERTED = 1 << 3;
constexpr int AUTO_EXPOSURE  = 1 << 6;

struct FeatureCommonInfo {
	const wchar_t* const* paths;
	uint32_t              path_count;
	void*                 internal;
	void*                 log_callback;
	int32_t               log_level;
	uint8_t               log_callback_only;
};
static_assert(sizeof(FeatureCommonInfo) == 40);
static_assert(sizeof(Resource) == 56);

struct Api {
	Result (*required_extensions)(uint32_t*, const char***, uint32_t*, const char***);
	Result (*init)(const char*, int, const char*, const wchar_t*, VkInstance, VkPhysicalDevice,
	               VkDevice, PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, int,
	               const FeatureCommonInfo*);
	Result (*shutdown)(VkDevice, int*);
	Result (*capabilities)(Parameter**);
	Result (*allocate)(Parameter**);
	Result (*destroy)(Parameter*);
	Result (*create)(VkDevice, VkCommandBuffer, int, Parameter*, Feature**);
	Result (*release)(Feature*);
	Result (*evaluate)(VkCommandBuffer, const Feature*, Parameter*, void*);
};

#ifdef _WIN32
HMODULE g_module = nullptr;
#else
void* g_module = nullptr;
#endif
Api          g_api {};
VkDevice     g_device       = nullptr;
Parameter*   g_capabilities = nullptr;
Parameter*   g_parameters   = nullptr;
std::wstring g_folder;

bool Succeeded(Result result) {
	return (static_cast<uint32_t>(result) & 0xfff00000u) != 0xbad00000u;
}

void Warn(const char* text, uint32_t code = 0) {
	std::printf("WARNING: DLSS: %s (0x%08x); the upscale stays linear.\n", text, code);
	std::fflush(stdout);
}

uint32_t FixedFlags(const Frame& frame) {
	return (frame.reverse_depth ? 1u : 0u) | (frame.auto_exposure ? 2u : 0u);
}

// The in-game menu's preset (-1: KYTY_DLSS_PRESET).
std::atomic<int> g_preset_override {-1};

uint32_t Preset() {
	if (const int chosen = g_preset_override.load(std::memory_order_acquire); chosen >= 0) {
		return static_cast<uint32_t>(chosen);
	}
	const char* text = KYTY_GETENV("KYTY_DLSS_PRESET");
	if (text == nullptr || text[0] < 'A' || text[0] > 'Z') {
		return 0; // the model's own
	}
	return static_cast<uint32_t>(text[0] - 'A' + 1);
}

void OpenCore() {
#ifdef _WIN32
	// The driver's service install records its folder.
	wchar_t folder[MAX_PATH];
	DWORD   size = sizeof(folder);
	if (RegGetValueW(HKEY_LOCAL_MACHINE,
	                 L"SYSTEM\\CurrentControlSet\\Services\\nvlddmkm\\Parameters\\NGXCore", L"NGXPath",
	                 RRF_RT_REG_SZ, nullptr, folder, &size) == ERROR_SUCCESS) {
		g_module = LoadLibraryW((std::wstring(folder) + L"\\_nvngx.dll").c_str());
	}
#endif
}

void CloseCore() {
#ifdef _WIN32
	if (g_module != nullptr) {
		FreeLibrary(g_module);
	}
#endif
	g_module = nullptr;
}

template <typename Function>
bool Bind(Function& function, const char* name) {
#ifdef _WIN32
	function = reinterpret_cast<Function>(reinterpret_cast<void*>(GetProcAddress(g_module, name)));
#else
	function = nullptr;
#endif
	return function != nullptr;
}

} // namespace

void EndIfStuck() {
	if (Common::FaultGuard::LoaderWorks()) {
		return;
	}
	std::printf("DLSS: Windows cannot load files or start threads after this crash, so the game ends here\n");
	std::fflush(stdout);
#ifdef _WIN32
	// Not through exit(): it would wait for the loader as well.
	TerminateProcess(GetCurrentProcess(), 0xc0000005u);
#endif
}

bool Wanted() {
	const char* folder = KYTY_GETENV("KYTY_DLSS_DIR");
	return folder != nullptr && folder[0] != 0;
}

void NoteDeviceStart() {
	if (!Wanted()) {
		return;
	}
	std::printf("DLSS: asking the video driver for the graphics device");
#ifdef _WIN32
	MEMORYSTATUSEX memory {};
	memory.dwLength = sizeof(memory);
	if (GlobalMemoryStatusEx(&memory) != 0) {
		constexpr double GB = 1024.0 * 1024.0 * 1024.0;
		std::printf("; %.1f of %.1f GB left for programs (RAM and paging file), %.1f of %.1f GB RAM free",
		            static_cast<double>(memory.ullAvailPageFile) / GB,
		            static_cast<double>(memory.ullTotalPageFile) / GB,
		            static_cast<double>(memory.ullAvailPhys) / GB,
		            static_cast<double>(memory.ullTotalPhys) / GB);
	}
#endif
	std::printf("\n");
	std::fflush(stdout);
}

void NoteDeviceReady() {
	if (Wanted()) {
		std::printf("DLSS: graphics device ready\n");
		std::fflush(stdout);
	}
}

// KYTY_DLSS_PROBE=1 (a test): a bare instance and device with VK_NVX_binary_import, made and
// destroyed at the point named by tag. Tells at which step of the start the driver begins to
// refuse the extension DLSS runs on.
void Probe(const char* tag) {
#ifdef _WIN32
	// With KYTY_DLSS_DIR the "start" point is not a test: it is what makes DLSS possible here.
	// PORTHEON 2026-11-12 (RTX 4060, NVIDIA 621.14): the device with VK_NVX_binary_import (the
	// driver's CUDA side, which NGX needs) failed with ErrorInitializationFailed in 8 of 8 starts
	// when it was the first one made after the guest address space was reserved, and was made in 2
	// of 2 once a device with that extension had been made and destroyed before the reservation.
	// The upstream build (bc934ef, --dlss) fails the same way on this PC.
	const bool  test = KYTY_GETENV("KYTY_DLSS_PROBE") != nullptr;
	const char* dir  = KYTY_GETENV("KYTY_DLSS_DIR");
	const bool  warm = std::strcmp(tag, "start") == 0 && dir != nullptr && dir[0] != 0;
	// KYTY_DLSS_TEST_WINDOW=taken (a test, PORTHEON 7.1): the game's fixed window (see below) is
	// reserved here for good, as a driver block over it would be. With KYTY_DLSS_DIR the start must
	// stop with "DLSS could not start: ..."; without it the game should end as the players' starts did
	// (a write to 0x18 at 0x902744a57 about 8 s in), which proves the mechanism.
	if (const char* window = KYTY_GETENV("KYTY_DLSS_TEST_WINDOW");
	    window != nullptr && std::strcmp(window, "taken") == 0 && std::strcmp(tag, "start") == 0) {
		const void* kept = VirtualAlloc(reinterpret_cast<void*>(0xfbf0000000ull), 0x10000000ull,
		                                MEM_RESERVE, PAGE_NOACCESS);
		std::printf("DLSS test: game window 0xfbf0000000..0xfc00000000 %s\n",
		            kept != nullptr ? "reserved and kept" : "could not be reserved");
		std::fflush(stdout);
	}
	if (!test && !warm) {
		return;
	}
	// Where the driver's CUDA side lives: it reserves 32 GB at 0x2'0000'0000..0xa'0000'0000 when
	// that is free, which is where the guest's code goes (0x8'0000'0000 up; the first try ended in
	// runtimeLinker's "g_invalid_memory == 0"). With the guest's ranges taken it settles above them
	// (10 GB at 0xfd'0000'0000, still below 1 TB, which it seems to need: once the guest ranges
	// are reserved for good and the host's own allocations fill what is left there, it fails).
	// So, for the warm-up only: everything below the guest's end is held while the device is made.
	struct Hold {
		void*  address;
		SIZE_T size;
	};
	static Hold holds[512];
	int         hold_count = 0;
	// Reserves every free 64 KB-aligned part of [start, stop) for the warm-up.
	const auto hold_free = [&](uint64_t start, uint64_t stop) {
		uint64_t                 address = start;
		MEMORY_BASIC_INFORMATION region {};
		while (address < stop && hold_count < 512 &&
		       VirtualQuery(reinterpret_cast<void*>(address), &region, sizeof(region)) != 0) {
			const auto base = reinterpret_cast<uint64_t>(region.BaseAddress);
			const auto end  = std::min<uint64_t>(stop, base + region.RegionSize);
			const auto from = (std::max(base, address) + 0xffffu) & ~uint64_t {0xffff};
			const auto to   = end & ~uint64_t {0xffff};
			if (region.State == MEM_FREE && to > from) {
				if (void* held = VirtualAlloc(reinterpret_cast<void*>(from), to - from, MEM_RESERVE,
				                              PAGE_NOACCESS);
				    held != nullptr) {
					holds[hold_count++] = {held, static_cast<SIZE_T>(to - from)};
				}
			}
			address = base + region.RegionSize;
		}
	};
	// The game's own fixed window: UFC 6 (eboot 0x1b47120) maps its shared registry with
	// MAP_FIXED|NO_OVERWRITE at 0xfbffffc000 and then 1 MB lower each try, 256 tries down to
	// 0xfbf00fc000. When the driver's block covered all of it (players' reports of 2026-11-14:
	// 73 GB reserved from 0xed00000000), the registry stayed null and the game wrote to 0x18 at
	// 0x902744a57 eight seconds after the start, every start.
	constexpr uint64_t game_window_begin = 0xfbf0000000ull;
	constexpr uint64_t game_window_end   = 0xfc00000000ull;
	if (warm) {
		// Held up to 944 GB only: with just the 16 GB above the guest's end (1008 GB) free, the
		// driver reserved 10 GB instead of its usual 32 and the first DLSS evaluation lost the
		// device. The last 64 GB of the guest's user range are left to it; the guest's allocator
		// only ever takes what is free.
		constexpr uint64_t guest_end = 0xec00000000ull;
		hold_free(0x40000, guest_end);
		// PORTHEON 7.1: the game's window is held too, and released with the rest, so that the
		// guest's own reservation gets it (the 944 GB limit above is unchanged).
		hold_free(game_window_begin, game_window_end);
	}
	const auto release_holds = [&] {
		for (int i = 0; i < hold_count; i++) {
			VirtualFree(holds[i].address, 0, MEM_RELEASE);
		}
		hold_count = 0;
	};
	HMODULE loader = LoadLibraryA("vulkan-1.dll");
	if (loader == nullptr) {
		release_holds();
		return;
	}
	const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
	    reinterpret_cast<void*>(GetProcAddress(loader, "vkGetInstanceProcAddr")));
	const auto create_instance =
	    reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
	VkApplicationInfo app {VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "probe", 1, "none", 1,
	                       VK_API_VERSION_1_3};
	const char*          instance_ext[] {"VK_KHR_get_physical_device_properties2"};
	VkInstanceCreateInfo instance_info {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app, 0,
	                                    nullptr, 1, instance_ext};
	VkInstance           instance = nullptr;
	if (create_instance(&instance_info, nullptr, &instance) != VK_SUCCESS) {
		std::printf("DLSS probe [%s]: no instance\n", tag);
		release_holds();
		return;
	}
	const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
	    gipa(instance, "vkEnumeratePhysicalDevices"));
	const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
	    gipa(instance, "vkGetPhysicalDeviceProperties"));
	const auto create_device =
	    reinterpret_cast<PFN_vkCreateDevice>(gipa(instance, "vkCreateDevice"));
	const auto destroy_device =
	    reinterpret_cast<PFN_vkDestroyDevice>(gipa(instance, "vkDestroyDevice"));
	const auto destroy_instance =
	    reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
	VkPhysicalDevice devices[8] {};
	uint32_t         count = 8;
	enumerate(instance, &count, devices);
	for (uint32_t i = 0; i < count; i++) {
		VkPhysicalDeviceProperties p {};
		properties(devices[i], &p);
		if (p.vendorID != 0x10de) {
			continue;
		}
		for (int with = test ? 0 : 1; with < 2; with++) {
			const float             priority = 1.0f;
			VkDeviceQueueCreateInfo queue {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1,
			                               &priority};
			const char*        ext[] {"VK_KHR_swapchain", "VK_NVX_binary_import"};
			VkDeviceCreateInfo info {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &queue, 0,
			                         nullptr, with != 0 ? 2u : 1u, ext, nullptr};
			VkDevice           device = nullptr;
			const auto         result = create_device(devices[i], &info, nullptr, &device);
			std::printf("DLSS probe [%s]: device %s VK_NVX_binary_import -> %d\n", tag,
			            with != 0 ? "with" : "without", static_cast<int>(result));
			if (device != nullptr) {
				destroy_device(device, nullptr);
			}
		}
	}
	destroy_instance(instance, nullptr);
	release_holds();
	if (warm) {
		// what stayed reserved inside the guest's ranges (nothing, when it went as meant)
		uint64_t                 address = 0x200000000ull;
		uint64_t                 inside  = 0;
		uint64_t                 above   = 0;
		uint64_t                 first   = 0;
		MEMORY_BASIC_INFORMATION region {};
		while (address < 0x10000000000ull &&
		       VirtualQuery(reinterpret_cast<void*>(address), &region, sizeof(region)) != 0) {
			if (region.State == MEM_RESERVE && region.RegionSize >= (1ull << 30)) {
				(address < 0xec00000000ull ? inside : above) += region.RegionSize;
				if (first == 0) {
					first = address;
				}
			}
			address = reinterpret_cast<uint64_t>(region.BaseAddress) + region.RegionSize;
		}
		std::printf("DLSS: driver prepared before the guest address space: %llu GB reserved from "
		            "0x%llx (%llu GB below 944 GB, where the guest lives)\n",
		            static_cast<unsigned long long>((inside + above) >> 30),
		            static_cast<unsigned long long>(first),
		            static_cast<unsigned long long>(inside >> 30));
		// Every allocation above 944 GB, by base and size (the probe line above counts only regions
		// of 1 GB or more; a player's gaps between them were the open question of 2026-11-14).
		{
			std::string list;
			int         listed    = 0;
			uint64_t    alloc     = 0;
			uint64_t    alloc_end = 0;
			const auto  flush     = [&] {
				if (alloc_end > alloc && listed < 24) {
					char item[64];
					std::snprintf(item, sizeof(item), "%s0x%llx+%llu MB", listed == 0 ? "" : ", ",
					              static_cast<unsigned long long>(alloc),
					              static_cast<unsigned long long>((alloc_end - alloc) >> 20));
					list += item;
					listed++;
				}
			};
			address = 0xec00000000ull;
			while (address < 0x10000000000ull &&
			       VirtualQuery(reinterpret_cast<void*>(address), &region, sizeof(region)) != 0) {
				const auto base = reinterpret_cast<uint64_t>(region.BaseAddress);
				const auto end  = base + region.RegionSize;
				if (region.State != MEM_FREE) {
					const auto owner = reinterpret_cast<uint64_t>(region.AllocationBase);
					if (owner != alloc || alloc_end != base) {
						flush();
						alloc = owner;
					}
					alloc_end = end;
				}
				address = end;
			}
			flush();
			std::printf("DLSS: reserved above 944 GB: %s\n", listed != 0 ? list.c_str() : "nothing");
		}
		// The game's window after the release: free when at least one of the game's 256 places for
		// its 16 KB registry (0xfbffffc000 - n MB, in the 64 KB block that holds it) is free.
		uint32_t places = 0;
		for (uint64_t n = 0; n < 256; n++) {
			const uint64_t block = (0xfbffffc000ull - n * 0x100000ull) & ~uint64_t {0xffff};
			MEMORY_BASIC_INFORMATION place {};
			if (VirtualQuery(reinterpret_cast<void*>(block), &place, sizeof(place)) != 0 &&
			    place.State == MEM_FREE &&
			    reinterpret_cast<uint64_t>(place.BaseAddress) + place.RegionSize >= block + 0x10000) {
				places++;
			}
		}
		std::printf("DLSS: game window 0x%llx..0x%llx %s\n",
		            static_cast<unsigned long long>(game_window_begin),
		            static_cast<unsigned long long>(game_window_end), places != 0 ? "free" : "taken");
		if (places != 0 && places < 256) {
			std::printf("DLSS: game window: %u of 256 places free\n", places);
		}
		std::fflush(stdout);
		if (places == 0) {
			// Stops before the guest starts: the launcher restarts without DLSS at once.
			EXIT("DLSS could not start: the video driver took the game's memory window\n");
		}
	}
	std::fflush(stdout);
#else
	(void)tag;
#endif
}

const char* ModeName(int32_t mode) {
	switch (mode) {
		case 0: return "DLSS performance";
		case 1: return "DLSS balanced";
		case 2: return "DLSS quality";
		case 3: return "DLSS ultra performance";
		case 4: return "DLSS ultra quality";
		case 5: return "DLAA";
		default: return "DLSS";
	}
}

bool Takes(const Creation& creation, const Frame& frame, const Inputs& inputs) {
	return creation.output_width == inputs.output.width &&
	       creation.output_height == inputs.output.height && creation.flags == FixedFlags(frame) &&
	       frame.width >= creation.min_width && frame.width <= creation.max_width &&
	       frame.height >= creation.min_height && frame.height <= creation.max_height;
}

std::optional<Creation> Choose(Parameter& capabilities, const Frame& frame, const Inputs& inputs) {
	void* callback = nullptr;
	if (!Succeeded(capabilities.Get("DLSSOptimalSettingsCallback", &callback)) ||
	    callback == nullptr) {
		return std::nullopt;
	}
	const auto settings = reinterpret_cast<Result (*)(Parameter*)>(callback);
	const auto read     = [&](const char* name, uint32_t& value) {
		uint32_t found = 0;
		if (Succeeded(capabilities.Get(name, &found)) && found != 0) {
			value = found;
		}
	};
	std::optional<Creation> best;
	uint32_t                best_distance = 0;
	const uint32_t          flags         = FixedFlags(frame);
	for (int mode = 0; mode <= DLAA; ++mode) {
		capabilities.Set("Width", inputs.output.width);
		capabilities.Set("Height", inputs.output.height);
		capabilities.Set("PerfQualityValue", mode);
		capabilities.Set("RTXValue", 0);
		uint32_t optimal_width  = 0;
		uint32_t optimal_height = 0;
		if (!Succeeded(settings(&capabilities))) {
			continue;
		}
		read("OutWidth", optimal_width);
		read("OutHeight", optimal_height);
		if (optimal_width == 0 || optimal_height == 0) {
			continue; // the model lacks the mode
		}
		Creation creation {inputs.output.width, inputs.output.height, flags,         mode,
		                   optimal_width,       optimal_height,       optimal_width, optimal_height};
		if (mode == DLAA) {
			creation.min_width = creation.max_width = inputs.output.width;
			creation.min_height = creation.max_height = inputs.output.height;
		} else {
			// Without a dynamic range the mode takes its optimal size only.
			read("DLSS.Get.Dynamic.Min.Render.Width", creation.min_width);
			read("DLSS.Get.Dynamic.Min.Render.Height", creation.min_height);
			read("DLSS.Get.Dynamic.Max.Render.Width", creation.max_width);
			read("DLSS.Get.Dynamic.Max.Render.Height", creation.max_height);
		}
		const auto distance =
		    std::max(optimal_width, frame.width) - std::min(optimal_width, frame.width);
		if (Takes(creation, frame, inputs) && (!best || distance < best_distance)) {
			best          = creation;
			best_distance = distance;
		}
	}
	return best;
}

void Load() {
	const char* folder = KYTY_GETENV("KYTY_DLSS_DIR");
	if (folder == nullptr || folder[0] == 0) {
		return;
	}
#ifdef _WIN32
	// PORTHEON 7.1: the folder from the wide environment, exact also with characters outside the ANSI
	// code page (the narrow copy has them replaced, and was read as UTF-8 here).
	if (const DWORD size = GetEnvironmentVariableW(L"KYTY_DLSS_DIR", nullptr, 0); size > 1) {
		g_folder.resize(size);
		const DWORD length = GetEnvironmentVariableW(L"KYTY_DLSS_DIR", g_folder.data(), size);
		g_folder.resize(length < size ? length : 0);
	}
	if (g_folder.empty()) {
		const int length = MultiByteToWideChar(CP_UTF8, 0, folder, -1, nullptr, 0);
		if (length <= 1) {
			return;
		}
		g_folder.resize(static_cast<size_t>(length - 1));
		MultiByteToWideChar(CP_UTF8, 0, folder, -1, g_folder.data(), length);
	}
#endif
	OpenCore();
	if (g_module == nullptr) {
		Warn("the NVIDIA driver has no NGX library");
		return;
	}
	if (!Bind(g_api.required_extensions, "NVSDK_NGX_VULKAN_RequiredExtensions") ||
	    !Bind(g_api.init, "NVSDK_NGX_VULKAN_Init_ProjectID_Ext") ||
	    !Bind(g_api.shutdown, "NVSDK_NGX_VULKAN_Shutdown1") ||
	    !Bind(g_api.capabilities, "NVSDK_NGX_VULKAN_GetCapabilityParameters") ||
	    !Bind(g_api.allocate, "NVSDK_NGX_VULKAN_AllocateParameters") ||
	    !Bind(g_api.destroy, "NVSDK_NGX_VULKAN_DestroyParameters") ||
	    !Bind(g_api.create, "NVSDK_NGX_VULKAN_CreateFeature1") ||
	    !Bind(g_api.release, "NVSDK_NGX_VULKAN_ReleaseFeature") ||
	    !Bind(g_api.evaluate, "NVSDK_NGX_VULKAN_EvaluateFeature")) {
		Warn("the NVIDIA driver's NGX library lacks an entry point");
		CloseCore();
	}
}

void AppendExtensions(std::vector<const char*>&                   out,
                      const std::vector<vk::ExtensionProperties>& available, bool device) {
	std::array<uint32_t, 2>     counts {};
	std::array<const char**, 2> names {};
	if (g_module == nullptr ||
	    !Succeeded(g_api.required_extensions(&counts[0], &names[0], &counts[1], &names[1]))) {
		return;
	}
	for (uint32_t i = 0; i < counts[device ? 1 : 0]; i++) {
		const char* name = names[device ? 1 : 0][i];
		const auto  same = [&](const char* other) { return std::strcmp(other, name) == 0; };
		const bool  have = std::any_of(available.begin(), available.end(), [&](const auto& properties) {
			return std::strcmp(properties.extensionName.data(), name) == 0;
		});
		// The device has bufferDeviceAddress from Vulkan 1.2: the EXT form must not be enabled
		// next to it.
		// KYTY_DLSS_SKIP_EXT=<name>[,<name>...]: extensions left out, for tests.
		const char* skip_list = KYTY_GETENV("KYTY_DLSS_SKIP_EXT");
		const bool  skip      = std::strcmp(name, "VK_EXT_buffer_device_address") == 0 ||
		                        (skip_list != nullptr && std::strstr(skip_list, name) != nullptr);
		const bool add  = have && !skip && std::none_of(out.begin(), out.end(), same);
		std::printf("DLSS: NGX %s extension %s%s\n", device ? "device" : "instance", name,
		            add ? " (added)" : skip ? " (left out)" : have ? " (already on)" : " (not available)");
		if (add) {
			out.push_back(name);
		}
	}
	std::fflush(stdout);
}

void Init(const GraphicContext& graphics, PFN_vkGetInstanceProcAddr get_instance_proc_addr,
          PFN_vkGetDeviceProcAddr get_device_proc_addr) {
	if (g_module == nullptr) {
		return;
	}
	// Static, since NGX may keep these pointers.
	static const wchar_t* const    paths[] {g_folder.c_str()};
	// KYTY_DLSS_LOG=1: NGX's own verbose log files (nvngx*.log) in the model folder (a test).
	static const FeatureCommonInfo info {paths, 1, nullptr, nullptr,
	                                     KYTY_GETENV("KYTY_DLSS_LOG") != nullptr ? 2 : 0, 0};
	// NVIDIA's code can crash here (report #41): the game then goes on without DLSS. What it leaves behind is not
	// touched again, not even to unload it.
	std::printf("DLSS: starting NVIDIA's DLSS\n");
	const Common::FaultGuard::Watch watch("DLSS start");
	Common::FaultGuard::Fault       fault;
	const auto                      crashed = [&](const char* step) {
		std::printf("WARNING: DLSS: NVIDIA's DLSS crashed at its start (%s): %s; DLSS is off this session\n", step,
		            fault.Text().c_str());
		std::fflush(stdout);
		EndIfStuck();
		g_module       = nullptr;
		g_device       = nullptr;
		g_capabilities = nullptr;
		g_parameters   = nullptr;
	};
	Result result {};
	if (!Common::FaultGuard::Run(
	        [&] {
		        result = g_api.init(PROJECT_ID, ENGINE_CUSTOM, "1.0", paths[0],
		                            static_cast<VkInstance>(graphics.instance),
		                            static_cast<VkPhysicalDevice>(graphics.physical_device),
		                            static_cast<VkDevice>(graphics.device), get_instance_proc_addr,
		                            get_device_proc_addr, SDK_VERSION, &info);
	        },
	        fault)) {
		crashed("init");
		return;
	}
	if (!Succeeded(result)) {
		Warn("NGX did not start", static_cast<uint32_t>(result));
		CloseCore();
		return;
	}
	g_device      = static_cast<VkDevice>(graphics.device);
	int available = 0;
	int status    = 0;
	bool answered = false;
	if (!Common::FaultGuard::Run(
	        [&] {
		        answered = Succeeded(g_api.capabilities(&g_capabilities)) && g_capabilities != nullptr &&
		                   Succeeded(g_capabilities->Get("SuperSampling.Available", &available));
	        },
	        fault)) {
		crashed("capabilities");
		return;
	}
	if (!answered || available == 0) {
		if (g_capabilities != nullptr) {
			(void)g_capabilities->Get("SuperSampling.FeatureInitResult", &status);
		}
		Warn("super resolution is unavailable; check nvngx_dlss.dll in KYTY_DLSS_DIR",
		     static_cast<uint32_t>(status));
		Shutdown();
		return;
	}
	if (!Succeeded(g_api.allocate(&g_parameters))) {
		Warn("NGX parameters could not be allocated");
		Shutdown();
		return;
	}
	std::printf("DLSS: on, model folder %ls\n", g_folder.c_str());
	std::fflush(stdout);
}

void Shutdown() {
	if (g_parameters != nullptr) {
		g_api.destroy(g_parameters);
		g_parameters = nullptr;
	}
	if (g_capabilities != nullptr) {
		g_api.destroy(g_capabilities);
		g_capabilities = nullptr;
	}
	if (g_device != nullptr) {
		int in_use = 0;
		g_api.shutdown(g_device, &in_use);
		g_device = nullptr;
	}
	CloseCore();
}

uint32_t CurrentPreset() {
	return Preset();
}

void SetPreset(uint32_t preset) {
	g_preset_override.store(static_cast<int>(preset), std::memory_order_release);
}

Parameter* Capabilities() {
	return g_parameters != nullptr ? g_capabilities : nullptr;
}

Feature* CreateFeature(vk::CommandBuffer command, const Creation& creation) {
	auto& parameters = *g_parameters;
	int   flags      = IS_HDR | MV_LOW_RES;
	if ((creation.flags & 1u) != 0) {
		flags |= DEPTH_INVERTED;
	}
	if ((creation.flags & 2u) != 0) {
		flags |= AUTO_EXPOSURE;
	}
	parameters.Set("CreationNodeMask", 1u);
	parameters.Set("VisibilityNodeMask", 1u);
	parameters.Set("Width", creation.max_width);
	parameters.Set("Height", creation.max_height);
	parameters.Set("OutWidth", creation.output_width);
	parameters.Set("OutHeight", creation.output_height);
	parameters.Set("PerfQualityValue", creation.mode);
	parameters.Set("DLSS.Feature.Create.Flags", flags);
	const uint32_t preset = Preset();
	for (const char* hint:
	     {"DLSS.Hint.Render.Preset.DLAA", "DLSS.Hint.Render.Preset.Quality",
	      "DLSS.Hint.Render.Preset.Balanced", "DLSS.Hint.Render.Preset.Performance",
	      "DLSS.Hint.Render.Preset.UltraPerformance", "DLSS.Hint.Render.Preset.UltraQuality"}) {
		parameters.Set(hint, preset);
	}
	Feature* feature = nullptr;
	std::printf("DLSS: creating %ux%u to %ux%u\n", creation.max_width, creation.max_height, creation.output_width,
	            creation.output_height);
	std::fflush(stdout);
	Result                    result {};
	Common::FaultGuard::Fault fault;
	if (!Common::FaultGuard::Run(
	        [&] {
		        result = g_api.create(g_device, static_cast<VkCommandBuffer>(command), SUPER_SAMPLING, g_parameters,
		                              &feature);
	        },
	        fault)) {
		std::printf("WARNING: DLSS: NVIDIA's DLSS crashed while it was created: %s\n", fault.Text().c_str());
		std::fflush(stdout);
		EndIfStuck();
		return nullptr;
	}
	if (!Succeeded(result)) {
		std::printf("WARNING: DLSS: creating a %ux%u to %ux%u feature failed (0x%08x)\n",
		            creation.max_width, creation.max_height, creation.output_width,
		            creation.output_height, static_cast<uint32_t>(result));
		std::fflush(stdout);
		return nullptr;
	}
	std::printf("DLSS: feature %s, render %ux%u (takes %ux%u to %ux%u) -> output %ux%u, flags 0x%x, "
	            "preset %u\n",
	            ModeName(creation.mode), creation.max_width, creation.max_height, creation.min_width,
	            creation.min_height, creation.max_width, creation.max_height, creation.output_width,
	            creation.output_height, static_cast<uint32_t>(flags), preset);
	std::fflush(stdout);
	return feature;
}

bool Evaluate(vk::CommandBuffer command, const Feature* feature, const Frame& frame, Inputs& inputs,
              bool reset) {
	auto& parameters = *g_parameters;
	parameters.Set("Color", static_cast<void*>(&inputs.color));
	parameters.Set("Depth", static_cast<void*>(&inputs.depth));
	parameters.Set("MotionVectors", static_cast<void*>(&inputs.motion));
	parameters.Set("ExposureTexture", static_cast<void*>(inputs.exposure));
	parameters.Set("Output", static_cast<void*>(&inputs.output));
	parameters.Set("Jitter.Offset.X", frame.jitter[0]);
	parameters.Set("Jitter.Offset.Y", frame.jitter[1]);
	parameters.Set("MV.Scale.X", frame.motion_scale[0]);
	parameters.Set("MV.Scale.Y", frame.motion_scale[1]);
	parameters.Set("DLSS.Pre.Exposure", frame.pre_exposure);
	parameters.Set("Reset", reset ? 1 : 0);
	parameters.Set("DLSS.Render.Subrect.Dimensions.Width", frame.width);
	parameters.Set("DLSS.Render.Subrect.Dimensions.Height", frame.height);
	parameters.Set("DLSS.Input.Color.Subrect.Base.X", frame.x);
	parameters.Set("DLSS.Input.Color.Subrect.Base.Y", frame.y);
	parameters.Set("DLSS.Input.Depth.Subrect.Base.X", frame.x);
	parameters.Set("DLSS.Input.Depth.Subrect.Base.Y", frame.y);
	parameters.Set("DLSS.Input.MV.Subrect.Base.X", frame.x);
	parameters.Set("DLSS.Input.MV.Subrect.Base.Y", frame.y);
	if (const auto result =
	        g_api.evaluate(static_cast<VkCommandBuffer>(command), feature, g_parameters, nullptr);
	    !Succeeded(result)) {
		Warn("evaluation failed", static_cast<uint32_t>(result));
		return false;
	}
	return true;
}

void ReleaseFeature(Feature* feature) {
	if (g_module != nullptr && feature != nullptr) {
		g_api.release(feature);
	}
}

} // namespace Libs::Graphics::Dlss
