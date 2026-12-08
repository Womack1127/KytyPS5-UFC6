#version 460
// Hand-written native GLSL 460 replacement for PS5 Pro fight pixel shader ec873fd17a27ea9e
// (Flipbook normal-mapped & 3-basis radiosity-normal-mapped particle shader with cubemap
// reflection, wrap-diffuse directional light, fog blend, premultiplied alpha, and exposure).
// Replaces 1,199 SPIR-V instructions (236 bitcasts) from spv_ec873fd17a27ea9e_r773.spvasm
// with native FP32 GLSL preserving exact descriptor interface, float controls, EarlyFragmentTests,
// NaN/signed-zero semantics, cubemap face/UV projection, and RTZ FP16 export packing.
#extension GL_EXT_spirv_intrinsics : require

layout(early_fragment_tests) in;

// Match translation float controls (spv_ec873fd17a27ea9e_r773 line 14):
//   SignedZeroInfNanPreserve 32 (4461, cap 4466)
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);

// GLSL.std.450 NMax (id 80) for RDNA2 V_MAX_F32 NaN semantics.
spirv_instruction(set = "GLSL.std.450", id = 80) float nmax(float a, float b);

// Exact descriptor interface of spv_ec873fd17a27ea9e_r773.spvasm.
layout(set = 1, binding = 60) uniform texture2D image_3[4];
layout(set = 1, binding = 61) uniform texture2DArray image_4[1];
layout(set = 1, binding = 106) uniform sampler samplers[1];
layout(set = 1, binding = 110, std430) buffer FlattenedSrt { uint d[]; } flattened_srt;

// Exact stage inputs / outputs (spv_ec873fd17a27ea9e_r773 lines 37-50).
layout(location = 0)  in vec4 in_param_0;  // xyz: fog color, w: fog opacity
layout(location = 1)  in vec4 in_param_1;  // xyz: world pos, w: alpha scale 0
layout(location = 2)  in vec4 in_param_2;  // xyz: albedo tint, w: flipbook phase
layout(location = 3)  in vec4 in_param_3;  // xyz: RNM basis 0 linear RGB, w: env reflection weight
layout(location = 4)  in vec4 in_param_4;  // xyz: RNM basis 1 linear RGB, w: dir light intensity
layout(location = 5)  in vec4 in_param_5;  // xyz: RNM basis 2 linear RGB, w: wrap diffuse factor
layout(location = 6)  in vec4 in_param_6;  // xyz: RNM basis 0 quadratic RGB, w: alpha scale 1
layout(location = 7)  in vec4 in_param_7;  // xyz: RNM basis 1 quadratic RGB, w: UV.x
layout(location = 8)  in vec4 in_param_8;  // xyz: RNM basis 2 quadratic RGB, w: UV.y
layout(location = 9)  in vec4 in_param_9;  // w: TBN row 2 (or col) z-basis component
layout(location = 10) in vec4 in_param_10; // TBN matrix components
layout(location = 11) in vec4 in_param_11; // TBN matrix components

layout(location = 0) out vec4 out_mrt_0;

// Flush fp32 denorms to signed zero (matches RDNA2 denorm flush before rcp/sqrt/rsq/log2).
float flushf(float x) {
	uint u = floatBitsToUint(x);
	return uintBitsToFloat((u & 0x7f800000u) == 0u ? (u & 0x80000000u) : u);
}

// V_MAX_F32: +-0 pairs by bit AND (+0 wins), else NMax.
float gmax(float a, float b) {
	uint ua = floatBitsToUint(a), ub = floatBitsToUint(b);
	return ((ua | ub) & 0x7fffffffu) == 0u ? uintBitsToFloat(ua & ub) : nmax(a, b);
}

// Clamp fp32 to [0, 1] with NaN -> 0.0 (matches .clamp modifier in spvasm).
float clamp01_nan0(float x) {
	return isnan(x) ? 0.0 : clamp(x, 0.0, 1.0);
}

// V_FRACT_F32 matching translator Fract clamped to <= 0.99999994 (0x3f7fffff).
float fract_f32(float x) {
	float f = fract(x);
	return (f > 0.99999994) ? 0.99999994 : f;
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

void main() {
	// Load constants from flattened_srt (exact word indices 44..57).
	float gridCols  = uintBitsToFloat(flattened_srt.d[44]);
	float gridRows  = uintBitsToFloat(flattened_srt.d[45]);
	vec3  camPos    = vec3(
		uintBitsToFloat(flattened_srt.d[46]),
		uintBitsToFloat(flattened_srt.d[47]),
		uintBitsToFloat(flattened_srt.d[48])
	);
	float mipBias   = uintBitsToFloat(flattened_srt.d[49]);
	float envPow    = uintBitsToFloat(flattened_srt.d[50]);
	vec3  dirColor  = vec3(
		uintBitsToFloat(flattened_srt.d[51]),
		uintBitsToFloat(flattened_srt.d[52]),
		uintBitsToFloat(flattened_srt.d[53])
	);

	// Flipbook frame UV calculation (current frame uv0 and next frame uv1 + blend factor).
	float cols = gmax(1.0, gridCols);
	float rows = gmax(1.0, gridRows);
	float invCols = 1.0 / flushf(cols);
	float invRows = 1.0 / flushf(rows);
	float totalFrames = cols * rows;

	float phase = fract_f32(in_param_2.w);
	float frameF = fma(phase, totalFrames, uintBitsToFloat(0x3727c5acu)); // +1e-5f
	float frame0 = floor(frameF);
	float blend  = fract_f32(frameF);

	float uvScaleX = in_param_7.w * invCols;
	float uvScaleY = in_param_8.w * invRows;

	// Frame 0 UV (uv0)
	float row0F = frame0 * invCols;
	float col0  = fma(-cols, trunc(row0F), frame0);
	float uv0_u = fma(invCols, col0, uvScaleX);
	float uv0_v = fma(floor(row0F), invRows, uvScaleY);

	// Frame 1 UV (uv1), wrapping to 0 when frame0 + 1 >= totalFrames (NGE = !(>=))
	float frame1Raw = 1.0 + frame0;
	float frame1 = !(frame1Raw >= totalFrames) ? frame1Raw : 0.0;
	float row1F = frame1 * invCols;
	float col1  = fma(-cols, trunc(row1F), frame1);
	float uv1_u = fma(invCols, col1, uvScaleX);
	float uv1_v = fma(floor(row1F), invRows, uvScaleY);

	vec2 uv0 = vec2(uv0_u, uv0_v);
	vec2 uv1 = vec2(uv1_u, uv1_v);

	// Normalized view vector V = normalize(camPos - worldPos).
	vec3 toCam = camPos - in_param_1.xyz;
	float toCamLen2 = fma(toCam.z, toCam.z, fma(toCam.y, toCam.y, toCam.x * toCam.x));
	float invToCamLen = inversesqrt(flushf(toCamLen2));
	vec3 V = toCam * invToCamLen;

	// Sample flipbook normal maps for frame 0 (image_3[0]) and frame 1 (image_3[1]).
	vec4 nSamp0 = texture(sampler2D(image_3[0], samplers[0]), uv0, mipBias);
	vec4 nSamp1 = texture(sampler2D(image_3[1], samplers[0]), uv1, mipBias);

	vec3 dirLightDir = vec3(
		uintBitsToFloat(flattened_srt.d[54]),
		uintBitsToFloat(flattened_srt.d[55]),
		uintBitsToFloat(flattened_srt.d[56])
	);

	// Unpack BC5/DXT5nm normal maps: nx = 2*(R*A) - 1, ny = 2*G - 1, nz = sqrt(sat(1 - nx^2 - ny^2)).
	float n0x = fma(2.0, nSamp0.x * nSamp0.w, -1.0);
	float n0y = fma(2.0, nSamp0.y, -1.0);
	float n0z = sqrt(flushf(clamp01_nan0(1.0 - fma(n0y, n0y, n0x * n0x))));

	float n1x = fma(2.0, nSamp1.x * nSamp1.w, -1.0);
	float n1y = fma(2.0, nSamp1.y, -1.0);
	float n1z = sqrt(flushf(clamp01_nan0(1.0 - fma(n1y, n1y, n1x * n1x))));

	// Blend tangent-space normal between frame 0 and frame 1.
	float nx = fma(n1x - n0x, blend, n0x);
	float ny = fma(n1y - n0y, blend, n0y);
	float nz = fma(n1z - n0z, blend, n0z);

	// Transform tangent-space normal into two world-space bases (reflection normal Nrefl and light normal Nlight).
	// Basis A (for reflection): uses (ny, nx, nz) with TBN columns in in_param_10, in_param_11, in_param_9.w.
	float nr_x = fma(in_param_10.z, nz, fma(nx, in_param_10.y, in_param_10.x * ny));
	float nr_y = fma(in_param_11.z, nz, fma(nx, in_param_11.y, in_param_11.x * ny));
	float nr_z = fma(nz, in_param_11.w, fma(nx, in_param_10.w, in_param_9.w * ny));
	float nrLen2 = fma(nr_z, nr_z, fma(nr_y, nr_y, nr_x * nr_x));
	float invNrLen = inversesqrt(flushf(nrLen2));
	vec3 Nrefl = vec3(nr_x, nr_y, nr_z) * invNrLen;

	// Basis B (for directional wrap-diffuse light): uses (nx, ny, nz) with transposed T/B.
	float nl_x = fma(ny, in_param_10.y, fma(nx, in_param_10.x, in_param_10.z * nz));
	float nl_y = fma(ny, in_param_11.y, fma(in_param_11.x, nx, in_param_11.z * nz));
	float nl_z = fma(ny, in_param_10.w, fma(nx, in_param_9.w, in_param_11.w * nz));
	float nlLen2 = fma(nl_z, nl_z, fma(nl_y, nl_y, nl_x * nl_x));
	float invNlLen = inversesqrt(flushf(nlLen2));

	// 3-basis Radiosity Normal Mapping (HL2 basis: +-sqrt(1/2), 1/sqrt(6), 1/sqrt(3), -sqrt(2/3)).
	const float c_invSqrt6  = uintBitsToFloat(0x3ed105eau); //  0.408248246
	const float c_nInvSqrt2 = uintBitsToFloat(0xbf350511u); // -0.707108557
	const float c_invSqrt3  = uintBitsToFloat(0x3f13cd3fu); //  0.577350557
	const float c_invSqrt2  = uintBitsToFloat(0x3f350511u); //  0.707108557
	const float c_nSqrt2o3  = uintBitsToFloat(0xbf510625u); // -0.816500008

	float ny_c = c_invSqrt6 * ny;
	float w0 = gmax(0.0, fma(nz, c_invSqrt3, fma(nx, c_nInvSqrt2, ny_c)));
	float w1 = gmax(0.0, fma(nx, c_invSqrt2, fma(nz, c_invSqrt3, ny_c)));
	float w2 = gmax(0.0, fma(ny, c_nSqrt2o3, c_invSqrt3 * nz));

	float w0_sq = w0 * w0;
	float w1_sq = w1 * w1;
	float w2_sq = w2 * w2;

	// Accumulate linear + quadratic RNM irradiance for RGB.
	float irrR = fma(w2_sq, in_param_8.x, fma(w1_sq, in_param_7.x, fma(w0_sq, in_param_6.x,
	             fma(w2, in_param_5.x, fma(w1, in_param_4.x, in_param_3.x * w0)))));
	float irrG = fma(in_param_8.y, w2_sq, fma(w1_sq, in_param_7.y, fma(w0_sq, in_param_6.y,
	             fma(w2, in_param_5.y, fma(w1, in_param_4.y, in_param_3.y * w0)))));
	float irrB = fma(in_param_8.z, w2_sq, fma(w1_sq, in_param_7.z, fma(w0_sq, in_param_6.z,
	             fma(w2, in_param_5.z, fma(w1, in_param_4.z, in_param_3.z * w0)))));

	// Reflection vector R = -V + 2 * dot(V, Nrefl) * Nrefl (note omod(1) = *2.0 on -dot(V, Nrefl)).
	float ndotv = fma(V.y, Nrefl.y, V.x * Nrefl.x);
	float neg2NdotV = fma(-V.z, Nrefl.z, -ndotv) * 2.0;
	float rx = fma(-Nrefl.x, neg2NdotV, -V.x);
	float ry = fma(-Nrefl.y, neg2NdotV, -V.y);
	float rz = fma(-Nrefl.z, neg2NdotV, -V.z);

	// RDNA2 cubemap projection (V_CUBEMA, V_CUBESC, V_CUBETC, V_CUBEID) into 2D array face.
	float ax = abs(rx), ay = abs(ry), az = abs(rz);
	bool zDom = (az >= ax) && (az >= ay);
	bool yDom = (ay >= ax);

	float cubeMA = zDom ? (rz * 2.0) : (yDom ? (ry * 2.0) : (rx * 2.0));
	float cubeSC = zDom ? ((rz < 0.0) ? -rx : rx)
	                    : (yDom ? rx : ((rx < 0.0) ? rz : -rz));
	float cubeTC = zDom ? -ry
	                    : (yDom ? ((ry < 0.0) ? -rz : rz) : -ry);
	float cubeID = zDom ? ((rz < 0.0) ? 5.0 : 4.0)
	                    : (yDom ? ((ry < 0.0) ? 3.0 : 2.0) : ((rx < 0.0) ? 1.0 : 0.0));

	float invMA = 1.0 / flushf(abs(cubeMA));
	float cubeU = fma(cubeSC, invMA, 1.5) - 1.0;
	float cubeV = fma(cubeTC, invMA, 1.5) - 1.0;
	uint faceU = uint(cubeID);
	float cubeLayer = float(faceU - ((faceU >> 3u) << 1u));

	// Sample flipbook albedo maps (image_3[2] = frame 1, image_3[3] = frame 0) and env cubemap array (image_4[0]).
	vec4 alb1 = texture(sampler2D(image_3[2], samplers[0]), uv1, mipBias);
	vec4 alb0 = texture(sampler2D(image_3[3], samplers[0]), uv0, mipBias);
	vec3 envRaw = texture(sampler2DArray(image_4[0], samplers[0]), vec3(cubeU, cubeV, cubeLayer), mipBias).xyz;

	// Directional wrap-diffuse light contribution.
	float nDotL = clamp01_nan0(invNlLen * fma(dirLightDir.z, nl_z, fma(dirLightDir.y, nl_y, dirLightDir.x * nl_x)));
	float wrap = in_param_5.w;
	float wrapDenom = 1.0 + wrap;
	float invWrapDenomSq = 1.0 / flushf(wrapDenom * wrapDenom);
	float diffAtten = clamp01_nan0(invWrapDenomSq * (wrap + nDotL));

	vec3 dirScaled = dirColor * in_param_4.w;
	const float invPi = uintBitsToFloat(0x3ea2f983u); // 1/pi
	float lightR = fma(dirScaled.x * diffAtten, invPi, irrR);
	float lightG = fma(dirScaled.y * diffAtten, invPi, irrG);
	float lightB = fma(dirScaled.z * diffAtten, invPi, irrB);

	// Blend flipbook albedo frames and apply env reflection pow(abs(env), envPow).
	vec4 alb = vec4(
		fma(alb1.x - alb0.x, blend, alb0.x),
		fma(alb1.y - alb0.y, blend, alb0.y),
		fma(alb1.z - alb0.z, blend, alb0.z),
		fma(blend, alb1.w - alb0.w, alb0.w)
	);

	float envR = exp2(envPow * log2(flushf(abs(envRaw.x))));
	float envG = exp2(envPow * log2(flushf(abs(envRaw.y))));
	float envB = exp2(envPow * log2(flushf(abs(envRaw.z))));

	float envW = in_param_3.w;
	float surfR = fma(alb.x, in_param_2.x, envR * envW);
	float surfG = fma(alb.y, in_param_2.y, envG * envW);
	float surfB = fma(alb.z, in_param_2.z, envB * envW);

	// Lit color, fog blend, premultiplied alpha, and exposure.
	float litR = surfR * lightR;
	float litG = surfG * lightG;
	float litB = surfB * lightB;

	float alpha = in_param_6.w * clamp01_nan0(in_param_1.w * alb.w);
	float fogTrans = 1.0 - in_param_0.w;

	float foggedR = fma(litR, fogTrans, in_param_0.x);
	float foggedG = fma(litG, fogTrans, in_param_0.y);
	float foggedB = fma(fogTrans, litB, in_param_0.z);

	float exposure = uintBitsToFloat(flattened_srt.d[57]);
	float finalR = exposure * (alpha * foggedR);
	float finalG = exposure * (alpha * foggedG);
	float finalB = exposure * (alpha * foggedB);

	// Match RDNA2 V_CVT_PKRTZ_F16_F32 compressed MRT0 export.
	uint pkRG = f32_to_f16_rtz_u16(finalR) | (f32_to_f16_rtz_u16(finalG) << 16u);
	uint pkBA = f32_to_f16_rtz_u16(finalB) | (f32_to_f16_rtz_u16(alpha)  << 16u);

	if (!gl_HelperInvocation) {
		out_mrt_0 = vec4(unpackHalf2x16(pkRG), unpackHalf2x16(pkBA));
	}
}
