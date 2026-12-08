#version 460
// Hand-written native GLSL 460 replacement for PS5 Pro fight forward-lit PBR pixel shader 7defe0f5a1a5356a
// (Alpha-dithered forward PBR pass with CSM + static shadow PCF, clustered local point/spot lights
// with IES/cookie/shadow PCF, disc-area directional sun with cloud shadows, 9-band SH indirect
// diffuse + DFG multi-scatter energy compensation, fog, premultiplied alpha, and exposure).
// Replaces 10,729 SPIR-V instructions (2,643 bitcasts, 192-dword LDS scratch) from
// spv_7defe0f5a1a5356a_r1075.spvasm with native FP32 GLSL preserving exact descriptor interface,
// float controls, BDA pagetable reads, subgroup cluster reductions, and RTZ FP16 export packing.
#extension GL_EXT_spirv_intrinsics : require
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#extension GL_KHR_shader_subgroup_quad : require
#extension GL_KHR_shader_subgroup_arithmetic : require

// Note: No early_fragment_tests (shader performs conditional discard).
// Match translation float controls (spv_7defe0f5a1a5356a_r1075 line 22):
//   SignedZeroInfNanPreserve 32 (4461, cap 4466)
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);

// GLSL.std.450 NMin (id 79) and NMax (id 80) for RDNA2 V_MIN/V_MAX NaN semantics.
spirv_instruction(set = "GLSL.std.450", id = 79) float nmin(float a, float b);
spirv_instruction(set = "GLSL.std.450", id = 80) float nmax(float a, float b);

// Exact descriptor interface of spv_7defe0f5a1a5356a_r1075.spvasm (set = 1).
layout(push_constant) uniform BufferResource { uint w[32]; } vsharp;
layout(set = 1, binding = 57,  std430) readonly buffer Buf { uint d[]; } buffers[5];
layout(set = 1, binding = 60)  uniform texture2D image_3[5];
layout(set = 1, binding = 61)  uniform texture2DArray image_4[2];
layout(set = 1, binding = 81)  uniform texture2D image_24[3];
layout(set = 1, binding = 106) uniform sampler samplers[7];
layout(set = 1, binding = 106) uniform samplerShadow shadow_samplers[7];
layout(set = 1, binding = 108, std430) buffer BdaPageTable { uint64_t p[]; } bda_pagetable;
layout(set = 1, binding = 109, std430) buffer FaultBuffer { uint d[]; } fault_buffer;
layout(set = 1, binding = 110, std430) buffer FlattenedSrt { uint d[]; } flattened_srt;

// Physical storage buffer reference for dynamic BDA reads (CSM matrices & PCF weight table).
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer BdaU32 { uint v; };

// Exact stage inputs / outputs (spv_7defe0f5a1a5356a_r1075 lines 50-63).
layout(location = 0) in vec4 in_param_0;      // xyz: fog color, w: fog opacity
layout(location = 1) in vec4 in_param_1;      // xyz: world pos, w: vertex alpha scale
layout(location = 2) in vec4 in_param_2;      // xyz: local normal, w: uv.x
layout(location = 3) in vec4 in_param_3;      // xyz: TBN/world row 0, w: uv.y
layout(location = 4) in vec4 in_param_4;      // xyz: TBN/world row 1
layout(location = 5) in vec4 in_param_5;      // xyz: TBN/world row 2
layout(location = 6) flat in vec4 in_param_6; // x: uint SH probe base index

layout(location = 0) out vec4 out_mrt_0;

const uint BCAP = 2147483392u;

// Exact translation of %get_bda_pointer (spv_7defe0f5a1a5356a_r1075 lines 712-745).
uint64_t get_bda_pointer(uint64_t addr) {
	bool hiRange = addr >= 8796093022208ul;
	uint64_t adj = hiRange ? (addr - 7696581394432ul) : addr;
	uint64_t page64 = adj >> 14ul;
	uint page = uint(page64);
	bool valid = (hiRange || (addr < 1099511627776ul)) && (page64 < 100663296ul);
	uint64_t base = bda_pagetable.p[valid ? page : 0u];
	if (valid && base == 0ul) {
		atomicOr(fault_buffer.d[page >> 5u], 1u << (page & 31u));
	}
	return (valid && base != 0ul) ? (base + (addr & 16383ul)) : 0ul;
}

uint bdaLoadU32(uint64_t guestAddr) {
	uint64_t hostAddr = get_bda_pointer(guestAddr);
	return (hostAddr != 0ul) ? BdaU32(hostAddr).v : 0u;
}

float bdaLoadF32(uint64_t guestAddr) {
	return uintBitsToFloat(bdaLoadU32(guestAddr));
}

float flushf(float x) {
	uint u = floatBitsToUint(x);
	return uintBitsToFloat((u & 0x7f800000u) == 0u ? (u & 0x80000000u) : u);
}

float gmin(float a, float b) {
	uint ua = floatBitsToUint(a), ub = floatBitsToUint(b);
	return ((ua | ub) & 0x7fffffffu) == 0u ? uintBitsToFloat(ua | ub) : nmin(a, b);
}

float gmax(float a, float b) {
	uint ua = floatBitsToUint(a), ub = floatBitsToUint(b);
	return ((ua | ub) & 0x7fffffffu) == 0u ? uintBitsToFloat(ua & ub) : nmax(a, b);
}

float clamp01_nan0(float x) {
	return isnan(x) ? 0.0 : clamp(x, 0.0, 1.0);
}

float fract_f32(float x) {
	float f = fract(x);
	return (f > 0.99999994) ? 0.99999994 : f;
}

uint cvti(float x) {
	bool n = isnan(x);
	bool lo = x <= -2.14748365e+09;
	bool hi = x >= 2.14748365e+09;
	float t = n ? 0.0 : (hi ? 2.14748352e+09 : (lo ? -2.14748365e+09 : trunc(x)));
	uint r = uint(int(t));
	return n ? 0u : (lo ? 0x80000000u : (hi ? 0x7fffffffu : r));
}

uint cvtu(float x) {
	bool big = x >= 4.2949673e+09;
	float t = (isnan(x) || x <= 0.0) ? 0.0 : trunc(x);
	return big ? 0xffffffffu : uint(big ? 4.29496704e+09 : t);
}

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

uint bufDwordIdx(uint byteOff, uint baseBytes) {
	uint safe = (byteOff >= baseBytes) ? min(byteOff, BCAP) : BCAP;
	return safe >> 2u;
}

// Compile-time-constant SSBO load helpers.
#define LOAD_U32(B, BYTE_OFF, BASE) (buffers[B].d[bufDwordIdx((BYTE_OFF) + (BASE), (BASE))])
#define LOAD_F32(B, BYTE_OFF, BASE) uintBitsToFloat(LOAD_U32(B, BYTE_OFF, BASE))

vec3 load_sh_xyz(uint elemIdx, uint base4) {
	uint byteOff = elemIdx * 16u + base4;
	uint safeOff = (byteOff >= base4) ? min(byteOff, BCAP) : BCAP;
	uint aligned = safeOff & 0xfffffffcu;
	return vec3(
		uintBitsToFloat(buffers[4].d[aligned >> 2u]),
		uintBitsToFloat(buffers[4].d[(aligned + 4u) >> 2u]),
		uintBitsToFloat(buffers[4].d[(aligned + 8u) >> 2u])
	);
}

// Load 4 bilinear-interpolated PCF gather weights from s0 + 1376 + (rowIdx << 4).
void loadPcfWeights(uint64_t s0Addr, uint rowIdx, vec4 bilerpW, out vec2 wOut) {
	uint64_t baseA = s0Addr + 1376ul + (uint64_t(rowIdx) << 4ul);
	float w0 = fma(bdaLoadF32(baseA + 12ul), bilerpW.w,
	           fma(bdaLoadF32(baseA +  8ul), bilerpW.z,
	           fma(bdaLoadF32(baseA +  4ul), bilerpW.y,
	               bdaLoadF32(baseA +  0ul) * bilerpW.x)));
	float w1 = fma(bdaLoadF32(baseA + 28ul), bilerpW.w,
	           fma(bdaLoadF32(baseA + 24ul), bilerpW.z,
	           fma(bdaLoadF32(baseA + 20ul), bilerpW.y,
	               bdaLoadF32(baseA + 16ul) * bilerpW.x)));
	wOut = vec2(w0, w1);
}

// Frostbite polynomial atan2(y, x) matching RDNA lines 719-750 for IES lookup.
float fast_atan2_ies(float y, float x) {
	float ax = abs(x), ay = abs(y);
	float mn = gmin(ax, ay);
	float mx = gmax(ax, ay);
	float t = mn * (1.0 / flushf(mx));
	float t2 = t * t;
	float p = fma(uintBitsToFloat(0x3caaae29u), t2, uintBitsToFloat(0xbdae5a36u));
	p = fma(p, t2, uintBitsToFloat(0x3e3876e2u));
	p = fma(p, t2, uintBitsToFloat(0xbea91cf3u));
	p = fma(p, t2, uintBitsToFloat(0x3f7ff738u));
	float a = t * p;
	float piHalfAdj = (ay < ax) ? fma(-2.0, a, uintBitsToFloat(0x3fc90fdbu)) : 0.0;
	float basePi = (-0.0 < y) ? uintBitsToFloat(0xc0490fdbu) : 0.0;
	float r = fma(p, t, piHalfAdj + basePi);
	bool negSign = (0.0 > gmin(-y, -x)) && (0.0 <= gmax(-y, -x));
	return negSign ? -r : r;
}

void main() {
	uint64_t s0Addr = (uint64_t(vsharp.w[1]) << 32ul) | uint64_t(vsharp.w[0] & 0xfffffffcu);
	uint64_t s2Addr = (uint64_t(vsharp.w[3]) << 32ul) | uint64_t(vsharp.w[2] & 0xfffffffcu);
	uint64_t s2Raw  = (uint64_t(vsharp.w[3]) << 32ul) | uint64_t(vsharp.w[2]);

	uint base0 = (vsharp.w[4] >>  0u) & 255u;
	uint base1 = (vsharp.w[4] >>  8u) & 255u;
	uint base2 = (vsharp.w[4] >> 16u) & 255u;
	uint base3 = (vsharp.w[4] >> 24u) & 255u;
	uint base4 = vsharp.w[5] & 255u;

	float ditherThresh = uintBitsToFloat(flattened_srt.d[128]);
	float mipBias      = uintBitsToFloat(flattened_srt.d[129]);
	float alphaFade    = 1.0;

	// Phase 1: Optional 2x2-quad stochastic blue-noise dither fade.
	if (!(ditherThresh >= 1.0)) {
		uint sliceIdx = cvti(uintBitsToFloat(flattened_srt.d[130])) & 63u;
		uint px = cvtu(gl_FragCoord.x) & 127u;
		uint py = cvtu(gl_FragCoord.y) & 127u;
		vec3 noiseCoord = vec3(float(px) * 0.0078125, float(py) * 0.0078125, float(sliceIdx));
		alphaFade = clamp01_nan0(1.0 - uintBitsToFloat(flattened_srt.d[131]));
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

	// Phase 2: World-space normal N, relative world position, and sun parameters.
	float nx0 = fma(in_param_3.z, in_param_2.z, fma(in_param_2.y, in_param_3.y, in_param_2.x * in_param_3.x));
	float ny0 = fma(in_param_4.z, in_param_2.z, fma(in_param_4.y, in_param_2.y, in_param_2.x * in_param_4.x));
	float nz0 = fma(in_param_5.z, in_param_2.z, fma(in_param_5.y, in_param_2.y, in_param_2.x * in_param_5.x));
	float invNLen = inversesqrt(flushf(fma(nz0, nz0, fma(ny0, ny0, nx0 * nx0))));
	vec3 N = vec3(nx0, ny0, nz0) * invNLen;

	vec3 sunColor     = vec3(
		uintBitsToFloat(flattened_srt.d[132]),
		uintBitsToFloat(flattened_srt.d[133]),
		uintBitsToFloat(flattened_srt.d[134])
	);
	float sunSpecScale = uintBitsToFloat(flattened_srt.d[135]);
	bool sunActive = (0.0 < gmax(gmax(sunColor.z, sunColor.x), sunColor.y));

	vec3 camPos = vec3(
		uintBitsToFloat(flattened_srt.d[136]),
		uintBitsToFloat(flattened_srt.d[137]),
		uintBitsToFloat(flattened_srt.d[138])
	);
	vec3 sunDir = vec3(
		uintBitsToFloat(flattened_srt.d[139]),
		uintBitsToFloat(flattened_srt.d[140]),
		uintBitsToFloat(flattened_srt.d[141])
	);
	vec3 relPos = in_param_1.xyz - camPos;

	float localShadBiasEn  = uintBitsToFloat(flattened_srt.d[142]);
	float localShadBiasVal = uintBitsToFloat(flattened_srt.d[143]);
	float csmBiasEn        = uintBitsToFloat(flattened_srt.d[144]);
	float csmBiasVal       = uintBitsToFloat(flattened_srt.d[145]);

	// Phase 3: Directional Sun CSM + Static Shadow Map PCF.
	float sunShadow = 1.0;
	if (sunActive) {
		uint csmEnd   = flattened_srt.d[146];
		uint csmStart = flattened_srt.d[147];
		bool hitCascade = false;
		float cascadeF = 0.0;
		vec3 csmCoord = vec3(0.0);

		if (csmEnd != 0u) {
			cascadeF = float(csmStart);
			for (uint c = csmStart; c < csmEnd; ++c) {
				uint64_t matAddr = s2Addr + 192ul + (uint64_t(c) << 6ul);
				float m00 = bdaLoadF32(matAddr +  0ul), m01 = bdaLoadF32(matAddr +  4ul), m02 = bdaLoadF32(matAddr +  8ul), m03 = bdaLoadF32(matAddr + 12ul);
				float m10 = bdaLoadF32(matAddr + 16ul), m11 = bdaLoadF32(matAddr + 20ul), m12 = bdaLoadF32(matAddr + 24ul), m13 = bdaLoadF32(matAddr + 28ul);
				float m20 = bdaLoadF32(matAddr + 32ul), m21 = bdaLoadF32(matAddr + 36ul), m22 = bdaLoadF32(matAddr + 40ul), m23 = bdaLoadF32(matAddr + 44ul);

				float su = fma(m00, relPos.x, fma(m01, relPos.y, fma(m02, relPos.z, m03)));
				float sv = fma(m10, relPos.x, fma(m11, relPos.y, fma(m12, relPos.z, m13)));
				float sz = fma(m20, relPos.x, fma(m21, relPos.y, fma(m22, relPos.z, m23)));
				csmCoord = vec3(su, sv, sz);
				hitCascade = true;

				float margin = gmin(gmin(1.0 - gmax(su, sv), gmin(su, sv)), sz);
				if (uintBitsToFloat(0x37800080u) < margin) {
					break;
				}
				cascadeF += 1.0;
			}
		}

		bool needStaticShadow = true;
		if (hitCascade) {
			if (csmBiasEn != 0.0) {
				float ndl = fma(sunDir.y, N.y, sunDir.x * N.x);
				float biasSign = (ndl > (-N.z * sunDir.z)) ? -csmBiasVal : csmBiasVal;
				uint cIdx = cvtu(cascadeF);
				float zScale = bdaLoadF32(s2Raw + 232ul + (uint64_t(cIdx) << 6ul));
				csmCoord.z = zScale * fma(csmCoord.z, 1.0 / flushf(zScale), -biasSign);
			}

			float texSize = uintBitsToFloat(flattened_srt.d[148]);
			float invSize = uintBitsToFloat(flattened_srt.d[149]);
			uint  staticThresh = flattened_srt.d[150];
			uint  kSize   = flattened_srt.d[151];
			uint  kOff    = flattened_srt.d[152];
			uint  kStride = flattened_srt.d[153];

			float px = fma(texSize, csmCoord.x, -0.5);
			float py = fma(texSize, csmCoord.y, -0.5);
			float fx = fract_f32(px);
			float fy = fract_f32(py);
			int halfK = int((kSize - 1u) >> 1u);
			float startU = fma(invSize, float(int(cvti(floor(px))) - halfK), invSize);
			float startV = fma(invSize, float(int(cvti(floor(py))) - halfK), invSize);
			float stepUV = 2.0 * invSize;
			vec4 bw = vec4(fx * fy, fy * (1.0 - fx), fx * (1.0 - fy), (1.0 - fx) * (1.0 - fy));

			float acc = 0.0;
			float vCoord = startV;
			uint rowBase = kOff;
			for (uint y = 0u; y < kSize; y += 2u) {
				float uCoord = startU;
				for (uint x = 0u; x < kSize; x += 2u) {
					vec4 g = textureGather(sampler2DShadow(image_24[0], shadow_samplers[1]), vec2(uCoord, vCoord), csmCoord.z);
					vec2 wTop, wBot;
					loadPcfWeights(s0Addr, rowBase + x, bw, wTop);
					loadPcfWeights(s0Addr, rowBase + x + kStride, bw, wBot);
					acc = fma(wBot.y, g.y, fma(wBot.x, g.x, fma(wTop.y, g.z, fma(wTop.x, g.w, acc))));
					uCoord += stepUV;
				}
				vCoord += stepUV;
				rowBase += (kStride << 1u);
			}
			sunShadow = clamp01_nan0(gmax(0.0, acc));
			needStaticShadow = (cascadeF >= float(staticThresh));
		}

		// Optional static/far shadow map (image_24[1]).
		uint staticEn = flattened_srt.d[154];
		if (needStaticShadow && staticEn > 0u) {
			uint skSize   = flattened_srt.d[155];
			uint skOff    = flattened_srt.d[156];
			uint skStride = flattened_srt.d[157];

			float stTexSize = uintBitsToFloat(flattened_srt.d[158]);
			float stInvSize = uintBitsToFloat(flattened_srt.d[159]);
			float m00 = uintBitsToFloat(flattened_srt.d[160]), m01 = uintBitsToFloat(flattened_srt.d[161]), m02 = uintBitsToFloat(flattened_srt.d[162]), m03 = uintBitsToFloat(flattened_srt.d[163]);
			float m10 = uintBitsToFloat(flattened_srt.d[164]), m11 = uintBitsToFloat(flattened_srt.d[165]), m12 = uintBitsToFloat(flattened_srt.d[166]), m13 = uintBitsToFloat(flattened_srt.d[167]);
			float m20 = uintBitsToFloat(flattened_srt.d[168]), m21 = uintBitsToFloat(flattened_srt.d[169]), m22 = uintBitsToFloat(flattened_srt.d[170]), m23 = uintBitsToFloat(flattened_srt.d[171]);

			float su = fma(m00, relPos.x, fma(m01, relPos.y, fma(m02, relPos.z, m03)));
			float sv = fma(m10, relPos.x, fma(m11, relPos.y, fma(m12, relPos.z, m13)));
			float sz = fma(m20, relPos.x, fma(m21, relPos.y, fma(m22, relPos.z, m23)));
			float margin = gmin(gmin(1.0 - gmax(su, sv), gmin(su, sv)), sz);
			if (0.0 < margin) {
				float px = fma(stTexSize, su, -0.5);
				float py = fma(stTexSize, sv, -0.5);
				float fx = fract_f32(px);
				float fy = fract_f32(py);
				int halfK = int((skSize - 1u) >> 1u);
				float startU = fma(stInvSize, float(int(cvti(floor(px))) - halfK), stInvSize);
				float startV = fma(stInvSize, float(int(cvti(floor(py))) - halfK), stInvSize);
				float stepUV = 2.0 * stInvSize;
				vec4 bw = vec4(fx * fy, fy * (1.0 - fx), fx * (1.0 - fy), (1.0 - fx) * (1.0 - fy));

				float acc = 0.0;
				float vCoord = startV;
				uint rowBase = skOff;
				for (uint y = 0u; y < skSize; y += 2u) {
					float uCoord = startU;
					for (uint x = 0u; x < skSize; x += 2u) {
						vec4 g = textureGather(sampler2DShadow(image_24[1], shadow_samplers[2]), vec2(uCoord, vCoord), sz);
						vec2 wTop, wBot;
						loadPcfWeights(s0Addr, rowBase + x, bw, wTop);
						loadPcfWeights(s0Addr, rowBase + x + skStride, bw, wBot);
						acc = fma(wBot.y, g.y, fma(wBot.x, g.x, fma(wTop.y, g.z, fma(wTop.x, g.w, acc))));
						uCoord += stepUV;
					}
					vCoord += stepUV;
					rowBase += (skStride << 1u);
				}
				sunShadow = gmin(1.0, gmin(sunShadow, gmax(0.0, acc)));
			}
		}
	}

	// Phase 4: View vector, albedo/alpha texture (image_3[0]), roughness, F0.
	vec3 toCam = camPos - in_param_1.xyz;
	float invCamLen = inversesqrt(flushf(fma(toCam.z, toCam.z, fma(toCam.y, toCam.y, toCam.x * toCam.x))));
	vec3 V = toCam * invCamLen;
	float ndotvRaw = fma(N.z, V.z, fma(N.y, V.y, V.x * N.x));

	vec2 uv = vec2(in_param_2.w, in_param_3.w);
	vec2 uvScale = vec2(uintBitsToFloat(flattened_srt.d[172]), uintBitsToFloat(flattened_srt.d[173]));
	vec4 albTex = texture(sampler2D(image_3[0], samplers[3]), uv * uvScale, mipBias);

	float reflParam = clamp01_nan0(gmax(0.0, uintBitsToFloat(flattened_srt.d[174])));
	float f0 = 0.16 * (reflParam * reflParam);
	float linRough = clamp01_nan0(1.0 - uintBitsToFloat(flattened_srt.d[175]));
	float roughSq = linRough * linRough;

	vec3 alb = vec3(
		clamp01_nan0(gmax(0.0, albTex.x)),
		clamp01_nan0(gmax(0.0, albTex.y)),
		clamp01_nan0(gmax(0.0, albTex.z))
	);
	float albAlpha = albTex.w;

	uint clusterEn     = flattened_srt.d[176];
	uint clusterStride = flattened_srt.d[177];
	float sunMsScale   = uintBitsToFloat(flattened_srt.d[178]);
	float locMsScale0  = uintBitsToFloat(flattened_srt.d[179]);
	float locMsScale1  = uintBitsToFloat(flattened_srt.d[180]);

	vec3 accDiff = vec3(0.0);
	vec3 accSpec = vec3(0.0);

	// Phase 5: Clustered Local Lights Loop (buffers[0..3]).
	if (clusterEn > 0u) {
		float clScaleX = uintBitsToFloat(flattened_srt.d[181]);
		float clScaleY = uintBitsToFloat(flattened_srt.d[182]);
		float clBiasX  = uintBitsToFloat(flattened_srt.d[183]);
		float clBiasY  = uintBitsToFloat(flattened_srt.d[184]);
		float clZMul   = uintBitsToFloat(flattened_srt.d[185]);
		float clZAdd   = uintBitsToFloat(flattened_srt.d[186]);
		uint  clZBits  = flattened_srt.d[187];
		uint  clZShift = flattened_srt.d[188];
		float clZNum   = uintBitsToFloat(flattened_srt.d[189]);
		float clZSub   = uintBitsToFloat(flattened_srt.d[190]);
		uint  clTilesX = flattened_srt.d[191];

		uint tileX = cvtu(fma(clScaleX, gl_FragCoord.x, clBiasX));
		uint tileY = cvtu(fma(gl_FragCoord.y, clScaleY, clBiasY));
		uint tileId = tileX + clTilesX * tileY;
		uint tileWordBase = clusterStride * tileId;

		float zLin = fma(clZNum * clZMul, 1.0 / flushf(gl_FragCoord.z - clZSub), clZAdd);
		uint zHalf = packHalf2x16(vec2(zLin, 0.0)) & 0xffffu;
		uint sh = clZShift & 31u;
		uint bw = min(clZBits & 31u, 32u - sh);
		uint zSlice = bitfieldExtract(zHalf, int(sh), int(bw));

		uint rangePacked = LOAD_U32(0, zSlice * 4u, base0);
		uint lMin = rangePacked & 0xffffu;
		uint lMax = rangePacked >> 16u;

		// Precompute local-light BRDF roughness/view terms.
		float aRough = gmax(uintBitsToFloat(0x3b03126fu), roughSq); // max(0.002, rough^2)
		float a2 = aRough * aRough;
		float ndotv = abs(ndotvRaw) + uintBitsToFloat(0x3727c5acu);
		float visV = sqrt(flushf(fma(ndotv, fma(-ndotv, a2, ndotv), a2)));
		float oneMinusV = 1.0 - ndotv;
		float fV = fma(-(oneMinusV * oneMinusV) * oneMinusV, oneMinusV * oneMinusV, 1.0);
		float rLog = clamp01_nan0(uintBitsToFloat(0x3d638e39u) * log2(flushf(fma(2.0, 1.0 / flushf(a2), -1.0))));
		float diffMix = clamp01_nan0(fma(uintBitsToFloat(0x400ccccdu), rLog, -0.5));
		float diffExpK = gmax(uintBitsToFloat(0x410e6666u), fma(uintBitsToFloat(0x42926666u), rLog, uintBitsToFloat(0xc1a9999au)));
		float diffPoly = fma(rLog, fma(uintBitsToFloat(0x420a0000u), rLog, uintBitsToFloat(0xc26c0000u)), uintBitsToFloat(0x41c40000u));
		float oneMinusF0 = 1.0 - f0;

		const float cMsOff = uintBitsToFloat(0x3f7fe5cau);
		const float cMsMul = uintBitsToFloat(0x3a030000u);
		vec3 msBase = vec3(
			clamp01_nan0(fma(cMsMul, alb.x, cMsOff)) - 1.0,
			clamp01_nan0(fma(cMsMul, alb.y, cMsOff)) - 1.0,
			clamp01_nan0(fma(cMsMul, alb.z, cMsOff)) - 1.0
		);
		vec3 msLoc0 = msBase * locMsScale0;
		vec3 msLoc1 = msBase * locMsScale1;

		uint locKSize   = flattened_srt.d[192];
		uint locKOff    = flattened_srt.d[193];
		uint locKStride = flattened_srt.d[194];
		float locTexSz  = uintBitsToFloat(flattened_srt.d[195]);
		float locInvSz  = uintBitsToFloat(flattened_srt.d[196]);
		int locNegHalfK = -int((locKSize - 1u) >> 1u);

		// Subgroup min/max over non-helper lanes for uniform cluster word iteration.
		uint sgMinWord = subgroupMin(gl_HelperInvocation ? 0xffffffffu : lMin) >> 5u;
		uint sgMaxWord = subgroupMax(gl_HelperInvocation ? 0u : lMax) >> 5u;

		for (uint w = sgMinWord; w <= sgMaxWord; ++w) {
			uint wStart = w << 5u;
			uint wEnd = wStart + 32u;
			uint mask = 0u;
			if (!(wEnd <= lMin) && !(wStart > lMax)) {
				int loBit = clamp(int(lMin) - int(wStart), 0, 31);
				int hiBit = clamp(int(lMax) - int(wStart), 0, 31);
				int cnt = clamp(hiBit - loBit + 1, 0, 32);
				mask = (cnt == 32) ? 0xffffffffu : (((1u << uint(cnt)) - 1u) << uint(loBit));
			}
			uint laneBits = LOAD_U32(1, (tileWordBase + w) * 4u, base1) & mask;
			uint sgBits = subgroupOr(gl_HelperInvocation ? 0u : laneBits);

			while (sgBits != 0u) {
				int bit = findLSB(sgBits);
				sgBits &= ~(1u << uint(bit));
				uint lightIdx = wStart + uint(bit);
				uint lOff = lightIdx << 7u;

				uint flags = LOAD_U32(2, lOff + 32u, base2);
				if (bitfieldExtract(flags, 19, 3) != 0u) continue;

				vec3 lPos = vec3(LOAD_F32(2, lOff + 0u, base2), LOAD_F32(2, lOff + 4u, base2), LOAD_F32(2, lOff + 8u, base2));
				float invRad2 = LOAD_F32(2, lOff + 12u, base2);
				float radiusBias2 = LOAD_F32(2, lOff + 28u, base2);
				vec3 spotDir = vec3(LOAD_F32(2, lOff + 48u, base2), LOAD_F32(2, lOff + 52u, base2), LOAD_F32(2, lOff + 56u, base2));
				float spotScale = LOAD_F32(2, lOff + 36u, base2);
				float spotOff   = LOAD_F32(2, lOff + 40u, base2);

				vec3 toL = lPos - relPos;
				float d2 = fma(toL.z, toL.z, fma(toL.y, toL.y, toL.x * toL.x));
				float invD = inversesqrt(flushf(d2));
				vec3 L = toL * invD;

				float rRatio = invRad2 * d2;
				float winAtten = clamp01_nan0(fma(-rRatio, rRatio, 1.0));
				float invDistAtten = 1.0 / flushf(gmax(uintBitsToFloat(0x38d1b717u), d2 + radiusBias2));
				float spotCos = fma(spotDir.z, L.z, fma(spotDir.y, L.y, spotDir.x * L.x));
				float spotAtten = clamp01_nan0(fma(spotScale, spotCos, spotOff));
				float ndotl = clamp01_nan0(gmax(0.0, fma(L.z, N.z, fma(L.y, N.y, N.x * L.x))));

				float angWin = spotAtten * winAtten;
				float atten = (angWin * angWin) * invDistAtten;
				float attenNdotL = atten * ndotl;

				vec3 lDiff = vec3(0.0);
				vec3 lSpec = vec3(0.0);

				if (0.0 < attenNdotL) {
					vec3 H = normalize(V + L);
					float ndoth = clamp01_nan0(gmax(0.0, fma(H.z, N.z, fma(N.y, H.y, N.x * H.x))));
					float ldoth = clamp01_nan0(fma(H.z, L.z, fma(L.y, H.y, L.x * H.x)));

					float omL = 1.0 - ndotl;
					float omL2 = omL * omL;
					float omH = 1.0 - ldoth;
					float omH2 = omH * omH;
					float omH5 = (omH2 * omH2) * omH;

					float fH = fma(omH5, oneMinusF0, f0);
					float diffTerm = fma(omH5, 1.0, ldoth);
					float diffDelta = fma(-omL2 * fV, omL2 * omL, fV - diffTerm);
					diffTerm = fma(diffDelta, diffMix, diffTerm);
					float ndothAbs = abs(fma(H.z, N.z, fma(N.y, H.y, N.x * H.x))) + uintBitsToFloat(0x3727c5acu);
					diffTerm = fma(ldoth, exp2(-diffExpK * sqrt(flushf(ndothAbs))) * diffPoly, diffTerm);
					diffTerm = gmax(0.0, diffTerm);

					// GGX D * V
					float dDen = fma(ndoth, fma(a2, ndoth, -ndoth), 1.0);
					float visL = sqrt(flushf(fma(ndotl, fma(-ndotl, a2, ndotl), a2)));
					float ggxDV = (0.5 * a2) * (1.0 / flushf((fma(ndotv, visL, visV * ndotl)) * (dDen * dDen)));
					float specBrdf = ggxDV * fH;

					vec3 lCol = vec3(LOAD_F32(2, lOff + 16u, base2), LOAD_F32(2, lOff + 20u, base2), LOAD_F32(2, lOff + 24u, base2));
					float diffMask = ((flags & (1u << 5u)) != 0u) ? attenNdotL : 0.0;
					float specMask = ((flags & (1u << 6u)) != 0u) ? attenNdotL : 0.0;
					lDiff = (lCol * diffMask) * diffTerm;
					lSpec = (lCol * specMask) * specBrdf;
				}

				// Shadow / IES / Cookie modulation (only if bit 8 of flags is set and atten > 0).
				if (((flags & 0x100u) != 0u) && (0.0 < atten)) {
					float shadowMod = 1.0;
					uint auxIdx = LOAD_U32(2, lOff + 44u, base2);
					uint auxOff = auxIdx * 208u;

					// Optional IES profile (bit 4).
					if (((flags & 16u) != 0u) && (0.0 < attenNdotL)) {
						vec3 iesY = vec3(LOAD_F32(2, lOff + 80u, base2), LOAD_F32(2, lOff + 84u, base2), LOAD_F32(2, lOff + 88u, base2));
						vec3 iesX = vec3(LOAD_F32(2, lOff + 64u, base2), LOAD_F32(2, lOff + 68u, base2), LOAD_F32(2, lOff + 72u, base2));
						float ly = fma(iesY.z, L.z, fma(iesY.y, L.y, iesY.x * L.x));
						float lx = fma(iesX.z, L.z, fma(iesX.y, L.y, iesX.x * L.x));
						float phi = fast_atan2_ies(ly, lx) * 0.159155;
						float theta = fma(-0.5, spotCos, 0.5);
						float iesSlice = float(LOAD_U32(3, auxOff + 68u, base3) & 0xffffu);
						shadowMod = textureLod(sampler2DArray(image_4[1], samplers[4]), vec3(phi, theta, iesSlice), 0.0).x;
					}

					// Optional local shadow map PCF (bits 11..12: 1=spot, 2=point cube).
					uint shadType = bitfieldExtract(flags, 11, 2);
					float s00 = LOAD_F32(3, auxOff +  0u, base3), s01 = LOAD_F32(3, auxOff +  4u, base3), s02 = LOAD_F32(3, auxOff +  8u, base3), s03 = LOAD_F32(3, auxOff + 12u, base3);
					float s10 = LOAD_F32(3, auxOff + 16u, base3), s11 = LOAD_F32(3, auxOff + 20u, base3), s12 = LOAD_F32(3, auxOff + 24u, base3), s13 = LOAD_F32(3, auxOff + 28u, base3);
					float s20 = LOAD_F32(3, auxOff + 32u, base3), s21 = LOAD_F32(3, auxOff + 36u, base3), s22 = LOAD_F32(3, auxOff + 40u, base3), s23 = LOAD_F32(3, auxOff + 44u, base3);
					float s30 = LOAD_F32(3, auxOff + 48u, base3), s31 = LOAD_F32(3, auxOff + 52u, base3), s32 = LOAD_F32(3, auxOff + 56u, base3), s33 = LOAD_F32(3, auxOff + 60u, base3);

					if ((shadType != 0u) && (0.0 < attenNdotL)) {
						float fadeScale = LOAD_F32(3, auxOff + 80u, base3);
						float fadeOff   = LOAD_F32(3, auxOff + 84u, base3);
						float shadFade = clamp01_nan0(fma(fadeScale, spotCos, fadeOff));
						float shadFade2 = shadFade * shadFade;
						if (0.0 < shadFade2) {
							float pu, pv, pz;
							uint faceIdx = 0u;
							bool inFrustum = true;
							if (shadType != 2u) {
								float cx = fma(s00, relPos.x, fma(s01, relPos.y, fma(s02, relPos.z, s03)));
								float cy = fma(s10, relPos.x, fma(s11, relPos.y, fma(s12, relPos.z, s13)));
								float cz = fma(s20, relPos.x, fma(s21, relPos.y, fma(s22, relPos.z, s23)));
								float cw = fma(s30, relPos.x, fma(s31, relPos.y, fma(s32, relPos.z, s33)));
								float invW = 1.0 / flushf(cw);
								pu = cx * invW;
								pv = -cy * invW;
								pz = cz * invW;
								inFrustum = (1.0 >= gmax(gmax(fma(-invW, cz, 1.0), abs(pu)), abs(pv)));
							} else {
								vec3 dVec = toL;
								float ax = abs(dVec.x), ay = abs(dVec.y), az = abs(dVec.z);
								bool zDom = (az >= ax) && (az >= ay);
								bool yDom = (ay >= ax);
								float cMA = zDom ? (dVec.z * 2.0) : (yDom ? (dVec.y * 2.0) : (dVec.x * 2.0));
								float cSC = zDom ? ((dVec.z < 0.0) ? -dVec.x : dVec.x) : (yDom ? dVec.x : ((dVec.x < 0.0) ? dVec.z : -dVec.z));
								float cTC = zDom ? -dVec.y : (yDom ? ((dVec.y < 0.0) ? -dVec.z : dVec.z) : -dVec.y);
								float cID = zDom ? ((dVec.z < 0.0) ? 5.0 : 4.0) : (yDom ? ((dVec.y < 0.0) ? 3.0 : 2.0) : ((dVec.x < 0.0) ? 1.0 : 0.0));
								faceIdx = cvtu(cID);
								float halfMA = 0.5 * abs(cMA);
								float invHalfMA = 1.0 / flushf(halfMA);
								pz = invHalfMA * fma(-halfMA, s22, s23);
								pu = -cSC * invHalfMA;
								pv = -cTC * invHalfMA;
							}

							if (localShadBiasEn != 0.0) {
								float bSign = (0.0 < ndotl) ? -localShadBiasVal : localShadBiasVal;
								float p0 = LOAD_F32(3, auxOff + 88u, base3);
								float p1 = LOAD_F32(3, auxOff + 92u, base3);
								float invDz = 1.0 / flushf(pz - p1);
								pz = fma(p0, 1.0 / flushf(fma(p0, invDz, bSign)), p1);
							}

							vec2 atlasScale = vec2(LOAD_F32(3, auxOff + 200u, base3), LOAD_F32(3, auxOff + 204u, base3));
							vec2 atlasOff   = vec2(LOAD_F32(3, auxOff + 96u + (faceIdx << 4u), base3), LOAD_F32(3, auxOff + 100u + (faceIdx << 4u), base3));
							float au = fma(pu, atlasScale.x, atlasOff.x);
							float av = fma(atlasScale.y, pv, atlasOff.y);

							float px = fma(locTexSz, au, -0.5);
							float py = fma(locTexSz, av, -0.5);
							float fx = fract_f32(px);
							float fy = fract_f32(py);
							float startU = fma(locInvSz, float(int(cvti(floor(px))) + locNegHalfK), locInvSz);
							float startV = fma(locInvSz, float(int(cvti(floor(py))) + locNegHalfK), locInvSz);
							float stepUV = 2.0 * locInvSz;
							vec4 bw = vec4(fx * fy, fy * (1.0 - fx), fx * (1.0 - fy), (1.0 - fx) * (1.0 - fy));

							float pcfAcc = 0.0;
							float vCoord = startV;
							uint rowBase = locKOff;
							for (uint y = 0u; y < locKSize; y += 2u) {
								float uCoord = startU;
								for (uint x = 0u; x < locKSize; x += 2u) {
									vec4 g = textureGather(sampler2DShadow(image_24[2], shadow_samplers[1]), vec2(uCoord, vCoord), pz);
									vec2 wTop, wBot;
									loadPcfWeights(s0Addr, rowBase + x, bw, wTop);
									loadPcfWeights(s0Addr, rowBase + x + locKStride, bw, wBot);
									pcfAcc = fma(wBot.y, g.y, fma(wBot.x, g.x, fma(wTop.y, g.z, fma(wTop.x, g.w, pcfAcc))));
									uCoord += stepUV;
								}
								vCoord += stepUV;
								rowBase += (locKStride << 1u);
							}
							float pcfVal = (inFrustum && (0.0 <= shadFade)) ? clamp01_nan0(gmax(0.0, pcfAcc)) : 1.0;
							float shadOpacity = LOAD_F32(3, auxOff + 76u, base3);
							float shadTerm = fma(shadOpacity, pcfVal - 1.0, 1.0) - 1.0;
							shadowMod = fma(shadTerm, shadowMod * shadFade2, shadowMod);
						}
					}

					// Optional cookie / projector texture (bits 9..10 and bit 7).
					float cookieMask = 1.0;
					if (bitfieldExtract(flags, 9, 2) > 0u) {
						float cx = fma(s02, relPos.z, fma(s01, relPos.y, fma(s00, relPos.x, s03)));
						float cy = fma(s12, relPos.z, fma(s11, relPos.y, fma(s10, relPos.x, s13)));
						float cz = fma(s22, relPos.z, fma(s21, relPos.y, fma(s20, relPos.x, s23)));
						float cw = fma(s32, relPos.z, fma(s31, relPos.y, fma(s30, relPos.x, s33)));
						cookieMask = (gmax(gmax(abs(cz), abs(cx)), abs(cy)) > cw) ? 0.0 : 1.0;
						if ((flags & (1u << 7u)) != 0u) {
							float invW = 1.0 / flushf(cw);
							vec4 cRect = vec4(
								LOAD_F32(3, auxOff + 112u, base3), LOAD_F32(3, auxOff + 116u, base3),
								LOAD_F32(3, auxOff + 120u, base3), LOAD_F32(3, auxOff + 124u, base3)
							);
							float cu = fma(0.5, fma(cRect.z * invW, cx, cRect.z), cRect.x);
							float cv = fma(cRect.w, fma(-0.5 * invW, cy, 0.5), cRect.y);
							vec3 cTex = textureLod(sampler2D(image_3[1], samplers[5]), vec2(cu, cv), 0.0).xyz;
							lSpec *= cTex;
							lDiff *= cTex;
						}
					}

					float totalMod = cookieMask * shadowMod;
					lDiff = fma(msLoc1, lDiff, lDiff);
					accSpec = fma(vec3(totalMod), lSpec, accSpec);
					accDiff = fma(vec3(totalMod), lDiff, accDiff);
				} else {
					accDiff = fma(msLoc0, lDiff, accDiff + lDiff);
					accSpec += lSpec;
				}
			}
		}
	}

	// Phase 6: Direct Directional Sun Light + Optional Cloud Shadow.
	if (sunActive) {
		float ndotlRaw = fma(sunDir.z, N.z, fma(sunDir.y, N.y, sunDir.x * N.x));
		vec3 sDiff = vec3(0.0);
		vec3 sSpec = vec3(0.0);

		if (0.0 < ndotlRaw) {
			uint cloudMode = flattened_srt.d[197];
			float cloudAtten = 1.0;
			if (cloudMode == 1u) {
				float c0 = uintBitsToFloat(flattened_srt.d[198]), c1 = uintBitsToFloat(flattened_srt.d[199]);
				float c2 = uintBitsToFloat(flattened_srt.d[200]), c3 = uintBitsToFloat(flattened_srt.d[201]);
				float c4 = uintBitsToFloat(flattened_srt.d[202]), c5 = uintBitsToFloat(flattened_srt.d[203]);
				float px = -sunDir.x * in_param_1.y;
				float pz = sunDir.z * -in_param_1.y;
				vec2 uvA = vec2(fma(c2, fma(c3, px, relPos.x), c0), fma(c2, fma(c3, pz, relPos.z), c1));
				float cl = exp2(c5 * log2(flushf(clamp01_nan0(c4 + textureLod(sampler2D(image_3[2], samplers[6]), uvA, 0.0).x))));
				if (c4 < 1.0) {
					float d0 = uintBitsToFloat(flattened_srt.d[204]), d1 = uintBitsToFloat(flattened_srt.d[205]);
					float d2 = uintBitsToFloat(flattened_srt.d[206]), d3 = uintBitsToFloat(flattened_srt.d[207]);
					float d4 = uintBitsToFloat(flattened_srt.d[208]), d5 = uintBitsToFloat(flattened_srt.d[209]);
					vec2 uvB = vec2(fma(d2, fma(d3, px, relPos.x), d0), fma(d2, fma(d3, pz, relPos.z), d1));
					cl *= exp2(d5 * log2(flushf(clamp01_nan0(d4 + textureLod(sampler2D(image_3[3], samplers[6]), uvB, 0.0).x))));
				}
				float f0c = uintBitsToFloat(flattened_srt.d[210]), f1c = uintBitsToFloat(flattened_srt.d[211]);
				float f2c = uintBitsToFloat(flattened_srt.d[212]), f3c = uintBitsToFloat(flattened_srt.d[213]);
				float distCam = sqrt(flushf(fma(relPos.z, relPos.z, fma(relPos.y, relPos.y, relPos.x * relPos.x))));
				float fade = gmax(clamp01_nan0(fma(f1c, distCam, f0c)), clamp01_nan0(fma(f3c, in_param_1.y, f2c)));
				float fade2 = fade * fade;
				cloudAtten = fma(fade2, -cl, fma(fade, fade, cl));
			} else if (cloudMode == 2u) {
				float c0 = uintBitsToFloat(flattened_srt.d[198]), c1 = uintBitsToFloat(flattened_srt.d[199]);
				float c2 = uintBitsToFloat(flattened_srt.d[200]), c5 = uintBitsToFloat(flattened_srt.d[203]);
				const float eps = uintBitsToFloat(0x358637bdu);
				float denom = !(abs(sunDir.y) < eps) ? sunDir.y : eps;
				float t = (c5 - in_param_1.y) * (1.0 / flushf(denom));
				vec2 uvC = vec2(c2 * (c0 + fma(sunDir.x, t, in_param_1.x)), c2 * (c1 + fma(sunDir.z, t, in_param_1.z)));
				cloudAtten = textureLod(sampler2D(image_3[2], samplers[6]), uvC, 0.0).x;
			}
			float effShadow = cloudAtten * sunShadow;

			// Disc-area sun specular direction clamping.
			float sunCos = uintBitsToFloat(flattened_srt.d[214]);
			float sunSin = uintBitsToFloat(flattened_srt.d[215]);
			vec3 R = fma(-N, vec3(-2.0 * ndotvRaw), -V);
			float rDotSun = fma(sunDir.z, R.z, fma(sunDir.y, R.y, sunDir.x * R.x));
			vec3 Lspec = R;
			if (sunCos > rDotSun) {
				vec3 perp = fma(sunDir, vec3(-rDotSun), R);
				float perpInvLen = inversesqrt(flushf(fma(perp.z, perp.z, fma(perp.y, perp.y, perp.x * perp.x))));
				vec3 clamped = fma(perp, vec3(sunSin * perpInvLen), sunDir * sunCos);
				Lspec = normalize(clamped);
			}

			vec3 Hdiff = normalize(sunDir + V);
			vec3 Hspec = normalize(Lspec + V);
			float ndotl = clamp01_nan0(gmax(0.0, ndotlRaw));
			float ndotlSpec = clamp01_nan0(fma(N.z, Lspec.z, fma(N.y, Lspec.y, Lspec.x * N.x)));
			float ndotv = abs(ndotvRaw) + uintBitsToFloat(0x3727c5acu);
			float ldoth = clamp01_nan0(fma(sunDir.z, Hdiff.z, fma(sunDir.y, Hdiff.y, sunDir.x * Hdiff.x)));
			float ndothDiff = fma(N.z, Hdiff.z, fma(N.y, Hdiff.y, N.x * Hdiff.x));
			float ndothSpec = clamp01_nan0(fma(N.z, Hspec.z, fma(N.y, Hspec.y, N.x * Hspec.x)));
			float ldothSpec = fma(Hspec.z, Lspec.z, fma(Hspec.y, Lspec.y, Lspec.x * Hspec.x));

			float sRough = gmax(uintBitsToFloat(0x3d372dbfu), linRough); // max(0.04472136, linRough)
			float sRough2 = sRough * sRough;
			float a2 = sRough2 * sRough2;

			float visV = sqrt(flushf(fma(ndotv, fma(-ndotv, a2, ndotv), a2)));
			float visL = sqrt(flushf(fma(ndotlSpec, fma(-ndotlSpec, a2, ndotlSpec), a2)));
			float dDen = fma(ndothSpec, fma(ndothSpec, a2, -ndothSpec), 1.0);
			float ggxDV = (0.5 * a2) * (1.0 / flushf((fma(ndotv, visL, visV * ndotlSpec)) * (dDen * dDen)));

			float omSpec = clamp01_nan0(1.0 - ldothSpec);
			float omSpec2 = omSpec * omSpec;
			float fSpec = fma(((1.0 - f0) * omSpec) * omSpec2, omSpec2, f0);
			float specBrdf = ggxDV * fSpec;

			float oneMinusV = 1.0 - ndotv;
			float fV = fma(-(oneMinusV * oneMinusV) * oneMinusV, oneMinusV * oneMinusV, 1.0);
			float omL = 1.0 - ndotl;
			float omL2 = omL * omL;
			float omH = 1.0 - ldoth;
			float omH2 = omH * omH;
			float diffTerm = fma(omH2 * omH2, omH, ldoth);
			float rLog = clamp01_nan0(uintBitsToFloat(0x3d638e39u) * log2(flushf(fma(2.0, 1.0 / flushf(a2), -1.0))));
			float diffMix = clamp01_nan0(fma(uintBitsToFloat(0x400ccccdu), rLog, -0.5));
			float diffExpK = gmax(uintBitsToFloat(0x410e6666u), fma(uintBitsToFloat(0x42926666u), rLog, uintBitsToFloat(0xc1a9999au)));
			float diffPoly = fma(rLog, fma(uintBitsToFloat(0x420a0000u), rLog, uintBitsToFloat(0xc26c0000u)), uintBitsToFloat(0x41c40000u));
			float diffDelta = fma(fV, -(omL2 * omL) * omL2, fV - diffTerm);
			diffTerm = fma(diffDelta, diffMix, diffTerm);
			diffTerm = fma(diffPoly, exp2(-diffExpK * sqrt(flushf(abs(ndothDiff) + uintBitsToFloat(0x3727c5acu)))) * ldoth, diffTerm);
			diffTerm = gmax(0.0, diffTerm);

			vec3 sunRad = sunColor * (ndotl * effShadow);
			sDiff = sunRad * diffTerm;
			sSpec = sunRad * specBrdf;
		}

		const float cMsOff = uintBitsToFloat(0x3f7fe5cau);
		const float cMsMul = uintBitsToFloat(0x3a030000u);
		vec3 msSun = vec3(
			clamp01_nan0(fma(cMsMul, alb.x, cMsOff)) - 1.0,
			clamp01_nan0(fma(cMsMul, alb.y, cMsOff)) - 1.0,
			clamp01_nan0(fma(cMsMul, alb.z, cMsOff)) - 1.0
		);
		accDiff = fma(msSun, sDiff * sunMsScale, accDiff + sDiff);
		accSpec = fma(vec3(sunSpecScale), sSpec, accSpec);
	}

	// Phase 7: 9-band SH indirect diffuse (buffers[4]) + DFG LUT (image_3[4]) + fog + exposure.
	uint shBase = floatBitsToUint(in_param_6.x);
	vec3 sh0 = load_sh_xyz(shBase + 0u, base4);
	vec3 sh1 = load_sh_xyz(shBase + 1u, base4);
	vec3 sh2 = load_sh_xyz(shBase + 2u, base4);
	vec3 sh3 = load_sh_xyz(shBase + 3u, base4);
	vec3 sh4 = load_sh_xyz(shBase + 4u, base4);
	vec3 sh5 = load_sh_xyz(shBase + 5u, base4);
	vec3 sh6 = load_sh_xyz(shBase + 6u, base4);
	vec3 sh7 = load_sh_xyz(shBase + 7u, base4);
	vec3 sh8 = load_sh_xyz(shBase + 8u, base4);

	vec4 dfg = textureLod(sampler2D(image_3[4], samplers[5]), vec2(clamp01_nan0(gmax(0.0, ndotvRaw)), roughSq), 0.0);

	float x2mZ2 = fma(N.z, -N.z, N.x * N.x);
	vec3 shLin = fma(vec3(x2mZ2), sh8, sh0 - sh4);
	shLin = fma(vec3(N.z), sh7 * N.x, shLin);
	shLin = fma(vec3(N.x), sh1, shLin);
	shLin = fma(vec3(N.z), sh3, shLin);
	vec3 shY = fma(fma(vec3(2.0), sh4, sh4), vec3(N.y), sh2);
	shY = fma(sh5, vec3(N.x), shY);
	shY = fma(sh6, vec3(N.z), shY);
	vec3 shAcc = fma(shY, vec3(N.y), shLin);

	float exposure = uintBitsToFloat(flattened_srt.d[216]);
	float shScale  = uintBitsToFloat(flattened_srt.d[217]);
	float specGain = uintBitsToFloat(flattened_srt.d[218]);

	vec3 shIrr = vec3(
		gmax(0.0, shScale * shAcc.x),
		gmax(0.0, shScale * shAcc.y),
		gmax(0.0, shScale * shAcc.z)
	);

	const float cMsOff = uintBitsToFloat(0x3f7fe5cau);
	const float cMsMul = uintBitsToFloat(0x3a030000u);
	vec3 ambMod = vec3(
		clamp01_nan0(fma(cMsMul, alb.x, cMsOff)),
		clamp01_nan0(fma(cMsMul, alb.y, cMsOff)),
		clamp01_nan0(fma(cMsMul, alb.z, cMsOff))
	);

	const float invPi = uintBitsToFloat(0x3ea2f983u);
	float specEnergy = fma(invPi, f0 * ((1.0 / flushf(dfg.x)) - 1.0), invPi);

	vec3 totalDiff = fma(vec3(dfg.z), ambMod * shIrr, accDiff * invPi);
	vec3 litColor = fma(totalDiff, alb, (accSpec * specGain) * specEnergy);

	// Fog blend, premultiplied alpha, exposure, and RTZ FP16 export.
	float alpha = in_param_1.w * clamp01_nan0(albAlpha * alphaFade);
	float fogTrans = 1.0 - in_param_0.w;
	vec3 fogged = fma(vec3(fogTrans), litColor, in_param_0.xyz);
	vec3 finalRGB = (fogged * alpha) * exposure;

	uint pkRG = f32_to_f16_rtz_u16(finalRGB.x) | (f32_to_f16_rtz_u16(finalRGB.y) << 16u);
	uint pkBA = f32_to_f16_rtz_u16(finalRGB.z) | (f32_to_f16_rtz_u16(alpha)      << 16u);

	if (!gl_HelperInvocation) {
		out_mrt_0 = vec4(unpackHalf2x16(pkRG), unpackHalf2x16(pkBA));
	}
}
