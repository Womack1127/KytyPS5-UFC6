#version 460
// Hand-written replacement for Pro full-screen post-FX pixel shader 8c58173ea55386e4
// (5-tap cross edge-aware luminance sharpening in perceptual FP16-bit-space + optional IGN bit-space dithering).
// Replaces 3,222 SPIR-V instructions (630 bitcasts, 214 selects) from spv_8c58173ea55386e4_r1168.spvasm
// with native FP16/FP32 GLSL preserving the exact descriptor interface, float controls, NaN/signed-zero
// semantics, RTZ vs RNE FP16 conversions, and FMA/rounding order.
#extension GL_EXT_samplerless_texture_functions : require
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#extension GL_EXT_shader_explicit_arithmetic_types_int16 : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_spirv_intrinsics : require

layout(early_fragment_tests) in;

// Match translation float controls (spv_8c58173ea55386e4_r1168 lines 18-20):
//   SignedZeroInfNanPreserve 32 (4461, cap 4466)
//   DenormPreserve 16           (4459, cap 4464)
//   SignedZeroInfNanPreserve 16 (4461, cap 4466)
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4464], 4459, 16);
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 16);

// GLSL.std.450 NMin (id 79) and NMax (id 80) for RDNA2 V_MIN/V_MAX NaN semantics.
spirv_instruction(set = "GLSL.std.450", id = 79) float nmin(float a, float b);
spirv_instruction(set = "GLSL.std.450", id = 80) float16_t nmax16(float16_t a, float16_t b);

// Exact descriptor interface of spv_8c58173ea55386e4_r1168.spvasm.
layout(push_constant) uniform BufferResource { uint w[32]; } vsharp;
layout(set = 1, binding = 57, std430) readonly buffer Buf { uint d[]; } buffers[1];
layout(set = 1, binding = 113, scalar) uniform UBuf { uint d[16384]; } uniform_buffers[1];
layout(set = 1, binding = 60) uniform texture2D image_3[1];

layout(location = 0) out vec4 out_mrt_0;

// Flush fp32 denorms to signed zero (matches RDNA2 fp32 denorm-flush before sqrt).
float flushf(float x) {
	uint u = floatBitsToUint(x);
	return uintBitsToFloat((u & 0x7f800000u) == 0u ? (u & 0x80000000u) : u);
}

// V_MIN_F32: +-0 pairs by bit OR (-0 wins), else NMin.
float gmin(float a, float b) {
	uint ua = floatBitsToUint(a), ub = floatBitsToUint(b);
	return ((ua | ub) & 0x7fffffffu) == 0u ? uintBitsToFloat(ua | ub) : nmin(a, b);
}

// V_MAX_F16: +-0 pairs by bit AND (+0 wins), else NMax.
float16_t gmax16(float16_t a, float16_t b) {
	uint16_t ua = float16BitsToUint16(a), ub = float16BitsToUint16(b);
	return ((ua | ub) & uint16_t(0x7fffu)) == uint16_t(0u)
		? uint16BitsToFloat16(ua & ub)
		: nmax16(a, b);
}

// Clamp fp32 to [0, 1] with NaN -> 0.0 (matches V_MAD_MIX*_F16.clamp in spvasm).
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

// V_FRACT_F32 matching translator Fract clamped to <= 0.99999994 (0x3f7fffff).
float fract_f32(float x) {
	float f = fract(x);
	return (f > 0.99999994) ? 0.99999994 : f;
}

// Unpack fp16 to fp32 via unpackHalf2x16.
float f16_to_f32(float16_t x) {
	return unpackHalf2x16(uint(float16BitsToUint16(x))).x;
}

// Round-to-nearest-even fp32 -> fp16 (matches V_CVT_F16_F32 / V_MAD_MIX*_F16 PackHalf2x16).
float16_t f32_to_f16_rne(float x) {
	return uint16BitsToFloat16(uint16_t(packHalf2x16(vec2(x, 0.0)) & 0xffffu));
}

// Round-toward-zero fp32 -> fp16 (bit-identical to translator V_CVT_PKRTZ_F16_F32).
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

float16_t f32_to_f16_rtz(float x) {
	return uint16BitsToFloat16(uint16_t(f32_to_f16_rtz_u16(x)));
}

// V_SQRT_F16 matching translator sqrt(flushf(UnpackHalf2x16(x).x)) rounded to fp16 (x < 0 -> 0xfe00).
float16_t sqrt_f16(float16_t x) {
	float fx = f16_to_f32(x);
	float s = sqrt(flushf(fx));
	uint p = packHalf2x16(vec2(s, 0.0));
	return uint16BitsToFloat16(uint16_t(fx < 0.0 ? 0xfe00u : (p & 0xffffu)));
}

// Signed 16-bit min/max returning low 16 bits.
uint max_i16(uint a, uint b) {
	int sa = int(a << 16u) >> 16;
	int sb = int(b << 16u) >> 16;
	return uint(max(sa, sb)) & 0xffffu;
}

uint min_i16(uint a, uint b) {
	int sa = int(a << 16u) >> 16;
	int sb = int(b << 16u) >> 16;
	return uint(min(sa, sb)) & 0xffffu;
}

// Perceptual forward transfer: FP16 bit-pattern -> [0, 1] -> piecewise quadratic S-curve.
float16_t fwd_curve(float16_t h) {
	uint bits = uint(float16BitsToUint16(gmax16(float16_t(0.0), h)));
	precise float scaled_f = fma(3.15030084e-5, float(bits), -0.0); // 0x38042219 = 1/31743
	float16_t s = f32_to_f16_rne(scaled_f);
	float16_t c = clamp(gmax16(float16_t(0.0), s), float16_t(0.0), float16_t(1.0));
	precise float16_t c2 = c * c;
	precise float16_t lo = float16_t(2.0) * c2;
	precise float16_t hi_fma = fma(float16_t(4.0), c, -lo);
	precise float16_t hi = float16_t(-1.0) + hi_fma;
	return (f16_to_f32(s) > 0.5) ? hi : lo;
}

// Rec.709 luminance in exact translator FP16+FP32 order.
float tap_luma(float16_t r, float16_t g, float16_t b) {
	const float16_t kG = uint16BitsToFloat16(uint16_t(0x39b9u)); // 0.715332031
	const float16_t kR = uint16BitsToFloat16(uint16_t(0x32ceu)); // 0.212646484
	const float kB = unpackHalf2x16(0x2c9fu).x;                  // 0.0722045898
	precise float16_t g_term = kG * g;
	precise float16_t rg = fma(kR, r, g_term);
	precise float luma = fma(kB, f16_to_f32(b), f16_to_f32(rg));
	return luma;
}

// Inverse piecewise quadratic S-curve: x <= 0.5 -> sqrt(0.5*x), else 1 - sqrt(0.5)*sqrt(1 - x).
float16_t inv_curve(float16_t raw_x) {
	const float16_t kNegInvSqrt2 = uint16BitsToFloat16(uint16_t(0xb9a8u)); // -0.70703125
	float16_t c = clamp(gmax16(float16_t(0.0), raw_x), float16_t(0.0), float16_t(1.0));
	bool gt_half = f16_to_f32(raw_x) > 0.5;
	precise float16_t lo_arg = float16_t(0.5) * c;
	precise float16_t hi_arg = float16_t(1.0) - c;
	float16_t sq = sqrt_f16(gt_half ? hi_arg : lo_arg);
	precise float16_t hi_val = fma(kNegInvSqrt2, sq, float16_t(1.0));
	return gt_half ? hi_val : sq;
}

// Edge weight: clamp(1.0 - 12.0 * abs(diff), 0.0, 1.0) rounded to fp16.
float16_t edge_weight(float diff) {
	precise float w_f = fma(-12.0, abs(diff), 1.0);
	return f32_to_f16_rne(clamp01_nan0(w_f));
}

void main() {
	const uint ubo_base = (vsharp.w[0] & 0xffu) >> 2u;

	const uint ix = cvti(gl_FragCoord.x) & 0xffffu;
	const uint iy = cvti(gl_FragCoord.y) & 0xffffu;
	const uint max_x = uniform_buffers[0].d[ubo_base + 8u];
	const uint max_y = uniform_buffers[0].d[ubo_base + 9u];

	const uint xm1 = max_i16(0u, (ix + 0xffffu) & 0xffffu);
	const uint ym1 = max_i16(0u, (iy + 0xffffu) & 0xffffu);
	const uint xp1 = min_i16(max_x, (ix + 1u) & 0xffffu);
	const uint yp1 = min_i16(max_y, (iy + 1u) & 0xffffu);

	// 5-tap '+' cross loads (RDNA2 order: left, up, center, right, down).
	vec3 t_left   = texelFetch(image_3[0], ivec2(int(xm1), int(iy)), 0).rgb;
	vec3 t_up     = texelFetch(image_3[0], ivec2(int(ix),  int(ym1)), 0).rgb;
	vec3 t_center = texelFetch(image_3[0], ivec2(int(ix),  int(iy)),  0).rgb;
	vec3 t_right  = texelFetch(image_3[0], ivec2(int(xp1), int(iy)),  0).rgb;
	vec3 t_down   = texelFetch(image_3[0], ivec2(int(ix),  int(yp1)), 0).rgb;

	// Convert taps to FP16 matching exact RDNA2 RNE vs RTZ per channel, then apply forward curve.
	float16_t l_r = fwd_curve(f32_to_f16_rne(t_left.r));
	float16_t l_g = fwd_curve(f32_to_f16_rtz(t_left.g));
	float16_t l_b = fwd_curve(f32_to_f16_rtz(t_left.b));

	float16_t u_r = fwd_curve(f32_to_f16_rne(t_up.r));
	float16_t u_g = fwd_curve(f32_to_f16_rtz(t_up.g));
	float16_t u_b = fwd_curve(f32_to_f16_rtz(t_up.b));

	float16_t c_r = fwd_curve(f32_to_f16_rtz(t_center.r));
	float16_t c_g = fwd_curve(f32_to_f16_rne(t_center.g));
	float16_t c_b = fwd_curve(f32_to_f16_rtz(t_center.b));

	float16_t r_r = fwd_curve(f32_to_f16_rne(t_right.r));
	float16_t r_g = fwd_curve(f32_to_f16_rtz(t_right.g));
	float16_t r_b = fwd_curve(f32_to_f16_rtz(t_right.b));

	float16_t d_r = fwd_curve(f32_to_f16_rne(t_down.r));
	float16_t d_g = fwd_curve(f32_to_f16_rtz(t_down.g));
	float16_t d_b = fwd_curve(f32_to_f16_rtz(t_down.b));

	// Per-tap Rec.709 luminance.
	float lum_left   = tap_luma(l_r, l_g, l_b);
	float lum_center = tap_luma(c_r, c_g, c_b);
	float lum_up     = tap_luma(u_r, u_g, u_b);
	float lum_right  = tap_luma(r_r, r_g, r_b);
	float lum_down   = tap_luma(d_r, d_g, d_b);

	// Center Rec.709 chroma (Cr, Cb) in exact FP16 packed FMA order.
	const float16_t kCrG = uint16BitsToFloat16(uint16_t(0xb744u)); // -0.454101562
	const float16_t kCbG = uint16BitsToFloat16(uint16_t(0xb62bu)); // -0.385498047
	const float16_t kCrR = uint16BitsToFloat16(uint16_t(0x3800u)); //  0.5
	const float16_t kCbR = uint16BitsToFloat16(uint16_t(0xaf55u)); // -0.114562988
	const float16_t kCrB = uint16BitsToFloat16(uint16_t(0xa9deu)); // -0.0458374023
	const float16_t kCbB = uint16BitsToFloat16(uint16_t(0x3800u)); //  0.5

	precise float16_t cr_0 = kCrG * c_g;
	precise float16_t cr_1 = fma(kCrR, c_r, cr_0);
	precise float16_t cr   = fma(kCrB, c_b, cr_1);

	precise float16_t cb_0 = kCbG * c_g;
	precise float16_t cb_1 = fma(kCbR, c_r, cb_0);
	precise float16_t cb   = fma(kCbB, c_b, cb_1);

	// Pairwise edge-aware weights (horizontal: left*right, vertical: up*down).
	float16_t w_left  = edge_weight(lum_left  - lum_center);
	float16_t w_up    = edge_weight(lum_up    - lum_center);
	float16_t w_right = edge_weight(lum_right - lum_center);
	float16_t w_down  = edge_weight(lum_down  - lum_center);

	const float16_t kQuarter = uint16BitsToFloat16(uint16_t(0x3400u)); // 0.25
	precise float16_t wh_prod = w_right * w_left;
	precise float16_t wh      = kQuarter * wh_prod;
	precise float16_t wv_prod = w_down * w_up;
	precise float16_t wv      = kQuarter * wv_prod;
	precise float16_t w_sum   = wv + wh;
	precise float16_t w_center = float16_t(2.0) * w_sum;

	// Weighted Laplacian in exact FP32 FMA order (lines 195, 201-206).
	precise float neg_ud = (-lum_down) + (-lum_up);
	precise float lap0 = fma(lum_center, f16_to_f32(w_center), -0.0);
	precise float lap1 = fma(-lum_right, f16_to_f32(wh), lap0);
	precise float lap2 = fma(-lum_left,  f16_to_f32(wh), lap1);
	precise float lap  = fma(f16_to_f32(wv), neg_ud, lap2);

	float sharpness = unpackHalf2x16(uniform_buffers[0].d[ubo_base + 10u] & 0xffffu).x;
	precise float y_sharp_f = fma(sharpness, lap, lum_center);
	float16_t y_sharp = f32_to_f16_rne(clamp01_nan0(y_sharp_f));

	// YCbCr -> RGB in exact FP16 FMA order (lines 207-209).
	const float16_t kGCb = uint16BitsToFloat16(uint16_t(0xb1ffu)); // -0.18737793
	const float16_t kBCb = uint16BitsToFloat16(uint16_t(0x3f6cu)); //  1.85546875
	const float16_t kRCr = uint16BitsToFloat16(uint16_t(0x3e4du)); //  1.57519531
	const float16_t kGCr = uint16BitsToFloat16(uint16_t(0xb77du)); // -0.468017578

	precise float16_t g_mid = fma(kGCb, cb, y_sharp);
	precise float16_t b_out = fma(kBCb, cb, y_sharp);
	precise float16_t r_out = fma(kRCr, cr, y_sharp);
	precise float16_t g_out = fma(kGCr, cr, g_mid);

	// Inverse perceptual curve -> [0, 31743] -> FP16 bit-pattern.
	float16_t inv_g = clamp(gmax16(float16_t(0.0), inv_curve(g_out)), float16_t(0.0), float16_t(1.0));
	float16_t inv_r = clamp(gmax16(float16_t(0.0), inv_curve(r_out)), float16_t(0.0), float16_t(1.0));
	float16_t inv_b = clamp(gmax16(float16_t(0.0), inv_curve(b_out)), float16_t(0.0), float16_t(1.0));

	precise float g_bits_f = fma(31743.0, f16_to_f32(inv_g), -0.0);
	precise float r_bits_f = fma(31743.0, f16_to_f32(inv_r), -0.0);
	precise float b_bits_f = fma(31743.0, f16_to_f32(inv_b), -0.0);

	uint r_u16 = cvtu(r_bits_f) & 0xffffu;
	uint g_u16 = cvtu(g_bits_f) & 0xffffu;
	uint b_u16 = cvtu(b_bits_f) & 0xffffu;

	// Optional IGN bit-space dithering (dither_flags != 0).
	uint dither_flags = uniform_buffers[0].d[ubo_base + 4u];
	if (dither_flags != 0u) {
		float r_f = unpackHalf2x16(r_u16).x;
		float g_f = unpackHalf2x16(g_u16).x;
		float b_f = unpackHalf2x16(b_u16).x;

		float seed = uintBitsToFloat(uniform_buffers[0].d[ubo_base + 5u]);
		bool mode_10bit = (dither_flags & 2u) == 2u;
		float scale_rg = mode_10bit ? 131072.0 : 8192.0; // S_BREV_B32(18) = 0x48000000
		float scale_b  = mode_10bit ? 262144.0 : 8192.0; // 0x48800000

		precise float ign_x = fma(0.0671105608, gl_FragCoord.x, seed);
		precise float ign_base = fma(gl_FragCoord.y, 0.00583714992, ign_x);

		precise float ng_in = 52.9829178 * fract_f32(ign_base);
		precise float nr_in = 52.9829178 * fract_f32(0.251941085 + ign_base);
		precise float nb_in = 52.9829178 * fract_f32(0.168853834 + ign_base);

		precise float ng = scale_rg * (-0.5 + fract_f32(ng_in));
		precise float nr = scale_rg * (-0.5 + fract_f32(nr_in));
		precise float nb = scale_b  * (-0.5 + fract_f32(nb_in));

		uint ug = cvti(ng) + floatBitsToUint(g_f);
		uint ur = floatBitsToUint(r_f) + cvti(nr);
		uint ub = cvti(nb) + floatBitsToUint(b_f);

		int ig = int(ug), ir = int(ur), ib = int(ub);
		float fg = gmin(65504.0, uintBitsToFloat(uint(max(-ig, ig))));
		float fr = gmin(65504.0, uintBitsToFloat(uint(max(-ir, ir))));
		float fb = gmin(65504.0, uintBitsToFloat(uint(max(-ib, ib))));

		r_u16 = f32_to_f16_rtz_u16(fr);
		g_u16 = f32_to_f16_rtz_u16(fg);
		b_u16 = packHalf2x16(vec2(fb, 0.0)) & 0xffffu;
	}

	// Compressed FP16 export to MRT0 (alpha = 0.0).
	vec2 rg_out = unpackHalf2x16(r_u16 | (g_u16 << 16u));
	vec2 ba_out = unpackHalf2x16(b_u16);
	out_mrt_0 = vec4(rg_out.x, rg_out.y, ba_out.x, ba_out.y);
}
