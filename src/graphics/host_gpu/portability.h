// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_GRAPHICS_PORTABILITY_H_
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_PORTABILITY_H_

#include "graphics/host_gpu/graphicContext.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace Libs::Graphics::Portability {

enum class Switch : uint32_t {
	StagingDevice,
	GlobalBarrierLite,
	ShaderBarrierNarrow,
	ComputeChain,
	ChainDeps,
	ChainImageSkip,
	IndirectInChain,
	ThreadCountMerge,
	LaterAccess,
	UploadBatchNarrow,
	FillBatchNarrow,
	UpscalerBarrierNarrow,
	TilerBarrierNarrow,
	Count
};

enum class Policy : uint8_t {
	All,
	Capability,
	NvidiaOnly,
	Off
};

struct ReplacementMeta {
	uint32_t min_subgroup      = 1;
	uint32_t max_subgroup      = 128;
	uint32_t required_subgroup = 0; // 0 = subgroup-size agnostic
	bool     needs_fp16        = false;
	bool     needs_int8        = false;
	bool     needs_bda         = false;
	bool     needs_uniform_std = false;
	bool     needs_float_ctrl  = false;
	bool     has_meta_file     = false;
	std::string skip_driver;    // skip_driver=<text>: not loaded when the Vulkan driver name/info contains it
};

// Initializes the single device-capability gate once during Vulkan device creation and prints
// one `portability:` summary line. On NVIDIA (e.g. RTX 3090), all default-on switches remain
// allowed so behaviour is unchanged. KYTY_PORTABILITY_FORCE=1 overrides all gates to allow.
void Init(const GraphicContext&                            graphics,
          const vk::PhysicalDeviceVulkan12Properties&      props12,
          const vk::PhysicalDeviceFloatControlsProperties& float_controls,
          const vk::PhysicalDeviceFeatures&                features10,
          const vk::PhysicalDeviceVulkan12Features&        features12,
          const vk::PhysicalDeviceVulkan13Features&        features13);

// Returns true if the given engine speed switch is permitted on the active GPU.
[[nodiscard]] bool Allow(Switch sw) noexcept;

// Returns true if KYTY_PORTABILITY_FORCE=1 is active.
[[nodiscard]] bool ForceEnabled() noexcept;

// Returns true if the active GPU is NVIDIA (vendorID == 0x10DE).
[[nodiscard]] bool IsNvidia() noexcept;

// Returns true on AMD's own Windows driver (not RADV/Mesa).
[[nodiscard]] bool IsAmdProprietary() noexcept;

// Returns true on AMD's own driver when shader groups are fixed at 64 (min = max = 64): the Radeon cards from before
// the RX 5000 series, such as the RX 580. Newer Radeon cards report 32 to 64.
[[nodiscard]] bool IsAmdFixedWave64() noexcept;

// Parses an optional sidecar manifest (<stem>.meta) and checks whether the replacement shader
// is safe to run on the active GPU. Sets `reason` on rejection.
[[nodiscard]] bool ParseReplacementMeta(const std::string& meta_path, ReplacementMeta& out);
// compute/fragment: whether the stage's pipeline can request meta.required_subgroup.
[[nodiscard]] bool ReplacementCompatible(const ReplacementMeta& meta, std::string* reason = nullptr,
                                         bool compute = false, bool fragment = false);

} // namespace Libs::Graphics::Portability

#endif /* EMULATOR_INCLUDE_EMULATOR_GRAPHICS_PORTABILITY_H_ */
