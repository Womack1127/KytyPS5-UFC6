// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_SHADERRECOMPILER_H_
#define EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_SHADERRECOMPILER_H_

#include "common/common.h"
#include "common/stringUtils.h"
#include "graphics/shader/recompiler/ir/passes/ResourceMaterialization.h"
#include "graphics/shader/shader.h"

#include <span>
#include <vector>

namespace Libs::Graphics::ShaderRecompiler {

struct CompileOptions {
	bool                        bindless_images = false;
	ShaderType                  stage           = ShaderType::Compute;
	uint32_t                    wave_size       = 64;
	uint32_t                    user_data_base  = 0;
	uint64_t                    shader_hash     = 0;
	bool                        dump_ir                    = true;
	bool                        early_dump                 = false;
	const char*                 dump_label                 = nullptr;
	std::span<const uint32_t>   user_data;
	std::span<const uint32_t>   back_code;
	ShaderStageInputInfo        input_info;
};

struct TranslateResult {
	IR::Program program;
	std::string decoded_dump;
	std::string cfg_dump;
	// The shader could not be translated (an unsupported encoding or resource); its draws and
	// dispatches are skipped.
	bool        skip_dispatch = false;
};

struct CompileResult {
	std::vector<uint32_t>  spirv;
	std::string            decoded_dump;
	std::string            ir_dump;
	IR::Program            program;
};

// Plain word loads and stores of storage buffers leave their range check to the device: with
// robustBufferAccess2, a load outside the bound range reads zero and a store there is dropped, as
// the shader's comparison with the range would do. Set before any compile, only when the device
// enables robustBufferAccess2 and nullDescriptor, checks storage buffer ranges in units of at most
// four bytes, and the renderer rounds storage buffer ranges down to whole dwords.
void SetHardwareStorageBufferBounds(bool enabled);
[[nodiscard]] bool HardwareStorageBufferBounds();
// With hardware storage buffer bounds, shaders clamp byte offsets to this cap and rely on the
// device to read zero there, so the renderer never binds a storage range past it.
inline constexpr uint32_t HardwareBoundsByteCap = 0x7fffff00u;

// KYTY_UNIFORM_BUFFERS=1 (with hardware storage buffer bounds): buffers a shader only reads by
// immediate-offset constant reads (s_buffer_load) also get a uniform buffer view, and those reads
// go through the constant cache. The renderer aligns storage views for both (see
// NativeStorageBuffer).
// Set before any compile: the device can bind those views (see vulkanWindow.cpp).
void SetUniformBuffersSupported(bool supported);
[[nodiscard]] bool UniformBuffersEnabled();

// KYTY_TABLE_MODE=1 (research, off by default): vertex and pixel shaders that only read their
// buffers read them and the flattened SRT through a per-draw block (IR::BindingLayout::table)
// instead of storage buffer descriptors. Set before any compile.
void SetTableMode(bool enabled);
[[nodiscard]] bool TableMode();

// Packed FP16 arithmetic runs as native 16-bit float vectors (shaderFloat16 with FP16 denormals
// and signed zero/Inf/NaN preserved) instead of through F32. Set before any compile, only when the
// device enables those; KYTY_NATIVE_FP16=0 turns it off.
void SetNativeFloat16(bool enabled);
[[nodiscard]] bool NativeFloat16();

// The device is an AMD card (see Spirv::EmitOptions::amd_host). Set before any compile;
// KYTY_AMD_SHADERS=0 keeps the exact translation there too.
void SetAmdHost(bool enabled);
[[nodiscard]] bool AmdHost();

// Whether the device has VK_KHR_fragment_shader_barycentric (Radeon RX 5000 does not). Set before
// any compile; without it, compiling a pixel shader that needs it prints a warning once.
void SetFragmentBarycentric(bool enabled);
[[nodiscard]] bool FragmentBarycentric();

// A compute shader whose FLOAT_MODE flushes 32-bit denormals in and out (FP_DENORM_32 = 0, as the
// default 0xc0) declares DenormFlushToZero for 32-bit floats instead of flushing each float input
// explicitly (usa-ratt's GT7 fork, round 98). Set before any compile, only when the device can
// flush 32-bit denormals apart from the other widths; KYTY_DENORM_FLUSH=0 turns it off.
void SetDenormFlushF32(bool enabled);
[[nodiscard]] bool DenormFlushF32();
// KYTY_COMPARE_FOLD=0: float compares flush a constant compare's other operand explicitly again
// instead of folding the flush into the comparison (EmitFloatCompare32). Bisect switch.
[[nodiscard]] bool CompareFlushFold();
// Scalar constant loads reject out-of-range offsets with a compare as well as the clamp
// (EmitReadConstBuffer). KYTY_SCALAR_CLAMP=1 drops the compare (fewer registers), "cs"/"vs"/"ps"
// for one stage, or a list of shader hash prefixes. Off by default: with it on, UFC 6's referee
// gets a black bar from his hair bun (2026-12-05, cause not found yet; not a 2 GiB binding, not an
// LDS race).
[[nodiscard]] bool ScalarClampOnly(uint64_t shader_hash, ShaderType stage);
// KYTY_UNIFORM_SCALARS (off by default; values as KYTY_SCALAR_CLAMP): wave-uniform values (the
// guest's SGPR state) are re-read with OpGroupNonUniformBroadcastFirst where the host compiler
// cannot prove them uniform, so it may keep them in uniform registers (spirvEmitterProgram.cpp,
// SelectUniformPins).
[[nodiscard]] bool UniformScalars(uint64_t shader_hash, ShaderType stage);
// KYTY_RELAXED_FLOAT (off by default; values as KYTY_SCALAR_CLAMP): float min, max and med3 run as
// the host's own instructions and 32-bit denormal inputs are not flushed. NaN results stay the
// guest's; the sign of a zero and results from denormals may differ. Shader replacements are
// looked up by the exact translation first, so they keep matching (KytyPS5 8dbee863).
[[nodiscard]] bool RelaxedFloat(uint64_t shader_hash, ShaderType stage);

// A float bound for a 16-bit float format (half-float render targets, written storage images of
// 16-bit float formats) is clamped to the half range first, as the guest GPU's conversion (D3D's,
// rounding toward zero) stores the largest half where the host's gives infinity (usa-ratt's GT7
// fork, cfa8a479e). KYTY_FLOAT_STORE_CLAMP=0 turns it off.
[[nodiscard]] bool FloatStoreClampEnabled();

[[nodiscard]] TranslateResult TranslateProgram(std::span<const uint32_t> code,
                                               const CompileOptions& options);
[[nodiscard]] CompileResult CompileProgram(TranslateResult translated,
                                           const CompileOptions& options,
                                           const IR::ResourceSpecialization& specialization,
	                                       uint32_t push_data_start_dword = 0);

} // namespace Libs::Graphics::ShaderRecompiler

#endif /* EMULATOR_INCLUDE_EMULATOR_GRAPHICS_SHADER_RECOMPILER_SHADERRECOMPILER_H_ */
