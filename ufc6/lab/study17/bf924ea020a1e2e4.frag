#version 460
// Hand-written replacement for Pro full-screen post-FX pixel shader bf924ea020a1e2e4
// (atmospheric height/distance fog + panoramic sky-fog lookup + optional IGN bit-space dithering).
// Replaces 1,912 SPIR-V instructions (212 bitcasts, 107 selects, ~70 redundant UBO offset reloads)
// from spv_bf924ea020a1e2e4_r932.spvasm with clean native FP32 GLSL preserving the exact descriptor
// interface, float controls, NaN/signed-zero semantics, RTZ export, and FMA order.
#extension GL_EXT_samplerless_texture_functions : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_spirv_intrinsics : require

layout(early_fragment_tests) in;

// Match translation float controls (spv_bf924ea020a1e2e4_r932 line 14):
//   SignedZeroInfNanPreserve 32 (4461, cap 4466)
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);

// GLSL.std.450 NMin (id 79) and NMax (id 80) for RDNA2 V_MIN/V_MAX NaN semantics.
spirv_instruction(set = "GLSL.std.450", id = 79) float nmin(float a, float b);
spirv_instruction(set = "GLSL.std.450", id = 80) float nmax(float a, float b);

// Exact descriptor interface of spv_bf924ea020a1e2e4_r932.spvasm.
layout(push_constant) uniform BufferResource { uint w[32]; } vsharp;
layout(set = 1, binding = 57, std430) readonly buffer Buf { uint d[]; } buffers[1];
layout(set = 1, binding = 113, scalar) uniform UBuf { uint d[16384]; } uniform_buffers[1];
layout(set = 1, binding = 60) uniform texture2D image_3[3];
layout(set = 1, binding = 106) uniform sampler samplers[2];

layout(location = 0) out vec4 out_mrt_0;

// Flush fp32 denorms to signed zero (matches RDNA2 fp32 denorm-flush before rcp/rsq/sqrt).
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

// Clamp fp32 to [0, 1] with NaN -> 0.0 (matches .clamp modifier in spvasm).
float clamp01_nan0(float x) {
	return isnan(x) ? 0.0 : clamp(x, 0.0, 1.0);
}

// V_FRACT_F32 matching translator Fract clamped to <= 0.99999994 (0x3f7fffff).
float fract_f32(float x) {
	float f = fract(x);
	return (f > 0.99999994) ? 0.99999994 : f;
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

uint ubo_u(uint base, uint idx) { return uniform_buffers[0].d[base + idx]; }
float ubo_f(uint base, uint idx) { return uintBitsToFloat(uniform_buffers[0].d[base + idx]); }

void main() {
	const uint ubo_base = (vsharp.w[0] & 0xffu) >> 2u;

	const float fx = gl_FragCoord.x;
	const float fy = gl_FragCoord.y;

	// Depth load coordinate with optional horizontal shift (ubo[143] = s51).
	uint uy = cvtu(fy);
	uint s36_u = ubo_u(ubo_base, 70u); // offset 280
	uint s51_u = ubo_u(ubo_base, 143u); // offset 544 + 28
	uint ix_depth = cvti(fx) << (s51_u & 31u);
	uint iy_depth = cvti(fy);
	float depth = texelFetch(image_3[0], ivec2(int(ix_depth), int(iy_depth)), 0).x;

	// Screen NDC coordinates (with optional interlaced/checkerboard X jitter from ubo[70]).
	precise float uv_y = ubo_f(ubo_base, 141u) * fy; // s49
	precise float uv_x0 = ubo_f(ubo_base, 140u) * fx; // s48
	precise float ndc_y = fma(2.0, uv_y, -1.0); // v4

	float jitter_bit = float((s36_u + uy) & 1u);
	precise float jitter = -0.5 + jitter_bit;
	precise float uv_x = fma(uintBitsToFloat(s36_u), jitter, uv_x0);
	precise float ndc_x = fma(2.0, uv_x, -1.0); // v5

	// Ray direction via inverse view-projection matrix (offset 464 = dwords 116..131, s20..s35).
	precise float ray_w0 = fma(-ndc_y, ubo_f(ubo_base, 129u), ubo_f(ubo_base, 131u));
	precise float ray_x0 = fma(-ndc_y, ubo_f(ubo_base, 117u), ubo_f(ubo_base, 119u));
	precise float ray_y0 = fma(-ndc_y, ubo_f(ubo_base, 121u), ubo_f(ubo_base, 123u));
	precise float ray_z0 = fma(-ndc_y, ubo_f(ubo_base, 125u), ubo_f(ubo_base, 127u));

	precise float ray_w = fma(ubo_f(ubo_base, 128u), ndc_x, ray_w0);
	precise float ray_x = fma(ubo_f(ubo_base, 116u), ndc_x, ray_x0);
	precise float ray_y = fma(ubo_f(ubo_base, 120u), ndc_x, ray_y0);
	precise float ray_z = fma(ubo_f(ubo_base, 124u), ndc_x, ray_z0);

	float inv_ray_w = 1.0 / flushf(ray_w);
	precise float rx = inv_ray_w * ray_x;
	precise float ry = inv_ray_w * ray_y;
	precise float rz = inv_ray_w * ray_z;

	// World position from depth via second inverse matrix (offset 400 = dwords 100..115, s4..s19).
	precise float wp_w0 = fma(depth, ubo_f(ubo_base, 114u), ubo_f(ubo_base, 115u));
	precise float wp_y0 = fma(depth, ubo_f(ubo_base, 106u), ubo_f(ubo_base, 107u));
	precise float wp_w1 = fma(ubo_f(ubo_base, 113u), -ndc_y, wp_w0);
	precise float wp_y1 = fma(-ndc_y, ubo_f(ubo_base, 105u), wp_y0);
	precise float wp_w  = fma(ubo_f(ubo_base, 112u), ndc_x, wp_w1);
	precise float wp_y  = fma(ubo_f(ubo_base, 104u), ndc_x, wp_y1);

	precise float rlen2_0 = rx * rx;
	precise float rlen2_1 = fma(ry, ry, rlen2_0);
	precise float rlen2   = fma(rz, rz, rlen2_1);

	float inv_wp_w = 1.0 / flushf(wp_w);
	float inv_rlen = inversesqrt(flushf(rlen2));

	// Delta height (cam_y = ubo[137] = s45).
	precise float dy = fma(inv_wp_w, wp_y, -ubo_f(ubo_base, 137u)); // v9
	// Normalized view direction (negated X and Z for panorama azimuth).
	precise float dir_nx = inv_rlen * (-rx); // v15
	precise float dir_nz = inv_rlen * (-rz); // v16
	precise float dir_y  = inv_rlen * ry;    // v0

	// Clamp |dy| >= 0.01 (V_CMP_NLT_F32 = unordered >=, true on NaN).
	float dy_safe = !(abs(dy) < 0.00999999978) ? dy : 0.00999999978; // v8

	// Fast polynomial atan2(dir_nx, dir_nz) (lines 69-98).
	float amax = gmax(abs(dir_nx), abs(dir_nz));
	float amin = gmin(abs(dir_nx), abs(dir_nz));
	float mmin = gmin(dir_nx, dir_nz);
	float mmax = gmax(dir_nx, dir_nz);

	float t = (1.0 / flushf(amax)) * amin; // v14
	precise float t2 = t * t;
	precise float p0 = fma(0.0208349992, t2, -0.0851330012);
	precise float p1 = fma(p0, t2, 0.180141002);
	precise float p2 = fma(p1, t2, -0.33029899);
	precise float p3 = fma(p2, t2, 0.999866009);
	precise float poly = t * p3;

	float pi_bias = (0.0 > dir_nz) ? -3.14159274 : 0.0; // v13
	precise float half_pi_term = fma(-2.0, poly, 1.57079637);
	float oct_bias = (abs(dir_nz) < abs(dir_nx)) ? half_pi_term : 0.0;
	precise float ang0 = oct_bias + pi_bias;
	precise float ang1 = fma(p3, t, ang0);
	bool neg_ang = (0.0 > mmin) && (0.0 <= mmax);
	float azimuth = neg_ang ? -ang1 : ang1; // v7

	// Remaining world position X, Z (s4..s7, s12..s15 = dwords 100..103, 108..111).
	precise float wp_x0 = fma(depth, ubo_f(ubo_base, 102u), ubo_f(ubo_base, 103u));
	precise float wp_x1 = fma(-ndc_y, ubo_f(ubo_base, 101u), wp_x0);
	precise float wp_x  = fma(ubo_f(ubo_base, 100u), ndc_x, wp_x1);

	precise float wp_z0 = fma(depth, ubo_f(ubo_base, 110u), ubo_f(ubo_base, 111u));
	precise float wp_z1 = fma(-ndc_y, ubo_f(ubo_base, 109u), wp_z0);
	precise float wp_z  = fma(ubo_f(ubo_base, 108u), ndc_x, wp_z1);

	precise float world_y = inv_wp_w * wp_y; // v15
	precise float dx = fma(inv_wp_w, wp_x, -ubo_f(ubo_base, 136u)); // v4 (s44)
	precise float dz = fma(inv_wp_w, wp_z, -ubo_f(ubo_base, 138u)); // v7 (s46)

	// Height-fog exponential integral & panorama UVs (offset 336 = dwords 84..99, s16..s31; offset 16 = dwords 4..11, s68..s75).
	precise float h_exp_arg = fma(ubo_f(ubo_base, 88u), dy_safe, ubo_f(ubo_base, 89u)); // s20, s21
	float h_exp = exp2(h_exp_arg); // v5

	precise float lut_u0 = fma(-0.499023438, dir_y, 0.500976562);
	float lut_u = fract_f32(lut_u0);
	float sky_mask_raw = textureLod(sampler2D(image_3[1], samplers[0]), vec2(lut_u, 0.5), 0.0).x;

	precise float y_fade0 = (-ubo_f(ubo_base, 99u)) * world_y; // -s31 * world_y
	precise float y_fade1 = fma(ubo_f(ubo_base, 99u), ubo_f(ubo_base, 71u), y_fade0); // s31 * s37 + y_fade0
	precise float y_fade_raw = 1.0 + y_fade1;
	float y_fade = clamp01_nan0(y_fade_raw); // v1

	precise float az_u0 = 3.14159274 + azimuth;
	precise float az_u1 = ubo_f(ubo_base, 8u) * az_u0; // s72
	precise float s72_p_s74 = ubo_f(ubo_base, 8u) + ubo_f(ubo_base, 10u); // v1 (s72 + s74)
	precise float az_u2 = fma(-0.159154937, az_u1, s72_p_s74);
	float az_u_clamped = clamp01_nan0(az_u2);
	precise float pano_u0 = ubo_f(ubo_base, 20u) + az_u_clamped; // s2 (offset 80)
	precise float pano_u = ubo_f(ubo_base, 21u) * pano_u0; // s3 (offset 84)

	precise float s73_p_s75 = ubo_f(ubo_base, 9u) + ubo_f(ubo_base, 11u); // v20
	precise float pano_v_raw = fma(-sky_mask_raw, ubo_f(ubo_base, 9u), s73_p_s75);
	float pano_v = clamp01_nan0(pano_v_raw);

	// Distance to fragment.
	precise float dist2_0 = dx * dx;
	precise float dist2_1 = fma(dy, dy, dist2_0);
	precise float dist2   = fma(dz, dz, dist2_1);
	float dist = sqrt(flushf(dist2)); // v9

	// Height-fog optical depth & transmittance.
	float dist_eff = gmax(0.0, dist - ubo_f(ubo_base, 98u)); // max(0, dist - s30)
	precise float h_poly_t_raw = fma(ubo_f(ubo_base, 97u), dist, ubo_f(ubo_base, 96u)); // s29, s28
	float h_poly_t = clamp01_nan0(h_poly_t_raw);
	precise float h_t2 = h_poly_t * h_poly_t;
	precise float h_p0 = fma(ubo_f(ubo_base, 93u), h_t2, ubo_f(ubo_base, 95u)); // s25, s27
	precise float h_p1 = fma(h_t2, ubo_f(ubo_base, 92u), ubo_f(ubo_base, 94u)); // s24, s26
	precise float h_density_raw = fma(h_p1, h_poly_t, h_p0);
	float h_density = clamp01_nan0(h_density_raw); // v9

	float inv_1_p_hexp = 1.0 / flushf(1.0 + h_exp);
	precise float h_fac0 = fma(inv_1_p_hexp, ubo_f(ubo_base, 90u), -ubo_f(ubo_base, 91u)); // s22, -s23
	precise float h_scale = (1.0 / flushf(dy_safe)) * h_fac0; // v7
	precise float h_tau = h_scale * dist_eff;
	float h_trans = exp2(-abs(h_tau));
	precise float h_fog = fma(-h_trans, h_density, h_density); // v12 = h_density * (1 - h_trans)

	// Sample panoramic fog color texture (image_3[2], samplers[1]).
	vec3 pano_rgb = textureLod(sampler2D(image_3[2], samplers[1]), vec2(pano_u, pano_v), 0.0).rgb;
	float pano_scale = ubo_f(ubo_base, 7u); // s71 (offset 16 + 12)
	precise float pr = pano_scale * pano_rgb.r;
	precise float pg = pano_scale * pano_rgb.g;
	precise float pb = pano_scale * pano_rgb.b;

	// Two cubic fog ramp curves (distance-based, scaled by 1/h_scale).
	float inv_h_scale = 1.0 / flushf(h_scale);
	precise float c0_t_raw = fma(ubo_f(ubo_base, 75u) * dist, inv_h_scale, ubo_f(ubo_base, 73u)); // s41, s39
	precise float c1_t_raw = fma(ubo_f(ubo_base, 74u) * dist, inv_h_scale, ubo_f(ubo_base, 72u)); // s40, s38
	float c0_t = clamp01_nan0(c0_t_raw);
	float c1_t = clamp01_nan0(c1_t_raw);

	precise float c0_t2 = c0_t * c0_t;
	precise float c1_t2 = c1_t * c1_t;

	// offset 312 = dwords 78..81 (s88..s91), offset 328 = dwords 82..83 (vcc_lo, vcc_hi)
	precise float c0_a = fma(ubo_f(ubo_base, 81u), c0_t2, ubo_f(ubo_base, 83u)); // s91, vcc_hi
	precise float c0_b = fma(c0_t2, ubo_f(ubo_base, 80u), ubo_f(ubo_base, 82u)); // s90, vcc_lo
	precise float c0_raw = fma(c0_b, c0_t, c0_a);
	float c0 = clamp01_nan0(c0_raw);

	precise float c1_a = fma(ubo_f(ubo_base, 77u), c1_t2, ubo_f(ubo_base, 79u)); // s43, s89
	precise float c1_b = fma(c1_t2, ubo_f(ubo_base, 76u), ubo_f(ubo_base, 78u)); // s42, s88
	precise float c1_raw = fma(c1_b, c1_t, c1_a);
	float c1 = clamp01_nan0(c1_raw);

	// Layer enable flags from s47 = ubo[139] (offset 544 + 12): bit 1 = fog0, bit 0 = fog1.
	uint flags = ubo_u(ubo_base, 139u);
	float en0 = ((flags & 2u) != 0u) ? 1.0 : 0.0; // vcc_lo
	float en1 = ((flags & 1u) != 0u) ? 1.0 : 0.0; // vcc_hi
	precise float en01 = en0 * en1;               // v20

	float f0 = gmax(y_fade * c0, h_fog); // v10
	float f1 = gmax(y_fade * c1, h_fog); // v11

	// Blend base fog color (s16..s18 = ubo[84..86]) and panoramic fog color (pr, pg, pb).
	float base_r = ubo_f(ubo_base, 84u);
	float base_g = ubo_f(ubo_base, 85u);
	float base_b = ubo_f(ubo_base, 86u);

	precise float w0 = en0 * f0; // v15
	precise float w1 = en1 * f1; // v12
	precise float a_sum = fma(en1, f1, w0); // v1

	precise float col0_r = base_r * f0; // v18
	precise float col0_g = base_g * f0; // v17
	precise float col0_b = base_b * f0; // v13

	precise float acc_r = fma(w1, pr, base_r * w0); // v19
	precise float acc_g = fma(pg, w1, base_g * w0); // v8
	precise float acc_b = fma(w1, pb, base_b * w0); // v15

	precise float diff_r = fma(pano_rgb.r, pano_scale, -col0_r);
	precise float diff_g = fma(pano_rgb.g, pano_scale, -col0_g);
	precise float diff_b = fma(pano_rgb.b, pano_scale, -col0_b);

	precise float corr_r0 = fma(base_r, f0, -acc_r);
	precise float corr_g0 = fma(base_g, f0, -acc_g);
	precise float corr_b0 = fma(base_b, f0, -acc_b);

	precise float corr_r = fma(diff_r, f1, corr_r0);
	precise float corr_g = fma(diff_g, f1, corr_g0);
	precise float corr_b = fma(diff_b, f1, corr_b0);

	precise float a_corr0 = (f1 - a_sum) + f0;
	precise float a_corr  = fma(f0, -f1, a_corr0);

	precise float fin_r = fma(corr_r, en01, acc_r);
	precise float fin_g = fma(corr_g, en01, acc_g);
	precise float fin_b = fma(corr_b, en01, acc_b);
	precise float out_a = fma(a_corr, en01, a_sum);

	float exposure = ubo_f(ubo_base, 142u); // s50 (offset 544 + 24)
	precise float out_r = exposure * fin_r;
	precise float out_g = exposure * fin_g;
	precise float out_b = exposure * fin_b;

	// Optional IGN bit-space dithering (ubo[196] = offset 784 != 0).
	uint dither_flags = ubo_u(ubo_base, 196u);
	if (dither_flags != 0u) {
		float seed = ubo_f(ubo_base, 197u); // offset 788
		bool mode_10bit = (dither_flags & 2u) == 2u;
		float scale_rg = mode_10bit ? 131072.0 : 8192.0;
		float scale_b  = mode_10bit ? 262144.0 : 8192.0;

		precise float ign_x = fma(0.0671105608, fx, seed);
		precise float ign_base = fma(fy, 0.00583714992, ign_x);

		precise float ng_in = 52.9829178 * fract_f32(ign_base);
		precise float nr_in = 52.9829178 * fract_f32(0.251941085 + ign_base);
		precise float nb_in = 52.9829178 * fract_f32(0.168853834 + ign_base);

		precise float ng = scale_rg * (-0.5 + fract_f32(ng_in));
		precise float nr = scale_rg * (-0.5 + fract_f32(nr_in));
		precise float nb = scale_b  * (-0.5 + fract_f32(nb_in));

		uint ug = cvti(ng) + floatBitsToUint(out_g);
		uint ur = floatBitsToUint(out_r) + cvti(nr);
		uint ub = cvti(nb) + floatBitsToUint(out_b);

		int ig = int(ug), ir = int(ur), ib = int(ub);
		out_g = uintBitsToFloat(uint(max(-ig, ig)));
		out_r = uintBitsToFloat(uint(max(-ir, ir)));
		out_b = uintBitsToFloat(uint(max(-ib, ib)));
	}

	// Clamp RGB to FP16 max (65504.0), convert RTZ to FP16, and export RGBA to MRT0.
	float cr = gmin(65504.0, out_r);
	float cg = gmin(65504.0, out_g);
	float cb = gmin(65504.0, out_b);

	uint rg_pk = f32_to_f16_rtz_u16(cr) | (f32_to_f16_rtz_u16(cg) << 16u);
	uint ba_pk = f32_to_f16_rtz_u16(cb) | (f32_to_f16_rtz_u16(out_a) << 16u);
	vec2 rg_out = unpackHalf2x16(rg_pk);
	vec2 ba_out = unpackHalf2x16(ba_pk);
	out_mrt_0 = vec4(rg_out.x, rg_out.y, ba_out.x, ba_out.y);
}
