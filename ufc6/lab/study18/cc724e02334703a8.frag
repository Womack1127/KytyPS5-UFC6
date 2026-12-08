#version 460
// Hand-written native GLSL 460 replacement for fullscreen SSSSS bilateral blur pixel shader cc724e02334703a8.
// Replaces 1,837 SPIR-V instructions (327 bitcasts, redundant push-constant offset reloads, emulated exec masks)
// from spv_cc724e02334703a8_r751.spvasm with clean native FP32 GLSL preserving the exact descriptor interface,
// EarlyFragmentTests, SignedZeroInfNanPreserve 32, denorm-flush semantics, FMA order, and RTZ FP16 export packing.
#extension GL_EXT_samplerless_texture_functions : require
#extension GL_EXT_spirv_intrinsics : require

layout(early_fragment_tests) in;

// Match translation float controls (spv_cc724e02334703a8_r751 line 15):
//   SignedZeroInfNanPreserve 32 (4461, cap 4466)
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);

// Exact descriptor & IO interface of spv_cc724e02334703a8_r751.spvasm.
layout(push_constant) uniform BufferResource { uint w[32]; } vsharp;
layout(set = 1, binding = 57, std430) readonly buffer Buf { uint d[]; } buffers[2];
layout(set = 1, binding = 60) uniform texture2D image_3[3];

layout(location = 0) out vec4 out_mrt_0;
layout(location = 1) out vec4 out_mrt_1;

// Flush fp32 denorms to signed zero (matches RDNA2 fp32 denorm-flush before rcp).
float flushf(float x) {
	uint u = floatBitsToUint(x);
	return uintBitsToFloat((u & 0x7f800000u) == 0u ? (u & 0x80000000u) : u);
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

uint buf0_u(uint base, uint idx) {
	return buffers[0].d[base + idx];
}

float buf0_f(uint base, uint idx) {
	return uintBitsToFloat(buffers[0].d[base + idx]);
}

void main() {
	const uint buf0_base = (vsharp.w[0] & 0xffu) >> 2u;
	const uint buf1_base = ((vsharp.w[0] >> 8u) & 0xffu) >> 2u;

	const float fx = gl_FragCoord.x;
	const float fy = gl_FragCoord.y;
	const ivec2 px = ivec2(int(cvti(fx)), int(cvti(fy)));

	// image_3[0]: G-buffer SSS/material flags (.x, .w), image_3[1]: scene color (.rgba), image_3[2]: depth (.x).
	const vec4 gbuf = texelFetch(image_3[0], px, 0);
	const vec4 col  = texelFetch(image_3[1], px, 0);
	const uint profile_mask = buf0_u(buf0_base, 7u); // offset 28

	vec3 out_rgb = col.rgb; // v12, v13, v14

	const uint gbuf_x = cvtu(fma(255.0, gbuf.x, 0.5));
	const uint gbuf_w = cvtu(fma(255.0, gbuf.w, 0.5));
	const uint profile_id = bitfieldExtract(gbuf_x, 5, 3); // v19
	const uint shading_model = gbuf_w & 15u;

	const bool is_sss_model = (shading_model == 2u) || (shading_model == 6u);
	const bool profile_enabled = (profile_mask & (1u << profile_id)) != 0u;

	if (is_sss_model && profile_enabled) {
		const float s22 = buf0_f(buf0_base, 5u);        // offset 20
		const uint tap_count = buf0_u(buf0_base, 6u);   // offset 24 (s23)
		const float s28 = buf0_f(buf0_base, 11u);       // offset 44
		const float min_radius = buf0_f(buf0_base, 9u); // offset 36 (s24)
		const float depth_num = buf0_f(buf0_base, 10u); // offset 40 (s25)
		const float scale_f = buf0_f(buf0_base, 1u);    // offset 4 (vcc_hi)

		const float depth = texelFetch(image_3[2], px, 0).x;

		// Profile scatter width from buffers[1] (stride 16 bytes = 4 dwords, .w component).
		const uint prof_stride_idx = ((tap_count << 1u) + 1u) * profile_id;
		const float prof_width = uintBitsToFloat(buffers[1].d[buf1_base + prof_stride_idx * 4u + 3u]);

		const float sss_strength = uintBitsToFloat(0x3d042108u) * float(gbuf_x & 31u); // (1/31) * strength
		precise float radius_world = prof_width * sss_strength; // v1

		const float lin_depth = depth_num * (1.0 / flushf(depth - s28)); // v20
		precise float screen_radius = ((s22 * scale_f) * (1.0 / flushf(lin_depth))) * radius_world * 0.5; // omod(3)

		if (min_radius < screen_radius) {
			const float fx_t = trunc(fx);
			const float fy_t = trunc(fy);
			const float step_scale = buf0_f(buf0_base, 13u); // offset 52 (s26)
			const float aspect = buf0_f(buf0_base, 14u);     // offset 56 (s27)
			const float max_depth = buf0_f(buf0_base, 15u);  // offset 60 (s29)

			const float blend_dir = clamp01_nan0(fma(uintBitsToFloat(0x3ba3d70au), screen_radius, -0.5)); // v3
			const float cx = 0.5 + fx_t; // v22
			const float cy = 0.5 + fy_t; // v21
			const float step_px = step_scale * screen_radius; // v23
			const float inv_radius_world = 1.0 / flushf(radius_world); // v25

			// Per-pixel rotation angle from truncated screen coords.
			precise float hash_y = uintBitsToFloat(0x3f365c49u) * fy_t;
			precise float phase = fract_f32(fma(fx_t, uintBitsToFloat(0x3f032916u), hash_y));
			precise float turns = uintBitsToFloat(0x3e026136u) * phase;
			const float cos_a = cos(fract(turns) * 6.28318548); // v29
			const float sin_turns = ((floatBitsToUint(turns) & 0x7fffffffu) == 0u) ? turns : fract(turns);
			const float sin_a = sin(sin_turns * 6.28318548); // v30

			// Profile RGB Gaussian falloff coefficients from buffers[0] (idx = 6 + profile_id, stride 4 dwords).
			const uint k_base = buf0_base + (6u + profile_id) * 4u;
			const vec3 k_falloff = vec3(
				uintBitsToFloat(buffers[0].d[k_base]),
				uintBitsToFloat(buffers[0].d[k_base + 1u]),
				uintBitsToFloat(buffers[0].d[k_base + 2u])
			);

			vec3 acc_c = col.rgb; // v24, v18, v17
			vec3 acc_w = vec3(uintBitsToFloat(0x3f800008u)); // v28, v27, v26 (1.000000954)

			const uint half_taps = tap_count >> 1u; // s22
			const int tap_limit = int(tap_count);   // s23 (signed compare S_CMP_LE_I32)

			for (int tap = 1; tap <= tap_limit; ++tap) {
				const float tap_f = float(tap);
				const bool is_odd = ((uint(tap) & 1u) != 0u);
				const bool is_inner = (uint(tap) < half_taps);

				const float s_dir = is_odd ? sin_a : -sin_a;
				const float dx_raw = is_inner ? cos_a : 1.0;
				const float dy_raw = is_inner ? s_dir : 0.0;

				precise float dir_y = fma(blend_dir, -dy_raw, dy_raw);
				precise float dir_x = fma(blend_dir, -dx_raw, dx_raw + blend_dir);

				precise float off_y = tap_f * step_px;
				precise float off_x = (aspect * tap_f) * step_px;

				const ivec2 coord_a = ivec2(
					int(cvti(fma(-off_x, dir_x, cx))),
					int(cvti(fma(-off_y, dir_y, cy)))
				);
				const ivec2 coord_b = ivec2(
					int(cvti(fma(off_x, dir_x, cx))),
					int(cvti(fma(off_y, dir_y, cy)))
				);

				const vec4 gbuf_a = texelFetch(image_3[0], coord_a, 0);
				const vec4 gbuf_b = texelFetch(image_3[0], coord_b, 0);
				const float depth_b = texelFetch(image_3[2], coord_b, 0).x;
				const float depth_a = texelFetch(image_3[2], coord_a, 0).x;

				const uint ga_x = cvtu(fma(255.0, gbuf_a.x, 0.5));
				const uint ga_w = cvtu(fma(255.0, gbuf_a.w, 0.5));
				const uint gb_x = cvtu(fma(255.0, gbuf_b.x, 0.5));
				const uint gb_w = cvtu(fma(255.0, gbuf_b.w, 0.5));

				const uint sm_a = ga_w & 15u;
				const uint prof_a = bitfieldExtract(ga_x, 5, 3);
				const uint sm_b = gb_w & 15u;
				const uint prof_b = bitfieldExtract(gb_x, 5, 3);

				const bool valid_a = ((sm_a == 2u) || (sm_a == 6u)) && (prof_a == profile_id);
				const bool valid_b = ((sm_b == 2u) || (sm_b == 6u)) && (prof_b == profile_id);

				const float lin_depth_b = depth_num * (1.0 / flushf(depth_b - s28));
				const float lin_depth_a = depth_num * (1.0 / flushf(depth_a - s28));

				const vec3 col_a = valid_a ? texelFetch(image_3[1], coord_a, 0).rgb : vec3(0.0);
				const vec3 col_b = valid_b ? texelFetch(image_3[1], coord_b, 0).rgb : vec3(0.0);

				precise float r_norm = step_scale * tap_f;
				precise float r2 = r_norm * r_norm;

				vec3 w_a = vec3(0.0);
				if (valid_a && (max_depth > lin_depth_a)) {
					precise float dz = inv_radius_world * ((-lin_depth) + lin_depth_a);
					precise float d2 = fma(dz, dz, r2);
					w_a = exp2(k_falloff * d2);
				}

				vec3 w_b = vec3(0.0);
				if (valid_b && (max_depth > lin_depth_b)) {
					precise float dz = inv_radius_world * ((-lin_depth) + lin_depth_b);
					precise float d2 = fma(dz, dz, r2);
					w_b = exp2(k_falloff * d2);
				}

				// Accumulate weights & weighted colors in exact RDNA2 order (lines 220-232).
				acc_w = (acc_w + w_b) + w_a;
				acc_c = fma(w_a, col_a, acc_c);
				acc_c = fma(col_b, w_b, acc_c);
			}

			out_rgb = vec3(
				(1.0 / flushf(acc_w.r)) * acc_c.r,
				(1.0 / flushf(acc_w.g)) * acc_c.g,
				(1.0 / flushf(acc_w.b)) * acc_c.b
			);
		}
	}

	// Compressed RTZ FP16 export to MRT0 (blurred RGB, alpha = 0.0) and MRT1 (original RGBA).
	uint m0_rg = f32_to_f16_rtz_u16(out_rgb.r) | (f32_to_f16_rtz_u16(out_rgb.g) << 16u);
	uint m0_ba = f32_to_f16_rtz_u16(out_rgb.b);
	vec2 m0_rg_f = unpackHalf2x16(m0_rg);
	vec2 m0_ba_f = unpackHalf2x16(m0_ba);
	out_mrt_0 = vec4(m0_rg_f.x, m0_rg_f.y, m0_ba_f.x, m0_ba_f.y);

	uint m1_rg = f32_to_f16_rtz_u16(col.r) | (f32_to_f16_rtz_u16(col.g) << 16u);
	uint m1_ba = f32_to_f16_rtz_u16(col.b) | (f32_to_f16_rtz_u16(col.a) << 16u);
	vec2 m1_rg_f = unpackHalf2x16(m1_rg);
	vec2 m1_ba_f = unpackHalf2x16(m1_ba);
	out_mrt_1 = vec4(m1_rg_f.x, m1_rg_f.y, m1_ba_f.x, m1_ba_f.y);
}
