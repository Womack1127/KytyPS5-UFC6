// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_SPIRVEMITTER_H_
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_SPIRVEMITTER_H_

#include "common/common.h"
#include "common/stringUtils.h"
#include "graphics/shader/recompiler/ir/ShaderIR.h"

#include <stdexcept>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler::Spirv {

// A planned program the emitter cannot express (a translator bug for that shader). The caller
// skips the shader's draws and dispatches instead of ending the session.
class ValidationError: public std::runtime_error {
public:
	using std::runtime_error::runtime_error;
};

// The exact translation, which the replacement shaders go by, has every option off.
struct EmitOptions {
	bool relaxed_float = false; // See ShaderRecompiler::RelaxedFloat.
	// The host is an AMD card. Its float min and max are the guest's own instructions: they order -0
	// below +0 and return the other operand for a NaN, so the exact translation's extra steps for
	// that are left out (upstream 2864818). A read of the first active lane takes lane 0 when no
	// lane is active, as the guest does; Vulkan leaves it undefined (upstream 919fac1).
	bool amd_host = false;
};
std::vector<uint32_t> EmitProgram(const IR::Program& program, ShaderStageInputInfo input_info,
                                  EmitOptions emit_options = {});

// Set once at device creation: the device enabled VK_KHR_shader_maximal_reconvergence
// (KYTY_MAX_RECONVERGENCE). Guest waves leave scalar loops (V_READFIRSTLANE waterfalls,
// S_FF1/V_READLANE walks) once a mask built from ballots is empty; every lane of the host
// subgroup must have reconverged at the loop for that, which only maximal reconvergence
// guarantees (CarRamRod a828533fd: the driver left lanes behind otherwise).
void SetMaximalReconvergence(bool enabled);

} // namespace Libs::Graphics::ShaderRecompiler::Spirv

#endif /* EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_SPIRVEMITTER_H_ */
