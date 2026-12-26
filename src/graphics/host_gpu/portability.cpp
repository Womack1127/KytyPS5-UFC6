// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "graphics/host_gpu/portability.h"

#include "common/logging/log.h"
#include "common/switches.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fmt/format.h>
#include <fstream>
#include <string>
#include <thread>

namespace Libs::Graphics::Portability {

namespace {

constexpr uint32_t kVendorNvidia = 0x10DEu;
constexpr uint32_t kVendorAmd    = 0x1002u;
constexpr uint32_t kVendorIntel  = 0x8086u;

constexpr uint64_t kRebarMinBytes = 1024ull * 1024ull * 1024ull; // 1 GiB DEVICE_LOCAL|HOST_VISIBLE

enum class Tier : uint8_t {
	Default,
	Safe,
	Aggressive,
};

struct SwitchSpec {
	Switch      sw;
	const char* env_name;
	const char* short_name;
	Policy      policy;
	bool        safe_tier; // Spec-correct Vulkan barrier narrowing safe on AMD/Intel.
};

constexpr std::array<SwitchSpec, static_cast<size_t>(Switch::Count)> kSpecs {{
    {Switch::StagingDevice,         "KYTY_STAGING_DEVICE",         "STAGING_DEVICE",          Policy::Capability, true},
    {Switch::GlobalBarrierLite,     "KYTY_GLOBAL_BARRIER_LITE",    "GLOBAL_BARRIER_LITE",     Policy::NvidiaOnly, true},
    {Switch::ShaderBarrierNarrow,   "KYTY_SHADER_BARRIER_NARROW",  "SHADER_BARRIER_NARROW",   Policy::NvidiaOnly, true},
    {Switch::ComputeChain,          "KYTY_COMPUTE_CHAIN",          "COMPUTE_CHAIN",           Policy::NvidiaOnly, false},
    {Switch::ChainDeps,             "KYTY_CHAIN_DEPS",             "CHAIN_DEPS",              Policy::NvidiaOnly, false},
    {Switch::ChainImageSkip,        "KYTY_CHAIN_IMAGE_SKIP",       "CHAIN_IMAGE_SKIP",        Policy::NvidiaOnly, false},
    {Switch::IndirectInChain,       "KYTY_INDIRECT_IN_CHAIN",      "INDIRECT_IN_CHAIN",       Policy::NvidiaOnly, false},
    {Switch::ThreadCountMerge,      "KYTY_THREADCOUNT_MERGE",      "THREADCOUNT_MERGE",       Policy::NvidiaOnly, false},
    {Switch::LaterAccess,           "KYTY_LATER_ACCESS",           "LATER_ACCESS",            Policy::NvidiaOnly, false},
    {Switch::UploadBatchNarrow,     "KYTY_UPLOAD_BATCH_NARROW",    "UPLOAD_BATCH_NARROW",     Policy::NvidiaOnly, true},
    {Switch::FillBatchNarrow,       "KYTY_FILL_BATCH_NARROW",      "FILL_BATCH_NARROW",       Policy::NvidiaOnly, true},
    {Switch::UpscalerBarrierNarrow, "KYTY_UPSCALER_BARRIER_NARROW","UPSCALER_BARRIER_NARROW", Policy::NvidiaOnly, true},
    {Switch::TilerBarrierNarrow,    "KYTY_TILER_BARRIER_NARROW",   "TILER_BARRIER_NARROW",    Policy::NvidiaOnly, true},
}};

Tier ParseTier(const char* text) noexcept {
	if (text == nullptr || text[0] == '\0') return Tier::Default;
	if (std::strcmp(text, "safe") == 0 || std::strcmp(text, "1") == 0) return Tier::Safe;
	if (std::strcmp(text, "aggressive") == 0 || std::strcmp(text, "all") == 0) return Tier::Aggressive;
	return Tier::Default;
}

const char* TierName(Tier tier) noexcept {
	switch (tier) {
		case Tier::Safe:       return "safe";
		case Tier::Aggressive: return "aggressive";
		default:               return "default";
	}
}

struct State {
	bool     initialized            = false;
	bool     force                  = false;
	uint32_t vendor_id              = 0;
	uint32_t subgroup_size          = 32;
	uint32_t min_subgroup_size      = 32;
	uint32_t max_subgroup_size      = 32;
	bool     subgroup_size_control  = false;
	bool     compute_size_control   = false; // pipelines can request a compute subgroup size
	bool     fragment_size_control  = false; // pipelines can request a fragment subgroup size
	bool     wave64                 = false;
	bool     has_rebar              = false;
	bool     has_fp16               = false;
	bool     has_int8               = false;
	bool     has_bda                = false;
	bool     has_uniform_std        = false;
	bool     has_float_ctrl_f32     = false;
	std::string driver;                     // "<driverName> <driverInfo>"
	std::array<bool, static_cast<size_t>(Switch::Count)> allowed {};
};

State g_state {};

const char* VendorName(uint32_t vendor_id) noexcept {
	switch (vendor_id) {
		case kVendorNvidia: return "NVIDIA";
		case kVendorAmd:    return "AMD";
		case kVendorIntel:  return "Intel";
		default:            return "Other";
	}
}

bool EnvTruthy(const char* name, bool default_value = false) noexcept {
	const char* v = KYTY_GETENV(name);
	if (v == nullptr) {
		return default_value;
	}
	return v[0] != '\0' && v[0] != '0';
}

bool HasLargeRebarHeap(const vk::PhysicalDeviceMemoryProperties& mem) noexcept {
	uint64_t best = 0;
	for (uint32_t i = 0; i < mem.memoryTypeCount; i++) {
		const auto flags = mem.memoryTypes[i].propertyFlags;
		if ((flags & vk::MemoryPropertyFlagBits::eDeviceLocal) &&
		    (flags & vk::MemoryPropertyFlagBits::eHostVisible)) {
			const uint32_t heap = mem.memoryTypes[i].heapIndex;
			if (heap < mem.memoryHeapCount) {
				best = std::max(best, static_cast<uint64_t>(mem.memoryHeaps[heap].size));
			}
		}
	}
	return best >= kRebarMinBytes;
}

std::string Trim(std::string_view sv) {
	while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
		sv.remove_prefix(1);
	}
	while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
		sv.remove_suffix(1);
	}
	return std::string(sv);
}

void CountReplacements(const char* dir_text, uint32_t& total_spv, uint32_t& matchable_spv) {
	total_spv     = 0;
	matchable_spv = 0;
	if (dir_text == nullptr || *dir_text == '\0') {
		return;
	}
	std::error_code ec;
	for (const auto& entry: std::filesystem::directory_iterator(dir_text, ec)) {
		if (!entry.is_regular_file(ec)) {
			continue;
		}
		const auto path = entry.path();
		if (path.extension() != ".spv") {
			continue;
		}
		total_spv++;
		const auto name     = path.filename().string();
		const bool is_iface = name.find("_iface_") != std::string::npos;
		if (g_state.wave64 && !is_iface && !g_state.force) {
			continue;
		}
		ReplacementMeta meta {};
		const auto      meta_path = path.parent_path() / (path.stem().string() + ".meta");
		(void)ParseReplacementMeta(meta_path.string(), meta);
		if (ReplacementCompatible(meta, nullptr, true)) {
			matchable_spv++;
		}
	}
}

} // namespace

bool ParseReplacementMeta(const std::string& meta_path, ReplacementMeta& out) {
	out = {};
	std::ifstream in(meta_path);
	if (!in) {
		return false;
	}
	out.has_meta_file = true;
	std::string line;
	while (std::getline(in, line)) {
		const auto hash_pos = line.find('#');
		if (hash_pos != std::string::npos) {
			line.resize(hash_pos);
		}
		const auto eq = line.find('=');
		if (eq == std::string::npos) {
			continue;
		}
		const auto key = Trim(std::string_view(line).substr(0, eq));
		const auto val = Trim(std::string_view(line).substr(eq + 1));
		if (key == "min_subgroup") {
			out.min_subgroup = static_cast<uint32_t>(std::strtoul(val.c_str(), nullptr, 10));
		} else if (key == "max_subgroup") {
			out.max_subgroup = static_cast<uint32_t>(std::strtoul(val.c_str(), nullptr, 10));
		} else if (key == "required_subgroup") {
			out.required_subgroup = static_cast<uint32_t>(std::strtoul(val.c_str(), nullptr, 10));
		} else if (key == "skip_driver") {
			out.skip_driver = val;
		} else if (key == "features") {
			out.needs_fp16        = val.find("fp16") != std::string::npos;
			out.needs_int8        = val.find("int8") != std::string::npos;
			out.needs_bda         = val.find("bda") != std::string::npos;
			out.needs_uniform_std = val.find("uniform_std") != std::string::npos;
			out.needs_float_ctrl  = val.find("float_controls_f32") != std::string::npos;
		}
	}
	return true;
}

bool ReplacementCompatible(const ReplacementMeta& meta, std::string* reason, bool compute,
                           bool fragment) {
	if (!g_state.initialized || g_state.force) {
		return true;
	}
	// No sidecar manifest: keep exact RTX 3090 / NVIDIA behaviour unchanged; on non-NVIDIA GPUs
	// without a manifest, skip unless subgroup size is fixed at 32 (min == max == 32).
	if (!meta.has_meta_file) {
		if (g_state.vendor_id == kVendorNvidia) {
			return true;
		}
		if (g_state.min_subgroup_size == 32u && g_state.max_subgroup_size == 32u &&
		    g_state.subgroup_size == 32u) {
			return true;
		}
		if (reason != nullptr) {
			*reason = fmt::format("no .meta manifest on non-NVIDIA subgroup={}/[{},{}]",
			                      g_state.subgroup_size, g_state.min_subgroup_size,
			                      g_state.max_subgroup_size);
		}
		return false;
	}
	// A driver whose compiler crashes on this shader (RX 6000 on AMD's older shader compiler, 26.11.2).
	if (!meta.skip_driver.empty() && g_state.driver.find(meta.skip_driver) != std::string::npos) {
		if (reason != nullptr) *reason = fmt::format("skipped on driver \"{}\"", meta.skip_driver);
		return false;
	}
	// A compute replacement that requires a size the host can request (e.g. 32 on AMD RDNA, whose
	// range is 32-64) runs at exactly that size: the compute pipeline requests it.
	bool forced = false;
	if (meta.required_subgroup != 0u) {
		const bool fixed_match = g_state.min_subgroup_size == meta.required_subgroup &&
		                         g_state.max_subgroup_size == meta.required_subgroup &&
		                         g_state.subgroup_size == meta.required_subgroup;
		const bool can_force = (compute && g_state.compute_size_control) ||
		                       (fragment && g_state.fragment_size_control);
		forced = !fixed_match && can_force &&
		         g_state.min_subgroup_size <= meta.required_subgroup &&
		         meta.required_subgroup <= g_state.max_subgroup_size;
		if (!fixed_match && !forced) {
			if (reason != nullptr) {
				*reason = fmt::format("requires fixed subgroup {} (host={}/[{},{}])",
				                      meta.required_subgroup, g_state.subgroup_size,
				                      g_state.min_subgroup_size, g_state.max_subgroup_size);
			}
			return false;
		}
	}
	if (!forced && (g_state.min_subgroup_size < meta.min_subgroup || g_state.max_subgroup_size > meta.max_subgroup)) {
		if (reason != nullptr) {
			*reason = fmt::format("host subgroup range [{},{}] outside [{},{}]",
			                      g_state.min_subgroup_size, g_state.max_subgroup_size,
			                      meta.min_subgroup, meta.max_subgroup);
		}
		return false;
	}
	if (meta.needs_fp16 && !g_state.has_fp16) {
		if (reason != nullptr) *reason = "missing shaderFloat16";
		return false;
	}
	if (meta.needs_int8 && !g_state.has_int8) {
		if (reason != nullptr) *reason = "missing shaderInt8";
		return false;
	}
	if (meta.needs_bda && !g_state.has_bda) {
		if (reason != nullptr) *reason = "missing bufferDeviceAddress";
		return false;
	}
	if (meta.needs_uniform_std && !g_state.has_uniform_std) {
		if (reason != nullptr) *reason = "missing uniformBufferStandardLayout";
		return false;
	}
	if (meta.needs_float_ctrl && !g_state.has_float_ctrl_f32) {
		if (reason != nullptr) *reason = "missing SignedZeroInfNanPreserve32";
		return false;
	}
	return true;
}

void Init(const GraphicContext&                            graphics,
          const vk::PhysicalDeviceVulkan12Properties&      props12,
          const vk::PhysicalDeviceFloatControlsProperties& float_controls,
          const vk::PhysicalDeviceFeatures&                /*features10*/,
          const vk::PhysicalDeviceVulkan12Features&        features12,
          const vk::PhysicalDeviceVulkan13Features&        features13) {
	const auto& props = graphics.GetPhysicalDeviceProperties();
	g_state.initialized           = true;
	g_state.force                 = EnvTruthy("KYTY_PORTABILITY_FORCE");
	g_state.vendor_id             = props.vendorID;
	g_state.driver                = fmt::format("{} {}", props12.driverName.data(), props12.driverInfo.data());
	g_state.subgroup_size         = graphics.subgroup_size;
	g_state.min_subgroup_size     = graphics.min_subgroup_size;
	g_state.max_subgroup_size     = graphics.max_subgroup_size;
	g_state.subgroup_size_control = graphics.compute_subgroup_size_control_enabled ||
	                                features13.subgroupSizeControl == VK_TRUE;
	g_state.compute_size_control  = graphics.compute_subgroup_size_control_enabled;
	g_state.fragment_size_control = graphics.compute_subgroup_size_control_enabled &&
	                                static_cast<bool>(graphics.required_subgroup_size_stages &
	                                                  vk::ShaderStageFlagBits::eFragment);
	g_state.wave64                = graphics.SupportsComputeWave64();
	g_state.has_rebar             = HasLargeRebarHeap(graphics.GetPhysicalDeviceMemoryProperties());
	g_state.has_fp16              = features12.shaderFloat16 == VK_TRUE;
	g_state.has_int8              = features12.shaderInt8 == VK_TRUE;
	g_state.has_bda               = features12.bufferDeviceAddress == VK_TRUE;
	g_state.has_uniform_std       = features12.uniformBufferStandardLayout == VK_TRUE;
	g_state.has_float_ctrl_f32    = float_controls.shaderSignedZeroInfNanPreserveFloat32 == VK_TRUE;

	const bool is_nvidia = g_state.vendor_id == kVendorNvidia;
	const Tier tier      = ParseTier(KYTY_GETENV("KYTY_PORTABILITY_TIER"));
	std::string gated_list;

	for (const auto& spec: kSpecs) {
		bool allow = true;
		switch (spec.policy) {
			case Policy::All:
				allow = true;
				break;
			case Policy::Capability:
				if (spec.sw == Switch::StagingDevice) {
					allow = is_nvidia || g_state.has_rebar;
				}
				break;
			case Policy::NvidiaOnly:
				allow = is_nvidia || (tier == Tier::Safe && spec.safe_tier) ||
				        tier == Tier::Aggressive;
				break;
			case Policy::Off:
				allow = false;
				break;
		}
		if (g_state.force) {
			allow = true;
		}
		g_state.allowed[static_cast<size_t>(spec.sw)] = allow;
		if (!allow) {
			const bool default_on = spec.sw == Switch::ChainDeps;
			if (EnvTruthy(spec.env_name, default_on)) {
				if (!gated_list.empty()) {
					gated_list += ",";
				}
				gated_list += spec.short_name;
			}
		}
	}

	const char* replace_dir = KYTY_GETENV("KYTY_SHADER_REPLACE");
	uint32_t    total_spv = 0, matchable_spv = 0;
	CountReplacements(replace_dir, total_spv, matchable_spv);
	std::string replace_label = "none";
	if (replace_dir != nullptr && *replace_dir != '\0') {
		const auto base = std::filesystem::path(replace_dir).filename().string();
		replace_label   = base.empty() ? "set" : base;
	}

	const auto cpu_cores = std::thread::hardware_concurrency();
	const auto line = fmt::format(
	    "portability: vendor={}(0x{:04x}) device=\"{}\" driver=\"{} {}\" (0x{:08x}) "
	    "cpu_cores={} subgroup={}(min={},max={},ctrl={},wave64={}) rebar={} tier={} force={} "
	    "gated=[{}] replacements={}({}/{})\n",
	    VendorName(props.vendorID), props.vendorID, props.deviceName.data(),
	    props12.driverName.data(), props12.driverInfo.data(), props.driverVersion,
	    cpu_cores, g_state.subgroup_size, g_state.min_subgroup_size, g_state.max_subgroup_size,
	    g_state.subgroup_size_control ? 1 : 0, g_state.wave64 ? 1 : 0,
	    g_state.has_rebar ? 1 : 0, TierName(tier), g_state.force ? 1 : 0,
	    gated_list.empty() ? "none" : gated_list, replace_label, matchable_spv, total_spv);
	Log::WriteToConsoleAndLog(line);
}

bool Allow(Switch sw) noexcept {
	if (!g_state.initialized || g_state.force) {
		return true;
	}
	return g_state.allowed[static_cast<size_t>(sw)];
}

bool ForceEnabled() noexcept {
	return g_state.force;
}

bool IsNvidia() noexcept {
	return g_state.vendor_id == kVendorNvidia;
}

bool IsAmdProprietary() noexcept {
	return g_state.vendor_id == kVendorAmd &&
	       g_state.driver.find("AMD proprietary") != std::string::npos;
}

bool IsAmdFixedWave64() noexcept {
	return IsAmdProprietary() && g_state.subgroup_size == 64u && g_state.min_subgroup_size == 64u &&
	       g_state.max_subgroup_size == 64u;
}

} // namespace Libs::Graphics::Portability
