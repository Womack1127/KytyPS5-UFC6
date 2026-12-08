#version 460
// Hand-written native GLSL 460 replacement for 6-MRT G-buffer head/face pixel shader 72122c802f09d293
// (alpha-test, 4-slot procedural impact UV-ripple & POM wave heightfield, 8-zone facial damage/bruise/cut
// array compositing, 40-channel facial wrinkle/blendshape normal+albedo blending, multi-layer skin/hair/sweat
// PBR, hardware dFdxFine/dFdyFine Toksvig specular AA, cube/octahedral normal encoding, L2 SH diffuse
// irradiance, and 6-MRT G-buffer export).
// Replaces 20,841 SPIR-V instructions (8,167 bitcasts, 48 manual DPP shuffles, emulated subgroup exec masks)
// from spv_72122c802f09d293_r869.spvasm with clean native FP32 GLSL preserving exact descriptor interface,
// SignedZeroInfNanPreserve 32, push-constant vsharp byte-base shifts, and RTZ FP16 / U16 MRT exports.
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_spirv_intrinsics : require

// Match translation float controls (spv_72122c802f09d293_r869 line 18):
//   SignedZeroInfNanPreserve 32 (4461, cap 4466)
spirv_execution_mode(extensions = ["SPV_KHR_float_controls"], capabilities = [4466], 4461, 32);

// GLSL.std.450 NMin (id 79) and NMax (id 80) for RDNA2 V_MIN_F32 / V_MAX_F32 NaN semantics.
spirv_instruction(set = "GLSL.std.450", id = 79) float nmin(float a, float b);
spirv_instruction(set = "GLSL.std.450", id = 80) float nmax(float a, float b);

// Exact descriptor & IO interface of spv_72122c802f09d293_r869.spvasm.
layout(push_constant) uniform BufferResource { uint w[32]; } vsharp;
layout(set = 1, binding = 57, std430) readonly buffer Buf { uint d[]; } buffers[5];
layout(set = 1, binding = 113, scalar) uniform UBuf { uint d[16384]; } uniform_buffers[4];
layout(set = 1, binding = 60) uniform texture2D image_3[27];
layout(set = 1, binding = 61) uniform texture2DArray image_4[13];
layout(set = 1, binding = 106) uniform sampler samplers[4];
layout(set = 1, binding = 110, std430) readonly buffer FlattenedSrt { uint d[]; } flattened_srt;

layout(location = 0) in vec4 in_param_0;
layout(location = 1) in vec4 in_param_1;
layout(location = 2) in vec4 in_param_2;
layout(location = 3) in vec4 in_param_3;
layout(location = 4) in vec4 in_param_4;
layout(location = 5) in vec4 in_param_5;
layout(location = 6) in vec4 in_param_6;
layout(location = 7) in vec4 in_param_7;
layout(location = 8) flat in vec4 in_param_8;
layout(location = 9) flat in vec4 in_param_9;

layout(location = 0) out vec4 out_mrt_0;
layout(location = 1) out vec4 out_mrt_1;
layout(location = 2) out vec4 out_mrt_2;
layout(location = 3) out vec4 out_mrt_3;
layout(location = 4) out uvec4 out_mrt_4;
layout(location = 5) out uvec4 out_mrt_5;

float flushf(float x) {
	uint u = floatBitsToUint(x);
	return uintBitsToFloat((u & 0x7f800000u) == 0u ? (u & 0x80000000u) : u);
}

// Denorm-flushed 3D normalization (matches RDNA2 V_RSQ_F32 denorm flush).
vec3 norm3(vec3 v) {
	return v * inversesqrt(flushf(dot(v, v)));
}

float gmin(float a, float b) {
	uint ua = floatBitsToUint(a), ub = floatBitsToUint(b);
	return ((ua | ub) & 0x7fffffffu) == 0u ? uintBitsToFloat(ua | ub) : nmin(a, b);
}

float gmax(float a, float b) {
	uint ua = floatBitsToUint(a), ub = floatBitsToUint(b);
	return ((ua | ub) & 0x7fffffffu) == 0u ? uintBitsToFloat(ua & ub) : nmax(a, b);
}

float gmed3(float a, float b, float c) {
	return gmax(gmin(a, b), gmin(gmax(a, b), c));
}

float clamp01_nan0(float x) {
	return isnan(x) ? 0.0 : clamp(x, 0.0, 1.0);
}

float fract_f32(float x) {
	float f = fract(x);
	return (f > 0.99999994) ? 0.99999994 : f;
}

float sin_turns(float turns) {
	float f = ((floatBitsToUint(turns) & 0x7fffffffu) == 0u) ? turns : fract(turns);
	return sin(f * 6.28318548);
}

int cvti(float x) {
	bool n = isnan(x);
	bool lo = x <= -2.14748365e+09;
	bool hi = x >= 2.14748365e+09;
	float t = n ? 0.0 : (hi ? 2.14748352e+09 : (lo ? -2.14748365e+09 : trunc(x)));
	int r = int(t);
	return n ? 0 : (lo ? int(0x80000000u) : (hi ? 0x7fffffff : r));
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

vec4 unpack_rtz_rgba(float r, float g, float b, float a) {
	vec2 rg = unpackHalf2x16(f32_to_f16_rtz_u16(r) | (f32_to_f16_rtz_u16(g) << 16u));
	vec2 ba = unpackHalf2x16(f32_to_f16_rtz_u16(b) | (f32_to_f16_rtz_u16(a) << 16u));
	return vec4(rg.x, rg.y, ba.x, ba.y);
}

float cubesc(float x, float y, float z) {
	float ax = abs(x), ay = abs(y), az = abs(z);
	if (az >= ax && az >= ay) return (z < 0.0) ? -x : x;
	if (ay >= ax) return x;
	return (x < 0.0) ? z : -z;
}

float cubetc(float x, float y, float z) {
	float ax = abs(x), ay = abs(y), az = abs(z);
	if (az >= ax && az >= ay) return -y;
	if (ay >= ax) return (y < 0.0) ? -z : z;
	return -y;
}

float cubeid(float x, float y, float z) {
	float ax = abs(x), ay = abs(y), az = abs(z);
	if (az >= ax && az >= ay) return (z < 0.0) ? 5.0 : 4.0;
	if (ay >= ax) return (y < 0.0) ? 3.0 : 2.0;
	return (x < 0.0) ? 1.0 : 0.0;
}

// Exact sRGB -> linear curve used on facial damage masks (L1805-1956).
float srgb_to_linear_dmg(float x, bool is_active) {
	if (!is_active) return 1.0;
	if (uintBitsToFloat(0x3d25a000u) >= x) {
		return uintBitsToFloat(0x3d9e7daeu) * x;
	}
	float a = fma(uintBitsToFloat(0x3f72a76fu), x, uintBitsToFloat(0x3d5581d2u));
	return exp2(uintBitsToFloat(0x4019999au) * log2(flushf(abs(a))));
}

// Wrinkle overlay blend (L2127-2162): if w < 0.5 -> 2*base*w + (1 - 2*w)*base^2, else base.
vec3 wrinkle_overlay(vec3 base, vec3 base2, float w) {
	if (0.5 > w) {
		float k = fma(-2.0, w, 1.0);
		return fma(vec3(k), base2, 2.0 * (base * w));
	}
	return base;
}

float tone_curve(float x, float tint, float bias) {
	if (0.5 >= x) {
		float w = clamp01_nan0(fma(2.0, x, bias));
		return fma(w, fma(2.0 * x, tint, -tint), tint);
	}
	return fma(1.0 - tint, fma(2.0, x, -2.0), 1.0);
}

float srt_f(uint idx) { return uintBitsToFloat(flattened_srt.d[idx]); }
uint  srt_u(uint idx) { return flattened_srt.d[idx]; }

vec3 load_sh_coeff(uint buf4_base, uint sh_idx) {
	uint o = buf4_base + sh_idx * 4u;
	return vec3(
		uintBitsToFloat(buffers[4].d[o]),
		uintBitsToFloat(buffers[4].d[o + 1u]),
		uintBitsToFloat(buffers[4].d[o + 2u])
	);
}

struct ImpactSlot {
	uint u_packed_center;
	float age;
	uint idx_enable, idx_use_mask, idx_target_region;
	uint idx_mask_a0, idx_mask_a1, idx_mask_b0, idx_mask_b1;
	uint idx_base_amp, idx_t_param, idx_freq_param, idx_slope_param;
	uint idx_dir_x, idx_dir_y, idx_dir_z, idx_dir_scale, idx_ext_x, idx_ext_y;
	uint idx_noise_freq, idx_noise_amp, idx_dir_amp, idx_falloff_pow;
	uint idx_wave_freq, idx_ao_amp, idx_pom_depth, idx_norm_amp;
	uint idx_decay_pow, idx_radial_freq, idx_radial_clamp, idx_phase_scale;
	uint idx_origin_x, idx_origin_y, idx_origin_z;
};

struct ImpactOut {
	float mask;
	float rough_mod;
	float tn_x;
	float tn_y;
};

ImpactOut eval_impact_slot(
	ImpactSlot sl,
	inout vec2 uv,
	vec2 uv_orig,
	vec2 uv_mask,
	uint region_id,
	vec3 world_pos,
	vec3 v_norm,
	vec3 v_tang,
	vec3 view_dir,
	vec3 view_ts,
	bool use_orig_u_for_partA
) {
	ImpactOut res;
	res.mask = 0.0;
	res.rough_mod = 1.0;
	res.tn_x = 0.0;
	res.tn_y = 0.0;

	const float enable = srt_f(sl.idx_enable);
	const float use_mask = srt_f(sl.idx_use_mask);
	const uint target_region = srt_u(sl.idx_target_region);
	const float ext_x = srt_f(sl.idx_ext_x);
	const float ext_y = srt_f(sl.idx_ext_y);
	const vec2 center = unpackHalf2x16(sl.u_packed_center);
	const float kEpsNle = uintBitsToFloat(0x34000000u);

	const vec3 bitang = cross(v_norm, v_tang);
	const vec3 wave_dir = vec3(srt_f(sl.idx_dir_x), srt_f(sl.idx_dir_y), srt_f(sl.idx_dir_z));

	if ((enable != 0.0) && !(sl.age > uintBitsToFloat(0x3e1c0ebfu))) {
		float w_a = 1.0;
		if (use_mask != 0.0) {
			float m = fma(srt_f(sl.idx_mask_a1), uv_mask.y, srt_f(sl.idx_mask_a0) * uv_mask.x);
			w_a = (target_region == region_id) ? m : 0.0;
		}
		if (!(w_a <= kEpsNle)) {
			vec2 d_uv = center - uv;
			float seam_off = (region_id == 1u || region_id == 3u) ? 0.0 : 0.5;
			float u_ref = use_orig_u_for_partA ? uv_orig.x : uv.x;
			float s0 = fma(w_a, -seam_off, u_ref);
			float s1 = fma(w_a, -seam_off, center.x);
			bool in_box = !(abs(d_uv.x) > ext_x) && !(abs(d_uv.y) > ext_y) && !(0.0 > (s1 * s0));
			if (in_box) {
				float dt_proj = dot(wave_dir, v_tang);
				float db_proj = dot(wave_dir, bitang);
				float ph_prod = (-srt_f(sl.idx_freq_param)) * srt_f(sl.idx_t_param);
				float env = gmax(0.0, fma(srt_f(sl.idx_slope_param), ph_prod, srt_f(sl.idx_base_amp)));
				float s_wave = sin_turns(0.159155 * ph_prod) * env;

				float d2 = dot(d_uv, d_uv);
				float p2 = dt_proj * dt_proj + db_proj * db_proj;
				float align = gmax(0.0, inversesqrt(flushf(d2 * p2)) * fma(db_proj, d_uv.y, d_uv.x * dt_proj));
				float amp = fma(align, s_wave * align, s_wave);

				float sx = (region_id == 3u) ? 1.0 : ((region_id == 1u) ? 0.7 : 0.3);
				float sy = (region_id == 3u) ? 1.0 : 0.7;

				float fx_fall = clamp01_nan0(fma(-4.0, (1.0 / flushf(ext_x)) * abs(d_uv.x), 4.0));
				float fy_fall = clamp01_nan0(fma(-4.0, (1.0 / flushf(ext_y)) * abs(d_uv.y), 4.0));
				float disp_scale = ((w_a * amp) * fx_fall) * fy_fall;

				float disp_x = (sx * w_a * d_uv.x) * disp_scale;
				float disp_y = (sy * w_a * d_uv.y) * disp_scale;
				const float kDispGain = uintBitsToFloat(0x4051f948u);

				uv.x = clamp01_nan0(gmax(center.x - ext_x, gmin(center.x + ext_x, fma(disp_x, kDispGain, uv.x))));
				uv.y = clamp01_nan0(gmax(center.y - ext_y, gmin(center.y + ext_y, fma(disp_y, kDispGain, uv.y))));
			}
		}
	}

	if ((enable != 0.0) && !(sl.age > uintBitsToFloat(0x3df9b132u))) {
		float w_b;
		if (use_mask == 0.0 || target_region != region_id) {
			w_b = (use_mask != 0.0) ? 0.0 : 1.0;
		} else {
			w_b = fma(srt_f(sl.idx_mask_b1), uv_mask.y, srt_f(sl.idx_mask_b0) * uv_mask.x);
		}
		if (!(w_b <= kEpsNle)) {
			vec2 d_uv = center - uv;
			float seam_off = (region_id == 1u || region_id == 3u) ? 0.0 : 0.5;
			float s0 = fma(w_b, -seam_off, uv.x);
			float s1 = fma(w_b, -seam_off, center.x);
			bool in_box = !(abs(d_uv.x) > ext_x) && !(abs(d_uv.y) > ext_y) && !(0.0 > (s1 * s0));
			if (in_box) {
				const float noise_freq  = srt_f(sl.idx_noise_freq);
				const float noise_amp   = srt_f(sl.idx_noise_amp);
				const float dir_amp     = srt_f(sl.idx_dir_amp);
				const float fall_pow    = srt_f(sl.idx_falloff_pow);
				const float wave_freq   = srt_f(sl.idx_wave_freq);
				const float ao_amp      = srt_f(sl.idx_ao_amp);
				const float pom_depth   = srt_f(sl.idx_pom_depth);
				const float norm_amp    = srt_f(sl.idx_norm_amp);
				const float decay_pow   = srt_f(sl.idx_decay_pow);
				const float radial_freq = srt_f(sl.idx_radial_freq);
				const float radial_max  = srt_f(sl.idx_radial_clamp);
				const float phase_scale = srt_f(sl.idx_phase_scale);
				const float t_param     = srt_f(sl.idx_t_param);
				const float freq_param  = srt_f(sl.idx_freq_param);
				const float base_amp    = srt_f(sl.idx_base_amp);
				const float slope_param = srt_f(sl.idx_slope_param);
				const float dir_scale   = srt_f(sl.idx_dir_scale);

				vec3 origin = vec3(srt_f(sl.idx_origin_x), srt_f(sl.idx_origin_y), srt_f(sl.idx_origin_z));
				vec3 wave_center = origin + (wave_dir * t_param) * dir_scale;

				float nf = 10.0 * noise_freq;
				float n_sum = sin_turns(0.159155 * (world_pos.x * nf))
				            + sin_turns(0.159155 * (world_pos.y * nf))
				            + sin_turns(0.159155 * (world_pos.z * nf));

				float dt_proj = dot(wave_dir, v_tang);
				float db_proj = dot(wave_dir, bitang);
				float d2 = dot(d_uv, d_uv);
				float p2 = dt_proj * dt_proj + db_proj * db_proj;
				float align = gmax(0.0, inversesqrt(flushf(d2 * p2)) * fma(db_proj, d_uv.y, d_uv.x * dt_proj));
				float dir_gain = fma(dir_amp, align, 1.0);

				float phase_t = freq_param * fma(10.0 * n_sum, noise_amp, t_param);
				float decay_arg = 1.0 - gmin(1.0, (slope_param * (1.0 / flushf(uintBitsToFloat(0x3e9c0ebfu) * base_amp))) * phase_t);
				float decay_env = exp2(decay_pow * log2(flushf(decay_arg)));
				float phase_off = phase_scale * phase_t;

				float ndotv = dot(v_norm, view_dir);
				float steps_f = fma(-8.0, ndotv, 10.0);
				int num_steps = cvti(steps_f);
				float d_layer = 1.0 / flushf(trunc(-steps_f));

				float pom_scale = (pom_depth * w_b) * dir_gain;
				float inv_vz = 1.0 / flushf(view_ts.z);
				vec2 ray_uv_max = vec2(view_ts.x * inv_vz, view_ts.y * inv_vz) * pom_scale;
				vec3 ray_ws_max = v_tang * ray_uv_max.x + bitang * ray_uv_max.y;

				vec2 step_uv = ray_uv_max * d_layer;
				vec3 step_ws = ray_ws_max * d_layer;
				vec2 cur_uv = ray_uv_max + step_uv;
				vec3 cur_ws = ray_ws_max + step_ws;
				float cur_layer = 1.0 + d_layer;

				vec2 prev_uv = cur_uv;
				vec3 prev_ws = cur_ws;
				float prev_layer = 1.0;
				float prev_h = pom_scale;
				float hit_h = 0.0;
				float hit_layer = cur_layer;
				bool hit = false;

				vec2 fin_uv = vec2(0.0);
				vec3 fin_ws = vec3(0.0);
				const float kRadFall = uintBitsToFloat(0xc1033bcdu);

				for (int st = 0; st < num_steps; ++st) {
					vec3 p_rel = (world_pos + cur_ws) - wave_center;
					float dist = sqrt(flushf(dot(p_rel, p_rel)));
					float r_env = exp2(fall_pow * log2(flushf(gmax(0.0, fma(kRadFall, dist, 1.0)))));
					float r_ph = gmin(radial_max, gmax(0.0, fma(radial_freq, -dist, phase_off)));
					float h = 0.5 * ((decay_env * r_env) * w_b) * fma(dir_gain, sin_turns((-wave_freq) * r_ph), dir_gain);
					if (h > cur_layer) {
						hit = true;
						hit_h = h;
						hit_layer = cur_layer;
						break;
					}
					prev_layer = cur_layer;
					prev_h = h;
					prev_uv = cur_uv;
					prev_ws = cur_ws;
					cur_layer += d_layer;
					cur_uv += step_uv;
					cur_ws += step_ws;
				}

				if (hit) {
					float denom = ((-prev_layer) + (-hit_h)) + hit_layer + prev_h;
					float frac = (1.0 / flushf(denom)) * (prev_h - prev_layer);
					fin_uv = fma(step_uv, vec2(frac), prev_uv);
					fin_ws = fma(step_ws, vec3(frac), prev_ws);
				}

				uv.x = clamp01_nan0(gmax(center.x - ext_x, gmin(center.x + ext_x, fin_uv.x + uv.x)));
				uv.y = clamp01_nan0(gmax(center.y - ext_y, gmin(center.y + ext_y, fin_uv.y + uv.y)));

				vec3 rel0 = world_pos - wave_center;
				vec3 rel_hit = (world_pos + fin_ws) - wave_center;
				vec3 dir0 = rel0 * inversesqrt(flushf(dot(rel0, rel0)));
				float dist_hit = sqrt(flushf(dot(rel_hit, rel_hit)));

				float r_ph_hit = gmin(radial_max, gmax(0.0, fma(radial_freq, -dist_hit, phase_off)));
				float r_env_hit = exp2(fall_pow * log2(flushf(gmax(0.0, fma(kRadFall, dist_hit, 1.0)))));
				float ang = uintBitsToFloat(0x40c90fdbu) * r_ph_hit;

				float s_slope = sin_turns(0.159155 * fma(wave_freq, ang, uintBitsToFloat(0x3fc90fdbu)));
				float s_crest = sin_turns(0.159155 * (wave_freq * (-ang)));

				vec3 axis = cross(dir0, v_norm);
				vec3 tang_rot = cross(axis, v_norm);
				vec3 n_pert = norm3(fma(vec3(s_slope), tang_rot, v_norm));

				float wave_str = ((ao_amp * r_env_hit) * decay_env) * dir_gain * w_b;
				res.mask = ((norm_amp * r_env_hit) * decay_env) * dir_gain * w_b;
				res.rough_mod = fma(wave_str, fma(0.5, s_crest, 0.5) - 1.0, 1.0);
				res.tn_x = dot(n_pert, v_tang);
				res.tn_y = dot(n_pert, bitang);
			}
		}
	}

	return res;
}

void main() {
	const float mip_bias = srt_f(356u);
	const vec2 uv_orig = in_param_7.xy;
	vec2 uv = uv_orig;

	// --- Alpha test / discard (L1-19) ---
	float alpha_cut = texture(sampler2D(image_3[0], samplers[0]), uv_orig, mip_bias).x;
	if (0.5 > alpha_cut) {
		discard;
	}

	const vec2 uv_mask = in_param_7.zw;
	const uint region_id = floatBitsToUint(in_param_8.x);
	const vec3 world_pos = in_param_0.xyz;
	const vec3 v_norm = in_param_1.xyz;
	const vec3 v_tang = in_param_2.xyz;
	const vec3 view_ts = in_param_6.xyz;

	const vec3 cam_pos = vec3(srt_f(357u), srt_f(358u), srt_f(359u));
	vec3 to_cam = cam_pos - world_pos;
	const vec3 view_dir = to_cam * inversesqrt(flushf(dot(to_cam, to_cam)));

	// --- 4-slot procedural impact UV-ripple & POM waves (L20-1718) ---
	const uint ub0_base = ((vsharp.w[0] >> 0u) & 0xffu) >> 2u;
	const uint ub1_base = ((vsharp.w[0] >> 8u) & 0xffu) >> 2u;
	const uint ub2_base = ((vsharp.w[0] >> 16u) & 0xffu) >> 2u;
	const uint ub3_base = ((vsharp.w[0] >> 24u) & 0xffu) >> 2u;

	ImpactSlot sl0 = ImpactSlot(
		uniform_buffers[0].d[ub0_base], uintBitsToFloat(uniform_buffers[0].d[ub0_base + 1u]),
		360u, 361u, 362u,  367u, 368u, 369u, 370u,
		371u, 372u, 373u, 374u,  375u, 376u, 377u, 378u,  379u, 380u,
		381u, 382u, 383u, 384u,  385u, 386u, 387u, 388u,  389u, 390u, 391u, 392u,  393u, 394u, 395u
	);
	ImpactSlot sl1 = ImpactSlot(
		uniform_buffers[1].d[ub1_base], uintBitsToFloat(uniform_buffers[1].d[ub1_base + 1u]),
		396u, 397u, 398u,  409u, 410u, 411u, 412u,
		401u, 402u, 399u, 400u,  403u, 404u, 405u, 406u,  407u, 408u,
		413u, 414u, 415u, 416u,  417u, 418u, 419u, 420u,  421u, 422u, 423u, 424u,  425u, 426u, 427u
	);
	ImpactSlot sl2 = ImpactSlot(
		uniform_buffers[2].d[ub2_base], uintBitsToFloat(uniform_buffers[2].d[ub2_base + 1u]),
		428u, 429u, 430u,  441u, 442u, 443u, 444u,
		433u, 434u, 431u, 432u,  435u, 436u, 437u, 438u,  439u, 440u,
		445u, 446u, 447u, 448u,  449u, 450u, 451u, 452u,  453u, 454u, 455u, 456u,  457u, 458u, 459u
	);
	ImpactSlot sl3 = ImpactSlot(
		uniform_buffers[3].d[ub3_base], uintBitsToFloat(uniform_buffers[3].d[ub3_base + 1u]),
		460u, 461u, 462u,  473u, 474u, 475u, 476u,
		465u, 466u, 463u, 464u,  467u, 468u, 469u, 470u,  471u, 472u,
		445u, 446u, 447u, 448u,  477u, 478u, 479u, 480u,  481u, 482u, 483u, 484u,  485u, 486u, 487u
	);

	ImpactOut io0 = eval_impact_slot(sl0, uv, uv_orig, uv_mask, region_id, world_pos, v_norm, v_tang, view_dir, view_ts, true);
	ImpactOut io1 = eval_impact_slot(sl1, uv, uv_orig, uv_mask, region_id, world_pos, v_norm, v_tang, view_dir, view_ts, false);
	ImpactOut io2 = eval_impact_slot(sl2, uv, uv_orig, uv_mask, region_id, world_pos, v_norm, v_tang, view_dir, view_ts, false);
	ImpactOut io3 = eval_impact_slot(sl3, uv, uv_orig, uv_mask, region_id, world_pos, v_norm, v_tang, view_dir, view_ts, false);

	// --- 8-zone facial bruise/cut/swelling damage system (L1719-2006) ---
	vec4 s_img1 = texture(sampler2D(image_3[1], samplers[0]), uv, mip_bias);

	float p3_w = in_param_3.w;
	float arr_pos = 5.0 * p3_w;
	float arr_l0 = floor(arr_pos);
	float arr_l1 = roundEven(arr_l0 - 1.0);
	float arr_frac = fract_f32(arr_pos);
	float arr_y1 = texture(sampler2DArray(image_4[0], samplers[0]), vec3(uv, arr_l1), mip_bias).y;
	float arr_y0 = texture(sampler2DArray(image_4[0], samplers[0]), vec3(uv, arr_l0), mip_bias).y;
	float arr_val = (0.0 < p3_w)
		? ((1.0 <= arr_pos) ? fma(arr_y0 - arr_y1, arr_frac, arr_y1) : fma(arr_frac, arr_y0 - 1.0, 1.0))
		: 1.0;

	// Facial damage zone UV affines & damage levels (srt[363..366], srt[489..492]).
	vec2 z_uv0 = vec2(fma(uintBitsToFloat(0x3ff63fa3u), uv.x, uintBitsToFloat(0xbf518ebbu)),
	                  fma(uintBitsToFloat(0x3fb648c5u), uv.y, uintBitsToFloat(0xbeaca8dfu)));
	vec2 z_uv1 = vec2(fma(uintBitsToFloat(0x40197a2bu), uv.x, uintBitsToFloat(0xbf76f9bdu)),
	                  fma(uintBitsToFloat(0x3f8e89fau), uv.y, uintBitsToFloat(0xbcda0712u)));
	vec2 z_uv2 = vec2(fma(uintBitsToFloat(0x3fc34552u), uv.x, uintBitsToFloat(0xbf068aa4u)),
	                  fma(uintBitsToFloat(0x3f9c363cu), uv.y, uintBitsToFloat(0xbe14d6b2u)));
	vec2 z_uv3 = vec2(fma(uintBitsToFloat(0x401399fau), uv.x, uintBitsToFloat(0xbf2bcee1u)),
	                  fma(uintBitsToFloat(0x3fd54c3bu), uv.y, uintBitsToFloat(0xbf0aba97u)));
	vec2 z_uv4 = vec2(fma(uintBitsToFloat(0x4065e295u), uv.x, uintBitsToFloat(0xbfa7e877u)),
	                  fma(uintBitsToFloat(0x3fd4189au), uv.y, uintBitsToFloat(0xbeed60c2u)));
	vec2 z_uv5 = vec2(fma(uintBitsToFloat(0x40022922u), uv.x, uintBitsToFloat(0xbdedd460u)),
	                  fma(uintBitsToFloat(0x3fa52ec0u), uv.y, uintBitsToFloat(0xbe510e1cu)));
	vec2 z_uv6 = vec2(fma(uintBitsToFloat(0x3ff06bb5u), uv.x, uintBitsToFloat(0xbe7f09ceu)),
	                  fma(uintBitsToFloat(0x3f971600u), uv.y, uintBitsToFloat(0xbddcb4d3u)));
	vec2 z_uv7 = vec2(uintBitsToFloat(0x3fb0e4b1u) * uv.x,
	                  fma(uintBitsToFloat(0x3f8f7f6du), uv.y, uintBitsToFloat(0xbd21a2c9u)));

	float d_fl[8];
	d_fl[0] = floor(srt_f(363u)); d_fl[1] = floor(srt_f(364u));
	d_fl[2] = floor(srt_f(365u)); d_fl[3] = floor(srt_f(366u));
	d_fl[4] = floor(srt_f(489u)); d_fl[5] = floor(srt_f(490u));
	d_fl[6] = floor(srt_f(491u)); d_fl[7] = floor(srt_f(492u));

	vec3 dz[8];
	dz[0] = texture(sampler2DArray(image_4[1], samplers[1]), vec3(z_uv0, roundEven(gmax(0.0, d_fl[0] - 1.0))), mip_bias).rgb;
	dz[1] = texture(sampler2DArray(image_4[2], samplers[1]), vec3(z_uv1, roundEven(gmax(0.0, d_fl[1] - 1.0))), mip_bias).rgb;
	dz[2] = texture(sampler2DArray(image_4[3], samplers[1]), vec3(z_uv2, roundEven(gmax(0.0, d_fl[2] - 1.0))), mip_bias).rgb;
	dz[3] = texture(sampler2DArray(image_4[4], samplers[1]), vec3(z_uv3, roundEven(gmax(0.0, d_fl[3] - 1.0))), mip_bias).rgb;
	dz[4] = texture(sampler2DArray(image_4[8], samplers[1]), vec3(z_uv4, roundEven(gmax(0.0, d_fl[4] - 1.0))), mip_bias).rgb;
	dz[5] = texture(sampler2DArray(image_4[6], samplers[1]), vec3(z_uv5, roundEven(gmax(0.0, d_fl[5] - 1.0))), mip_bias).rgb;
	dz[6] = texture(sampler2DArray(image_4[9], samplers[1]), vec3(z_uv6, roundEven(gmax(0.0, d_fl[6] - 1.0))), mip_bias).rgb;
	dz[7] = texture(sampler2DArray(image_4[7], samplers[1]), vec3(z_uv7, roundEven(gmax(0.0, d_fl[7] - 1.0))), mip_bias).rgb;

	float dm[8];
	for (int i = 0; i < 8; ++i) {
		dm[i] = srgb_to_linear_dmg(dz[i].g, d_fl[i] != 0.0);
	}

	// Damage normal maps from image_4[5] (samplers[2], 8 layers: 6, 5, 7, 4, 3, 1, 0, 2).
	vec4 dn0 = texture(sampler2DArray(image_4[5], samplers[2]), vec3(z_uv0, 6.0), mip_bias);
	vec4 dn1 = texture(sampler2DArray(image_4[5], samplers[2]), vec3(z_uv1, 5.0), mip_bias);
	vec4 dn2 = texture(sampler2DArray(image_4[5], samplers[2]), vec3(z_uv2, 7.0), mip_bias);
	vec4 dn3 = texture(sampler2DArray(image_4[5], samplers[2]), vec3(z_uv3, 4.0), mip_bias);
	vec4 dn4 = texture(sampler2DArray(image_4[5], samplers[2]), vec3(z_uv4, 3.0), mip_bias);
	vec4 dn5 = texture(sampler2DArray(image_4[5], samplers[2]), vec3(z_uv5, 1.0), mip_bias);
	vec4 dn6 = texture(sampler2DArray(image_4[5], samplers[2]), vec3(z_uv6, 0.0), mip_bias);
	vec4 dn7 = texture(sampler2DArray(image_4[5], samplers[2]), vec3(z_uv7, 2.0), mip_bias);

	float dmg_w_sum = (arr_val - 1.0) + (dm[0] - 1.0) + (dm[1] - 1.0) + (dm[2] - 1.0)
	                + (dm[3] - 1.0) + (dm[4] - 1.0) + (dm[5] - 1.0) + (dm[6] - 1.0) + (dm[7] - 1.0);
	float dmg_nx = (1.0 - arr_val) * (s_img1.x * s_img1.w)
	             + (1.0 - dm[0]) * (dn0.x * dn0.w) + (1.0 - dm[1]) * (dn1.x * dn1.w)
	             + (1.0 - dm[2]) * (dn2.x * dn2.w) + (1.0 - dm[3]) * (dn3.x * dn3.w)
	             + (1.0 - dm[4]) * (dn4.x * dn4.w) + (1.0 - dm[5]) * (dn5.x * dn5.w)
	             + (1.0 - dm[6]) * (dn6.x * dn6.w) + (1.0 - dm[7]) * (dn7.x * dn7.w);
	float dmg_ny = (1.0 - arr_val) * s_img1.y
	             + (1.0 - dm[0]) * dn0.y + (1.0 - dm[1]) * dn1.y
	             + (1.0 - dm[2]) * dn2.y + (1.0 - dm[3]) * dn3.y
	             + (1.0 - dm[4]) * dn4.y + (1.0 - dm[5]) * dn5.y
	             + (1.0 - dm[6]) * dn6.y + (1.0 - dm[7]) * dn7.y;

	float dmg_n_scale = srt_f(488u); // s4+1712
	vec2 dmg_n_xy = vec2(fma(2.0, dmg_nx, dmg_w_sum), fma(2.0, dmg_ny, dmg_w_sum)) * dmg_n_scale;

	// Track deepest damage zone (minimum mask across dm[0..7] and arr_val) for spec/rough override.
	float min_dm = dm[0];
	float dmg_r_sel = dz[0].r;
	float dmg_b_sel = dz[0].b;
	for (int i = 1; i < 8; ++i) {
		if (dm[i] < min_dm) {
			min_dm = dm[i];
			dmg_r_sel = dz[i].r;
			dmg_b_sel = dz[i].b;
		}
	}
	bool arr_is_min = (arr_val < min_dm);
	float dmg_min_all = gmin(arr_val, min_dm); // v48

	// --- 40-channel facial wrinkle / blendshape masks (image_4[10], 10 slices, L1970-2060) ---
	vec4 wm0 = texture(sampler2DArray(image_4[10], samplers[0]), vec3(uv_orig, 0.0), mip_bias);
	vec4 wm1 = texture(sampler2DArray(image_4[10], samplers[0]), vec3(uv_orig, 1.0), mip_bias);
	vec4 wm2 = texture(sampler2DArray(image_4[10], samplers[0]), vec3(uv_orig, 2.0), mip_bias);
	vec4 wm3 = texture(sampler2DArray(image_4[10], samplers[0]), vec3(uv_orig, 3.0), mip_bias);
	vec4 wm4 = texture(sampler2DArray(image_4[10], samplers[0]), vec3(uv_orig, 4.0), mip_bias);
	vec4 wm5 = texture(sampler2DArray(image_4[10], samplers[0]), vec3(uv_orig, 5.0), mip_bias);
	vec4 wm6 = texture(sampler2DArray(image_4[10], samplers[0]), vec3(uv_orig, 6.0), mip_bias);
	vec4 wm7 = texture(sampler2DArray(image_4[10], samplers[0]), vec3(uv_orig, 7.0), mip_bias);
	vec4 wm8 = texture(sampler2DArray(image_4[10], samplers[0]), vec3(uv_orig, 8.0), mip_bias);
	vec4 wm9 = texture(sampler2DArray(image_4[10], samplers[0]), vec3(uv_orig, 9.0), mip_bias);

	float w_wr0 = clamp01_nan0(
		  dot(wm0, vec4(srt_f(493u), srt_f(494u), srt_f(495u), srt_f(496u)))
		+ dot(wm1, vec4(srt_f(501u), srt_f(502u), srt_f(503u), srt_f(504u)))
		+ dot(wm2, vec4(srt_f(497u), srt_f(498u), srt_f(499u), srt_f(500u)))
		+ dot(wm3, vec4(srt_f(505u), srt_f(506u), srt_f(507u), srt_f(508u)))
	);
	float w_wr1 = clamp01_nan0(
		  dot(wm4, vec4(srt_f(509u), srt_f(510u), srt_f(511u), srt_f(512u)))
		+ dot(wm5, vec4(srt_f(513u), srt_f(514u), srt_f(515u), srt_f(516u)))
	);
	float w_wr2 = clamp01_nan0(
		  dot(wm6, vec4(srt_f(517u), srt_f(518u), srt_f(519u), srt_f(520u)))
		+ dot(wm7, vec4(srt_f(521u), srt_f(522u), srt_f(523u), srt_f(524u)))
		+ dot(wm8, vec4(srt_f(527u), srt_f(528u), srt_f(529u), srt_f(530u)))
		+ dot(wm9, vec4(srt_f(531u), srt_f(532u), srt_f(533u), srt_f(534u)))
	);
	if (1.0 < (w_wr0 + w_wr1 + w_wr2)) {
		float inv_w = inversesqrt(flushf(w_wr0 * w_wr0 + w_wr1 * w_wr1 + w_wr2 * w_wr2));
		w_wr0 *= inv_w; w_wr1 *= inv_w; w_wr2 *= inv_w;
	}

	// Wrinkle albedo AO (image_4[11], layers 0..2) & wrinkle normals (image_4[12], layers 0..2).
	vec2 uv_tile0 = vec2(srt_f(525u) * uv.x, srt_f(526u) * uv.y);
	vec2 uv_tile0_orig = vec2(srt_f(525u) * uv_orig.x, srt_f(526u) * uv_orig.y);
	vec2 uv_alb = vec2(srt_f(535u) * uv.x, srt_f(536u) * uv.y);

	float wr_ao0 = texture(sampler2DArray(image_4[11], samplers[0]), vec3(uv_orig, 0.0), mip_bias).x;
	float wr_ao1 = texture(sampler2DArray(image_4[11], samplers[0]), vec3(uv_orig, 1.0), mip_bias).x;
	float wr_ao2 = texture(sampler2DArray(image_4[11], samplers[0]), vec3(uv_orig, 2.0), mip_bias).x;

	vec4 s_img2 = texture(sampler2D(image_3[2], samplers[0]), uv_tile0, mip_bias);
	vec4 s_img3 = texture(sampler2D(image_3[3], samplers[0]), uv_tile0, mip_bias);

	vec4 wn0 = texture(sampler2DArray(image_4[12], samplers[0]), vec3(uv_tile0_orig, 0.0), mip_bias);
	vec4 wn1 = texture(sampler2DArray(image_4[12], samplers[0]), vec3(uv_tile0_orig, 1.0), mip_bias);
	vec4 wn2 = texture(sampler2DArray(image_4[12], samplers[0]), vec3(uv_tile0_orig, 2.0), mip_bias);

	vec3 s_img4 = texture(sampler2D(image_3[4], samplers[3]), uv_alb, mip_bias).rgb;

	// Blend base normal (s_img2 -> s_img3 via in_param_0.w) + 3 wrinkle normals (wn0, wn1, wn2).
	float p0_w = in_param_0.w;
	vec2 nb2_xy = vec2(fma(2.0, s_img2.x * s_img2.w, -1.0), fma(2.0, s_img2.y, -1.0));
	vec2 nb3_xy = vec2(fma(2.0, s_img3.x * s_img3.w, -1.0), fma(2.0, s_img3.y, -1.0));
	float nb2_z = sqrt(flushf(clamp01_nan0(1.0 - dot(nb2_xy, nb2_xy))));
	float nb3_z = sqrt(flushf(clamp01_nan0(1.0 - dot(nb3_xy, nb3_xy))));
	vec3 n_skin = vec3(
		fma(nb3_xy.x - nb2_xy.x, p0_w, nb2_xy.x),
		fma(p0_w, nb3_xy.y - nb2_xy.y, nb2_xy.y),
		fma(p0_w, nb3_z - nb2_z, nb2_z)
	);

	vec2 wn0_xy = vec2(fma(2.0, wn0.x * wn0.w, -1.0), fma(2.0, wn0.y, -1.0));
	vec2 wn1_xy = vec2(fma(2.0, wn1.x * wn1.w, -1.0), fma(2.0, wn1.y, -1.0));
	vec2 wn2_xy = vec2(fma(2.0, wn2.x * wn2.w, -1.0), fma(2.0, wn2.y, -1.0));
	float wn0_z = sqrt(flushf(clamp01_nan0(1.0 - dot(wn0_xy, wn0_xy))));
	float wn1_z = sqrt(flushf(clamp01_nan0(1.0 - dot(wn1_xy, wn1_xy))));
	float wn2_z = sqrt(flushf(clamp01_nan0(1.0 - dot(wn2_xy, wn2_xy))));

	// Apply 3 wrinkle layers sequentially to n_skin & s_img4 albedo.
	float w_alb_str = srt_f(537u); // s4+2224
	vec3 s4_sq = s_img4 * s_img4;
	vec3 alb_wr = mix(s_img4, wrinkle_overlay(s_img4, s4_sq, wr_ao0), w_alb_str * w_wr0);
	alb_wr = mix(alb_wr, wrinkle_overlay(s_img4, s4_sq, wr_ao1), w_alb_str * w_wr1);
	alb_wr = mix(alb_wr, wrinkle_overlay(s_img4, s4_sq, wr_ao2), w_alb_str * w_wr2);

	float wr_ao_blend = mix(mix(mix(1.0, (wr_ao0 <= 0.5) ? (2.0 * wr_ao0) : 1.0, w_wr0),
	                            (wr_ao1 <= 0.5) ? (2.0 * wr_ao1) : 1.0, w_wr1),
	                        (wr_ao2 <= 0.5) ? (2.0 * wr_ao2) : 1.0, w_wr2);

	vec3 n_wr = vec3(
		mix(mix(mix(n_skin.x, n_skin.x + wn0_xy.x, w_wr0), n_skin.x + wn1_xy.x, w_wr1), n_skin.x + wn2_xy.x, w_wr2),
		mix(mix(mix(n_skin.y, n_skin.y + wn0_xy.y, w_wr0), n_skin.y + wn1_xy.y, w_wr1), n_skin.y + wn2_xy.y, w_wr2),
		n_skin.z * mix(mix(mix(1.0, wn0_z, w_wr0), wn1_z, w_wr1), wn2_z, w_wr2)
	);
	n_wr = norm3(n_wr);

	// --- Facial hair / brow / detail normals & world normal (image_3[5..15], L2253-2459) ---
	float s_img5 = texture(sampler2D(image_3[5], samplers[0]), uv, mip_bias).x;
	vec2 uv_sub = vec2(
		(uv_alb.x - srt_f(538u)) * (1.0 / flushf((srt_f(540u) == 0.0 || srt_f(541u) == 0.0) ? 1.0 : srt_f(540u))),
		(uv_alb.y - srt_f(539u)) * (1.0 / flushf((srt_f(540u) == 0.0 || srt_f(541u) == 0.0) ? 1.0 : srt_f(541u)))
	);
	vec2 uv_tile1 = vec2(srt_f(544u) * uv.x, srt_f(545u) * uv.y);

	vec4 s_img6  = texture(sampler2D(image_3[6],  samplers[2]), uv_alb, mip_bias);
	vec4 s_img7  = texture(sampler2D(image_3[7],  samplers[2]), uv_alb, mip_bias);
	vec4 s_img8  = texture(sampler2D(image_3[8],  samplers[2]), uv_sub, mip_bias);
	vec2 s_img9  = texture(sampler2D(image_3[9],  samplers[1]), uv_sub, mip_bias).rg;
	vec3 s_img10 = texture(sampler2D(image_3[10], samplers[1]), uv_alb, mip_bias).rgb;
	vec3 s_img11 = texture(sampler2D(image_3[11], samplers[1]), uv_alb, mip_bias).rgb;
	vec2 s_img12 = texture(sampler2D(image_3[12], samplers[0]), uv, mip_bias).rg;
	vec4 s_img13 = texture(sampler2D(image_3[13], samplers[0]), uv_tile0, mip_bias);
	float s_img14 = texture(sampler2D(image_3[14], samplers[0]), uv, mip_bias).x;
	vec3 s_img15 = texture(sampler2D(image_3[15], samplers[0]), uv_tile1, mip_bias).rgb;

	float dmg_spec_final  = arr_is_min ? s_img12.r : dmg_r_sel;
	float dmg_rough_final = arr_is_min ? s_img12.g : dmg_b_sel;

	// Combine facial hair / brow detail normals (s_img6..8) onto n_wr.
	vec3 n_face = norm3(vec3(
		fma(2.0, s_img8.x * s_img8.w + s_img6.x * s_img6.w + s_img7.x * s_img7.w, n_wr.x - 3.0),
		fma(2.0, s_img8.y + s_img6.y + s_img7.y, n_wr.y - 3.0),
		n_wr.z
	));

	// Hair/brow mask combining s_img5, s_img9, s_img10, s_img11.
	float hair_m = 1.0 - gmax(gmax(1.0 - s_img11.r, 1.0 - s_img9.r), 1.0 - s_img10.r);
	float skin_mask = gmin(s_img5, hair_m); // v8

	// RNM detail normal (s_img15) scaled by srt[542] * s_img14 * skin_mask.
	float det_str = (srt_f(542u) * s_img14) * skin_mask;
	vec2 n15_xy = fma(vec2(2.0), s_img15.xy, vec2(-1.0));
	float n15_z = sqrt(flushf(clamp01_nan0(1.0 - dot(n15_xy, n15_xy))));
	vec3 t_rnm = vec3(n_face.xy, n_face.z + 1.0);
	vec3 u_rnm = vec3(-det_str * n15_xy, fma(det_str, n15_z - 1.0, 1.0));
	vec3 n_rnm = norm3(t_rnm * dot(t_rnm, u_rnm) - u_rnm * t_rnm.z);

	// Add 4-slot impact normals + micro-normal (s_img13) + 8-zone damage normal (dmg_n_xy).
	vec2 imp_tn = clamp01_nan0(gmax(0.0, io0.mask)) * vec2(io0.tn_x, io0.tn_y)
	            + clamp01_nan0(gmax(0.0, io1.mask)) * vec2(io1.tn_x, io1.tn_y)
	            + clamp01_nan0(gmax(0.0, io2.mask)) * vec2(io2.tn_x, io2.tn_y)
	            + clamp01_nan0(gmax(0.0, io3.mask)) * vec2(io3.tn_x, io3.tn_y);
	float imp_inv_len = inversesqrt(flushf(1.0 + dot(imp_tn, imp_tn)));

	float p2_w = clamp01_nan0(gmax(0.0, in_param_2.w));
	vec2 n13_xy = vec2(fma(2.0 * s_img13.w, s_img13.x, -1.0), fma(2.0, s_img13.y, -1.0));
	vec3 n_ts = norm3(vec3(
		fma(n13_xy.x, p2_w, fma(imp_inv_len, imp_tn.x, n_rnm.x)),
		fma(n13_xy.y, p2_w, fma(imp_inv_len, imp_tn.y, n_rnm.y)),
		n_rnm.z
	));

	float dmg_n_blend = clamp01_nan0(fma(-dmg_min_all, srt_f(543u), srt_f(543u))); // v31
	vec3 n_ts_final = vec3(
		fma(dmg_n_xy.x - n_ts.x, dmg_n_blend, n_ts.x),
		fma(dmg_n_xy.y - n_ts.y, dmg_n_blend, n_ts.y),
		fma(dmg_n_blend, -n_ts.z, n_ts.z + dmg_n_blend)
	);

	mat3 tbn = mat3(
		vec3(in_param_3.x, in_param_4.x, in_param_5.x),
		vec3(in_param_3.y, in_param_4.y, in_param_5.y),
		vec3(in_param_3.z, in_param_4.z, in_param_5.z)
	);
	vec3 N_world = norm3(tbn * n_ts_final);
	float ndv = dot(view_dir, N_world);
	if (!(ndv > 0.0)) {
		float n2 = dot(N_world, N_world);
		vec3 n_proj = N_world - ndv * view_dir;
		N_world = n_proj * inversesqrt(flushf(fma((1.0 / flushf(n2)) * (-ndv), ndv, 1.0)));
	}
	vec3 Nw = norm3(N_world);

	// --- Albedo, facial hair/makeup/tattoo tinting, HSV shift & SH evaluation (L2460-2849) ---
	vec2 uv_img16 = vec2(uv_alb.x, fma(2.0, uv_alb.y, -1.0));
	vec3 s_img16 = texture(sampler2D(image_3[16], samplers[1]), uv_img16, mip_bias).rgb;
	vec4 s_img17 = texture(sampler2D(image_3[17], samplers[3]), uv_alb, mip_bias);
	vec3 s_img18 = texture(sampler2D(image_3[18], samplers[3]), uv, mip_bias).rgb;
	vec2 uv_det2 = vec2(srt_f(578u) * uv.x, srt_f(579u) * uv.y);
	vec3 s_img19 = texture(sampler2D(image_3[19], samplers[0]), uv_det2, mip_bias).rgb;
	vec4 s_img20 = texture(sampler2D(image_3[20], samplers[0]), uv_orig, mip_bias);

	// Blend base skin albedo (alb_wr) with s_img17 + 3 facial hair/brow/tattoo color layers (srt[550..564]).
	float s_549 = srt_f(549u);
	vec3 alb0;
	for (int c = 0; c < 3; ++c) {
		float a17 = s_img17[c], aw = alb_wr[c];
		alb0[c] = fma(s_img17.a, fma(s_549, fma(a17, aw, -a17), a17 - aw), aw);
	}
	vec3 c_hair0 = vec3(srt_f(553u), srt_f(554u), srt_f(555u)) * s_img9.g;
	vec3 c_hair1 = mix(vec3(srt_f(556u), srt_f(557u), srt_f(558u)),
	                   vec3(srt_f(550u), srt_f(551u), srt_f(552u)), 1.0 - s_img10.g);
	vec3 c_hair2 = mix(vec3(srt_f(559u), srt_f(560u), srt_f(561u)),
	                   vec3(srt_f(562u), srt_f(563u), srt_f(564u)), 1.0 - s_img11.g);
	alb0 = mix(alb0, c_hair0, 1.0 - s_img9.r);
	alb0 = mix(alb0, c_hair1, 1.0 - s_img10.r);
	alb0 = mix(alb0, c_hair2, 1.0 - s_img11.r);

	// HSV saturation boost (s_img16, srt[546..548], srt[577]).
	vec3 tint_sq = vec3(srt_f(546u), srt_f(547u), srt_f(548u));
	tint_sq *= tint_sq;
	vec3 rgb_src = tint_sq * (1.0 - s_img16.b) * uintBitsToFloat(0x3ee8ba2eu);
	float gb_max = gmax(rgb_src.g, rgb_src.b);
	float gb_min = gmin(rgb_src.g, rgb_src.b);
	bool g_lt_b = (rgb_src.g < rgb_src.b);
	float v_max = gmax(rgb_src.r, gb_max);
	float r_min_gb = gmin(rgb_src.r, gb_max);
	bool r_lt_gb = (rgb_src.r < gb_max);
	float v_min = gmin(gb_min, r_min_gb);
	float chroma = v_max - v_min;
	float sat = (1.0 / flushf(v_max + uintBitsToFloat(0x3727c5acu))) * chroma;
	float sat_boost = (uintBitsToFloat(0x3c23d70au) < sat)
		? clamp01_nan0(sat * (1.0 + srt_f(577u))) : 0.0;
	float hue_off = r_lt_gb ? (g_lt_b ? uintBitsToFloat(0x3f2aaaabu) : uintBitsToFloat(0xbeaaaaabu))
	                        : (g_lt_b ? -1.0 : 0.0);
	float hue = abs(fma(r_min_gb - gb_min, 1.0 / flushf(fma(6.0, chroma, uintBitsToFloat(0x3727c5acu))), hue_off));
	vec3 hsv_k = vec3(
		clamp01_nan0(abs(fma(6.0, hue, -3.0)) - 1.0),
		clamp01_nan0(2.0 - abs(6.0 * hue - 2.0)),
		clamp01_nan0(2.0 - abs(6.0 * hue - 4.0))
	);
	vec3 hsv_rgb = (hsv_k - 1.0) * (sat_boost * v_max) + v_max;

	float w_img16 = 1.0 - s_img16.r;
	float s_565 = srt_f(565u); // s4+16
	float wet_pow = gmin(s_img20.a, exp2(srt_f(580u) * log2(flushf(abs(s_565))))); // v65
	vec3 alb_pre_ov = mix(alb0, hsv_rgb, w_img16);

	float p1_w = in_param_1.w;
	float p4_w = in_param_4.w;
	float mask_ov = gmax(
		srt_f(584u) * s_img20.g * clamp01_nan0(s_565 + s_img20.a - 1.0),
		s_img20.g * p4_w
	);
	vec3 c_overlay = vec3(srt_f(568u), srt_f(569u), srt_f(585u));
	vec3 alb_base;
	for (int c = 0; c < 3; ++c) {
		float m2 = fma(p1_w * alb_pre_ov[c], s_img18[c] - 1.0, alb_pre_ov[c]);
		float oc = c_overlay[c];
		float ov = (0.5 > m2) ? (2.0 * m2 * (oc * oc))
		                      : fma(1.0 - oc * oc, fma(2.0, m2, -2.0), 1.0);
		alb_base[c] = fma(mask_ov, ov - m2, m2);
	}

	float bias_tc = srt_f(576u);
	vec3 c_tint0 = vec3(srt_f(573u), srt_f(574u), srt_f(575u));
	vec3 c_tint1 = vec3(srt_f(593u), srt_f(594u), srt_f(595u));
	vec3 alb_t0 = vec3(
		tone_curve(alb_base.r, c_tint0.r, bias_tc),
		tone_curve(alb_base.g, c_tint0.g, bias_tc),
		tone_curve(alb_base.b, c_tint0.b, bias_tc)
	);
	vec3 alb_t1 = vec3(
		tone_curve(alb_base.r, c_tint1.r, bias_tc),
		tone_curve(alb_base.g, c_tint1.g, bias_tc),
		tone_curve(alb_base.b, c_tint1.b, bias_tc)
	);

	// --- L2 Spherical Harmonics diffuse irradiance (buffers[4], 9 taps, L2627-2747) ---
	const uint buf4_base = (vsharp.w[1] & 0xffu) >> 2u;
	const uint sh_base = floatBitsToUint(in_param_9.x);
	vec3 sh0 = load_sh_coeff(buf4_base, sh_base + 0u);
	vec3 sh1 = load_sh_coeff(buf4_base, sh_base + 1u);
	vec3 sh2 = load_sh_coeff(buf4_base, sh_base + 2u);
	vec3 sh3 = load_sh_coeff(buf4_base, sh_base + 3u);
	vec3 sh4 = load_sh_coeff(buf4_base, sh_base + 4u);
	vec3 sh5 = load_sh_coeff(buf4_base, sh_base + 5u);
	vec3 sh6 = load_sh_coeff(buf4_base, sh_base + 6u);
	vec3 sh7 = load_sh_coeff(buf4_base, sh_base + 7u);
	vec3 sh8 = load_sh_coeff(buf4_base, sh_base + 8u);

	float nx2_m_nz2 = fma(-Nw.z, Nw.z, Nw.x * Nw.x);
	vec3 sh_acc = (sh0 - sh4)
	            + sh8 * nx2_m_nz2
	            + sh7 * (Nw.x * Nw.z)
	            + sh1 * Nw.x
	            + sh3 * Nw.z
	            + (sh4 * (3.0 * Nw.y) + sh2 + sh5 * Nw.x + sh6 * Nw.z) * Nw.y;
	vec3 sh_s = sh_acc * srt_f(586u);
	vec3 sh_irr = vec3(gmax(0.0, sh_s.r), gmax(0.0, sh_s.g), gmax(0.0, sh_s.b)) * srt_f(661u);

	// --- Animated sweat / droplets, Toksvig AA, remaining masks (image_3[21..26], L2848-3385) ---
	vec2 uv_sw0 = vec2(srt_f(596u) * uv.x, srt_f(597u) * uv.y);
	vec2 uv_sw2 = vec2(srt_f(598u) * uv.x, srt_f(599u) * uv.y);
	vec2 s_img21 = texture(sampler2D(image_3[21], samplers[0]), uv_sw0, mip_bias).rg;
	vec4 s_img22 = texture(sampler2D(image_3[22], samplers[0]), uv_sw2, mip_bias);
	vec3 s_img23 = texture(sampler2D(image_3[23], samplers[0]), uv_sw0, mip_bias).rgb;

	float time_s = srt_f(602u);
	float sw_speed = srt_f(603u);
	float sw_t_u = fma(500.0, s_img21.r, time_s);
	float sw_t_v = fma(500.0, s_img21.g, time_s);
	float sw_off_u = fma(sw_speed, sw_t_u, fma(s_img21.r, 500.0, sin_turns(uintBitsToFloat(0xbe22f983u) * (sw_speed * sw_t_u))));
	float sw_off_v = fma(sw_speed, sw_t_v, fma(s_img21.g, 500.0, sin_turns(uintBitsToFloat(0xbe22f983u) * (sw_speed * sw_t_v))));
	vec2 uv_sw1 = vec2(fma(srt_f(604u), uv.x, -sw_off_u), fma(srt_f(605u), uv.y, -sw_off_v));
	float s_img24_a = texture(sampler2D(image_3[24], samplers[0]), uv_sw1, mip_bias).a;

	vec2 s_img25 = texture(sampler2D(image_3[25], samplers[0]), uv, mip_bias).rg;
	vec2 s_img26 = texture(sampler2D(image_3[26], samplers[0]), uv, mip_bias).rg;

	float wet_lvl = gmin(s_565, s_img20.a);
	bool wet_mask_b = (s_565 >= (s_img20.b + uintBitsToFloat(0x3a83126fu)));
	bool wet_mask_r = (s_565 >= (s_img20.r + uintBitsToFloat(0x3a83126fu)));

	float sw_hi0 = clamp01_nan0(4.0 * s_img21.r);
	float sw_lo0 = clamp01_nan0(sw_hi0 - srt_f(609u));
	float sw_r0 = (1.0 / flushf(1.0 - srt_f(601u))) * clamp01_nan0(wet_lvl - srt_f(601u));
	float sw_t0 = clamp01_nan0((1.0 / flushf(sw_hi0 - sw_lo0)) * (sw_r0 - sw_lo0));
	float sw_sm0 = wet_mask_b ? (sw_t0 * sw_t0 * fma(-2.0, sw_t0, 3.0)) : 0.0;

	float sw_lo1 = clamp01_nan0(s_img22.b - srt_f(607u));
	float sw_r1 = (1.0 / flushf(1.0 - srt_f(600u))) * clamp01_nan0(wet_lvl - srt_f(600u));
	float sw_t1 = clamp01_nan0((1.0 / flushf(s_img22.b - sw_lo1)) * (sw_r1 - sw_lo1));
	float sw_sm1 = wet_mask_r ? (sw_t1 * sw_t1 * fma(-2.0, sw_t1, 3.0)) : 0.0;

	float wet_eff = fma(-wet_pow, dmg_n_blend, wet_pow); // v24
	float coat_flat = srt_f(608u) * wet_eff;
	float streak_w = sw_sm1 * gmed3(1.0, -(fma(2.0, s_img22.a, -1.0)), 0.0); // v6
	float tang_up = clamp01_nan0(fma(v_tang.x, v_norm.z, v_norm.x * (-v_tang.z)));
	float drop_w = ((s_img23.b * s_img24_a) * sw_sm0) * tang_up; // v18
	float streak_n_w = skin_mask * streak_w;
	float drop_n_w = skin_mask * drop_w;

	vec3 n_coat_ts = vec3(
		fma(coat_flat, -n_ts_final.x, n_ts_final.x),
		fma(coat_flat, -n_ts_final.y, n_ts_final.y),
		fma(coat_flat, -n_ts_final.z, n_ts_final.z + coat_flat)
	);
	n_coat_ts.x = fma(fma(2.0, s_img22.r, -n_coat_ts.x) - 1.0, streak_n_w, n_coat_ts.x);
	n_coat_ts.y = fma(fma(2.0, s_img22.g, -n_coat_ts.y) - 1.0, streak_n_w, n_coat_ts.y);
	n_coat_ts.z = fma(streak_n_w, -n_coat_ts.z, n_coat_ts.z + streak_n_w);
	n_coat_ts.x = fma(fma(4.0, s_img23.r, -n_coat_ts.x) - 2.0, drop_n_w, n_coat_ts.x);
	n_coat_ts.y = fma(fma(4.0, s_img23.g, -n_coat_ts.y) - 2.0, drop_n_w, n_coat_ts.y);
	n_coat_ts.z = fma(2.0 - n_coat_ts.z, drop_n_w, n_coat_ts.z);

	vec3 N_coat = norm3(tbn * n_coat_ts);
	float ncdv = dot(view_dir, N_coat);
	if (!(ncdv > 0.0)) {
		N_coat = fma(vec3(-2.0), view_dir * ncdv, N_coat);
	}
	vec3 Nc = norm3(N_coat);

	// Hardware quad derivatives for Toksvig AA (replaces 48 DPP shuffles).
	vec3 dN1_dx = dFdxFine(N_world);
	vec3 dN1_dy = dFdyFine(N_world);
	float var_n1 = gmin(uintBitsToFloat(0x3f90c3bfu), dot(dN1_dx, dN1_dx) + dot(dN1_dy, dN1_dy));

	vec3 dN2_dx = dFdxFine(N_coat);
	vec3 dN2_dy = dFdyFine(N_coat);
	float var_n2 = gmin(uintBitsToFloat(0x3f90c3bfu), dot(dN2_dx, dN2_dx) + dot(dN2_dy, dN2_dy));

	// Cube-face & octahedral normal encodings.
	float cube_u = fma(0.5, cubesc(Nw.x, Nw.y, Nw.z), 0.5);
	float cube_v = fma(0.5, cubetc(Nw.x, Nw.y, Nw.z), 0.5);
	uint cube_id_u = cvtu(cubeid(Nw.x, Nw.y, Nw.z));

	float inv_l1_w = 1.0 / flushf(abs(Nw.x) + abs(Nw.y) + abs(Nw.z));
	vec2 oct_w = Nw.xy * inv_l1_w;
	if (0.0 > Nw.z) {
		oct_w = vec2(
			(oct_w.x >= 0.0) ? (1.0 - abs(oct_w.y)) : -(1.0 - abs(oct_w.y)),
			(oct_w.y >= 0.0) ? (1.0 - abs(oct_w.x)) : -(1.0 - abs(oct_w.x))
		);
	}
	uint oct_w_x = cvtu(fma(4095.0, clamp01_nan0(fma(0.5, oct_w.x, 0.5)), 0.5));
	uint oct_w_y = cvtu(fma(4095.0, clamp01_nan0(fma(0.5, oct_w.y, 0.5)), 0.5));
	uint oct_w_24 = (oct_w_y << 12u) | oct_w_x;

	float inv_l1_c = 1.0 / flushf(abs(Nc.x) + abs(Nc.y) + abs(Nc.z));
	vec2 oct_c = Nc.xy * inv_l1_c;
	if (0.0 > Nc.z) {
		oct_c = vec2(
			(oct_c.x >= 0.0) ? (1.0 - abs(oct_c.y)) : -(1.0 - abs(oct_c.y)),
			(oct_c.y >= 0.0) ? (1.0 - abs(oct_c.x)) : -(1.0 - abs(oct_c.x))
		);
	}
	uint oct_c_x = cvtu(fma(65535.0, clamp01_nan0(fma(0.5, oct_c.x, 0.5)), 0.5));
	uint oct_c_y = cvtu(fma(65535.0, clamp01_nan0(fma(0.5, oct_c.y, 0.5)), 0.5));

	// Main roughness, coat roughness, specular, AO, SSS & final albedo (L2663-3385).
	float r_main0 = fma(srt_f(567u) - srt_f(566u), s_img19.r, srt_f(566u));
	float w_img16_s = srt_f(582u) * w_img16;
	r_main0 = fma(w_img16_s, srt_f(581u) - r_main0, r_main0);
	float r_main_w = clamp01_nan0(r_main0 * fma(srt_f(571u) - srt_f(570u), wet_pow, srt_f(570u)));
	float r_main_dry = fma(wet_pow, srt_f(583u) - srt_f(572u), srt_f(572u));
	float r_main = fma(skin_mask, fma(dmg_n_blend, dmg_rough_final - r_main_w, r_main_w - r_main_dry), r_main_dry);
	float rm_inv = 1.0 - r_main;
	rm_inv = rm_inv * rm_inv;
	float rm_aa = clamp01_nan0(fma(uintBitsToFloat(0x3e22f981u), var_n1, rm_inv * rm_inv));
	float rm_sqrt = inversesqrt(flushf(inversesqrt(flushf(rm_aa))));
	float rm_out = gmed3(1.0, -(rm_sqrt - 1.0), 0.0);
	float mrt0_b = 0.5 + (((cube_id_u & 1u) != 0u)
		? fma(uintBitsToFloat(0x3eff0000u), rm_out, uintBitsToFloat(0x3ac0300cu))
		: fma(uintBitsToFloat(0xbeff0000u), rm_out, uintBitsToFloat(0xbac0300cu)));
	float mrt0_a = uintBitsToFloat(0x3eaaaaabu) * float(cube_id_u >> 1u);

	float ao_t1 = srt_f(606u) * fma(srt_f(619u) - srt_f(613u), s_img19.g, srt_f(613u));
	float ao_min = gmin(gmin(ao_t1, gmin(gmin(s_img11.b, s_img16.g), s_img10.b)), s_img9.g);
	float ndv_clamped = clamp01_nan0(dot(Nw, view_dir));
	float rm_sq = rm_sqrt * rm_sqrt;
	float spec_ao_exp = exp2(fma(-16.0, rm_sq, -1.0)) * log2(flushf(abs(ao_min + ndv_clamped)));
	float spec_ao_pow = fma(-fma(-7.0, rm_sq, 8.0), ndv_clamped, ndv_clamped + fma(-7.0, rm_sq, 8.0));
	float mrt1_a = clamp01_nan0(exp2(log2(flushf(clamp01_nan0(exp2(spec_ao_exp) + ao_min - 1.0))) * spec_ao_pow));
	uint ao_u8 = cvtu(fma(255.0, clamp01_nan0(gmax(0.0, ao_min)), 0.5));

	float cav_v = clamp01_nan0(fma(srt_f(618u) - srt_f(625u), skin_mask * (fma(s_img14, s_img15.b - 1.0, 1.0) - 1.0), srt_f(618u)));
	float cav_p = exp2(srt_f(630u) * log2(flushf(cav_v)));
	float env_p = exp2(srt_f(624u) * log2(flushf(clamp01_nan0(srt_f(627u) * fma(srt_f(620u) - srt_f(610u), s_img19.b, srt_f(610u))))));
	float wr_p  = exp2(srt_f(629u) * log2(flushf(clamp01_nan0(srt_f(623u) * fma(srt_f(621u) - srt_f(615u), wr_ao_blend, srt_f(615u))))));
	float ao_all = gmin(gmin(env_p, cav_p), wr_p);
	ao_all = gmin(gmin(io1.rough_mod, ao_all), io2.rough_mod);
	ao_all = clamp01_nan0(gmax(0.0, gmin(gmin(io3.rough_mod, ao_all), io0.rough_mod)));
	uint ao_all_u8 = cvtu(fma(255.0, ao_all, 0.5));
	uint mat_id_u = cvtu(srt_f(659u));
	uint mrt4_b = (mat_id_u << 8u) | ao_all_u8;

	// Specular / coat / SSS / MRT2 packing.
	float s_622_mix = fma(uintBitsToFloat(0x3ed1eb85u), srt_f(622u) - srt_f(612u), srt_f(612u));
	float spec_base = fma(srt_f(626u) - s_622_mix, w_img16_s, s_622_mix);
	float spec_wet = fma(wet_pow, srt_f(617u) - srt_f(616u), srt_f(616u));
	float spec_b0 = clamp01_nan0(spec_base * fma(srt_f(628u) - srt_f(614u), wet_pow, srt_f(614u)));
	float mrt2_b = fma(skin_mask, fma(dmg_n_blend, dmg_spec_final - spec_b0, spec_b0 - spec_wet), spec_wet);
	float spec_comb = fma(skin_mask, spec_base - spec_wet, spec_wet);

	float det_r_base = fma(dmg_n_blend, srt_f(646u) - srt_f(632u), srt_f(632u));
	det_r_base = fma(srt_f(633u) - det_r_base, wet_eff, det_r_base);
	float r_coat = clamp01_nan0(s_img25.g * det_r_base);
	r_coat = clamp01_nan0(fma(srt_f(637u) - r_coat, streak_w, r_coat));
	r_coat = clamp01_nan0(fma(srt_f(640u) - r_coat, drop_w, r_coat));
	float r_dry = fma(wet_eff, srt_f(648u) - srt_f(639u), srt_f(639u));
	float r_blended = fma(skin_mask, r_coat - r_dry, r_dry);
	float r_aa2 = 1.0 - r_blended;
	r_aa2 = r_aa2 * r_aa2;
	r_aa2 = clamp01_nan0(fma(uintBitsToFloat(0x3e22f981u), var_n2, r_aa2 * r_aa2));
	float coat_rough_final = clamp01_nan0(1.0 - inversesqrt(flushf(inversesqrt(flushf(r_aa2)))));
	uint coat_rough_u8 = cvtu(fma(255.0, coat_rough_final, 0.5));

	float s_rough0 = fma(dmg_n_blend, srt_f(649u) - srt_f(634u), srt_f(634u));
	s_rough0 = fma(srt_f(651u) - s_rough0, wet_eff, s_rough0);
	float rough_m = clamp01_nan0(spec_comb * s_rough0);
	rough_m = fma(srt_f(653u) - rough_m, streak_w, rough_m);
	float rough_dry = fma(wet_eff, srt_f(650u) - srt_f(635u), srt_f(635u));
	float rough_m_final = clamp01_nan0(fma(skin_mask, fma(srt_f(654u) - rough_m, drop_w, rough_m - rough_dry), rough_dry));
	uint rough_m_u8 = cvtu(fma(255.0, rough_m_final, 0.5));

	float ao_t0 = clamp01_nan0(srt_f(638u) * fma(srt_f(647u) - srt_f(636u), s_img25.r, srt_f(636u)));
	float ao_p0 = exp2(srt_f(641u) * log2(flushf(ao_t0)));
	float w_img16_m1 = w_img16_s - 1.0;
	float sss_v = fma(fma(ao_p0, w_img16_m1, srt_f(642u)), dmg_n_blend, ao_p0 * (-w_img16_m1));
	float wet_max = gmax(gmax(wet_eff, streak_w), drop_w);
	sss_v = fma(srt_f(643u) - sss_v, wet_max, sss_v);
	float sss_final = clamp01_nan0(fma(skin_mask, sss_v - srt_f(644u), srt_f(644u)));
	uint sss_u8 = cvtu(fma(255.0, sss_final, 0.5));

	float s26_r = fma(s_img26.r - uintBitsToFloat(0x3d4ccccdu), skin_mask, uintBitsToFloat(0x3d4ccccdu));
	float mrt2_r_val = clamp01_nan0(srt_f(656u) * fma(s26_r, srt_f(655u) - srt_f(652u), srt_f(652u)));
	mrt2_r_val = fma(srt_f(657u) - mrt2_r_val, dmg_n_blend, mrt2_r_val);
	float mrt2_r = fma(uintBitsToFloat(0x3df8f8fau), clamp01_nan0((-w_img16_m1) * mrt2_r_val), uintBitsToFloat(0x3f20a0a1u));
	float mrt2_g = clamp01_nan0(fma(w_img16_m1, clamp01_nan0(srt_f(660u) * fma(srt_f(658u) - srt_f(645u), s_img26.g, srt_f(645u))), 1.0));

	// Final albedo RGB for MRT1.rgb.
	float w_alb_b = clamp01_nan0(srt_f(587u) * dmg_min_all);
	float t_lo = clamp01_nan0((1.0 / flushf(srt_f(588u) - srt_f(611u))) * (w_alb_b - srt_f(611u)));
	float sm_lo = t_lo * t_lo * fma(-2.0, t_lo, 3.0);
	float t_hi = clamp01_nan0((1.0 / flushf(srt_f(589u) - srt_f(588u))) * (w_alb_b - srt_f(588u)));
	float sm_hi = t_hi * t_hi * fma(-2.0, t_hi, 3.0);
	bool below_mid = (srt_f(588u) > w_alb_b);

	vec3 c_alt = vec3(srt_f(590u), srt_f(591u), srt_f(592u));
	vec3 alb_hi = vec3(
		(0.5 > alb_base.r) ? (c_alt.r * (2.0 * alb_base.r)) : fma(-(2.0 - 2.0 * alb_base.r), 1.0 - c_alt.r, 1.0),
		(0.5 > alb_base.g) ? (c_alt.g * (2.0 * alb_base.g)) : fma(-(2.0 - 2.0 * alb_base.g), 1.0 - c_alt.g, 1.0),
		(0.5 > alb_base.b) ? (c_alt.b * (2.0 * alb_base.b)) : fma(-(2.0 - 2.0 * alb_base.b), 1.0 - c_alt.b, 1.0)
	);
	vec3 alb_sel = below_mid ? mix(alb_t1, alb_t0, sm_lo) : mix(alb_t0, alb_hi, sm_hi);
	vec3 alb_mix = mix(alb_base, alb_sel, dmg_n_blend);
	vec3 alb_dry = mix(alb_pre_ov, alb_pre_ov * c_tint1, dmg_n_blend);
	vec3 alb_wet_mix = mix(alb_mix, alb_dry, 1.0 - skin_mask);
	float wet_dark = fma(drop_w, drop_w - streak_w, streak_w);
	vec3 alb_final = mix(alb_wet_mix, alb_wet_mix * srt_f(631u), wet_dark);

	// --- Exact 6-MRT G-buffer exports (L3387-3392) ---
	out_mrt_0 = unpack_rtz_rgba(cube_u, cube_v, mrt0_b, mrt0_a);
	out_mrt_1 = unpack_rtz_rgba(alb_final.r, alb_final.g, alb_final.b, mrt1_a);
	out_mrt_2 = unpack_rtz_rgba(mrt2_r, mrt2_g, mrt2_b, uintBitsToFloat(0x3f56d6d7u));
	out_mrt_3 = unpack_rtz_rgba(sh_irr.r, sh_irr.g, sh_irr.b, 0.0);

	uint mrt4_w0 = (ao_u8 << 24u) | oct_w_24;
	out_mrt_4 = uvec4(oct_w_24 & 0xffffu, mrt4_w0 >> 16u, mrt4_b & 0xffffu, 0u);

	uint mrt5_sr = ((sss_u8 << 8u) | rough_m_u8) & 0xffffu;
	out_mrt_5 = uvec4(oct_c_y & 0xffffu, oct_c_x & 0xffffu, coat_rough_u8 & 0xffffu, mrt5_sr);
}
