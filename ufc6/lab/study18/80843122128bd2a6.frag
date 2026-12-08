#version 460
// Hand-written native GLSL 460 replacement for fullscreen volumetric spotlight / god-ray raymarcher 80843122128bd2a6.
// Replaces 1,583 SPIR-V instructions (524 bitcasts, emulated subgroup exec masks inside the raymarch loop)
// from spv_80843122128bd2a6_r879.spvasm with clean native FP32 GLSL preserving the exact descriptor interface,
// EarlyFragmentTests, SignedZeroInfNanPreserve 32, denorm-flush semantics, NaN/signed-zero rules, FMA order,
// and RTZ FP16 export packing.
#extension GL_EXT_spirv_intrinsics : require

layout(early_fragment_tests) in;

// Match translation float controls (spv_80843122128bd2a6_r879 line 17):
//   SignedZeroInfNanPreserve 32 (4461, cap 4466)
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);

// GLSL.std.450 NMin (id 79) and NMax (id 80) for RDNA2 V_MIN_F32 / V_MAX_F32 NaN semantics.
spirv_instruction(set = "GLSL.std.450", id = 79) float nmin(float a, float b);
spirv_instruction(set = "GLSL.std.450", id = 80) float nmax(float a, float b);

// Exact descriptor & IO interface of spv_80843122128bd2a6_r879.spvasm.
layout(set = 1, binding = 60) uniform texture2D image_3[2];
layout(set = 1, binding = 106) uniform sampler samplers[2];
layout(set = 1, binding = 110, std430) readonly buffer FlattenedSrt { uint d[]; } flattened_srt;

layout(location = 0) in vec4 in_param_0;
layout(location = 1) in vec4 in_param_1;
layout(location = 2) in vec4 in_param_2;
layout(location = 3) in vec4 in_param_3;
layout(location = 4) in vec4 in_param_4;
layout(location = 5) in vec4 in_param_5;
layout(location = 6) in vec4 in_param_6;
layout(location = 7) in vec4 in_param_7;

layout(location = 0) out vec4 out_mrt_0;

// Flush fp32 denorms to signed zero (matches RDNA2 fp32 denorm-flush before rcp/rsq/log2).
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

float srt_f(uint idx) {
	return uintBitsToFloat(flattened_srt.d[idx]);
}

void main() {
	float acc_r = 0.0; // v31
	float acc_g = 0.0; // v26
	float acc_b = 0.0; // v30

	const float ray_len = in_param_1.w; // v5
	const float kEps = uintBitsToFloat(0x38d1b717u); // 9.99999975e-05

	// V_CMPX_NLT_F32: unordered >= (true on NaN).
	if (!(ray_len < kEps)) {
		const uint max_steps = cvtu(srt_f(24u)); // v6 (s4+48)
		const float exp_param = in_param_2.w;    // v4
		const bool neg_exp = (0.0 > exp_param);  // s38
		const float exp_pow = gmax(1.0, abs(exp_param)); // v7

		// Initial normalized step width (v20).
		float steps_clamped = gmax(1.0, float(max_steps));
		float first_step_frac;
		if (neg_exp) {
			float t0 = 1.0 + (1.0 / flushf(-steps_clamped));
			first_step_frac = 1.0 - exp2(log2(flushf(t0)) * exp_pow);
		} else {
			first_step_frac = exp2(exp_pow * (-log2(flushf(steps_clamped))));
		}

		// Depth texture UV & per-pixel hash jitter (s32..s35 = srt[25..28], frame_seed = srt[29]).
		const float s32 = srt_f(25u);
		const float s33 = srt_f(26u);
		const float s34 = srt_f(27u);
		const float s35 = srt_f(28u);
		const float frame_seed = srt_f(29u);

		const float fx = gl_FragCoord.x;
		const float fy = gl_FragCoord.y;
		const float depth_sample = textureLod(
			sampler2D(image_3[0], samplers[0]),
			vec2(s32 * fx, s33 * fy),
			0.0
		).x;

		// Wang-style integer hash -> [0, 1) jitter (v34).
		uint hx = cvtu(fx);
		uint hy = cvtu(fy);
		uint ht = cvtu(20000.0 * frame_seed); // 0x469c4000
		uint h = hy + ht + (0x0019660du * hx);
		h = (h ^ (h >> 16u)) ^ 61u;
		h = (h << 3u) + h;
		h = (h >> 4u) ^ h;
		h = 0x27d4eb2du * h;
		h = (h >> 15u) ^ h;
		const float rand01 = uintBitsToFloat(0x2f800000u) * float(h); // 2^-32 * h

		// Entry linear Z from in_param_7.xy and srt[30..31].
		const float z_denom = fma(in_param_7.x, 1.0 / flushf(in_param_7.y), -srt_f(30u));
		const float entry_z = srt_f(31u) * (1.0 / flushf(z_denom));

		// Camera-to-pixel ray direction & max raymarch distance clamped to scene depth (v42).
		const vec3 world_pos = in_param_1.xyz;
		const vec3 cam_pos = vec3(srt_f(32u), srt_f(33u), srt_f(34u));
		const vec3 to_cam = cam_pos - world_pos;

		precise float dist2_0 = to_cam.x * to_cam.x;
		precise float dist2_1 = fma(to_cam.y, to_cam.y, dist2_0);
		precise float dist2   = fma(to_cam.z, to_cam.z, dist2_1);
		const float inv_dist = inversesqrt(flushf(dist2));

		const float inv_cos = 1.0 / flushf(inv_dist * entry_z);
		const vec3 ray_dir = vec3(
			inv_dist * (-to_cam.x),
			inv_dist * (-to_cam.y),
			inv_dist * (-to_cam.z)
		);

		const float depth_diff = depth_sample - s35;
		const float scene_dz = fma(s34, 1.0 / flushf(depth_diff), -entry_z);
		const float max_t = scene_dz * inv_cos; // v42

		const float inv_steps = 1.0 / flushf(steps_clamped); // v28
		const float cone_scale = uintBitsToFloat(0x405a827au) * srt_f(35u); // (2 + sqrt(2)) * srt[35]
		const float inner_r = srt_f(36u);
		const float inner_r_neg2 = inner_r * (-inner_r); // v43
		const float radial_scale = srt_f(37u); // s40

		// Light basis vectors & cookie transform.
		const vec3 light_pos = in_param_2.xyz;   // v38, v11, v13
		const vec3 light_fwd = in_param_3.xyz;   // v33, v9, v25
		const float inv_range = in_param_3.w;    // v14
		const float inv_xy = in_param_4.w;       // v15
		const vec3 light_right = in_param_5.xyz; // v27, v32, v10
		const vec4 cookie_xform = in_param_6;    // v16..v19

		// light_up = cross(light_right, light_fwd) in exact RDNA2 FMA order (v39, v40, v41).
		precise float up_x = fma(-light_right.z, light_fwd.y, light_fwd.z * light_right.y);
		precise float up_y = fma(-light_right.x, light_fwd.z, light_fwd.x * light_right.z);
		precise float up_z = fma(-light_right.y, light_fwd.x, light_fwd.y * light_right.x);
		const vec3 light_up = vec3(up_x, up_y, up_z);

		const vec3 base_rel = world_pos - light_pos;
		const float kNegInvSqrt2 = uintBitsToFloat(0xbf3504f3u); // -0.707106769
		const float kMinAtten = uintBitsToFloat(0x34b2f4fcu);    // 3.33333332e-07
		const float kCookieBias = uintBitsToFloat(0xbc257a78u);  // -0.0101

		float prev_t = 0.0;                  // v20
		float dt = first_step_frac * ray_len; // v44
		float max_a0 = 0.0;                  // v21
		float max_a1 = 0.0;                  // v22
		float max_a2 = 0.0;                  // v23

		for (uint step = 0u; step < max_steps; ++step) {
			float step_f = float(int(step));
			float frac_t;
			if (neg_exp) {
				float u = abs(fma(inv_steps, -step_f, 1.0));
				frac_t = 1.0 - exp2(log2(flushf(u)) * exp_pow);
			} else {
				float u = abs(step_f * inv_steps);
				frac_t = exp2(log2(flushf(u)) * exp_pow);
			}

			precise float t_raw = fma(ray_len, frac_t, dt * rand01);
			float t = gmin(max_t, t_raw);
			bool hit_depth = (t >= max_t);

			// Sample position relative to light.
			precise float px = fma(t, ray_dir.x, base_rel.x);
			precise float py = fma(t, ray_dir.y, base_rel.y);
			precise float pz = fma(t, ray_dir.z, base_rel.z);

			// Project into light basis (right, up, fwd).
			precise float lx = fma(pz, light_right.z, fma(light_right.y, py, light_right.x * px));
			precise float ly = fma(pz, light_up.z,    fma(light_up.y,    py, light_up.x    * px));
			precise float lz = fma(pz, light_fwd.z,   fma(py, light_fwd.y,   light_fwd.x   * px));

			precise float d2 = fma(pz, pz, fma(py, py, px * px));
			float inv_d2 = 1.0 / flushf(d2);

			precise float spx = inv_range * px;
			precise float spy = inv_range * py;
			precise float spz = inv_range * pz;
			precise float sd2 = fma(spz, spz, fma(spy, spy, spx * spx));

			precise float u_proj = inv_xy * lx;
			precise float v_proj = inv_xy * ly;
			precise float w_proj = inv_range * lz;
			precise float proj_len2 = fma(w_proj, w_proj, fma(v_proj, v_proj, u_proj * u_proj));
			float inv_proj_len = inversesqrt(flushf(proj_len2));

			float dist_atten = clamp01_nan0(1.0 - sd2);
			float inner_atten = clamp01_nan0(radial_scale * (inner_r_neg2 + sd2));
			float cone_atten = clamp01_nan0(cone_scale * fma(w_proj, inv_proj_len, kNegInvSqrt2));

			precise float atten = ((inv_d2 * cone_atten) * dist_atten) * inner_atten;

			max_a0 = gmax(max_a0, atten);
			max_a1 = gmax(max_a1, atten);
			max_a2 = gmax(max_a2, atten);

			bool low_atten = (kMinAtten >= atten);
			bool seen_light = (kEps < ((max_a0 + max_a1) + max_a2));
			if ((seen_light && low_atten) || hit_depth) {
				break;
			}

			precise float cu = fma(inv_proj_len, u_proj, 0.5);
			precise float cv = fma(inv_proj_len, v_proj, 0.5);
			dt = t - prev_t;
			prev_t = t;

			vec2 cookie_uv = vec2(
				fma(cookie_xform.x, cu, cookie_xform.z),
				fma(cookie_xform.y, cv, cookie_xform.w)
			);
			vec3 cookie = textureLod(sampler2D(image_3[1], samplers[1]), cookie_uv, 0.0).rgb;

			float cr = clamp01_nan0(kCookieBias + cookie.r);
			float cg = clamp01_nan0(kCookieBias + cookie.g);
			float cb = clamp01_nan0(kCookieBias + cookie.b);

			acc_r = fma(dt, atten * cr, acc_r);
			acc_g = fma(dt, atten * cg, acc_g);
			acc_b = fma(dt, atten * cb, acc_b);
		}
	}

	// Final light tint, intensity, and fade (srt[38..39], in_param_4.xyz, in_param_5.w, in_param_0.w).
	const float mul0 = srt_f(38u); // vcc_lo (s0+824)
	const float mul1 = srt_f(39u); // vcc_hi (s0+828)
	const vec3 tint = in_param_4.xyz;
	const float weight = in_param_5.w;
	const float fade = 1.0 - in_param_0.w;

	precise float out_r = ((((mul1 * tint.r) * weight) * acc_r) * mul0) * fade;
	precise float out_g = ((((mul1 * tint.g) * weight) * acc_g) * mul0) * fade;
	precise float out_b = ((((mul1 * tint.b) * weight) * acc_b) * mul0) * fade;

	// Compressed RTZ FP16 export to MRT0 (alpha = 0.0).
	uint rg_pk = f32_to_f16_rtz_u16(out_r) | (f32_to_f16_rtz_u16(out_g) << 16u);
	uint ba_pk = f32_to_f16_rtz_u16(out_b);
	vec2 rg_out = unpackHalf2x16(rg_pk);
	vec2 ba_out = unpackHalf2x16(ba_pk);
	out_mrt_0 = vec4(rg_out.x, rg_out.y, ba_out.x, ba_out.y);
}
