#version 460
// Hand-written native GLSL 460 replacement for PS5 Pro fight G-Buffer pixel shader 46328ab47f62679d
// (Dithered alpha-test character/material G-Buffer pass with detail albedo/normal/smoothness/mask
// blending, Specular-AA normal variance via quad derivatives, cube-face + octahedral normal encoding,
// and 9-band SH indirect diffuse lighting into 5 MRTs).
// Replaces 3,778 SPIR-V instructions (875 bitcasts) from spv_46328ab47f62679d_r988.spvasm
// with native FP32 GLSL preserving exact descriptor interface, float controls, quad dither/AA
// semantics, NaN/signed-zero semantics, RTZ FP16 packing, and uvec4 MRT4 encoding.
#extension GL_EXT_spirv_intrinsics : require
#extension GL_KHR_shader_subgroup_quad : require

// Note: No early_fragment_tests (shader performs conditional discard).
// Match translation float controls (spv_46328ab47f62679d_r988 line 17):
//   SignedZeroInfNanPreserve 32 (4461, cap 4466)
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);

// GLSL.std.450 NMin (id 79) and NMax (id 80) for RDNA2 V_MIN/V_MAX NaN semantics.
spirv_instruction(set = "GLSL.std.450", id = 79) float nmin(float a, float b);
spirv_instruction(set = "GLSL.std.450", id = 80) float nmax(float a, float b);

// Exact descriptor interface of spv_46328ab47f62679d_r988.spvasm.
layout(push_constant) uniform BufferResource { uint w[32]; } vsharp;
layout(set = 1, binding = 57, std430) readonly buffer Buf { uint d[]; } buffers[1];
layout(set = 1, binding = 60) uniform texture2D image_3[6];
layout(set = 1, binding = 61) uniform texture2DArray image_4[1];
layout(set = 1, binding = 106) uniform sampler samplers[4];
layout(set = 1, binding = 110, std430) buffer FlattenedSrt { uint d[]; } flattened_srt;

// Exact stage inputs / outputs (spv_46328ab47f62679d_r988 lines 42-57).
layout(location = 0) in vec4 in_param_0;      // xyz: world pos, w: uv0.x
layout(location = 1) in vec4 in_param_1;      // xyz: TBN row 0, w: uv0.y
layout(location = 2) in vec4 in_param_2;      // xyz: TBN row 1, w: uv1.x
layout(location = 3) in vec4 in_param_3;      // xyz: TBN row 2, w: uv1.y
layout(location = 4) flat in vec4 in_param_4; // x: uint SH probe base index

layout(location = 0) out vec4  out_mrt_0;
layout(location = 1) out vec4  out_mrt_1;
layout(location = 2) out vec4  out_mrt_2;
layout(location = 3) out vec4  out_mrt_3;
layout(location = 4) out uvec4 out_mrt_4;

const uint BCAP = 2147483392u;

// Flush fp32 denorms to signed zero.
float flushf(float x) {
	uint u = floatBitsToUint(x);
	return uintBitsToFloat((u & 0x7f800000u) == 0u ? (u & 0x80000000u) : u);
}

// V_MIN_F32: +-0 pairs by bit OR (-0 wins), else NMin.
float gmin(float a, float b) {
	uint ua = floatBitsToUint(a), ub = floatBitsToUint(b);
	return ((ua | ub) & 0x7fffffffu) == 0u ? uintBitsToFloat(ua | ub) : nmin(a, b);
}

// V_MAX_F32: +-0 pairs by bit AND (+0 wins), else NMax.
float gmax(float a, float b) {
	uint ua = floatBitsToUint(a), ub = floatBitsToUint(b);
	return ((ua | ub) & 0x7fffffffu) == 0u ? uintBitsToFloat(ua & ub) : nmax(a, b);
}

// Clamp fp32 to [0, 1] with NaN -> 0.0.
float clamp01_nan0(float x) {
	return isnan(x) ? 0.0 : clamp(x, 0.0, 1.0);
}

// V_CVT_I32_F32 matching translator saturation/NaN handling.
uint cvti(float x) {
	bool n = isnan(x);
	bool lo = x <= -2.14748365e+09;
	bool hi = x >= 2.14748365e+09;
	float t = n ? 0.0 : (hi ? 2.14748352e+09 : (lo ? -2.14748365e+09 : trunc(x)));
	uint r = uint(int(t));
	return n ? 0u : (lo ? 0x80000000u : (hi ? 0x7fffffffu : r));
}

// V_CVT_U32_F32 matching translator saturation/NaN handling.
uint cvtu(float x) {
	bool big = x >= 4.2949673e+09;
	float t = (isnan(x) || x <= 0.0) ? 0.0 : trunc(x);
	return big ? 0xffffffffu : uint(big ? 4.29496704e+09 : t);
}

// V_CVT_PKRTZ_F16_F32 single-lane round-toward-zero fp32 -> fp16 bits.
uint f32_to_f16_rtz_u16(float x) {
	uint u = floatBitsToUint(x);
	uint sign = (u >> 16u) & 0x8000u;
	uint e = (u >> 23u) & 0xffu;
	uint mant = u & 0x7fffffu;

	uint norm = sign | ((e - 112u) << 10u) | (mant >> 13u);
	uint shift = (e > 112u) ? 14u : ((e < 103u) ? 31u : (126u - e));
	uint denorm = sign | ((mant | 0x800000u) >> shift);
	uint nan_val = sign | 0x7c00u | (mant >> 13u) | 0x200u;
	uint inf_val = sign | 0x7c00u;
	uint sat_val = sign | 0x7bffu;

	uint r = (e <= 112u) ? denorm : norm;
	r = (e < 103u) ? sign : r;
	r = (e >= 143u) ? sat_val : r;
	r = (e == 255u) ? ((mant == 0u) ? inf_val : nan_val) : r;
	return r & 0xffffu;
}

// Load 3 floats from buffers[0] with 16-byte stride + vsharp byte base (matches BUFFER_LOAD_FORMAT_XYZ).
vec3 load_sh_xyz(uint elemIdx, uint baseBytes) {
	uint byteOff = elemIdx * 16u + baseBytes;
	uint safeOff = (byteOff >= baseBytes) ? min(byteOff, BCAP) : BCAP;
	uint aligned = safeOff & 0xfffffffcu;
	uint d0 = buffers[0].d[aligned >> 2u];
	uint d1 = buffers[0].d[(aligned + 4u) >> 2u];
	uint d2 = buffers[0].d[(aligned + 8u) >> 2u];
	return vec3(uintBitsToFloat(d0), uintBitsToFloat(d1), uintBitsToFloat(d2));
}

void main() {
	float ditherThresh = uintBitsToFloat(flattened_srt.d[76]);
	float mipBias      = uintBitsToFloat(flattened_srt.d[77]);
	float alphaFade    = 1.0;

	// Optional 2x2-quad stochastic blue-noise dither fade.
	if (!(ditherThresh >= 1.0)) {
		uint sliceIdx = cvti(uintBitsToFloat(flattened_srt.d[78])) & 63u;
		uint px = cvtu(gl_FragCoord.x) & 127u;
		uint py = cvtu(gl_FragCoord.y) & 127u;
		vec3 noiseCoord = vec3(float(px) * 0.0078125, float(py) * 0.0078125, float(sliceIdx));
		alphaFade = clamp01_nan0(1.0 - uintBitsToFloat(flattened_srt.d[79]));
		float noise = texture(sampler2DArray(image_4[0], samplers[0]), noiseCoord, mipBias).x;

		float diff = alphaFade - noise;
		float dX = subgroupQuadSwapHorizontal(diff);
		float dY = subgroupQuadSwapVertical(diff);
		float dD = subgroupQuadSwapDiagonal(diff);

		uint failCount = ((0.0 > dX) ? 1u : 0u)
		               + ((0.0 > dD) ? 1u : 0u)
		               + ((0.0 > dY) ? 1u : 0u)
		               + ((-noise < -alphaFade) ? 1u : 0u);
		if (failCount > 1u) {
			discard;
		}
	}

	// Sample base albedo + alpha (image_3[0]) and alpha-test at 0.5.
	vec2 uv0 = vec2(in_param_0.w, in_param_1.w);
	vec2 baseUvScale = vec2(
		uintBitsToFloat(flattened_srt.d[80]),
		uintBitsToFloat(flattened_srt.d[81])
	);
	vec4 baseTex = texture(sampler2D(image_3[0], samplers[1]), uv0 * baseUvScale, mipBias);
	if (0.5 > (baseTex.w * alphaFade)) {
		discard;
	}

	// Sample detail albedo/mask (image_3[1]) and detail normal (image_3[2]).
	vec2 uv1 = vec2(in_param_2.w, in_param_3.w);
	vec2 detMaskUvScale = vec2(
		uintBitsToFloat(flattened_srt.d[82]),
		uintBitsToFloat(flattened_srt.d[83])
	);
	vec4 detTex = texture(sampler2D(image_3[1], samplers[2]), uv1 * detMaskUvScale, mipBias);

	bool mulDetailAlbedo = (flattened_srt.d[84] != 0u);
	float detScaleB      = uintBitsToFloat(flattened_srt.d[85]);
	bool useMaskAlpha    = (flattened_srt.d[86] != 0u);

	vec2 detNormUvScale = vec2(
		uintBitsToFloat(flattened_srt.d[87]),
		uintBitsToFloat(flattened_srt.d[88])
	);
	vec4 detNormSamp = texture(sampler2D(image_3[2], samplers[3]), uv0 * detNormUvScale, mipBias);

	// Detail albedo blending + optional luminance desaturation.
	float maskW = useMaskAlpha ? fma(-detTex.w, baseTex.w, baseTex.w) : 1.0;

	float detScaleR = uintBitsToFloat(flattened_srt.d[96]);
	float detScaleG = uintBitsToFloat(flattened_srt.d[97]);
	float detR = (detScaleR * detTex.x) * 2.0;
	float detG = (detScaleG * detTex.y) * 2.0;
	float detB = (detScaleB * detTex.z) * 2.0;

	if (mulDetailAlbedo) {
		detR = baseTex.x * detR;
		detG = baseTex.y * detG;
		detB = baseTex.z * detB;
	}

	float maskBias = gmax(-1.0, uintBitsToFloat(flattened_srt.d[98]));
	float detBlend = clamp01_nan0(fma(-0.25, maskBias, detTex.w * (1.0 + maskBias)));

	float albR = fma(detR - baseTex.x, detBlend, baseTex.x);
	float albG = fma(detG - baseTex.y, detBlend, baseTex.y);
	float albB = fma(detB - baseTex.z, detBlend, baseTex.z);

	if (flattened_srt.d[99] != 0u) {
		float lum = fma(albB, uintBitsToFloat(0x3de978d5u),
		            fma(albG, uintBitsToFloat(0x3f1645a2u),
		                albR * uintBitsToFloat(0x3e991687u)));
		albR = fma(maskW, lum - albR, albR);
		albG = fma(maskW, lum - albG, albG);
		albB = fma(maskW, lum - albB, albB);
	}

	// Apply albedo tint (MRT1 RGB).
	float tintR = fma(uintBitsToFloat(flattened_srt.d[92]) - 0.5, maskW, 0.5);
	float tintG = fma(uintBitsToFloat(flattened_srt.d[93]) - 0.5, maskW, 0.5);
	float tintB = fma(uintBitsToFloat(flattened_srt.d[109]) - 0.5, maskW, 0.5);
	float outAlbR = (albR * tintR) * 2.0;
	float outAlbG = (albG * tintG) * 2.0;
	float outAlbB = (albB * tintB) * 2.0;

	// Base normal map (image_3[3]) + detail normal perturbation + normal flattening.
	vec2 baseNormUvScale = vec2(
		uintBitsToFloat(flattened_srt.d[100]),
		uintBitsToFloat(flattened_srt.d[101])
	);
	vec4 baseNormSamp = texture(sampler2D(image_3[3], samplers[0]), uv0 * baseNormUvScale, mipBias);

	float detNormStrength = uintBitsToFloat(flattened_srt.d[102]);
	float detNormFlatten  = uintBitsToFloat(flattened_srt.d[103]) * detBlend;

	float dnx = fma(2.0 * detNormSamp.w, detNormSamp.x, -1.0);
	float dny = fma(2.0, detNormSamp.y, -1.0);

	float bnx = fma(2.0, baseNormSamp.x * baseNormSamp.w, -1.0);
	float bny = fma(2.0, baseNormSamp.y, -1.0);
	float bnzSq = clamp01_nan0(1.0 - fma(bny, bny, bnx * bnx));
	float bnz = sqrt(flushf(bnzSq));

	float combX = fma(detNormStrength, dnx, bnx);
	float combY = fma(detNormStrength, dny, bny);
	float combInvLen = inversesqrt(flushf(fma(combY, combY, fma(combX, combX, bnzSq))));
	combX *= combInvLen;
	combY *= combInvLen;
	float combZ = bnz * combInvLen;

	// Lerp tangent normal towards (0, 0, 1) by detNormFlatten and renormalize.
	float tnX = fma(detNormFlatten, -combX, combX);
	float tnY = fma(detNormFlatten, -combY, combY);
	float tnZ = fma(detNormFlatten, -combZ, fma(uintBitsToFloat(flattened_srt.d[103]), detBlend, combZ));
	float tnInvLen = inversesqrt(flushf(fma(tnZ, tnZ, fma(tnY, tnY, tnX * tnX))));
	tnX *= tnInvLen;
	tnY *= tnInvLen;
	tnZ *= tnInvLen;

	// Transform tangent normal to world space via TBN rows (in_param_1..3.xyz).
	float wnX = fma(tnZ, in_param_1.z, fma(tnY, in_param_1.y, in_param_1.x * tnX));
	float wnY = fma(tnZ, in_param_2.z, fma(tnY, in_param_2.y, in_param_2.x * tnX));
	float wnZ = fma(tnZ, in_param_3.z, fma(tnY, in_param_3.y, in_param_3.x * tnX));
	float wnInvLen = inversesqrt(flushf(fma(wnZ, wnZ, fma(wnY, wnY, wnX * wnX))));
	vec3 N = vec3(wnX, wnY, wnZ) * wnInvLen;

	// Specular-AA normal variance via 2x2 quad derivatives (matches DPP 0xf5-0xa0 / 0xee-0x44).
	vec3 dNdx = dFdxFine(N);
	vec3 dNdy = dFdyFine(N);
	float normVar = fma(dNdy.z, dNdy.z, fma(dNdy.y, dNdy.y, fma(dNdy.x, dNdy.x,
	                fma(dNdx.z, dNdx.z, fma(dNdx.y, dNdx.y, dNdx.x * dNdx.x)))));
	float clampedVar = gmin(uintBitsToFloat(0x3f90c3bfu), normVar); // min(1.1309737, normVar)

	// Octahedral normal encoding (12+12 bits for MRT4).
	float invL1 = 1.0 / flushf(fma(abs(wnZ), abs(wnInvLen), fma(abs(wnInvLen), abs(wnY), abs(N.x))));
	float octX0 = invL1 * N.x;
	float octY0 = invL1 * N.y;
	float foldX = fma(abs(invL1), abs(N.y), -1.0);
	float foldY = fma(abs(invL1), abs(N.x), -1.0);
	float octX = (0.0 > N.z) ? ((0.0 <= octX0) ? -foldX : foldX) : octX0;
	float octY = (0.0 > N.z) ? ((0.0 <= octY0) ? -foldY : foldY) : octY0;
	uint octXu = cvtu(fma(4095.0, clamp01_nan0(fma(0.5, octX, 0.5)), 0.5));
	uint octYu = cvtu(fma(4095.0, clamp01_nan0(fma(0.5, octY, 0.5)), 0.5));
	uint octPacked24 = (octYu << 12u) | octXu;

	// RDNA2 cubemap face/SC/TC encoding of world normal N (for MRT0).
	float ax = abs(N.x), ay = abs(N.y), az = abs(N.z);
	bool zDom = (az >= ax) && (az >= ay);
	bool yDom = (ay >= ax);
	float cubeSC = zDom ? ((N.z < 0.0) ? -N.x : N.x)
	                    : (yDom ? N.x : ((N.x < 0.0) ? N.z : -N.z));
	float cubeTC = zDom ? -N.y
	                    : (yDom ? ((N.y < 0.0) ? -N.z : N.z) : -N.y);
	float cubeID = zDom ? ((N.z < 0.0) ? 5.0 : 4.0)
	                    : (yDom ? ((N.y < 0.0) ? 3.0 : 2.0) : ((N.x < 0.0) ? 1.0 : 0.0));
	uint cubeIDu = cvtu(cubeID);
	float cubeAxisF = float(cubeIDu >> 1u) * uintBitsToFloat(0x3eaaaaabu); // * (1/3)
	bool cubeNegSign = (cubeIDu & 1u) != 0u;

	// Sample material maps (image_3[4]: R=subsurface, G=cavity, B=AO, A=smoothness; image_3[5]: R=mask).
	vec2 matUvScale = vec2(
		uintBitsToFloat(flattened_srt.d[104]),
		uintBitsToFloat(flattened_srt.d[105])
	);
	vec2 matUv = uv0 * matUvScale;
	vec4 matTex = texture(sampler2D(image_3[4], samplers[0]), matUv, mipBias);
	float extraMask = texture(sampler2D(image_3[5], samplers[0]), matUv, mipBias).x;

	// Smoothness blending + Specular-AA filtering.
	float detSmoothW = uintBitsToFloat(flattened_srt.d[106]) * detBlend;
	float smoothVal = fma(detSmoothW, uintBitsToFloat(flattened_srt.d[91]) - matTex.w, matTex.w);
	float rough = 1.0 - smoothVal;
	float rough2 = rough * rough;
	float rough4 = clamp01_nan0(fma(uintBitsToFloat(0x3e22f981u), clampedVar, rough2 * rough2)); // + 1/(2*pi) * var
	float filtRough = inversesqrt(flushf(inversesqrt(flushf(rough4)))); // rough4^(1/4)
	float filtRough2 = filtRough * filtRough;
	float filtSmooth = clamp(1.0 - filtRough, 0.0, 1.0);

	// Pack cubeFaceSign + filtSmooth into MRT0.z.
	float sPos = fma(uintBitsToFloat(0x3eff0000u), filtSmooth, uintBitsToFloat(0x3ac0300cu));
	float sNeg = fma(uintBitsToFloat(0xbeff0000u), filtSmooth, uintBitsToFloat(0xbac0300cu));
	float mrt0Z = 0.5 + (cubeNegSign ? sPos : sNeg);

	// View-dependent specular occlusion (MRT1.w) using AO (matTex.z), NdotV, and filtRough2.
	vec3 camPos = vec3(
		uintBitsToFloat(flattened_srt.d[89]),
		uintBitsToFloat(flattened_srt.d[90]),
		uintBitsToFloat(flattened_srt.d[107])
	);
	vec3 toCam = camPos - in_param_0.xyz;
	float invCamDist = inversesqrt(flushf(fma(toCam.z, toCam.z, fma(toCam.y, toCam.y, toCam.x * toCam.x))));
	vec3 V = toCam * invCamDist;
	float ndotv = clamp01_nan0(fma(N.z, V.z, fma(V.y, N.y, V.x * N.x)));

	float soExp1 = exp2(fma(-16.0, filtRough2, -1.0));
	float soTerm = exp2(soExp1 * log2(flushf(abs(matTex.z + ndotv))));
	float soBase = clamp01_nan0((matTex.z + soTerm) - 1.0);
	float soPow = fma(uintBitsToFloat(0xc0e00000u), filtRough2, 8.0); // 8 - 7 * rough^2
	float soExp2 = fma(ndotv, -soPow, ndotv + soPow);
	float specOcc = clamp01_nan0(exp2(log2(flushf(soBase)) * soExp2));

	// Detail subsurface (MRT2.z) and extra mask (MRT2.y).
	float detExtraMaskW = uintBitsToFloat(flattened_srt.d[108]) * detBlend;
	float outExtraMask = fma(uintBitsToFloat(flattened_srt.d[110]) - extraMask, detExtraMaskW, extraMask);

	float detSubsurfW = uintBitsToFloat(flattened_srt.d[112]) * detBlend;
	float outSubsurf = fma(detSubsurfW, uintBitsToFloat(flattened_srt.d[111]) - matTex.x, matTex.x);

	// 9-band SH indirect diffuse lighting (buffers[0], MRT3).
	uint shBase = floatBitsToUint(in_param_4.x);
	uint bufBase = vsharp.w[0] & 0xffu;
	vec3 sh0 = load_sh_xyz(shBase + 0u, bufBase);
	vec3 sh1 = load_sh_xyz(shBase + 1u, bufBase);
	vec3 sh2 = load_sh_xyz(shBase + 2u, bufBase);
	vec3 sh3 = load_sh_xyz(shBase + 3u, bufBase);
	vec3 sh4 = load_sh_xyz(shBase + 4u, bufBase);
	vec3 sh5 = load_sh_xyz(shBase + 5u, bufBase);
	vec3 sh6 = load_sh_xyz(shBase + 6u, bufBase);
	vec3 sh7 = load_sh_xyz(shBase + 7u, bufBase);
	vec3 sh8 = load_sh_xyz(shBase + 8u, bufBase);

	float x2mZ2 = fma(N.z, -N.z, N.x * N.x);
	vec3 shLin = fma(vec3(x2mZ2), sh8, sh0 - sh4);
	shLin = fma(vec3(N.z), sh7 * N.x, shLin);
	shLin = fma(vec3(N.x), sh1, shLin);
	shLin = fma(vec3(N.z), sh3, shLin);

	vec3 shY = fma(vec3(3.0) * sh4, vec3(N.y), sh2);
	shY = fma(sh5, vec3(N.x), shY);
	shY = fma(sh6, vec3(N.z), shY);
	vec3 shAcc = fma(shY, vec3(N.y), shLin);

	float shScale = uintBitsToFloat(flattened_srt.d[95]);
	float shExp   = uintBitsToFloat(flattened_srt.d[94]);
	vec3 outSH = vec3(
		shExp * gmax(0.0, shScale * shAcc.x),
		shExp * gmax(0.0, shScale * shAcc.y),
		shExp * gmax(0.0, shScale * shAcc.z)
	);

	// Pack MRT4 (uvec4): octahedral normal (12+12 bits) + 8-bit AO + 8-bit cavity.
	uint aoU8  = cvtu(fma(255.0, clamp01_nan0(gmax(0.0, matTex.z)), 0.5));
	uint cavU8 = cvtu(fma(255.0, clamp01_nan0(gmax(0.0, matTex.y)), 0.5)) & 0xffffu;
	uint mrt4W0 = octPacked24 & 0xffffu;
	uint mrt4W1 = ((aoU8 << 24u) | octPacked24) >> 16u;

	// Match RDNA2 V_CVT_PKRTZ_F16_F32 compressed exports for MRT0..3 and uvec4 for MRT4.
	uint m0_rg = f32_to_f16_rtz_u16(fma(0.5, cubeSC, 0.5)) | (f32_to_f16_rtz_u16(fma(0.5, cubeTC, 0.5)) << 16u);
	uint m0_ba = f32_to_f16_rtz_u16(mrt0Z)                 | (f32_to_f16_rtz_u16(cubeAxisF) << 16u);

	uint m1_rg = f32_to_f16_rtz_u16(outAlbR) | (f32_to_f16_rtz_u16(outAlbG) << 16u);
	uint m1_ba = f32_to_f16_rtz_u16(outAlbB) | (f32_to_f16_rtz_u16(specOcc) << 16u);

	uint m2_rg = f32_to_f16_rtz_u16(0.0)        | (f32_to_f16_rtz_u16(outExtraMask) << 16u);
	uint m2_ba = f32_to_f16_rtz_u16(outSubsurf) | (f32_to_f16_rtz_u16(uintBitsToFloat(0x3f50d0d1u)) << 16u);

	uint m3_rg = f32_to_f16_rtz_u16(outSH.x) | (f32_to_f16_rtz_u16(outSH.y) << 16u);
	uint m3_ba = f32_to_f16_rtz_u16(outSH.z) | (f32_to_f16_rtz_u16(0.0) << 16u);

	if (!gl_HelperInvocation) {
		out_mrt_0 = vec4(unpackHalf2x16(m0_rg), unpackHalf2x16(m0_ba));
		out_mrt_1 = vec4(unpackHalf2x16(m1_rg), unpackHalf2x16(m1_ba));
		out_mrt_2 = vec4(unpackHalf2x16(m2_rg), unpackHalf2x16(m2_ba));
		out_mrt_3 = vec4(unpackHalf2x16(m3_rg), unpackHalf2x16(m3_ba));
		out_mrt_4 = uvec4(mrt4W0, mrt4W1, cavU8, 0u);
	}
}
