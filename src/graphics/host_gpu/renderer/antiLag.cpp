// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/host_gpu/renderer/antiLag.h"

#include "common/switches.h"
#include "graphics/host_gpu/renderer/dlssg.h"
#include "graphics/host_gpu/renderer/frameGen.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace Libs::Graphics::AntiLag {

namespace {

std::atomic<PFN_vkAntiLagUpdateAMD> g_update {nullptr};
VkDevice                            g_device = nullptr;
std::atomic<uint64_t>               g_frame {1}; // the frame the game is working on
thread_local uint64_t               t_present_frame = 0;

void Update(VkAntiLagStageAMD stage, uint64_t frame) noexcept {
	const auto update = g_update.load(std::memory_order_acquire);
	if (update == nullptr) {
		return;
	}
	VkAntiLagPresentationInfoAMD info {};
	info.sType      = VK_STRUCTURE_TYPE_ANTI_LAG_PRESENTATION_INFO_AMD;
	info.stage      = stage;
	info.frameIndex = frame;
	VkAntiLagDataAMD data {};
	data.sType             = VK_STRUCTURE_TYPE_ANTI_LAG_DATA_AMD;
	data.mode              = VK_ANTI_LAG_MODE_ON_AMD;
	data.maxFPS            = 0; // the engine has its own frame rate limit
	data.pPresentationInfo = &info;
	update(g_device, &data);
}

} // namespace

bool Wanted() {
	const char* value = KYTY_GETENV("KYTY_ANTI_LAG");
	return (value == nullptr || std::strcmp(value, "0") != 0) && Dlssg::LowLatencyRequested() &&
	       !Dlssg::Requested() && !FrameGen::Requested();
}

bool Supported(vk::PhysicalDevice physical_device) {
	vk::PhysicalDeviceAntiLagFeaturesAMD anti_lag {};
	vk::PhysicalDeviceFeatures2          features {};
	features.pNext = &anti_lag;
	physical_device.getFeatures2(&features);
	return anti_lag.antiLag == VK_TRUE;
}

void Init(vk::Device device) {
	const auto update = VULKAN_HPP_DEFAULT_DISPATCHER.vkAntiLagUpdateAMD;
	std::printf("AMD Anti-Lag: %s\n", update != nullptr ? "on" : "not offered by the driver");
	std::fflush(stdout);
	g_device = device;
	g_update.store(update, std::memory_order_release);
}

void Shutdown() {
	g_update.store(nullptr, std::memory_order_release);
}

bool Active() noexcept {
	return g_update.load(std::memory_order_acquire) != nullptr;
}

void* EndGuestFrame() noexcept {
	return Active() ? reinterpret_cast<void*>(g_frame.load(std::memory_order_acquire)) : nullptr;
}

void BeginNextGuestFrame() noexcept {
	if (Active()) {
		Update(VK_ANTI_LAG_STAGE_INPUT_AMD, g_frame.fetch_add(1, std::memory_order_acq_rel) + 1);
	}
}

void SetPresentFrame(void* frame) noexcept {
	t_present_frame = Active() ? reinterpret_cast<uint64_t>(frame) : 0;
}

void MarkPresent() noexcept {
	if (t_present_frame != 0) {
		Update(VK_ANTI_LAG_STAGE_PRESENT_AMD, t_present_frame);
		t_present_frame = 0;
	}
}

} // namespace Libs::Graphics::AntiLag
