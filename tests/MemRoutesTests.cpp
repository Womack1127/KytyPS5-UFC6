// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The log's start line "memroutes: " (vulkanWindow.cpp; the functions are cut out of it at build time, memRoutes/cut.cmake).
//   memroutes_tests        with made-up cards: the line, its length, that it asks three things and is written once
//   memroutes_tests card   with the first card of this PC (Mesa's software card will do). Without one: nothing to do.
#undef VK_NO_PROTOTYPES
#undef VULKAN_HPP_DISPATCH_LOADER_DYNAMIC
#undef VULKAN_HPP_NO_CONSTRUCTORS
#undef VULKAN_HPP_NO_EXCEPTIONS
#define VK_NO_PROTOTYPES // (As the engine's build has them.)
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#define VULKAN_HPP_NO_CONSTRUCTORS
#define VULKAN_HPP_NO_EXCEPTIONS
#include <vulkan/vulkan.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fmt/format.h>
#include <string>
#include <utility>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

VULKAN_HPP_DEFAULT_DISPATCH_LOADER_DYNAMIC_STORAGE

namespace {

void Check(bool condition, const std::string& text) {
	if (!condition) {
		std::fprintf(stderr, "MemRoutesTests: %s\n", text.c_str());
		std::exit(1);
	}
}

#define MEM_ROUTES_PLACE
#include "mem_routes_cut.inc"
#undef MEM_ROUTES_PLACE

namespace MadeUp {
struct Card {
	vk::PhysicalDeviceFeatures             features;
	std::vector<vk::QueueFamilyProperties> families;
	mutable uint32_t                       asked = 0;

	void getFeatures(vk::PhysicalDeviceFeatures* out) const {
		asked++;
		*out = features;
	}
	void getQueueFamilyProperties(uint32_t* count, vk::QueueFamilyProperties* out) const {
		asked++;
		if (out == nullptr) {
			*count = static_cast<uint32_t>(families.size());
			return;
		}
		*count = std::min(*count, static_cast<uint32_t>(families.size()));
		std::copy_n(families.begin(), *count, out);
	}
};
struct GraphicContext {
	Card     physical_device;
	uint32_t queue_family = 0;
	struct {
		vk::PhysicalDeviceLimits limits;
	} physical_device_properties;
};
#include "mem_routes_cut.inc"

GraphicContext Make(bool sparse, bool buffers, std::vector<vk::QueueFlags> families, uint32_t own, uint64_t space) {
	GraphicContext graphics;
	graphics.physical_device.features.sparseBinding         = sparse ? VK_TRUE : VK_FALSE;
	graphics.physical_device.features.sparseResidencyBuffer = buffers ? VK_TRUE : VK_FALSE;
	for (const auto flags: families) {
		graphics.physical_device.families.emplace_back().queueFlags = flags;
	}
	graphics.queue_family                                              = own;
	graphics.physical_device_properties.limits.sparseAddressSpaceSize = space;
	return graphics;
}

void Test(const char* self) {
	using enum vk::QueueFlagBits;
	const auto line = [](const GraphicContext& graphics, const char* want) {
		const auto got = MemRoutesLine(graphics);
		Check(got == want, "got " + got + "want " + want);
		Check(got.size() - 1u <= 100, "a line of more than 100 characters");
	};
	line(Make(true, true, {eGraphics | eCompute | eSparseBinding}, 0, uint64_t {1} << 40u), "memroutes: v=1 sparse=1/1 spq=1 spspace=1048576MiB\n");
	line(Make(true, false, {eGraphics, eTransfer | eSparseBinding}, 0, uint64_t {1} << 31u), "memroutes: v=1 sparse=1/0 spq=0 spspace=2048MiB\n");
	line(Make(false, true, {eGraphics, eTransfer | eSparseBinding}, 1, (uint64_t {1} << 20u) - 1u), "memroutes: v=1 sparse=0/1 spq=1 spspace=0MiB\n");
	line(Make(false, false, {eGraphics | eSparseBinding}, 0, UINT64_MAX), "memroutes: v=1 sparse=0/0 spq=1 spspace=17592186044415MiB\n");
	line(Make(true, true, {eGraphics | eSparseBinding}, 7, 0), "memroutes: v=1 sparse=1/1 spq=0 spspace=0MiB\n"); // (A family that is not there.)
	line(Make(true, true, {}, UINT32_MAX, 0), "memroutes: v=1 sparse=1/1 spq=0 spspace=0MiB\n");
	// Written once, however often the start comes by, and then nothing is asked again.
	const auto file = std::filesystem::path(self).concat(".line.txt").string();
	Check(std::freopen(file.c_str(), "w", stdout) != nullptr, "no file for the line");
	const auto first = Make(true, true, {eGraphics | eSparseBinding}, 0, uint64_t {1} << 31u), second = first;
	PrintMemRoutes(first);
	PrintMemRoutes(second);
	PrintMemRoutes(first);
	Check(first.physical_device.asked == 3 && second.physical_device.asked == 0, "other questions than the three");
	char text[256] {};
	FILE* f = std::fopen(file.c_str(), "r");
	Check(f != nullptr && std::fread(text, 1, sizeof(text) - 1u, f) != 0, "no line"); // (It was flushed.)
	std::fclose(f);
	Check(std::string(text) == "memroutes: v=1 sparse=1/1 spq=1 spspace=2048MiB\n", std::string("written: ") + text);
	Check(Lines == 3, "the line is made in another place of vulkanWindow.cpp, too"); // (The function, its text, and the one call.)
	Check(InPlace && Mentioned == 2, "the line is asked for in another place of vulkanWindow.cpp (memRoutes/cut.cmake)");
}
} // namespace MadeUp

namespace Real {
struct GraphicContext {
	vk::PhysicalDevice           physical_device;
	uint32_t                     queue_family = 0;
	vk::PhysicalDeviceProperties physical_device_properties;
};
#include "mem_routes_cut.inc"

int None(const char* what) {
	std::fprintf(stderr, "MemRoutesTests: no %s here, nothing to ask\n", what);
	return std::getenv("KYTY_TEST_SOFTWARE_GPU") != nullptr ? 1 : 0;
}
int Test() {
#ifdef _WIN32
	const auto library = LoadLibraryA("vulkan-1.dll");
	const auto get     = library != nullptr ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(reinterpret_cast<void*>(GetProcAddress(library, "vkGetInstanceProcAddr"))) : nullptr;
#else
	void* const library = dlopen("libvulkan.so.1", RTLD_NOW);
	const auto  get     = library != nullptr ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr")) : nullptr;
#endif
	if (get == nullptr) {
		return None("Vulkan");
	}
	VULKAN_HPP_DEFAULT_DISPATCHER.init(get);
	vk::ApplicationInfo    app {};
	vk::InstanceCreateInfo info {};
	vk::Instance           instance;
	app.pApplicationName  = "memroutes_tests";
	app.apiVersion        = VK_API_VERSION_1_3;
	info.pApplicationInfo = &app;
	if (vk::createInstance(&info, nullptr, &instance) != vk::Result::eSuccess) {
		return None("instance");
	}
	VULKAN_HPP_DEFAULT_DISPATCHER.init(instance);
	uint32_t       count = 1;
	GraphicContext graphics;
	(void)instance.enumeratePhysicalDevices(&count, &graphics.physical_device);
	if (count == 0) {
		return None("card");
	}
	graphics.physical_device.getProperties(&graphics.physical_device_properties);
	const auto from = std::chrono::steady_clock::now();
	const auto line = MemRoutesLine(graphics);
	const auto took = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - from).count();
	PrintMemRoutes(graphics);
	unsigned           a = 9, b = 9, queue = 9;
	unsigned long long space = 0;
	Check(std::sscanf(line.c_str(), "memroutes: v=1 sparse=%u/%u spq=%u spspace=%lluMiB\n", &a, &b, &queue, &space) == 4 && a < 2 && b < 2 && queue < 2, "a line: " + line);
	Check(space == graphics.physical_device_properties.limits.sparseAddressSpaceSize / 1048576u, "spspace: " + line);
	std::fprintf(stderr, "MemRoutesTests: ok on %s, %.0f microseconds\n", graphics.physical_device_properties.deviceName.data(), took);
	instance.destroy();
	return 0;
}
} // namespace Real

} // namespace

int main(int argc, char** argv) {
	if (argc > 1 && std::strcmp(argv[1], "card") == 0) {
		return Real::Test();
	}
	MadeUp::Test(argv[0]);
	std::fprintf(stderr, "MemRoutesTests: ok\n");
	return 0;
}
